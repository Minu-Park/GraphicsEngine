#pragma once

#include "../WorkbenchAdapter.h"
#include "../WorkbenchRenderInput.h"
#include "WorkbenchFixtureContract.h"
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

inline std::optional<GraphicsImageReader> checkedImage(const GraphicsSourceSnapshot& snapshot, ExpectedImage expected)
{
    return snapshot.root ? checkedFixtureImage(*snapshot.root, expected) : std::nullopt;
}

// Isolated source registry: refusal must not fall back to the implicit
// binding, create tickets, notify observers or replace the retained root.
[[nodiscard]] inline bool verifyFixtureRenderIngress()
{
    std::optional<GraphicsFrameEvent> terminal;
    int callbacks = 0;
    GraphicsViewer viewer(GraphicsFrameContext::local());
    const auto binding = viewer.addSource({0U, fixtureSourceId(FixtureKind::Image), "Synthetic Image"});
    auto before = makeSyntheticFrame(FixtureKind::Image, initial.sequence);
    auto after = makeSyntheticFrame(FixtureKind::Image, nextFrame.sequence);
    if (!binding || !before || !after)
        return false;

    const auto state = std::make_shared<GraphicsPresentationRouteState>();
    const GraphicsPresentationRouteToken obsolete{state, state->advanceGeneration()};
    const GraphicsPresentationRouteToken current{state, state->advanceGeneration()};
    const auto original = makeFixtureRenderSource(FixtureKind::Image, current.generation, std::move(before).value());
    const auto replacement = makeFixtureRenderSource(FixtureKind::Image, current.generation, std::move(after).value());
    if (!original || !replacement
        || !submitFixtureRenderInput(viewer, *original, current, std::nullopt, {}).admitted())
        return false;
    const auto retained = viewer.sourceSnapshot(*binding);
    if (!retained || !checkedImage(*retained, initial))
        return false;

    const auto observe = [&](const GraphicsFrameEvent& outcome) {
        ++callbacks;
        terminal = outcome;
    };
    const auto refused = [&](const GraphicsRenderSource& packet, GraphicsPresentationRouteToken route,
                             GraphicsSubmitStatus expected) {
        const auto result = submitFixtureRenderInput(viewer, packet, route, retained->revision, observe);
        const auto snapshot = viewer.sourceSnapshot(*binding);
        return result.status == expected && !result.ticket && !callbacks && !terminal && snapshot
            && snapshot->revision == retained->revision && snapshot->root == retained->root;
    };
    const auto wrongSequence = GraphicsRenderSource::make(replacement->sourceId(),
        {current.generation, initial.sequence}, replacement->frame());
    const auto unknownSource = GraphicsRenderSource::make("unregistered-fixture",
        replacement->revision(), replacement->frame());
    if (!wrongSequence || !unknownSource
        || !refused(*replacement, obsolete, GraphicsSubmitStatus::StaleRoute)
        || !refused(*wrongSequence, current, GraphicsSubmitStatus::InvalidPayload)
        || !refused(*unknownSource, current, GraphicsSubmitStatus::UnregisteredSource))
        return false;

    const auto applied = submitFixtureRenderInput(viewer, *replacement, current, retained->revision, observe);
    const auto updated = viewer.sourceSnapshot(*binding);
    if (applied.status != GraphicsSubmitStatus::Accepted || !applied.ticket || !updated
        || callbacks != 1 || !terminal || terminal->outcome != GraphicsFrameOutcome::Applied
        || terminal->ticket.admissionSequence != applied.ticket->admissionSequence
        || terminal->ticket.source != *binding || !terminal->committed
        || *terminal->committed != updated->revision || terminal->root != updated->root
        || updated->revision.source != *binding || updated->revision.revision <= retained->revision.revision
        || !checkedImage(*retained, initial))
        return false;
    const auto image = checkedImage(*updated, nextFrame);
    return image && image->data() == imageBytes(replacement->frame(), 0U).data();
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
        const auto image = checkedImage(*snapshot, expected);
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
            if (!verifyFixtureRenderIngress()) {
                qWarning("RenderInput fixture admission or immutable-root preservation failed");
                return 1;
            }
            qInfo("RenderInput fixture refused stale, invalid and unknown inputs before admitting one exact root");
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
            if (status.lastImportCopyBytes != 0 || image->data() != imageBytes(*joined.root, 0U).data())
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
