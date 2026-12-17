#pragma once

#include "../WorkbenchAdapter.h"
#include "engine/GraphicsViewer.h"

#include <QDebug>
#include <QObject>
#include <QPointer>
#include <QStringList>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace ge::workbench::tests {

// The reference sums cover logical pixels only; the fixture's row padding
// must not contribute to the histogram or the composite mean.
struct ExpectedImage
{
    int width;
    std::uint64_t sequence;
    std::uint64_t sum;
    int minimum;
};
constexpr ExpectedImage initial{161, 0, 1400292, 24};
constexpr ExpectedImage composite{322, 1, 1400292 + 1458140, 24};
constexpr ExpectedImage nextFrame{161, 2, 1515988, 32};

inline const GraphicsImage* checkedImage(const GraphicsSourceSnapshot& snapshot, ExpectedImage expected)
{
    if (!snapshot.root || snapshot.root->images().size() != 1
        || snapshot.root->metadata().frameIndex != expected.sequence)
        return nullptr;
    const auto& image = snapshot.root->images().front().payload;
    if (!image.isValid() || image.pixelFormat != GraphicsImagePixelFormat::Mono8
        || image.width != expected.width || image.height != 97 || image.data()[0] != expected.minimum)
        return nullptr;
    if (image.width == 322 && (image.data()[160] != 104 || image.data()[161] != 28))
        return nullptr;
    std::uint64_t sum = 0;
    for (int y = 0; y < image.height; ++y) {
        const auto* row = image.data() + static_cast<std::size_t>(y) * image.stride;
        for (int x = 0; x < image.width; ++x)
            sum += row[x];
    }
    return sum == expected.sum ? &image : nullptr;
}

// Progress follows actual submission outcomes, never a fixed rendering delay.
struct Exercise final : QObject
{
    enum Step { Initial, Composite, Replay, Next, Detaching, Restoring } step = Initial;
    GraphicsSourceSnapshot original;
    GraphicsSourceSnapshot joined;
    GraphicsSourceRevision previous;
    GraphicsSourceSnapshot latest;
    QStringList pages;
    QPointer<GraphicsViewer> detached;
    int replacements = 0;

    std::optional<int> checkPlacement(WorkbenchAdapter& adapter)
    {
        auto* viewer = adapter.viewer();
        const auto binding = latest.revision.source;
        const auto snapshot = viewer->sourceSnapshot(binding);
        if (!snapshot || snapshot->revision != latest.revision || snapshot->root != latest.root
            || viewer->pageIdsForSource(binding) != pages || replacements != 1)
            return 1;
        auto* host = viewer->hostViewerForSource(binding);
        if (step == Detaching) {
            if (!adapter.status().hasDetachedView) return std::nullopt;
            if (!host || host == viewer || !host->isDetachedView()) return 1;
            detached = host;
            if (!adapter.restore()) return 1;
            step = Restoring;
            return std::nullopt;
        }
        if (detached || adapter.status().hasDetachedView) return std::nullopt;
        if (host != viewer) return 1;
        qInfo("Detach and restore preserved the committed root, revision and pages");
        return 0;
    }

    std::optional<int> advance(WorkbenchAdapter& adapter)
    {
        if (!adapter.viewer()) return 1;
        if (step == Detaching || step == Restoring)
            return checkPlacement(adapter);
        const auto status = adapter.status();
        if (status.pending)
            return std::nullopt;
        const auto snapshot = adapter.viewer()->activeSourceSnapshot();
        if (!snapshot || status.selected != FixtureKind::Image || !status.imageStatistics)
            return 1;
        if (step != Initial && (status.lastOutcome != GraphicsFrameOutcome::Applied
            || status.lastApplied != snapshot->revision || snapshot->revision.source != previous.source
            || snapshot->revision.revision <= previous.revision || !checkedImage(original, initial)))
            return 1;
        const auto expected = step == Initial ? initial : step == Next ? nextFrame : composite;
        const auto* image = checkedImage(*snapshot, expected);
        const auto& stats = *status.imageStatistics;
        const auto count = static_cast<std::uint64_t>(expected.width) * 97;
        if (!image || stats.count != count || stats.minimum != expected.minimum || stats.maximum != 238
            || !stats.bins || !std::isfinite(stats.mean)
            || std::abs(stats.mean - static_cast<double>(expected.sum) / count) > 1e-8)
            return 1;
        previous = snapshot->revision;
        qInfo() << "Committed image:" << previous.revision << image->width << image->height
                << "min/max/mean/bins:" << stats.minimum << stats.maximum << stats.mean << stats.bins;
        switch (step) {
        case Initial:
            original = *snapshot;
            if (!adapter.composite()) return 1;
            step = Composite;
            break;
        case Composite:
            joined = *snapshot;
            if (!adapter.rerun()) return 1;
            step = Replay;
            break;
        case Replay:
            if (status.lastImportCopyBytes != 0 || image->data() != joined.root->images().front().payload.data())
                return 1;
            // Queue and replace without yielding. A later positive commit plus
            // its event count proves that stale work did not also publish.
            connect(adapter.viewer(), &GraphicsViewer::primaryFrameCommitted, this,
                [this](const GraphicsPrimaryCommit& commit) {
                    if (commit.change == GraphicsPrimaryChange::Replaced && commit.snapshot
                        && commit.snapshot->revision.source == original.revision.source)
                        ++replacements;
                });
            if (!adapter.requestSyntheticFrame(FixtureKind::Image, 99) || !adapter.status().pending) return 1;
            adapter.cancelPending();
            if (adapter.status().pending || replacements
                || !adapter.requestSyntheticFrame(FixtureKind::Image, 5)
                || !adapter.requestSyntheticFrame(FixtureKind::Image, nextFrame.sequence))
                return 1;
            step = Next;
            break;
        case Next:
            if (replacements != 1 || !checkedImage(joined, composite)) return 1;
            qInfo("Only the latest queued frame committed; retained frames remain readable");
            latest = *snapshot;
            pages = adapter.viewer()->pageIdsForSource(previous.source);
            if (pages.isEmpty() || !adapter.detach()) return 1;
            step = Detaching;
            break;
        case Detaching:
        case Restoring:
            return 1; // Handled before active-source readback.
        }
        return std::nullopt;
    }
};

} // namespace ge::workbench::tests
