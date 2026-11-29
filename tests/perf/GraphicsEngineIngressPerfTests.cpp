/** @file GraphicsEngineIngressPerfTests.cpp
 * @brief Private continuous native ingress measurement; no product policy changes.
 */
#include "engine/GraphicsViewer.h"
#include "engine/GraphicsFrameBuilder.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QEventLoop>
#include "graphics/image/ImageViewWidget.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QWindow>
#include <QTimer>
#include <omp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

namespace {
/** @brief Reports observed percentiles without treating unobserved stages as zero. */
QJsonObject distribution(std::vector<double> values)
{
    if (values.empty()) return {{"samples", 0}};
    std::sort(values.begin(), values.end());
    const auto p = [&](double fraction) {
        const double index = fraction * (values.size() - 1);
        const auto low = std::size_t(index), high = std::size_t(std::ceil(index));
        return values[low] + (values[high] - values[low]) * (index - low);
    };
    return {{"samples", int(values.size())}, {"p50Ms", p(.5)}, {"p95Ms", p(.95)},
        {"p99Ms", p(.99)}, {"maxMs", values.back()}};
}

/** @brief Owns and touches every declared byte before measurement. */
GraphicsFrame imageFrame(int width, int height)
{
    const std::size_t count = std::size_t(width) * height;
    GraphicsFrameBuilder builder(GraphicsFrameContext::local());
    auto region = builder.reserve<std::uint8_t>(count);
    if (!region) return {};
    std::memset(region.value().data(), 85, count);
    region.value().data()[0] = 17;
    region.value().data()[count - 1] = 231;
    GraphicsImage image;
    image.pixels = builder.seal(std::move(region).value());
    image.width = width; image.height = height;
    image.stride = width; image.bitsPerPixel = 8; image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addImage("image", std::move(image));
    auto published = std::move(builder).publish();
    return published ? std::move(published).value() : GraphicsFrame{};
}

/** @brief Pumps the native GUI until completion or the measured deadline. */
bool waitFor(const std::function<bool()>& done, int timeoutMs = 15000)
{
    if (done()) return true;
    QEventLoop loop;
    QTimer poll, deadline;
    poll.setInterval(1); deadline.setSingleShot(true);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (done()) loop.quit(); });
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    poll.start(); deadline.start(timeoutMs);
    loop.exec();
    return done();
}

/** @brief Captures one complete presentation boundary while no producer is running. */
bool present(GraphicsViewer& engine, const GraphicsFrame& frame, double& milliseconds)
{
    QElapsedTimer timer; timer.start();
    auto complete = std::make_shared<bool>(false);
    GraphicsSubmitOptions options;
    // Wait for the exact committed resource to be painted, or for the ticket to end without a paint.
    options.onOutcome = [&engine, complete](const GraphicsFrameEvent& event) {
        if (event.outcome != GraphicsFrameOutcome::Applied || !event.committed || !event.root
            || event.root->images().empty()) { *complete = true; return; }
        const GraphicsResourceKey key{event.committed->source, event.root->images().front().descriptor.id};
        const auto target = engine.presentationTarget(*event.committed, key);
        if (!target || !engine.observePresentation(*event.committed, *target,
                [complete](GraphicsRenderResult) { *complete = true; })) *complete = true;
    };
    if (!engine.setFrame(frame, std::move(options)).admitted()) return false;
    if (!waitFor([&] { return *complete; })) return false;
    milliseconds = timer.nsecsElapsed() / 1e6;
    return true;
}
}

int main(int argc, char** argv)
{
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication app(argc, argv);
    QCommandLineParser parser; parser.addHelpOption();
    parser.addOption({"out", "JSON report path.", "path", "ingress-perf.json"});
    parser.addOption({"mixed", "Interleave a real 2 GiB + 64 KiB Mono8 frame at 1 Hz."});
    parser.addOption({"seconds", "Measured continuous input duration.", "n", "8"});
    parser.addOption({"warmup", "Continuous input warmup duration.", "n", "2"});
    parser.process(app);
    const int seconds = parser.value("seconds").toInt(), warmup = parser.value("warmup").toInt();
    const bool mixed = parser.isSet("mixed");
    if (seconds < 1 || warmup < 0 || QGuiApplication::platformName() == "offscreen"
        || QGuiApplication::platformName() == "minimal") return 2;
    QJsonArray errors;
    const auto normal = imageFrame(1920, 1080);
    const auto large = mixed ? imageFrame(65536, 32769) : GraphicsFrame{};
    GraphicsViewer engine(GraphicsFrameContext::local()); engine.setWindowFlag(Qt::WindowStaysOnTopHint);
    engine.resize(1280, 800); engine.show(); engine.raise(); engine.activateWindow();
    auto options = engine.displayOptions();
    options.presentation.maxPendingBytes = 64ull << 20;
    if (!options.presentation.isValid()) return 2;
    engine.setDisplayOptions(options);
    double seedNormalMs = 0, seedLargeMs = 0;
    bool largeRasterValid = !mixed;
    if (mixed) {
        if (!present(engine, large, seedLargeMs)) errors.append("Large seed did not present");
        for (auto* view : engine.findChildren<ImageViewWidget*>()) {
            const auto& raster = view->image();
            if (raster.size() == QSize(65536, 32769)
                && raster.constBits() == large.images().front().payload.data()) largeRasterValid = true;
        }
        if (!largeRasterValid) errors.append("Large seed was not retained as an exact native raster");
    }
    if (!present(engine, normal, seedNormalMs)) errors.append("Normal seed did not present");
    if (!errors.empty()) return 3;
    engine.resetPresentationStats();
    QElapsedTimer epoch; epoch.start();
    const qint64 warmupNs = qint64(warmup) * 1000000000;
    struct Observations {
        std::vector<double> applied[2], submit[2], heartbeat;
        std::uint64_t admitted[2]{}, rejected[2]{}, appliedCount[2]{};
    } observations;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> sequence{0};
    QTimer heartbeat; heartbeat.setTimerType(Qt::PreciseTimer); heartbeat.setInterval(5);
    qint64 previousTick = epoch.nsecsElapsed();
    std::uint64_t unexposedTicks = 0;
    QObject::connect(&heartbeat, &QTimer::timeout, &engine, [&] {
        const auto now = epoch.nsecsElapsed();
        if (previousTick >= warmupNs) {
            observations.heartbeat.push_back((now - previousTick) / 1e6);
            if (!engine.windowHandle()->isExposed()) ++unexposedTicks;
        }
        previousTick = now;
    });
    heartbeat.start();
    const auto produce = [&](int kind, const GraphicsFrame& frame, std::chrono::microseconds interval) {
        auto next = std::chrono::steady_clock::now();
        while (!stop.load()) {
            const auto submitted = epoch.nsecsElapsed();
            GraphicsSubmitOptions submit;
            (void)++sequence;
            submit.onOutcome = [&, kind, submitted](const GraphicsFrameEvent& event) {
                if (event.outcome != GraphicsFrameOutcome::Applied) return;
                if (submitted >= warmupNs) {
                    ++observations.appliedCount[kind];
                    observations.applied[kind].push_back((epoch.nsecsElapsed() - submitted) / 1e6);
                }
            };
            const auto result = engine.setFrame(frame, std::move(submit));
            if (submitted >= warmupNs) {
                observations.submit[kind].push_back((epoch.nsecsElapsed() - submitted) / 1e6);
                if (result.admitted()) ++observations.admitted[kind];
                else ++observations.rejected[kind];
            }
            next += interval;
            // Do not issue a catch-up burst after an OS scheduling stall.
            next = std::max(next, std::chrono::steady_clock::now());
            std::this_thread::sleep_until(next);
        }
    };
    std::thread normalProducer([&] { produce(0, normal, std::chrono::microseconds(16667)); });
    std::thread largeProducer;
    if (mixed) largeProducer = std::thread([&] { produce(1, large, std::chrono::seconds(1)); });
    waitFor([&] { return epoch.elapsed() >= (seconds + warmup) * 1000; }, (seconds + warmup + 10) * 1000);
    stop.store(true); normalProducer.join();
    if (largeProducer.joinable()) largeProducer.join();
    heartbeat.stop();
    if (!waitFor([&] { return engine.presentationStats().queueDepth == 0; })) errors.append("Ingress did not drain");
    double settleMs = 0;
    if (!present(engine, normal, settleMs)) errors.append("Presentation did not settle");
    if (unexposedTicks) errors.append("Native measurement window was occluded");
    const auto stats = engine.presentationStats();
    const auto terminal = stats.presented + stats.skipped + stats.coalesced + stats.staleDiscarded
        + stats.cancelled + stats.rejectedCapacity + stats.oversize + stats.invalidPayload;
    if (stats.input != terminal || stats.queueDepth || stats.pendingBytes) errors.append("Terminal accounting mismatch");
    const auto largeBytes = mixed ? large.images().front().payload.pixels.size() : 0;
    const auto allowedPending = mixed ? largeBytes : options.presentation.maxPendingBytes;
    if (stats.peakPendingBytes > allowedPending || stats.maxQueueDepth > 1) errors.append("Exclusive bound exceeded");
    if (!observations.admitted[0] || !observations.appliedCount[0]) errors.append("Normal input made no progress");
    if (mixed && (!observations.admitted[1] || !observations.appliedCount[1])) errors.append("Large input made no progress");
    double recoveryMs = 0;
    if (!present(engine, normal, recoveryMs)
        || !engine.activeSourceSnapshot().has_value()
        || engine.activeSourceSnapshot()->root->images().front().payload.pixels.allocation()
               != normal.images().front().payload.pixels.allocation())
        errors.append("Normal source did not recover exactly");
    QJsonArray sources;
    for (int kind = 0; kind < 2; ++kind) sources.append(QJsonObject{
        {"kind", kind ? "large" : "normal"}, {"admitted", double(observations.admitted[kind])},
        {"rejected", double(observations.rejected[kind])}, {"applied", double(observations.appliedCount[kind])},
        {"submit", distribution(observations.submit[kind])}, {"enqueueToApplied", distribution(observations.applied[kind])}});
    QJsonObject report{{"schema", 1}, {"errors", errors}, {"sources", sources},
        {"meta", QJsonObject{{"gitDescribe", GRAPHICSENGINE_PERF_GIT_DESCRIBE}, {"qt", qVersion()},
            {"buildType", GRAPHICSENGINE_PERF_BUILD_TYPE}, {"os", QSysInfo::prettyProductName()},
            {"qpaPlatform", QGuiApplication::platformName()}, {"openmpThreads", omp_get_max_threads()},
            {"dpr", engine.devicePixelRatioF()}, {"mixed", mixed}, {"seconds", seconds}, {"warmupSeconds", warmup},
            {"pendingCapBytes", double(options.presentation.maxPendingBytes)},
            {"normalBytes", double(normal.images().front().payload.pixels.size())}, {"largeBytes", double(largeBytes)},
            {"largeNativeRasterAliasesSource", largeRasterValid}, {"unexposedHeartbeatTicks", double(unexposedTicks)}}},
        {"heartbeatInterval", distribution(observations.heartbeat)},
        {"seedNormalPresentMs", seedNormalMs}, {"seedLargePresentMs", seedLargeMs}, {"normalRecoveryPresentMs", recoveryMs},
        {"stats", QJsonObject{{"input", double(stats.input)}, {"presented", double(stats.presented)},
            {"coalesced", double(stats.coalesced)}, {"oversize", double(stats.oversize)},
            {"rejectedCapacity", double(stats.rejectedCapacity)}, {"skipped", double(stats.skipped)},
            {"staleDiscarded", double(stats.staleDiscarded)}, {"cancelled", double(stats.cancelled)},
            {"invalidPayload", double(stats.invalidPayload)}, {"pendingBytes", double(stats.pendingBytes)},
            {"peakPendingBytes", double(stats.peakPendingBytes)}, {"maxQueueDepth", double(stats.maxQueueDepth)},
            {"terminalAccountingExact", stats.input == terminal}}},
        {"note", "60 Hz normal and 1 Hz large input share one LatestOnly source. Applied is GUI payload application, not a frame-specific swap. The 5 ms heartbeat measures GUI dispatch intervals. Seed/recovery wait for the actual presentation boundary. Fixtures are immutable, allocated and touched before timing; no device, file decode or physical-display timing."}};
    QFile file(parser.value("out")); if (!file.open(QIODevice::WriteOnly)) return 2;
    file.write(QJsonDocument(report).toJson());
    return errors.empty() ? 0 : 3;
}
