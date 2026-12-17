#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "WorkbenchWindow.h"
#include "engine/GraphicsViewer.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QTimer>

#include <cmath>
#include <cstdint>
#include <optional>

using namespace ge::workbench;

namespace {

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

const GraphicsImage* checkedImage(const GraphicsSourceSnapshot& snapshot, ExpectedImage expected)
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
struct Exercise
{
    enum Step { Initial, Composite, Replay, Next } step = Initial;
    GraphicsSourceSnapshot original;
    GraphicsSourceSnapshot joined;
    GraphicsSourceRevision previous;

    std::optional<int> advance(WorkbenchAdapter& adapter)
    {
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
            if (!adapter.requestSyntheticFrame(FixtureKind::Image, nextFrame.sequence)) return 1;
            step = Next;
            break;
        case Next:
            return checkedImage(joined, composite) ? 0 : 1;
        }
        return std::nullopt;
    }
};

} // namespace

int main(int argc, char* argv[])
{
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeWorkbench"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Inspect synthetic Image and Range frames in the native GraphicsEngine viewer."));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("range"), QStringLiteral("Start on the Range source.")});
    parser.addOption({QStringLiteral("smoke"), QStringLiteral("Check both committed source snapshots and exit (default timeout: 15 s).")});
    parser.addOption({QStringLiteral("exercise"), QStringLiteral("Verify Image, Composite, Reprocess and the next frame using committed data.")});
    parser.addOption({QStringLiteral("quit-after-ms"), QStringLiteral("Close after a positive number of milliseconds, or set the probe timeout."), QStringLiteral("ms")});
    parser.process(app);

    const bool smoke = parser.isSet(QStringLiteral("smoke"));
    const bool range = parser.isSet(QStringLiteral("range"));
    const bool exercise = parser.isSet(QStringLiteral("exercise"));
    if (exercise && (smoke || range)) {
        qCritical("--exercise must run separately from --smoke and --range");
        return 2;
    }
    const bool probe = smoke || exercise;
    int timeout = probe ? 15000 : 0;
    if (parser.isSet(QStringLiteral("quit-after-ms"))) {
        bool ok = false;
        timeout = parser.value(QStringLiteral("quit-after-ms")).toInt(&ok);
        if (!ok || timeout <= 0) {
            qCritical("--quit-after-ms requires a positive integer");
            return 2;
        }
    }

    WorkbenchWindow window;
    window.show();
    QTimer startup;
    bool confirmed = false;
    Exercise check;
    if (probe || range) {
        QObject::connect(&startup, &QTimer::timeout, &window, [&] {
            auto& adapter = window.adapter();
            if (check.step == Exercise::Initial && !adapter.ready())
                return;
            if (exercise) {
                const auto result = check.advance(adapter);
                if (!result) return;
                startup.stop();
                confirmed = *result == 0;
                if (!confirmed)
                    qCritical() << "Image exercise failed at step" << static_cast<int>(check.step);
                app.exit(*result);
                return;
            }
            startup.stop();
            if (range && !adapter.selectSource(FixtureKind::Range)) {
                qWarning("Unable to select the Range source");
                if (smoke)
                    app.exit(1);
                return;
            }
            if (smoke) {
                confirmed = true;
                qInfo("Both synthetic source snapshots committed");
                app.exit(0);
            }
        });
        startup.start(50);
        if (!probe) {
            QTimer::singleShot(15000, &startup, [&startup] {
                if (startup.isActive()) {
                    startup.stop();
                    qWarning("Range startup selection timed out");
                }
            });
        }
    }
    if (timeout > 0) {
        QTimer::singleShot(timeout, &window, [probe, &app] {
            if (probe)
                qCritical("Timed out waiting for the requested source commits");
            app.exit(probe ? 1 : 0);
        });
    }
    const int result = app.exec();
    return probe && !confirmed && result == 0 ? 1 : result;
}
