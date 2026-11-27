#include "BenchAllocation.h"
#include "BenchProcess.h"
#include "engine/GraphicsFrameBuilder.h"
#include "frameplane/GraphicsFramePlanePeer.h"
#include <QCoreApplication>
#include <chrono>
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using namespace GraphicsFramePlane;

struct PayloadCopies {
    std::uint64_t count = 0, bytes = 0;
    void copy(void* destination, const void* source, std::size_t size, bool sdkEquivalent) {
        std::memcpy(destination, source, size);
        if (!sdkEquivalent) { ++count; bytes += size; }
    }
};

// Private producer protocol: token width height fps durationSeconds. The host supplies the invitation.
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 8) return 2;
    const int width = std::atoi(argv[2]);
    const int height = std::atoi(argv[3]);
    const double fps = std::atof(argv[4]);
    const double seconds = std::atof(argv[5]);
    const double warmup = std::atof(argv[6]);
    const bool traceAllocations = std::atoi(argv[7]) != 0;
    if (width <= 0 || height <= 0 || fps < 0 || seconds <= 0 || warmup < 0) return 2;
    const auto bytes = std::size_t(width) * std::size_t(height);
    if (bytes < 32 || bytes > 1024ULL * 1024 * 1024) return 2;
    std::vector<std::vector<std::uint8_t>> sources;
    for (int i = 1; i <= 4; ++i) sources.emplace_back(bytes, std::uint8_t(0x11 * i));
    auto connected = GraphicsFramePlanePeer::connect(QString::fromLocal8Bit(argv[1]), GraphicsPeerRole::Producer);
    if (!connected) return 3;
    auto& session = *connected.session;
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    while (session.availableCredits() == 0 && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (session.availableCredits() == 0) return 4;
    std::puts("READY");
    std::fflush(stdout);
    if (std::getchar() == EOF) return 5;
    auto start = Clock::now();
    std::uint64_t published = 0, dropped = 0, windowDropped = 0;
    PayloadCopies copies;
    std::array<std::uint64_t, 100000> waits{};
    std::size_t waitSamples = 0;
    std::uint64_t waitCount = 0, waitTotalNs = 0, waitMaxNs = 0, traceFrames = 0;
    GraphicsFramePlaneStats initialStats{};
    BenchProcessSample processStart{};
    bool startedWindow = false;
    auto startNs = std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count();
    for (std::uint64_t sequence = 1; Clock::now() - start < std::chrono::duration<double>(seconds + warmup); ++sequence) {
        if (fps > 0) {
            const auto delay = std::chrono::duration<double>((sequence - 1) / fps);
            std::this_thread::sleep_until(start + std::chrono::duration_cast<Clock::duration>(delay));
        }
        const bool inWindow = Clock::now() - start >= std::chrono::duration<double>(warmup);
        if (inWindow && !startedWindow) {
            std::puts("WINDOW"); std::fflush(stdout);
            const auto paused = Clock::now();
            if (std::getchar() == EOF) return 10;
            start += Clock::now() - paused;
            startNs = std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count();
            initialStats = session.stats(); processStart = benchProcessSample(); copies = {}; BenchAlloc::count = 0; BenchAlloc::enabled = true; if (traceAllocations) BenchAlloc::beginTrace(); startedWindow = true;
        }
        GraphicsFrameBuilder builder(*session.context());
        auto region = builder.reserve<std::uint8_t>(bytes, 64);
        if (!region && fps == 0) {
            const auto waitStart = Clock::now();
            do {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
                region = builder.reserve<std::uint8_t>(bytes, 64);
            } while (!region && Clock::now() - start < std::chrono::duration<double>(seconds + warmup));
            const auto ns = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - waitStart).count());
            if (inWindow) { ++waitCount; waitTotalNs += ns; waitMaxNs = std::max(waitMaxNs, ns); if (waitSamples < waits.size()) waits[waitSamples++] = ns; }
            if (!region) break;
        }
        if (!region) { ++dropped; if (inWindow) ++windowDropped; continue; }
        const auto copyStart = Clock::now();
        copies.copy(region.value().data(), sources[(sequence - 1) % sources.size()].data(), bytes, true);
        const auto copyEnd = Clock::now();
        const auto copyNs = std::chrono::duration_cast<std::chrono::nanoseconds>(copyEnd - copyStart).count();
        const auto publishNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        std::memcpy(region.value().data(), &sequence, sizeof(sequence));
        std::memcpy(region.value().data() + 8, &publishNs, sizeof(publishNs));
        std::memcpy(region.value().data() + 16, &copyNs, sizeof(copyNs));
        std::memcpy(region.value().data() + 24, &startNs, sizeof(startNs));
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region).value());
        image.width = width; image.height = height; image.stride = width; image.bitsPerPixel = 8;
        image.pixelFormat = width == 1024 && height == 1024 ? GraphicsImagePixelFormat::Mono8 : GraphicsImagePixelFormat::BayerRG8;
        builder.addImage("img", image);
        auto frame = std::move(builder).publish();
        if (!frame || session.publish(frame.value()) != GraphicsPublishResult::Sent) return 6;
        ++published;
        if (traceAllocations && BenchAlloc::trace.load() && Clock::now() < BenchAlloc::traceEnd) ++traceFrames;
    }
    BenchAlloc::enabled = false;
    const auto allocations = BenchAlloc::count.load();
    if (traceAllocations) BenchAlloc::dump("producer", traceFrames);
    const auto processEnd = benchProcessSample();
    const auto windowEndStats = session.stats();
    std::puts("ENDWINDOW"); std::fflush(stdout);
    if (std::getchar() == EOF) return 11;
    const auto drainDeadline = Clock::now() + std::chrono::seconds(30);
    while (session.stats().frames < published && Clock::now() < drainDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (session.stats().frames < published) return 7;
    const auto finalStats = session.stats();
    std::sort(waits.begin(), waits.begin() + waitSamples);
    const auto waitP95 = waitSamples ? waits[std::size_t((waitSamples - 1) * 0.95)] : 0;
    std::printf("DONE %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %d %d %llu %llu %llu %llu\n", static_cast<unsigned long long>(published), static_cast<unsigned long long>(dropped), static_cast<unsigned long long>(windowDropped), static_cast<unsigned long long>(windowEndStats.creditRequests - initialStats.creditRequests), static_cast<unsigned long long>(windowEndStats.grants - initialStats.grants), static_cast<unsigned long long>(finalStats.creditRequests), static_cast<unsigned long long>(finalStats.grants), allocations, static_cast<unsigned long long>(copies.count), static_cast<unsigned long long>(copies.bytes), static_cast<unsigned long long>(processEnd.cpuNs - processStart.cpuNs), static_cast<unsigned long long>(processEnd.workingSet), static_cast<unsigned long long>(processEnd.peakWorkingSet), static_cast<unsigned long long>(processEnd.commit), static_cast<unsigned long long>(processEnd.peakCommit), int(processEnd.memoryValid), int(processEnd.commitValid), static_cast<unsigned long long>(waitCount), static_cast<unsigned long long>(waitTotalNs), static_cast<unsigned long long>(waitP95), static_cast<unsigned long long>(waitMaxNs));
    std::fflush(stdout);
    if (std::getchar() == EOF) return 8;
    session.goodbye();
    while (!session.isClosed() && Clock::now() < drainDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return session.isClosed() ? 0 : 9;
}
