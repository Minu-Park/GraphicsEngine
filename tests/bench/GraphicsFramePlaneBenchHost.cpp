#include "BenchAllocation.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

using namespace GraphicsFramePlane;
using Clock = std::chrono::steady_clock;

static QJsonObject quantiles(std::vector<std::uint64_t> values)
{
    std::sort(values.begin(), values.end());
    auto q = [&](double f) { return values.empty() ? 0.0 : double(values[std::size_t(f * (values.size() - 1))]); };
    return {{"count", double(values.size())}, {"p50", q(.5)}, {"p95", q(.95)}, {"p99", q(.99)}};
}

static bool run(int width, int height, double fps, int credits, double seconds, double warmup, bool verify, QJsonObject& out)
{
    const auto bytes = std::size_t(width) * std::size_t(height);
    const auto budget = (bytes + 65536) * std::size_t(credits + 2);
    GraphicsEngine engine({budget});
    auto registration = engine.registerProducer({"frame-plane-bench", 0, budget});
    if (!registration) return false;
    auto producer = std::move(registration).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    std::uint64_t received = 0, windowReceived = 0, gaps = 0, failures = 0, immutabilityViolations = 0, last = 0, windowLast = 0;
    std::vector<std::uint64_t> latency, copy;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrame frame) {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        std::lock_guard<std::mutex> lock(mutex);
        if (frame.images().size() != 1 || frame.images()[0].payload.pixels.size() != bytes) { ++failures; return; }
        const auto& pixels = frame.images()[0].payload.pixels;
        std::uint64_t seq = 0; std::int64_t sent = 0, copied = 0, start = 0;
        std::memcpy(&seq, pixels.data(), 8); std::memcpy(&sent, pixels.data()+8, 8); std::memcpy(&copied, pixels.data()+16, 8); std::memcpy(&start, pixels.data()+24, 8);

        if (seq <= last) ++failures;
        last = seq; ++received;
        for (std::size_t i = 4096; i < bytes; i += 4096) if (pixels[i] != std::uint8_t(0x11 * (1 + (seq - 1) % 4))) { ++immutabilityViolations; if (verify) ++failures; break; }
        if (sent >= start + std::int64_t(warmup * 1e9) && sent < start + std::int64_t((warmup + seconds) * 1e9)) {
            ++windowReceived;
            if (windowLast && seq > windowLast + 1) gaps += seq - windowLast - 1;
            windowLast = seq;
            if (now >= sent && sent > 0) latency.push_back(std::uint64_t(now - sent));
            if (copied >= 0) copy.push_back(std::uint64_t(copied));
        }
    };
    auto holder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    if (!holder) return false;
    auto& host = *holder.value();
    QString error;
    auto invitation = host.createProducerInvitation(100, producer, {{bytes, 64, std::size_t(credits)}}, &error);
    if (!invitation) { std::fprintf(stderr, "invitation: %s\n", qPrintable(error)); return false; }
    QProcess child;
    child.setProgram(QCoreApplication::applicationDirPath() + "/GraphicsEngineFramePlaneBenchProducer");
    child.setArguments({invitation->childToken(), QString::number(width), QString::number(height), QString::number(fps), QString::number(seconds), QString::number(warmup)});
#ifndef Q_OS_WIN
    std::function<void()> setup;
    if (!invitation->channel()->childProcessSetup(&setup, &error)) return false;
    child.setChildProcessModifier(setup);
#endif
    child.start();
    if (!child.waitForStarted(10000)) return false;
    auto pinned = GraphicsPeerProcess::pin(std::uint64_t(child.processId()), &error);
    if (!pinned) { child.kill(); child.waitForFinished(); return false; }
    auto accepted = host.accept(*invitation, std::move(pinned).value(), 20000);
    if (!accepted) { std::fprintf(stderr, "accept: %s\n", qPrintable(accepted.errorMessage)); child.kill(); child.waitForFinished(); return false; }
    if (!child.waitForReadyRead(30000) || child.readLine().trimmed() != "READY") { child.kill(); child.waitForFinished(); return false; }
    child.write("\n"); child.waitForBytesWritten(5000);
    GraphicsFramePlaneStats hostStart{}, hostEnd{};
    bool sawStart = false, sawEnd = false;
    QByteArray done;
    while (child.state() != QProcess::NotRunning && !done.startsWith("DONE ")) {
        if (!child.canReadLine() && !child.waitForReadyRead(60000)) break;
        while (child.canReadLine()) {
            done = child.readLine().trimmed();
            if (done == "WINDOW") { hostStart = accepted.session->stats(); BenchAlloc::count = 0; BenchAlloc::enabled = true; sawStart = true; child.write("\n"); child.waitForBytesWritten(5000); }
            if (done == "ENDWINDOW") { BenchAlloc::enabled = false; hostEnd = accepted.session->stats(); sawEnd = true; child.write("\n"); child.waitForBytesWritten(5000); }
            if (done.startsWith("DONE ")) break;
        }
    }
    if (!sawStart || !sawEnd) { child.kill(); child.waitForFinished(); return false; }
    unsigned long long published = 0, dropped = 0, windowDropped = 0, peerRequests = 0, peerGrants = 0, peerRequestsTotal = 0, peerGrantsTotal = 0, peerAllocs = 0;
    if (std::sscanf(done.constData(), "DONE %llu %llu %llu %llu %llu %llu %llu %llu", &published, &dropped, &windowDropped, &peerRequests, &peerGrants, &peerRequestsTotal, &peerGrantsTotal, &peerAllocs) != 8) { child.kill(); child.waitForFinished(); return false; }
    const auto limit = Clock::now() + std::chrono::seconds(30);
    for (;;) {
        { std::lock_guard<std::mutex> lock(mutex); if (received >= published) break; }
        if (Clock::now() >= limit) { child.kill(); child.waitForFinished(); return false; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    child.write("\n"); child.waitForBytesWritten(5000);
    if (!child.waitForFinished(30000) || child.exitCode() != 0) { child.kill(); child.waitForFinished(); return false; }
    const auto hostStats = accepted.session->stats();
    host.shutdown();
    out = {{"config", QJsonObject{{"width",width},{"height",height},{"fps",fps},{"slots",credits},{"durationSeconds",seconds},{"warmupSeconds",warmup}}},
           {"totals", QJsonObject{{"published",double(published)},{"droppedNoGrant",double(dropped)},{"hostReceived",double(received)},{"sequenceGaps",double(gaps)},{"verifyFailures",double(failures)}}},
           {"window", QJsonObject{{"seconds",seconds},{"hostReceived",double(windowReceived)},{"droppedNoGrant",double(windowDropped)},{"hostReceivedFps",double(windowReceived)/seconds},{"geAppliedFps",double(windowReceived)/seconds}}},
           {"sessionStats", QJsonObject{{"producer_window", QJsonObject{{"creditRequests",double(peerRequests)},{"grants",double(peerGrants)}}},{"producer_total", QJsonObject{{"creditRequests",double(peerRequestsTotal)},{"grants",double(peerGrantsTotal)}}},{"host_window", QJsonObject{{"creditRequests",double(hostEnd.creditRequests-hostStart.creditRequests)},{"grants",double(hostEnd.grants-hostStart.grants)}}},{"host_total", QJsonObject{{"creditRequests",double(hostStats.creditRequests)},{"grants",double(hostStats.grants)}}}}},
           {"immutability_violations",double(immutabilityViolations)},
           {"allocations_window",QJsonObject{{"host",double(BenchAlloc::count.load())},{"producer",double(peerAllocs)}}},
           {"steadyAllocsPerFrame",QJsonObject{{"host",windowReceived ? double(BenchAlloc::count.load())/windowReceived : 0.0},{"producer",windowReceived ? double(peerAllocs)/windowReceived : 0.0}}},
           {"producerCopyNs",quantiles(copy)}, {"publishToReceiveNs",quantiles(latency)}};
    return failures == 0 && immutabilityViolations == 0;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser p; p.addHelpOption();
    p.addOption({"profile", "Profile A, B or D", "profile", "D"});
    p.addOption({"duration", "Duration in seconds", "seconds", "20"});
    p.addOption({"warmup", "Warmup seconds", "seconds", "5"});
    p.addOption({"runs", "Runs", "count", "1"});
    p.addOption({"json", "Output JSON", "path"});
    p.addOption({"verify", "Verify image pages"});
    p.addOption({"width", "Override width", "pixels"});
    p.addOption({"height", "Override height", "pixels"});
    p.addOption({"fps", "Override FPS (zero is unpaced)", "fps"});
    p.addOption({"credits", "Override credit count", "count", "12"});
    p.process(app);
    const auto profile = p.value("profile");
    if (profile != "A" && profile != "B" && profile != "D") return 2;
    const double warmup = p.value("warmup").toDouble();
    const double seconds = p.value("duration").toDouble(); const int runs = p.value("runs").toInt();
    const int width = p.isSet("width") ? p.value("width").toInt() : (profile == "D" ? 1024 : 13376);
    const int height = p.isSet("height") ? p.value("height").toInt() : (profile == "D" ? 1024 : 9528);
    const int credits = p.value("credits").toInt();
    if (seconds <= 0 || warmup < 0 || runs <= 0 || width <= 0 || height <= 0 || credits <= 0 || credits > 64 || (p.isSet("fps") && p.value("fps").toDouble() < 0)) return 2;
    QJsonArray results;
    for (int i=0; i<runs; ++i) {
        for (int mode = 0; mode < (profile == "D" && !p.isSet("fps") ? 2 : 1); ++mode) {
            QJsonObject result;
            const double fps = p.isSet("fps") ? p.value("fps").toDouble() : (profile == "A" ? 19.2 : (mode == 1 ? 1000.0 : 0.0));
            if (!run(width, height, fps, credits, seconds, warmup, p.isSet("verify"), result)) return 1;
            result.insert("profile", profile); result.insert("run", i+1); results.append(result);
        }
    }
    const QByteArray json = QJsonDocument(QJsonObject{{"runs", results}}).toJson();
    if (p.isSet("json")) { QFile file(p.value("json")); if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size()) return 1; }
    std::fwrite(json.constData(), 1, std::size_t(json.size()), stdout);
    return 0;
}
