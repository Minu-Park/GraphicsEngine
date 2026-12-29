#include "../GraphicsImageFixture.h"
#include "BenchAllocation.h"
#include "BenchProcess.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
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
#include <condition_variable>
#include <deque>
#include <memory>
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

struct Consumer {
    struct Item { GraphicsFrame frame; std::int64_t sent; bool window; };
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Item> queue;
    std::thread thread;
    bool stopping = false;
    std::uint64_t received = 0, dropped = 0;
    std::vector<std::uint64_t> latency;
    explicit Consumer(int slowMs) : thread([this, slowMs] {
        auto nextStall = Clock::now() + std::chrono::seconds(5);
        for (;;) {
            Item item;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return stopping || !queue.empty(); });
                if (queue.empty() && stopping) break;
                item = std::move(queue.front()); queue.pop_front();
            }
            if (slowMs > 0 && Clock::now() >= nextStall) {
                std::this_thread::sleep_for(std::chrono::milliseconds(slowMs));
                nextStall += std::chrono::seconds(5);
            }
            if (item.window) {
                const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
                ++received;
                if (now >= item.sent) latency.push_back(std::uint64_t(now - item.sent));
            }
        }
    }) {}
    void submit(const GraphicsFrame& frame, std::int64_t sent, bool window, std::size_t capacity) {
        std::lock_guard<std::mutex> lock(mutex);
        if (queue.size() >= capacity) { if (window) ++dropped; return; }
        queue.push_back({frame, sent, window}); changed.notify_one();
    }
    void finish() {
        { std::lock_guard<std::mutex> lock(mutex); stopping = true; }
        changed.notify_one(); if (thread.joinable()) thread.join();
    }
    ~Consumer() { finish(); }
};

static bool run(int width, int height, double fps, int credits, double seconds, double warmup, bool verify, bool pageVerify, int consumerCount, int slowMs, bool traceAllocations, QJsonObject& out)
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
    std::uint64_t traceFrames = 0;
    std::vector<std::unique_ptr<Consumer>> consumers;
    for (int i = 0; i < consumerCount; ++i) consumers.push_back(std::make_unique<Consumer>(i == 0 ? slowMs : 0));
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        for (auto& frame : batch) {
            const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
            std::lock_guard<std::mutex> lock(mutex);
            if (frame.images().size() != 1 || imageBytesRef(frame).size() != bytes) { ++failures; continue; }
            const auto& pixels = imageBytesRef(frame);
            std::uint64_t seq = 0; std::int64_t sent = 0, copied = 0, start = 0;
            std::memcpy(&seq, pixels.data(), 8); std::memcpy(&sent, pixels.data()+8, 8); std::memcpy(&copied, pixels.data()+16, 8); std::memcpy(&start, pixels.data()+24, 8);

            if (seq <= last || sent <= 0 || start <= 0 || sent < start || copied < 0) ++failures;
            last = seq; ++received;
            if (traceAllocations && BenchAlloc::trace.load() && Clock::now() < BenchAlloc::traceEnd) ++traceFrames;
            if (pageVerify) for (std::size_t i = 4096; i < bytes; i += 4096) if (pixels[i] != std::uint8_t(0x11 * (1 + (seq - 1) % 4))) { ++immutabilityViolations; if (verify) ++failures; break; }
            const bool inWindow = sent >= start + std::int64_t(warmup * 1e9) && sent < start + std::int64_t((warmup + seconds) * 1e9);
            for (auto& consumer : consumers) consumer->submit(frame, sent, inWindow, std::size_t(credits));
            if (inWindow) {
                ++windowReceived;
                if (windowLast && seq > windowLast + 1) gaps += seq - windowLast - 1;
                windowLast = seq;
                if (now >= sent && sent > 0) latency.push_back(std::uint64_t(now - sent));
                if (copied >= 0) copy.push_back(std::uint64_t(copied));
            }
        }
    };
    auto holder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    if (!holder) return false;
    auto& host = *holder.value();
    std::string error;
    auto invitation = host.createProducerInvitation(100, producer, {{bytes, 64, std::size_t(credits)}}, &error);
    if (!invitation) { std::fprintf(stderr, "invitation: %s\n", error.c_str()); return false; }
    QProcess child;
    child.setProgram(QCoreApplication::applicationDirPath() + "/GraphicsEngineFramePlaneBenchProducer");
    child.setArguments({QString::fromStdString(invitation->childToken()), QString::number(width), QString::number(height), QString::number(fps), QString::number(seconds), QString::number(warmup), traceAllocations ? "1" : "0"});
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
    if (!accepted) { std::fprintf(stderr, "accept: %s\n", accepted.errorMessage.c_str()); child.kill(); child.waitForFinished(); return false; }
    if (!child.waitForReadyRead(30000) || child.readLine().trimmed() != "READY") { child.kill(); child.waitForFinished(); return false; }
    child.write("\n"); child.waitForBytesWritten(5000);
    GraphicsFramePlaneStats hostStart{}, hostEnd{};
    BenchProcessSample processStart{}, processEnd{};
    bool sawStart = false, sawEnd = false;
    QByteArray done;
    while (child.state() != QProcess::NotRunning && !done.startsWith("DONE ")) {
        if (!child.canReadLine() && !child.waitForReadyRead(60000)) break;
        while (child.canReadLine()) {
            done = child.readLine().trimmed();
            if (done == "WINDOW") { hostStart = accepted.session->stats(); processStart = benchProcessSample(); BenchAlloc::count = 0; BenchAlloc::enabled = true; if (traceAllocations) BenchAlloc::beginTrace(); sawStart = true; child.write("\n"); child.waitForBytesWritten(5000); }
            if (done == "ENDWINDOW") { BenchAlloc::enabled = false; processEnd = benchProcessSample(); hostEnd = accepted.session->stats(); sawEnd = true; child.write("\n"); child.waitForBytesWritten(5000); }
            if (done.startsWith("DONE ")) break;
        }
    }
    if (!sawStart || !sawEnd) { child.kill(); child.waitForFinished(); return false; }
    unsigned long long published = 0, dropped = 0, windowDropped = 0, peerRequests = 0, peerGrants = 0, peerRequestsTotal = 0, peerGrantsTotal = 0, peerAllocs = 0, payloadCopies = 0, payloadCopyBytes = 0, peerCpu = 0, peerWs = 0, peerPeakWs = 0, peerCommit = 0, peerPeakCommit = 0;
    int peerMemoryValid = 0, peerCommitValid = 0;
    unsigned long long waitCount = 0, waitTotal = 0, waitP95 = 0, waitMax = 0;
    if (std::sscanf(done.constData(), "DONE %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %d %d %llu %llu %llu %llu", &published, &dropped, &windowDropped, &peerRequests, &peerGrants, &peerRequestsTotal, &peerGrantsTotal, &peerAllocs, &payloadCopies, &payloadCopyBytes, &peerCpu, &peerWs, &peerPeakWs, &peerCommit, &peerPeakCommit, &peerMemoryValid, &peerCommitValid, &waitCount, &waitTotal, &waitP95, &waitMax) != 21) { child.kill(); child.waitForFinished(); return false; }
    const auto limit = Clock::now() + std::chrono::seconds(30);
    for (;;) {
        { std::lock_guard<std::mutex> lock(mutex); if (received >= published) break; }
        if (Clock::now() >= limit) { child.kill(); child.waitForFinished(); return false; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    child.write("\n"); child.waitForBytesWritten(5000);
    if (!child.waitForFinished(30000) || child.exitCode() != 0) { child.kill(); child.waitForFinished(); return false; }
    const auto hostStats = accepted.session->stats();
    if (traceAllocations) { const auto details = child.readAllStandardError(); std::fwrite(details.constData(), 1, std::size_t(details.size()), stderr); BenchAlloc::dump("host", traceFrames); }
    host.shutdown();
    QJsonArray consumerResults;
    for (auto& consumer : consumers) {
        consumer->finish();
        consumerResults.append(QJsonObject{{"received_window",double(consumer->received)}, {"drops_window",double(consumer->dropped)},
            {"fps", double(consumer->received)/seconds}, {"publishToReceiveNs",quantiles(consumer->latency)}});
    }
    out = {{"config", QJsonObject{{"width",width},{"height",height},{"fps",fps},{"slots",credits},{"durationSeconds",seconds},{"warmupSeconds",warmup}}},
           {"totals", QJsonObject{{"published",double(published)},{"droppedNoGrant",double(dropped)},{"hostReceived",double(received)},{"sequenceGaps",double(gaps)},{"verifyFailures",double(failures)}}},
           {"window", QJsonObject{{"seconds",seconds},{"hostReceived",double(windowReceived)},{"droppedNoGrant",double(windowDropped)},{"hostReceivedFps",double(windowReceived)/seconds},{"geAppliedFps",double(windowReceived)/seconds}}},
           {"sessionStats", QJsonObject{{"producer_window", QJsonObject{{"creditRequests",double(peerRequests)},{"grants",double(peerGrants)}}},{"producer_total", QJsonObject{{"creditRequests",double(peerRequestsTotal)},{"grants",double(peerGrantsTotal)}}},{"host_window", QJsonObject{{"creditRequests",double(hostEnd.creditRequests-hostStart.creditRequests)},{"grants",double(hostEnd.grants-hostStart.grants)}}},{"host_total", QJsonObject{{"creditRequests",double(hostStats.creditRequests)},{"grants",double(hostStats.grants)}}}}},
           {"credit_wait_count",double(waitCount)},
           {"credit_wait_time_ns",QJsonObject{{"total",double(waitTotal)},{"p95",double(waitP95)},{"max",double(waitMax)}}},
           {"transport_fps",double(windowReceived)/seconds},
           {"pageVerification",pageVerify},
           {"immutability_violations",pageVerify ? QJsonValue(double(immutabilityViolations)) : QJsonValue()},
           {"copies_window",QJsonObject{{"count",double(payloadCopies)},{"bytes",double(payloadCopyBytes)}}},
           {"consumers",consumerResults},
           {"allocations_window",QJsonObject{{"host",double(BenchAlloc::count.load())},{"producer",double(peerAllocs)}}},
           {"steadyAllocsPerFrame",QJsonObject{{"host",windowReceived ? double(BenchAlloc::count.load())/windowReceived : 0.0},{"producer",windowReceived ? double(peerAllocs)/windowReceived : 0.0}}},
           {"cpuTimeNs",QJsonObject{{"host",double(processEnd.cpuNs-processStart.cpuNs)},{"producer",double(peerCpu)}}},
           {"cpuPercentOneCore",QJsonObject{{"host",double(processEnd.cpuNs-processStart.cpuNs)/seconds/1e7},{"producer",double(peerCpu)/seconds/1e7}}},
           {"workingSetBytes",QJsonObject{{"host",processEnd.memoryValid ? QJsonValue(double(processEnd.workingSet)) : QJsonValue()},{"producer",peerMemoryValid ? QJsonValue(double(peerWs)) : QJsonValue()}}},
           {"peakWorkingSetBytes",QJsonObject{{"host",processEnd.memoryValid ? QJsonValue(double(processEnd.peakWorkingSet)) : QJsonValue()},{"producer",peerMemoryValid ? QJsonValue(double(peerPeakWs)) : QJsonValue()}}},
           {"commitBytes",QJsonObject{{"host",processEnd.commitValid ? QJsonValue(double(processEnd.commit)) : QJsonValue()},{"producer",peerCommitValid ? QJsonValue(double(peerCommit)) : QJsonValue()}}},
           {"peakCommitBytes",QJsonObject{{"host",processEnd.commitValid ? QJsonValue(double(processEnd.peakCommit)) : QJsonValue()},{"producer",peerCommitValid ? QJsonValue(double(peerPeakCommit)) : QJsonValue()}}},
           {"producerCopyNs",quantiles(copy)}, {"publishToReceiveNs",quantiles(latency)}};
    return failures == 0 && immutabilityViolations == 0 && payloadCopies == 0 && payloadCopyBytes == 0;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser p; p.addHelpOption();
    p.addOption({"profile", "Profile A, B, C, D or F", "profile", "D"});
    p.addOption({"duration", "Duration in seconds", "seconds", "20"});
    p.addOption({"warmup", "Warmup seconds", "seconds", "5"});
    p.addOption({"runs", "Runs", "count", "1"});
    p.addOption({"json", "Output JSON", "path"});
    p.addOption({"alloc-sites", "Record the first second of allocation sites"});
    p.addOption({"verify", "Verify image pages"});
    p.addOption({"no-page-verify", "Skip page pattern verification for diagnostics"});
    p.addOption({"consumers", "Fan-out consumers", "count", "3"});
    p.addOption({"slow-consumer-ms", "One consumer stalls every five seconds", "milliseconds", "500"});
    p.addOption({"width", "Override width", "pixels"});
    p.addOption({"height", "Override height", "pixels"});
    p.addOption({"fps", "Override FPS (zero is unpaced)", "fps"});
    p.addOption({"credits", "Override credit count", "count"});
    p.process(app);
    const auto profile = p.value("profile");
    if (profile != "A" && profile != "B" && profile != "C" && profile != "D" && profile != "F") return 2;
    const double warmup = p.value("warmup").toDouble();
    const double seconds = p.value("duration").toDouble(); const int runs = p.value("runs").toInt();
    const int width = p.isSet("width") ? p.value("width").toInt() : (profile == "D" ? 1024 : 13376);
    const int height = p.isSet("height") ? p.value("height").toInt() : (profile == "D" ? 1024 : 9528);
    const int credits = p.isSet("credits") ? p.value("credits").toInt() : (profile == "C" ? 10 : 12);
    const int consumerCount = p.value("consumers").toInt();
    const int slowMs = p.value("slow-consumer-ms").toInt();
    if (seconds <= 0 || warmup < 0 || runs <= 0 || width <= 0 || height <= 0 || credits <= 0 || std::size_t(credits) > kMaxWriterSlots || consumerCount < 1 || consumerCount > 64 || slowMs < 0 || (p.isSet("fps") && p.value("fps").toDouble() < 0)) return 2;
    QJsonArray results;
    for (int i=0; i<runs; ++i) {
        for (int mode = 0; mode < (profile == "D" && !p.isSet("fps") ? 2 : 1); ++mode) {
            QJsonObject result;
            const double fps = p.isSet("fps") ? p.value("fps").toDouble() : ((profile == "A" || profile == "C" || profile == "F") ? 19.2 : (mode == 1 ? 1000.0 : 0.0));
            if (!run(width, height, fps, credits, seconds, warmup, p.isSet("verify"), !p.isSet("no-page-verify"), profile == "F" ? consumerCount : 0, slowMs, p.isSet("alloc-sites"), result)) return 1;
            result.insert("profile", profile); result.insert("run", i+1); results.append(result);
        }
    }
    const QByteArray json = QJsonDocument(QJsonObject{{"runs", results}}).toJson();
    if (p.isSet("json")) { QFile file(p.value("json")); if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size()) return 1; }
    std::fwrite(json.constData(), 1, std::size_t(json.size()), stdout);
    return 0;
}
