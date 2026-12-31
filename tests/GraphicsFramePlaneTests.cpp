#include "QtTestHangLimit.h"
#include "FramePlaneTestSupport.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsEngineTestHooks.h"
#include "backend/GraphicsSharedAllocation.h"
#include "backend/GraphicsSharedBroker.h"
#include "backend/ManagedArenaBlock.h"
#include "engine/GraphicsFrameImport.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlaneOutbox.h"
#include "backend/GraphicsFramePlaneTestProbe.h"
#include "frameplane/GraphicsFramePlanePeer.h"
#include "frameplane/GraphicsFramePlaneProtocol.h"
#include "frameplane/GraphicsFrameWire.h"
#include "framerecord/GraphicsFrameRecord.h"
#include "frameplane/GraphicsPeerProcess.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "ipc/NativeIpcChannel.h"
#include "ipc/NativeSharedRegion.h"

#include <QCoreApplication>
#include <QProcess>
#include <QScopeGuard>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <new>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <functional>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "TestMemoryPageSize.h"

namespace {
thread_local bool countFramePlaneNew = false;
thread_local std::size_t framePlaneNewCount = 0;
// Bytes requested from operator new on every thread while countAllNewBytes is set.
std::atomic<bool> countAllNewBytes{false};
std::atomic<std::size_t> allNewBytes{0};
void noteNewBytes(const std::size_t size) noexcept
{
    if (countAllNewBytes.load(std::memory_order_relaxed)) allNewBytes.fetch_add(size, std::memory_order_relaxed);
}

/** Deterministic sampled budget mirroring GraphicsEngineBackendTests::smallBudget. */
[[nodiscard]] graphics_backend_detail::MemoryBudgetSample floorTestBudget(
    const std::size_t room, const graphics_backend_detail::MemoryPressure pressure =
                                graphics_backend_detail::MemoryPressure::Normal)
{
    graphics_backend_detail::MemoryBudgetSample sample;
    sample.constraints[0] = {64U * 1024U * 1024U, 32U * 1024U * 1024U, false};
    sample.constraints[1] = {16U * 1024U * 1024U, 4U * 1024U * 1024U + room, false};
    sample.count = 2U;
    sample.pressure = pressure;
    return sample;
}
}

#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
namespace {
std::atomic<int> selectedFramePlaneProbe{-1};
std::atomic<std::size_t> framePlaneProbeCalls{0};
std::atomic<std::size_t> framePlaneProbeAllocations{0};
std::mutex peerGateMutex;
std::condition_variable peerGateCondition;
bool peerGateClosed = false;
bool peerGateEntered = false;
std::atomic<int> armedFramePlaneFault{-1};
std::atomic<unsigned> smallRequests{0};
std::atomic<unsigned> largeRequests{0};
std::atomic<unsigned> otherRequests{0};
std::mutex freedGateMutex;
std::condition_variable freedGateCondition;
bool freedGateClosed = false;
bool freedGateEntered = false;
std::uint64_t freedGatePeer = 0;
std::atomic<std::uint64_t> monitoredReader{0};
std::atomic<std::size_t> partialSent{0};
std::atomic<std::size_t> partialTotal{0};
std::atomic<unsigned> stablePartialObservations{0};
}
namespace GraphicsFramePlaneTestProbe {
void waitPeerPumpGate() noexcept
{
    std::unique_lock<std::mutex> lock(peerGateMutex);
    if (!peerGateClosed) return;
    peerGateEntered = true;
    peerGateCondition.notify_all();
    peerGateCondition.wait(lock, [] { return !peerGateClosed; });
}
void waitFreedObserverGate(std::uint64_t peerId) noexcept
{
    std::unique_lock<std::mutex> lock(freedGateMutex);
    if (!freedGateClosed || freedGateEntered || peerId != freedGatePeer) return;
    freedGateEntered = true;
    freedGateCondition.notify_all();
    freedGateCondition.wait(lock, [] { return !freedGateClosed; });
}
void observeHostWrite(std::uint64_t peerId, bool frame, bool prepared, std::size_t sent, std::size_t total) noexcept
{
    if (peerId != monitoredReader.load() || !frame || !prepared || total == 0U || sent >= total) return;
    const auto previousTotal = partialTotal.exchange(total);
    const auto previousSent = partialSent.exchange(sent);
    if (previousTotal == total && previousSent == sent) ++stablePartialObservations;
}
bool injectFault(Fault fault) noexcept
{
    int expected = static_cast<int>(fault);
    return armedFramePlaneFault.compare_exchange_strong(expected, -1);
}
void recordCreditRequest(std::uint64_t bytes, std::uint64_t alignment) noexcept
{
    if (bytes == 256U && alignment == 64U) ++smallRequests;
    else if (bytes == 512U && alignment == 64U) ++largeRequests;
    else ++otherRequests;
}
void begin(Path path) noexcept
{
    if (selectedFramePlaneProbe.load(std::memory_order_relaxed) == static_cast<int>(path)) {
        framePlaneNewCount = 0;
        countFramePlaneNew = true;
    }
}
void end(Path path) noexcept
{
    if (selectedFramePlaneProbe.load(std::memory_order_relaxed) == static_cast<int>(path)) {
        countFramePlaneNew = false;
        framePlaneProbeAllocations.fetch_add(framePlaneNewCount, std::memory_order_relaxed);
        framePlaneProbeCalls.fetch_add(1U, std::memory_order_relaxed);
    }
}
}
#endif

void* operator new(std::size_t size)
{
    if (countFramePlaneNew) ++framePlaneNewCount;
    noteNewBytes(size);
    if (void* p = std::malloc(size == 0U ? 1U : size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    if (countFramePlaneNew) ++framePlaneNewCount;
    noteNewBytes(size);
    return std::malloc(size == 0U ? 1U : size);
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept { return ::operator new(size, tag); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void* operator new(std::size_t size, std::align_val_t alignment)
{
    if (countFramePlaneNew) ++framePlaneNewCount;
    noteNewBytes(size);
    const auto align = static_cast<std::size_t>(alignment);
#ifdef _WIN32
    if (void* p = _aligned_malloc(size == 0U ? 1U : size, align)) return p;
#else
    void* p = nullptr;
    if (posix_memalign(&p, align, size == 0U ? 1U : size) == 0) return p;
#endif
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t& tag) noexcept
{ return ::operator new(size, alignment, tag); }
void freeFramePlaneAligned(void* p) noexcept
{
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete(void* p, std::align_val_t) noexcept { freeFramePlaneAligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { freeFramePlaneAligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { freeFramePlaneAligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { freeFramePlaneAligned(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { freeFramePlaneAligned(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { freeFramePlaneAligned(p); }

using namespace GraphicsFramePlane;
using FramePlaneTest::makeFilledImageFrame;

namespace {

std::uint64_t selfOsPid() noexcept
{
#ifdef Q_OS_WIN
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
/** The most new backings the Host allocated between two of its pumps, including a turn its next pump has not closed. */
unsigned maxNewBackingsBetweenPumps() noexcept
{
    return std::max(GraphicsFramePlaneTestProbe::maxNewBackingsPerTurn.load(),
        GraphicsFramePlaneTestProbe::newBackingsSincePump.load());
}
#endif

bool waitUntil(const std::function<bool()>& predicate, const int timeoutMs = graphics_test::hangLimitMs)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct FrameObservation
{
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::uint8_t first = 0;
    std::uint8_t last = 0;
    std::size_t bytes = 0;
    std::uint32_t generation = 0;
};

FrameObservation observe(const GraphicsFrame& frame, const GraphicsPeerId peerId = 0, const GraphicsConnectionEpoch epoch = 0)
{
    FrameObservation observation;
    observation.peerId = peerId;
    observation.epoch = epoch;
    const auto& pixels = imageBytesRef(frame);
    observation.bytes = pixels.size();
    observation.first = pixels[0];
    observation.last = pixels[pixels.size() - 1U];
    observation.generation = pixels.allocation()->generation();
    return observation;
}

/** Collects the host's callbacks; every callback runs on a session I/O thread. */
struct HostObserver
{
    std::mutex mutex;
    std::vector<FrameObservation> frames;
    std::vector<GraphicsSessionEvent> events;
    std::vector<GraphicsFrame> retained;
    std::vector<std::vector<std::uint8_t>> routes;
    std::vector<GraphicsOfferId> releasedOffers;
    std::atomic<std::uint64_t> callbackCount{0};
    bool retainFrames = false;
    // Off by default: the zero-allocation probes count allocations inside the callback too.
    bool captureRoutes = false;
    /** The product's answer to a class demand (the plane never prepares a class by itself). */
    std::function<void(GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t)> onDemand;
    std::size_t retainLimit = (std::numeric_limits<std::size_t>::max)();

    GraphicsFramePlaneHostCallbacks callbacks()
    {
        GraphicsFramePlaneHostCallbacks callbacks;
        callbacks.onOfferReleased = [this](GraphicsPeerId, GraphicsConnectionEpoch, const GraphicsOfferId offerId) {
            std::lock_guard<std::mutex> lock(mutex);
            releasedOffers.push_back(offerId);
        };
        callbacks.onFrame = [this](const GraphicsPeerId peerId, const GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch) {
            callbackCount.fetch_add(1U);
            if (captureRoutes) {
                const auto route = batch.routeBytes();
                std::lock_guard<std::mutex> lock(mutex);
                routes.emplace_back(route.data(), route.data() + route.size());
            }
            for (const GraphicsFrame& frame : batch) {
                const FrameObservation observation = observe(frame, peerId, epoch);
                std::lock_guard<std::mutex> lock(mutex);
                frames.push_back(observation);
                if (retainFrames && retained.size() < retainLimit) retained.push_back(frame);
            }
        };
        callbacks.onClassDemand = [this](GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, std::size_t bytes, std::size_t alignment) {
            if (onDemand) onDemand(peerId, epoch, bytes, alignment);
        };
        callbacks.onSessionEvent = [this](const GraphicsSessionEvent& event) {
            callbackCount.fetch_add(1U);
            std::lock_guard<std::mutex> lock(mutex);
            events.push_back(event);
        };
        return callbacks;
    }

    std::size_t frameCount()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return frames.size();
    }

    std::size_t releasedOfferCount()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return releasedOffers.size();
    }

    /** A copy of the index-th frame the host received and retained (retainFrames must be set). */
    GraphicsFrame retainedFrame(const std::size_t index)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return index < retained.size() ? retained[index] : GraphicsFrame{};
    }

    void dropRetainedFrames()
    {
        std::lock_guard<std::mutex> lock(mutex);
        retained.clear();
    }

    std::optional<GraphicsSessionEvent> findEvent(const GraphicsSessionEvent::Kind kind, const GraphicsPeerId peerId)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& event : events) {
            if (event.kind == kind && event.peerId == peerId) return event;
        }
        return std::nullopt;
    }

    std::optional<GraphicsSessionEvent> waitEvent(
        const GraphicsSessionEvent::Kind kind, const GraphicsPeerId peerId, const int timeoutMs = graphics_test::hangLimitMs)
    {
        std::optional<GraphicsSessionEvent> found;
        waitUntil([&] {
            found = findEvent(kind, peerId);
            return found.has_value();
        }, timeoutMs);
        return found;
    }
};

/** Collects the frames a reader peer receives. */
struct ReaderObserver
{
    std::mutex mutex;
    std::vector<FrameObservation> frames;
    std::vector<GraphicsFrame> retained;
    std::vector<std::vector<std::uint8_t>> routes;
    bool retainFrames = false;
    std::size_t retainLimit = (std::numeric_limits<std::size_t>::max)();

    GraphicsPeerOptions options()
    {
        GraphicsPeerOptions options;
        options.onFrame = [this](GraphicsFrameBatchView batch) {
            {
                const auto route = batch.routeBytes();
                std::lock_guard<std::mutex> lock(mutex);
                routes.emplace_back(route.data(), route.data() + route.size());
            }
            for (const GraphicsFrame& frame : batch) {
                const FrameObservation observation = observe(frame);
                std::lock_guard<std::mutex> lock(mutex);
                frames.push_back(observation);
                if (retainFrames && retained.size() < retainLimit) retained.push_back(frame);
            }
        };
        return options;
    }

    std::size_t frameCount()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return frames.size();
    }
};

struct Connected
{
    GraphicsPeerAcceptResult acc;
    GraphicsPeerConnectResult conn;
};

/** Connects an in-process peer (the test process is both host and peer). */
Connected connectPeer(
    GraphicsFramePlaneHost& host, GraphicsPeerInvitation& invitation, const GraphicsPeerRole role, GraphicsPeerOptions options = {})
{
    const std::string token = invitation.childToken();
    auto future = std::async(std::launch::async, [token, role, options = std::move(options)]() mutable {
        return GraphicsFramePlanePeer::connect(token, role, std::move(options));
    });
    auto acc = host.accept(invitation, selfOsPid(), 10000);
    auto conn = future.get();
    return Connected{std::move(acc), std::move(conn)};
}

/** Reserves, builds and publishes one frame, waiting for the host to grant credit when the wallet is empty. */
bool publishWhenCredited(GraphicsFramePlanePeerSession& session, const std::uint8_t fill, const std::size_t bytes = 256U)
{
    GraphicsFrame frame;
    if (!waitUntil([&] {
            frame = makeFilledImageFrame(*session.context(), fill, bytes);
            return frame.isValid();
        })) {
        return false;
    }
    return session.publish(frame) == GraphicsPublishResult::Sent;
}

struct ClassControlObserver
{
    std::mutex mutex;
    std::vector<GraphicsClassControlResult> results;

    void add(const GraphicsClassControlResult& result)
    {
        std::lock_guard<std::mutex> lock(mutex);
        results.push_back(result);
    }

    [[nodiscard]] std::vector<GraphicsClassControlResult> copy()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return results;
    }

    [[nodiscard]] std::vector<GraphicsClassControlResult> forRevision(const std::uint64_t revision)
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<GraphicsClassControlResult> found;
        for (const auto& result : results) {
            if (result.controlRevision == revision) found.push_back(result);
        }
        return found;
    }
};

/** Waits until @p count results of @p revision arrived and returns them in callback order. */
bool waitForControlResults(
    ClassControlObserver& observer, const std::uint64_t revision, const std::size_t count,
    std::vector<GraphicsClassControlResult>* out = nullptr)
{
    std::vector<GraphicsClassControlResult> found;
    const bool arrived = waitUntil([&] {
        found = observer.forRevision(revision);
        return found.size() >= count;
    });
    if (out != nullptr) *out = found;
    return arrived;
}

struct ResourceObserver
{
    std::mutex mutex;
    std::vector<GraphicsFrameResourceObservation> observations;

    void add(const GraphicsFrameResourceObservation& observation)
    {
        std::lock_guard<std::mutex> lock(mutex);
        observations.push_back(observation);
    }

    [[nodiscard]] std::optional<GraphicsFrameResourceObservation> demand(const std::uint64_t sequence)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& observation : observations) {
            if (observation.demandSequence == sequence) return observation;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<GraphicsFrameResourceObservation> control(const std::uint64_t revision)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& observation : observations) {
            if (observation.controlRevision == revision) return observation;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::vector<GraphicsFrameResourceObservation> pressureTransitions()
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<GraphicsFrameResourceObservation> result;
        for (const auto& observation : observations) {
            if (observation.transition == GraphicsResourceTransition::PressureEntered
                || observation.transition == GraphicsResourceTransition::PressureExited) result.push_back(observation);
        }
        return result;
    }
};

/** A hand-driven peer that speaks the protocol directly, for hostile-message tests. */
struct RawPeer
{
    std::unique_ptr<Ipc::native::IpcChannel> channel;
    WelcomeMessage welcome;
    std::vector<Ipc::RegionDescriptor> descriptors;
    std::vector<InstallMessage> installs;
    std::vector<GrantMessage> grants;

    bool pumpGrants(const std::size_t count)
    {
        const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (grants.size() < count && std::chrono::steady_clock::now() < deadline) {
            Ipc::native::IpcChannel::Message message;
            std::string error;
            if (channel->receive(&message, 1000, &error) != Ipc::native::IpcChannel::ReceiveStatus::Message) continue;
            MessageType type{};
            if (peekMessageHeader(message.payload, &type) != MessageHeaderStatus::Ok) return false;
            if (type == MessageType::Install) {
                InstallMessage install;
                if (!decodeInstall(message.payload, &install) || !message.descriptor.has_value()) return false;
                installs.push_back(install);
                descriptors.push_back(std::move(*message.descriptor));
            } else if (type == MessageType::Grant) {
                GrantMessage grant;
                if (!decodeGrant(message.payload, &grant)) return false;
                grants.push_back(grant);
            }
        }
        return grants.size() >= count;
    }

    bool send(const std::string& payload)
    {
        std::string error;
        return channel->send(payload, &error);
    }
};

struct RawConnected
{
    GraphicsPeerAcceptResult acc;
    RawPeer peer;
    bool ok = false;
};

struct RawHostPeer
{
    std::mutex mutex;
    std::optional<GraphicsSessionEvent> ended;
    std::unique_ptr<Ipc::native::IpcChannel> channel;
    GraphicsPeerConnectResult peer;

    bool connect()
    {
        std::string error;
        channel = Ipc::native::IpcChannel::createHost(&error);
        if (!channel) return false;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        if (!generateNonce128(nonce, &error)) return false;
        const std::string token = encodeInvitationToken(channel->childEndpoint(), nonce);
        GraphicsPeerOptions options;
        options.onSessionEvent = [this](const GraphicsSessionEvent& event) {
            if (event.kind == GraphicsSessionEvent::Kind::Ended) {
                std::lock_guard<std::mutex> lock(mutex);
                ended = event;
            }
        };
        auto future = std::async(std::launch::async, [token, options = std::move(options)]() mutable {
            return GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, std::move(options));
        });
        Ipc::native::IpcChannel::Message message;
        const bool ready = channel->waitForPeer(selfOsPid(), graphics_test::hangLimitMs, &error)
            && channel->receive(&message, graphics_test::hangLimitMs, &error) == Ipc::native::IpcChannel::ReceiveStatus::Message;
        WelcomeMessage welcome;
        welcome.peerId = 1400U;
        welcome.epoch = 1U;
        welcome.domainId = 1U;
        const bool sent = ready && channel->send(encodeWelcome(welcome), &error);
        if (!sent) channel->close();
        peer = future.get();
        return sent && static_cast<bool>(peer);
    }
};

RawConnected connectRaw(GraphicsFramePlaneHost& host, GraphicsPeerInvitation& invitation, const GraphicsPeerRole role)
{
    std::string endpoint;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    std::string error;
    RawConnected result;
    if (!decodeInvitationToken(invitation.childToken(), &endpoint, &nonce, &error)) return result;

    auto future = std::async(std::launch::async, [endpoint, nonce, role]() -> RawPeer {
        RawPeer peer;
        std::string peerError;
        peer.channel = Ipc::native::IpcChannel::connectChild(endpoint, &peerError);
        if (!peer.channel) return peer;
        HelloMessage hello;
        hello.role = role;
        hello.nonce = nonce;
        hello.osProcessId = selfOsPid();
        if (!peer.send(encodeHello(hello))) {
            peer.channel.reset();
            return peer;
        }
        Ipc::native::IpcChannel::Message reply;
        if (peer.channel->receive(&reply, graphics_test::hangLimitMs, &peerError) != Ipc::native::IpcChannel::ReceiveStatus::Message
            || !decodeWelcome(reply.payload, &peer.welcome)) {
            peer.channel.reset();
        }
        return peer;
    });
    result.acc = host.accept(invitation, selfOsPid(), 10000);
    result.peer = future.get();
    result.ok = static_cast<bool>(result.acc) && result.peer.channel != nullptr;
    return result;
}

/** Puts all samples in a fixed storage, so a record can name storage a message never listed. */
struct FixedIndexLocator final : GraphicsSampleLocator
{
    std::uint32_t index = 0;
    GraphicsResult<GraphicsStoragePlace> locate(const void*, std::size_t, std::size_t) const noexcept override
    {
        return GraphicsStoragePlace{index, 0U};
    }
};

struct GraphicsGrantLike
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
};

std::string encodeBodyWithIndex(const std::uint32_t index)
{
    GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 1U, 16U);
    FixedIndexLocator locator;
    locator.index = index;
    std::vector<std::uint8_t> body;
    if (!writeGraphicsFrameRecord(frame, locator, body)) return {};
    return std::string(reinterpret_cast<const char*>(body.data()), static_cast<qsizetype>(body.size()));
}

} // namespace

class GraphicsFramePlaneTests final : public QObject
{
    Q_OBJECT

private slots:
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    void pendingCreditRequestsCoalesceByClass();
    void stalledFreedObserverDoesNotBlockOtherRetires();
    void stalledReaderDoesNotBlockProducerOrOtherReader();
    void noAllocRetire();
    void noAllocRelease();
    void noAllocFinalRelease();
    void noAllocFreedNotification();
    void noAllocDuplicateCheck();
    void noAllocViewsScratch();
    void noAllocDuplicateCheckMultiLease();
    void noAllocViewsScratchMultiLease();
    void noAllocRoster();
    void noAllocReaderSlot();
    void noAllocTopUpGrant();
    void noAllocHostRelease();
    void noAllocPeerPublish();
    void noAllocHostPublishDecode();
    void noAllocLocalReaderView();
    void noAllocFrameSourceBegin();
    void noAllocFrameSourceBuildPublishRelease_data();
    void noAllocFrameSourceBuildPublishRelease();
    void noAllocBatchPublishAndDecode();
#endif
    void outboxPreservesBatchAndReleaseOrder();
    void outboxCommitReusesLinksWithoutAllocating();
    void allocationCounterDetectsOperatorNew();
    void outboxRejectsWholeInvalidBatch();
    void outboxCancelsUnstartedInstall();
    void handshakeProducerAndReaderSucceed();
    void handshakeRejectionsNamedAndRegisterNothing();
    void replayedHelloOnALiveSessionIsAProtocolError();
    void epochsNeverReusedAcrossReconnectsOfSamePeerId();
    void roundTripProducerToHostToReader();
    void calibratedImageGridCrossesMatchedPeers();
    void readerReceivesInstallBeforeFrame();
    void creditsRefillAsynchronouslyAndExhaustionIsImmediateCapacity();
    void steadySupplyStaysToppedUpWithoutExcessCreditRequests();
    void topUpOnIdleFromAnotherSessionNeedsNoCreditRequest();
    void reclaimRecoversUnusedCreditsUnderBudgetPressure();
    void allocationFailureRetriesWithoutAnotherDemand();
    void backingStoreFailureRetriesWithoutAnotherDemand();
    void allocationRetrySpacing();
    void recoveryDuringRetryRegistration();
    void capacityDemandRefillsAfterReaderRelease();
    void grantedDemandThenSelfDependentWait();
    void noGrowthIsScopedToTheObservingAttempt();
    void idleCapacityDoesNotEndBudgetPressure();
    void pressurePreservesReservedWriterUntilPublish();
    void budgetRecoveryAfterSessionClose();
    void retryEligibleSessionCloseRecovery();
    void peerRejectsUnexpectedDemandResults();
    void unrelatedClassUpdateKeepsDemandPending();
    void pressureDemandSchedulesAtMostOneGrant();
    void demandGrowsAtTarget();
    void demandWithPublishedBacking_data();
    void demandWithPublishedBacking();
    void demandRegrowsAboveRetainedBackingsAfterIdleShrink();
    void publishedBackingGrowthRespectsBudgetAndReclaims();
    void demandGrowthCapacity();
    void demandAtShapeLimit();
    void consumerClassesClampToSlotBound();
    void consumerShapeBeyondLimitIsRefused();
    void classControlCompletesPerClass();
    void classSnapshotReportsFloorBudgetUnderCriticalSample();
    void classControlFailureAfterApplyReportsPreviousApplied();
    void declarationLimitPartialRemembersRequest();
    void demandObservationsCarryDecidingOwnerEvidence();
    void adaptiveCommitmentCapacityRefusalPreservesFrameAndRecovers();
    void budgetObservationBurstCoalescesOnSessionIo();
    void deactivationAndCutoffRejectStaleDemand();
    void deactivationPreservesWritingAndRetainedBackings();
    void coldAdmissionFenceCancelsPausedCall();
    void warmMissSignalCoalescesWithoutLockOrAllocation();
    void boundedBaselineWarmUp();
    void newBackingBoundSpansClassesInOneTurn();
    void explicitDemandBelowBaselineIsBounded();
    void grantPoolTracksAdmittedWork();
    void idleGrowthShrinks();
    void loweredBaselineShrinksDespiteRecentDemand();
    void publishedCreditLeavesNoReclaimRequestBehind();
    void pressureShrinksDemandGrowth();
    void budgetPressureReclaimsAndRecoveryRefills();
    void pressureFreesReturnedIdleBackings();
    void pressureRetireBoundedByEventTarget();
    void floorCriticalReclaimsOnlyAboveFloor();
    void floorWarningCoveringDoesNotReclaim();
    void floorWarningRepeatedDropsDoNotChurn();
    void floorWarningCeilingBelowChargeReclaimsToBudget();
    void floorRefillUnderCriticalAfterSettling();
    void steadyWarningAtFloorDoesNotChurn();
    void largeDeclarationWithoutGrantsAllocatesLittle();
    void reclaimPreservesReservedCredits();
    void goodbyeWithGrantInFlightCleanlyClosesRepeatedly();
    void activeProducerYieldsPublishTopUpWhileOtherStarved();
    void writerRetentionBlocksRegrantWhileTheWorkerHoldsItsFrame();
    void repeatPublishOfHeldFrameHasNoGrantedStorage();
    void readerHoldBlocksRegrantUntilReleased();
    void retireDropsPeerMappingsAndTheCountStaysBounded();
    void hostilePublishClosesTheSessionWithANamedError();
    void goodbyeClosesCleanlyAndLeftoverLeasesAreUncertain();
    void queuedReaderOfferGoodbye();
    void goodbyeReleasesAllUnusedCreditsBeforeClose();
    void disconnectQuarantinesUntilPinnedProcessExit();
    void pinnedProcessExitProducesValidProofWithExitCode();
    void shutdownDuringTrafficJoinsAndNoCallbackRunsAfterwards();
    void secondHostOnSameBrokerRefusedUntilFirstDestroyed();
    void publishRouteBytesSizesAndFanOut();
    void publishBatchAtomicAndBadLeaseRejection();
    void demandV5Codec();
    void demandResultsAndSequenceValidation();
    void demandCallbackRefusalResolvesSequence();
    void demandGrantPrecedesResult();
    void demandAllocationFailureIsTransient();
    void pendingDemandClosesWaiter();
    void liveClassDemandPrepareClassesAndRefuse();
    void ungrantableClassIsRefusedPerClassAndOthersKeepWorking();
    void largeClassIsGrantedUnderBudgetWhenLargeMemoryIsEnabled();
    void waitForCreditAndTypedErrors();
    void waitForCreditReportsReliedDemand();
    void coldDemandBeforeDeclarationCarriesItsDecision();
    void parkedDemandWithoutDeclarationAnswersAtDeadline();
    void parkedDemandTopsUpWithoutGrowth();
    void waitForCreditDoesNotAdoptLaterDemandAfterSupersededTicket();
    void waitForCreditRefusedReportsNoDemand();
    void waitForCreditReportsResolvedDemandWhileLaterDemandPending();
    void waitForCreditRecapturesStandInDemandBeforeQueueingOwn();
    void frameSourceSingleCreditSuballocationAndOverflow();
    void installMappingFailureIsPerClassProvisioningFailure();
    void installMappingFailureLeavesOtherClassesWorking();
    void installFailureWaitReportsPlatformAllocation();
    void installFailureNoGrowthUntilReservationSerialChanges();
    void installFailureRetireClearsRecordForReuse();
    void installFailureFenceClearsUntilNewFailure();
    void loweringTheTargetReturnsIdleCreditsAndFreesTheirBacking();
    void inUseCreditAtLoweringIsRetiredAfterItsLastReleaseAndNeverRegranted();
    void producerKeepsTheTargetCreditsInSteadyStateAfterLowering();
    void raisingTheTargetAfterLoweringRegrowsAlsoWhileRetirementsArePending();
    void loweringRacingAFairnessReclaimStaysConsistent();
    void bidirectionalInstallAndRetireCodecCarryTheAccessRight();
    void bidirectionalCapabilitiesAreImmutableAtTheHandshake();
    void bidirectionalPeerHoldsWriterAndReaderLeasesReleasedWriterFirst();
    void bidirectionalPeerHoldsWriterAndReaderLeasesReleasedReaderFirst();
    void repeatedOffersOfTheSameBackingReuseTheReadOnlyMapping();
    void staleGenerationAndNonReaderOffersAreRefused();
    void keptFrameOfAReleasedBufferSetIsOffered();
    void deviceFrameOfferedToTheBidirectionalPeerIsReadOnlyAndNotBroadcast();
    void retireDropsBothMappingsOfABackingMappedWritableAndReadOnly();
    void offerRefusalsAreTypedAndLeaveNothingBehind();
    void heapFrameIsMaterializedOnceIntoBrokerVisibleStorageChargedToTheHostProducer();
    void materializationKeepsAliasesOffsetsAndMetadataAndCopiesOnlyTheReferencedExtent();
    void sharedBackingsAreOfferedDirectlyWithoutCopyOrCharge();
    void materializationRefusalsAreTypedAndCleanUpProvisionalStorage();
    void materializedRepresentationsAreEvictedUnderTheSameBudgetsAndReusedOnlyWhileValid();
    void sessionEndingDuringMaterializationAndOfferLeavesConsistentAccounting();
    void readerViewsCarryVerifiedDomainAndLeaseProvenanceAndAuthorizeOnlyOfferedExtents();
    void selfOutputReplayViewIsReadOnlyAuthorizedAndTheWritableMappingIsNot();
    void zeroWriterTransactionForwardsAnOfferedBackingWithoutCredit();
    void mixedTransactionSealsOneWriterAndKeepsReferencesAndAliasesAcrossFrames();
    void alreadyPublishedReferencesNeedNoSecondSealAndOldFramesStillRefuseRepublication();
    void transactionWithASurfaceArrives();
    void transactionRefusalsAreTypedAndLeaveFramesAndCreditsUntouched();
    void transactionFaultsAtEveryBoundaryNeverShowAPartialTransactionOrLeak();
    void hostRefusesHostileTransactionsBeforeSealingAnything();
    void previousProtocolVersionIsRefusedWithATypedRejectAndNoLegacyPath();
    void creditProgressRefusesSelfDependentWaitsAndNeverBlocksTheWarmReserve();
    void materializationCacheDoesNotKeepItsHeapSourceAliveAndNeverMatchesAReusedAddress();
    void transactionOutboxIsBoundedAndRefusesWhenEveryRecordIsInFlight();
    void concurrentTransactionsStayWithinTheBoundedRecordsAndAllArrive();
    void measureCreditWaitAndLiveOfferBoundsForTheProposals();
    void transactionLimitsAreTheWireLimitsAndRefuseTypedNeverClamp();
    void foreignBrokerMaterializerIsRefusedWithoutTouchingEitherBroker();
    void failedBatchRollsBackProvisionalMaterialization();
    void foreignSessionWriterBackingIsRefusedEvenWithMatchingPublishedLeaseId();
    void frameSourceContextEnforcesBorrowAuthorityAndRejectsExternalAdmission();
    void fixedBufferSetRoundTripPressureAndRelease();
    void fixedRangeSourceKeepsLastReader();
    void fixedBufferSetOverBudgetRefusedAllOrNothing();
    void fixedBufferSetReleaseOrderingWithPendingPublishAndRegrant();
    void fixedBufferSetReleaseFromCallbackDoesNotDeadlock();
    void fixedBufferSetRepeatedStartStopDoesNotGrowMetadata();
    void memoryOfAFrameKeptAfterItsBufferSetIsReportedWhenGivenBack();
    void sessionEndDuringBufferSetRequestKeepsItsRecord();
    void sessionEndDuringBufferSetReleaseDoesNotDeadlock();
    void bufferSetRequestFromItsOwnCallbackIsRefused();
    void fixedBufferSetFailedPublishLeavesSlotUnsealed();
    void fixedBufferSetLargeAtomicBatch_data();
    void fixedBufferSetLargeAtomicBatch();
    void retirementLetsMoreThanClassLimitShapesDeliver();
    void retirementReturnsWriterSlotBudget();
    void retainedFrameKeepsClassUntilReaderReleases();
    void tokenCapturedAfterFenceKeepsClassForRetirement();
    void oldTokenAfterRetirementCancelsAfterEntryReuse();
    void waiterBlockedDuringRetirementReturnsCancelled();
    void setTargetDuringPendingRetirementWinsAndReportsStale();
    void setTargetDuringPendingRetirementDeliversFromRealPeer();
    void activeClassLimitStillRefusesThe257thShape();
    void classRetireCodecMalformedAndProtocolVersion();
    void classRetiredProtocolErrors();
private:
    void exerciseBidirectionalHolders(bool releaseWriterFirst);
};

#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
void GraphicsFramePlaneTests::stalledReaderDoesNotBlockProducerOrOtherReader()
{
    GraphicsEngine engine({16U * 1024U * 1024U});
    auto producer = engine.registerProducer({"saturated-reader", 0U, 16U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto rawInvitation = host.value()->createReaderInvitation(300U, &error);
    QVERIFY2(rawInvitation != nullptr, error.c_str());
    auto stalled = connectRaw(*host.value(), *rawInvitation, GraphicsPeerRole::Reader);
    QVERIFY(stalled.ok);
    ReaderObserver readerObserver;
    auto liveInvitation = host.value()->createReaderInvitation(301U, &error);
    QVERIFY2(liveInvitation != nullptr, error.c_str());
    auto live = connectPeer(*host.value(), *liveInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(live.acc && live.conn);
    auto producerInvitation = host.value()->createProducerInvitation(100U, producer, {{256U, 64U, 12U}}, &error);
    QVERIFY2(producerInvitation != nullptr, error.c_str());
    auto prod = connectPeer(*host.value(), *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() == 12U; }));
    GraphicsFrameAssembler builder(*prod.conn.session->context());
    auto region = builder.reserve<std::uint8_t>(256U, 64U);
    QVERIFY(region);
    std::fill(region.value().begin(), region.value().end(), 0x31U);
    const auto pixels = builder.seal(std::move(region).value());
    for (int i = 0; i < 2000; ++i) FramePlaneTest::addMonoImage(builder, "large-" + std::to_string(i), pixels);
    auto frameResult = std::move(builder).publish();
    QVERIFY(frameResult);
    GraphicsFrame largeFrame = std::move(frameResult).value();
    monitoredReader = 300U; partialSent = 0U; partialTotal = 0U; stablePartialObservations = 0U;
    const auto resetMonitor = qScopeGuard([] { monitoredReader = 0U; });
    QCOMPARE(prod.conn.session->publish(largeFrame), GraphicsPublishResult::Sent);
    largeFrame = {};
    Ipc::native::IpcChannel::Message install;
    QCOMPARE(stalled.peer.channel->receive(&install, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    InstallMessage installBody;
    QVERIFY(decodeInstall(install.payload, &installBody));
    QVERIFY(install.descriptor.has_value());
    // Leave the raw reader unread. Each new fan-out wakes its host pump.
    for (int i = 0; i < 8; ++i) {
        QVERIFY(publishWhenCredited(*prod.conn.session, static_cast<std::uint8_t>(i)));
        QVERIFY(waitUntil([&] { return readerObserver.frameCount() >= static_cast<std::size_t>(i + 2); }, graphics_test::hangLimitMs));
    }
    QVERIFY2(waitUntil([] { return stablePartialObservations.load() >= 2U; }, graphics_test::hangLimitMs),
        "Reader A did not show a stable partial write while its socket was unread.");
    QVERIFY(partialTotal.load() > 64U * 1024U);
    QVERIFY(partialSent.load() < partialTotal.load());
    QVERIFY(prod.acc.session->stats().frames >= 9U);
    QVERIFY(waitUntil([&] { return live.acc.session->stats().releases >= 9U; }, graphics_test::hangLimitMs));
    QVERIFY(!prod.acc.session->hasEnded());
    QVERIFY(!live.acc.session->hasEnded());

    // Goodbye while the first Frame is provably partial, with eight later frames waiting behind it:
    // keep the uncertain started backing quarantined, but not the eight that never started transport.
    QVERIFY(stalled.peer.send(encodeGoodbye()));
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 300U);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->reason, GraphicsSessionEndReason::LeftoverLeases);
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{1U});
    QVERIFY(!prod.acc.session->hasEnded());
    QVERIFY(!live.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::stalledFreedObserverDoesNotBlockOtherRetires()
{
    GraphicsEngine engine({1024U});
    auto producerA = engine.registerProducer({"retire-a", 0U, 1024U}).value();
    auto producerB = engine.registerProducer({"retire-b", 0U, 1024U}).value();
    auto producerC = engine.registerProducer({"retire-c", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker);
    QVERIFY(host.hasValue());
    std::string error;
    auto invitationA = host.value()->createProducerInvitation(100U, producerA, {{256U, 64U, 4U}}, &error);
    QVERIFY2(invitationA != nullptr, error.c_str());
    auto a = connectPeer(*host.value(), *invitationA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 4U; }));
    for (int i = 0; i < 4; ++i) QVERIFY(publishWhenCredited(*a.conn.session, 0x21U));
    // Publish-driven top-up regrants backings an active producer has freed, so the shared budget is recovered through Reclaim.
    QVERIFY(waitUntil([&] {
        for (GraphicsAllocationId id = 1; id <= 4; ++id) {
            const auto state = broker.backingState(id);
            if (!state || (state.value() != GraphicsBackingState::Idle && state.value() != GraphicsBackingState::Granted)) {
                return false;
            }
        }
        return true;
    }));
    Connected b, c;
    {
        std::lock_guard<std::mutex> lock(freedGateMutex);
        freedGatePeer = 100U; freedGateEntered = false; freedGateClosed = true;
    }
    const auto openGate = qScopeGuard([] {
        { std::lock_guard<std::mutex> lock(freedGateMutex); freedGateClosed = false; }
        freedGateCondition.notify_all();
    });
    auto invitationB = host.value()->createProducerInvitation(200U, producerB, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitationB != nullptr, error.c_str());
    b = connectPeer(*host.value(), *invitationB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    {
        std::unique_lock<std::mutex> lock(freedGateMutex);
        QVERIFY(freedGateCondition.wait_for(lock, graphics_test::hangLimit, [] { return freedGateEntered; }));
    }
    auto invitationC = host.value()->createProducerInvitation(300U, producerC, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitationC != nullptr, error.c_str());
    c = connectPeer(*host.value(), *invitationC, GraphicsPeerRole::Producer);
    QVERIFY(c.acc && c.conn);
    QVERIFY(waitUntil([&] { return c.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires >= 1U; }));
    QVERIFY(a.acc.session->stats().retireHighWater <= 4U);
    {
        std::lock_guard<std::mutex> lock(freedGateMutex);
        freedGateClosed = false;
    }
    freedGateCondition.notify_all();
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires == 2U; }));
    QCOMPARE(a.acc.session->stats().retires, std::uint64_t{2});
    qInfo() << "Stalled observer retire high-water:" << a.acc.session->stats().retireHighWater;
}

void GraphicsFramePlaneTests::pendingCreditRequestsCoalesceByClass()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-credit-pending", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker);
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(100U, producer,
        {{256U, 64U, 1U}, {512U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 2U; }));
    GraphicsFrameAssembler heldSmall(*peer.conn.session->context());
    GraphicsFrameAssembler heldLarge(*peer.conn.session->context());
    auto small = heldSmall.reserve<std::uint8_t>(256U, 64U);
    auto large = heldLarge.reserve<std::uint8_t>(512U, 64U);
    QVERIFY(small && large);
    smallRequests = 0; largeRequests = 0; otherRequests = 0;
    {
        std::lock_guard<std::mutex> lock(peerGateMutex);
        peerGateEntered = false;
        peerGateClosed = true;
    }
    const auto releaseGate = qScopeGuard([] {
        { std::lock_guard<std::mutex> lock(peerGateMutex); peerGateClosed = false; }
        peerGateCondition.notify_all();
    });
    GraphicsFrameAssembler first(*peer.conn.session->context());
    QVERIFY(!first.reserve<std::uint8_t>(256U, 64U));
    {
        std::unique_lock<std::mutex> lock(peerGateMutex);
        QVERIFY(peerGateCondition.wait_for(lock, graphics_test::hangLimit, [] { return peerGateEntered; }));
    }
    for (int i = 0; i < 10; ++i) {
        GraphicsFrameAssembler smallRetry(*peer.conn.session->context());
        GraphicsFrameAssembler largeRetry(*peer.conn.session->context());
        QVERIFY(!smallRetry.reserve<std::uint8_t>(256U, 64U));
        QVERIFY(!largeRetry.reserve<std::uint8_t>(512U, 64U));
    }
    QCOMPARE(smallRequests.load(), 0U);
    QCOMPARE(largeRequests.load(), 0U);
    {
        std::lock_guard<std::mutex> lock(peerGateMutex);
        peerGateClosed = false;
    }
    peerGateCondition.notify_all();
    QVERIFY(waitUntil([] { return smallRequests.load() >= 1U && largeRequests.load() >= 1U; }));
    // Goodbye is behind all admitted requests, so host closure proves the FIFO drained.
    peer.conn.session->goodbye();
    QVERIFY(waitUntil([&] { return peer.acc.session->hasEnded(); }));
    QCOMPARE(smallRequests.load(), 1U);
    QCOMPARE(largeRequests.load(), 1U);
    QCOMPARE(otherRequests.load(), 0U);
    QCOMPARE(peer.acc.session->stats().creditRequests, std::uint64_t{2});
}

void runMultiLeaseAllocationProbe(const GraphicsFramePlaneTestProbe::Path path)
{
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-multi-lease-probe", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);

    constexpr std::size_t kSlots = 3U;
    constexpr std::size_t kBytes = 4096U;
    constexpr int kWarmupFrames = 6;
    constexpr int kMeasuredFrames = 12;
    auto producerInvitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;

    for (int index = 0; index < kWarmupFrames; ++index) {
        QVERIFY2(publishWhenCredited(session, static_cast<std::uint8_t>(index + 1U), kBytes),
                 qPrintable(QString("multi-lease warm-up frame %1").arg(index)));
    }
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == kWarmupFrames && readerObserver.frameCount() == kWarmupFrames;
    }));

    framePlaneProbeCalls.store(0U);
    framePlaneProbeAllocations.store(0U);
    selectedFramePlaneProbe.store(static_cast<int>(path));
    const auto resetProbe = qScopeGuard([] { selectedFramePlaneProbe.store(-1); });
    for (int index = 0; index < kMeasuredFrames; ++index) {
        GraphicsFrame frame;
        QVERIFY2(waitUntil([&] {
                     frame = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(index + 17U), kBytes, 3U);
                     return frame.isValid();
                 }),
                 qPrintable(QString("multi-lease measured frame %1").arg(index)));
        QCOMPARE(frame.images().size(), std::size_t{3U});
        QCOMPARE(session.publish(frame), GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == kWarmupFrames + kMeasuredFrames
            && readerObserver.frameCount() == kWarmupFrames + kMeasuredFrames;
    }));
    selectedFramePlaneProbe.store(-1);
    QVERIFY(framePlaneProbeCalls.load() > 1U);
    QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0});
}

void GraphicsFramePlaneTests::noAllocDuplicateCheckMultiLease()
{
    runMultiLeaseAllocationProbe(GraphicsFramePlaneTestProbe::Path::Duplicate);
}

void GraphicsFramePlaneTests::noAllocViewsScratchMultiLease()
{
    runMultiLeaseAllocationProbe(GraphicsFramePlaneTestProbe::Path::Views);
}

#define RUN_PROBE_TEST(name, path, scenario) \
void GraphicsFramePlaneTests::name() \
{ \
    framePlaneProbeCalls.store(0U); \
    framePlaneProbeAllocations.store(0U); \
    selectedFramePlaneProbe.store(static_cast<int>(GraphicsFramePlaneTestProbe::Path::path)); \
    scenario(); \
    selectedFramePlaneProbe.store(-1); \
    QVERIFY(framePlaneProbeCalls.load() > 1U); \
    QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0}); \
}
RUN_PROBE_TEST(noAllocRetire, Retire, retireDropsPeerMappingsAndTheCountStaysBounded)
RUN_PROBE_TEST(noAllocRelease, Release, roundTripProducerToHostToReader)
RUN_PROBE_TEST(noAllocFinalRelease, FinalRelease, roundTripProducerToHostToReader)
RUN_PROBE_TEST(noAllocFreedNotification, Freed, retireDropsPeerMappingsAndTheCountStaysBounded)
RUN_PROBE_TEST(noAllocDuplicateCheck, Duplicate, roundTripProducerToHostToReader)
RUN_PROBE_TEST(noAllocViewsScratch, Views, roundTripProducerToHostToReader)
RUN_PROBE_TEST(noAllocRoster, Roster, roundTripProducerToHostToReader)
RUN_PROBE_TEST(noAllocReaderSlot, ReaderSlot, roundTripProducerToHostToReader)
#undef RUN_PROBE_TEST

void runSteadyTopUpAllocationProbe(const GraphicsFramePlaneTestProbe::Path path)
{
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-topup-probe", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    std::atomic<unsigned> resourceObservations{0U};
    auto callbacks = hostObserver.callbacks();
    callbacks.onResourceObservation = [&](const auto&) { ++resourceObservations; };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kSlots = 4U;
    constexpr std::size_t kBytes = 4096U;
    constexpr int kWarmupFrames = 8;
    constexpr int kMeasuredFrames = 24;
    hostObserver.frames.reserve(static_cast<std::size_t>(kWarmupFrames + kMeasuredFrames));
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));
    {
        std::vector<GraphicsFrameContext> held;
        for (std::size_t slot = 0U; slot < kSlots; ++slot) {
            auto acquired = session.tryBeginFrame(kBytes);
            QVERIFY(acquired);
            held.push_back(std::move(acquired).value());
        }
        const auto empty = session.tryBeginFrame(kBytes);
        QVERIFY(!empty);
        QCOMPARE(empty.error(), GraphicsFrameError::NoReadyCredit);
    }

    for (int index = 0; index < kWarmupFrames; ++index) {
        QVERIFY2(publishWhenCredited(session, static_cast<std::uint8_t>(index + 1U), kBytes),
                 qPrintable(QString("top-up warm-up frame %1").arg(index)));
    }
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == kWarmupFrames
            && prod.acc.session->stats().releases >= static_cast<std::uint64_t>(kWarmupFrames);
    }));
    QVERIFY(waitUntil([&] { return session.availableCredits() >= kSlots - 1U; }));

    framePlaneProbeCalls.store(0U);
    framePlaneProbeAllocations.store(0U);
    selectedFramePlaneProbe.store(static_cast<int>(path));
    const auto resetProbe = qScopeGuard([] { selectedFramePlaneProbe.store(-1); });
    for (int index = 0; index < kMeasuredFrames; ++index) {
        QVERIFY2(publishWhenCredited(session, static_cast<std::uint8_t>(index + 33U), kBytes),
                 qPrintable(QString("top-up measured frame %1").arg(index)));
        QVERIFY(waitUntil([&] {
            return prod.acc.session->stats().releases >= static_cast<std::uint64_t>(kWarmupFrames + index + 1);
        }));
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == kWarmupFrames + kMeasuredFrames; }));
    selectedFramePlaneProbe.store(-1);
    QVERIFY(framePlaneProbeCalls.load() > 1U);
    QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0});
    QCOMPARE(resourceObservations.load(), 0U);
}

void GraphicsFramePlaneTests::noAllocTopUpGrant()
{
    runSteadyTopUpAllocationProbe(GraphicsFramePlaneTestProbe::Path::TopUpGrant);
}

void GraphicsFramePlaneTests::noAllocHostRelease()
{
    runSteadyTopUpAllocationProbe(GraphicsFramePlaneTestProbe::Path::HostRelease);
}

void GraphicsFramePlaneTests::noAllocHostPublishDecode()
{
    runSteadyTopUpAllocationProbe(GraphicsFramePlaneTestProbe::Path::HostPublishDecode);
}

void GraphicsFramePlaneTests::noAllocLocalReaderView()
{
    runSteadyTopUpAllocationProbe(GraphicsFramePlaneTestProbe::Path::LocalReaderView);
}

void GraphicsFramePlaneTests::noAllocPeerPublish()
{
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-peer-publish-probe", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kSlots = 4U;
    constexpr std::size_t kBytes = 4096U;
    constexpr int kWarmupFrames = 8;
    constexpr int kMeasuredFrames = 24;
    hostObserver.frames.reserve(static_cast<std::size_t>(kWarmupFrames + kMeasuredFrames));

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));

    for (int index = 0; index < kWarmupFrames; ++index) {
        QVERIFY2(publishWhenCredited(session, static_cast<std::uint8_t>(index + 1U), kBytes),
                 qPrintable(QString("peer-publish warm-up frame %1").arg(index)));
    }
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == kWarmupFrames
            && prod.acc.session->stats().releases >= static_cast<std::uint64_t>(kWarmupFrames)
            && session.availableCredits() >= kSlots - 1U;
    }));

    std::size_t outOfScopeBuilderAllocs = 0;
    framePlaneProbeCalls.store(0U);
    framePlaneProbeAllocations.store(0U);
    selectedFramePlaneProbe.store(static_cast<int>(GraphicsFramePlaneTestProbe::Path::PeerPublish));
    const auto resetProbe = qScopeGuard([] { selectedFramePlaneProbe.store(-1); });

    for (int index = 0; index < kMeasuredFrames; ++index) {
        QVERIFY(waitUntil([&] { return session.availableCredits() >= 1U; }));

        GraphicsFrameAssembler builder(*session.context());
        auto region = builder.reserve<std::uint8_t>(kBytes, 64U);
        QVERIFY(region.hasValue());

        framePlaneNewCount = 0;
        countFramePlaneNew = true;
        std::fill(region.value().begin(), region.value().end(), static_cast<std::uint8_t>(index + 33U));
        auto pixels = builder.seal(std::move(region).value());
        countFramePlaneNew = false;
        QCOMPARE(framePlaneNewCount, std::size_t{0});

        framePlaneNewCount = 0;
        countFramePlaneNew = true;
        FramePlaneTest::addMonoImage(builder, "img", pixels);
        pixels = {};
        auto built = std::move(builder).publish();
        countFramePlaneNew = false;
        QVERIFY(built.hasValue());
        outOfScopeBuilderAllocs += framePlaneNewCount;

        GraphicsFrame frame = std::move(built).value();
        QCOMPARE(session.publish(frame), GraphicsPublishResult::Sent);

        framePlaneNewCount = 0;
        countFramePlaneNew = true;
        frame = {};
        countFramePlaneNew = false;
        QCOMPARE(framePlaneNewCount, std::size_t{0});

        QVERIFY(waitUntil([&] {
            return prod.acc.session->stats().releases >= static_cast<std::uint64_t>(kWarmupFrames + index + 1);
        }));
    }
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == kWarmupFrames + kMeasuredFrames
            && session.availableCredits() >= kSlots - 1U;
    }));
    selectedFramePlaneProbe.store(-1);
    qInfo("noAllocPeerPublish: out-of-scope GraphicsFrameAssembler allocations across %d frames = %zu",
          kMeasuredFrames, outOfScopeBuilderAllocs);
    QVERIFY(framePlaneProbeCalls.load() >= static_cast<std::size_t>(kMeasuredFrames * 4));
    QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0});
}

void GraphicsFramePlaneTests::noAllocFrameSourceBegin()
{
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-framesrc-alloc", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kSlots = 4U;
    constexpr std::size_t kClassBytes = 4096U;
    constexpr int kWarmup = 6;
    constexpr int kMeasured = 16;
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{kClassBytes, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));

    auto runOne = [&](const std::uint8_t fill) -> bool {
        auto ctxRes = GraphicsFrameContextAccess::beginFrame(session.frameSource(), 1024U);
        if (!ctxRes) return false;
        GraphicsFrameAssembler builder(ctxRes.value());
        auto reg = builder.reserve<std::uint8_t>(512U, 64U);
        if (!reg) return false;
        std::fill(reg.value().begin(), reg.value().end(), fill);
        FramePlaneTest::addMonoImage(builder, "src", builder.seal(std::move(reg).value()));
        auto built = std::move(builder).publish();
        if (!built) return false;
        return session.publish(built.value()) == GraphicsPublishResult::Sent;
    };

    for (int i = 0; i < kWarmup; ++i) {
        QVERIFY(waitUntil([&] { return session.availableCredits() >= 1U; }));
        QVERIFY(runOne(static_cast<std::uint8_t>(i + 1)));
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == kWarmup; }));

    framePlaneProbeCalls.store(0U);
    framePlaneProbeAllocations.store(0U);
    selectedFramePlaneProbe.store(static_cast<int>(GraphicsFramePlaneTestProbe::Path::FrameSourceBegin));
    const auto resetProbe = qScopeGuard([] { selectedFramePlaneProbe.store(-1); });
    for (int i = 0; i < kMeasured; ++i) {
        QVERIFY(waitUntil([&] { return session.availableCredits() >= 1U; }));
        QVERIFY(runOne(static_cast<std::uint8_t>(i + 33)));
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == kWarmup + kMeasured; }));
    selectedFramePlaneProbe.store(-1);
    QVERIFY(framePlaneProbeCalls.load() >= static_cast<std::size_t>(kMeasured));
    QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0});
}

void GraphicsFramePlaneTests::noAllocFrameSourceBuildPublishRelease_data()
{
    QTest::addColumn<bool>("builderOpensSource");
    QTest::newRow("context") << false;
    QTest::newRow("source") << true;
}

void GraphicsFramePlaneTests::noAllocFrameSourceBuildPublishRelease()
{
    QFETCH(const bool, builderOpensSource);
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-framesrc-build", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());

    constexpr std::size_t kSlots = 2U;
    std::string err;
    auto invitation = hostHolder.value()->createProducerInvitation(100U, producer, {{4096U, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(*hostHolder.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));

    // A steady producer keeps its names, metadata and field descriptors for the run; each is longer than any small-string
    // buffer, so building them into fresh content would allocate on every frame.
    static constexpr const char* kImageId = "frameplane.zero-alloc.intensity-image";
    static constexpr const char* kRangeId = "frameplane.zero-alloc.height-range";
    static constexpr const char* kGroupId = "frameplane.zero-alloc.sensor-group";
    GraphicsFrameMetadata metadata;
    metadata.sourceName = "frameplane.zero-alloc.peer-source-name";
    metadata.frameId = "frameplane.zero-alloc.frame-identifier";
    MeasurementFieldDescriptor intensityField = RangeFrame{}.intensityField;
    intensityField.id = "frameplane.zero-alloc.intensity-field";
    intensityField.displayName = "Frame-plane intensity display name";

    RangeFrame range;
    range.width = 8;
    range.height = 8;

    std::uint64_t frameIndex = 0;
    // One frame: beginFrame, write and seal an image and a range, add them, publish, send, then release it. The host
    // grants the credit again on its own thread after its Release, so wait for it without allocating.
    const auto runOnce = [&]() -> bool {
        const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (session.availableCredits() == 0U) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            std::this_thread::yield();
        }
        const auto finish = [&](auto& builder, RangeFrame& added) {
            added.intensityField = intensityField;
            metadata.frameIndex = ++frameIndex;
            builder.metadata() = metadata;
            auto published = builder.publish();
            if (!published) return false;
            const GraphicsFrame& frame = published.value();
            return frame.isValid() && frame.metadata().frameIndex == frameIndex
                && GraphicsFrameAssembler::slice<float>(
                       samplesOf(frame, frame.ranges()[0].payload.z.samples), 63U * sizeof(float), 1U).value()[0] == 1.5F
                && frame.ranges()[0].payload.intensityField.id == intensityField.id
                && frame.images()[0].descriptor.groupId == kGroupId
                && session.publish(frame) == GraphicsPublishResult::Sent;
        };
        if (builderOpensSource) {
            GraphicsFrameBuilder builder(session.frameSource());
            const auto image = builder.addImage(
                kImageId, 16, 16, GraphicsPixelFormat::Mono8, "Peer image display name", kGroupId);
            const auto added =
                builder.addRange(kRangeId, 8, 8, "Peer range display name", kGroupId);
            const auto z = added.addZ<float>();
            if (!added) return false;
            std::fill_n(image.data(), 256U, static_cast<std::uint8_t>(frameIndex));
            std::fill_n(z.data(), 64U, 1.5F);
            return finish(builder, *added);
        }

        auto contextResult = GraphicsFrameContextAccess::beginFrame(session.frameSource(), 1024U);
        if (!contextResult) return false;
        GraphicsFrameAssembler builder(contextResult.value());
        auto pixels = builder.reserve<std::uint8_t>(256U, 64U);
        auto heights = builder.reserve<float>(64U);
        if (!pixels || !heights) return false;
        std::fill(pixels.value().begin(), pixels.value().end(), static_cast<std::uint8_t>(frameIndex));
        std::fill(heights.value().begin(), heights.value().end(), 1.5F);

        ImageSamples{16, 16, GraphicsPixelFormat::Mono8}.addTo(
            builder, builder.seal(std::move(pixels).value()), kImageId, "Peer image display name", kGroupId);

        GraphicsResourceSamples(builder, kRangeId, kGroupId, 8, 8)
            .add(builder.seal(std::move(heights).value()), GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange(kRangeId, range, "Peer range display name", kGroupId);
        return finish(builder, builder.content().ranges.back().payload);
    };

    constexpr int kWarmup = 8;
    constexpr int kMeasured = 64;
    for (int index = 0; index < kWarmup; ++index) QVERIFY(runOnce());

    framePlaneNewCount = 0;
    countFramePlaneNew = true;
    bool allBuilt = true;
    for (int index = 0; index < kMeasured; ++index) allBuilt = runOnce() && allBuilt;
    countFramePlaneNew = false;
    QVERIFY(allBuilt);
    qInfo("noAllocFrameSourceBuildPublishRelease: %d frames allocated %zu blocks", kMeasured, framePlaneNewCount);
    QCOMPARE(framePlaneNewCount, std::size_t{0});
    QVERIFY(waitUntil([&] {
        return hostObserver.frameCount() == static_cast<std::size_t>(kWarmup + kMeasured)
            && session.availableCredits() >= kSlots - 1U;
    }));
    // Every producer frame and every host-decoded frame took a pooled content.
    QCOMPARE(session.stats().contentPoolFallbacks, std::uint64_t{0});
    QCOMPARE(prod.acc.session->stats().contentPoolFallbacks, std::uint64_t{0});
}

void GraphicsFramePlaneTests::noAllocBatchPublishAndDecode()
{
    selectedFramePlaneProbe.store(-1);
    GraphicsEngine engine({4U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-batch-alloc", 0U, 4U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kSlots = 9U;
    constexpr std::size_t kBytes = 4096U;
    constexpr int kWarmupBatches = 4;
    constexpr int kMeasuredBatches = 8;
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));

    std::array<std::uint8_t, 64U> route{};
    route.fill(0x5AU);

    auto sendBatch3 = [&](const std::uint8_t seed) -> bool {
        if (!waitUntil([&] { return session.availableCredits() >= 3U; })) return false;
        GraphicsFrame f0 = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(seed), 256U);
        GraphicsFrame f1 = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(seed + 1U), 256U);
        GraphicsFrame f2 = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(seed + 2U), 256U);
        const GraphicsFrame* ptrs[3] = {&f0, &f1, &f2};
        return session.publishBatch(
            Span<const GraphicsFrame* const>(ptrs, 3U),
            Span<const std::uint8_t>(route.data(), route.size())) == GraphicsPublishResult::Sent;
    };

    for (int i = 0; i < kWarmupBatches; ++i) {
        QVERIFY(sendBatch3(static_cast<std::uint8_t>(i * 3 + 1)));
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == static_cast<std::size_t>(kWarmupBatches * 3); }));

    for (const auto path : {GraphicsFramePlaneTestProbe::Path::PeerPublish, GraphicsFramePlaneTestProbe::Path::HostPublishDecode}) {
        framePlaneProbeCalls.store(0U);
        framePlaneProbeAllocations.store(0U);
        selectedFramePlaneProbe.store(static_cast<int>(path));
        const auto resetProbe = qScopeGuard([] { selectedFramePlaneProbe.store(-1); });
        const std::size_t baseCount = hostObserver.frameCount();
        for (int i = 0; i < kMeasuredBatches; ++i) {
            QVERIFY(sendBatch3(static_cast<std::uint8_t>(i * 3 + 50)));
        }
        QVERIFY(waitUntil([&] { return hostObserver.frameCount() == baseCount + static_cast<std::size_t>(kMeasuredBatches * 3); }));
        selectedFramePlaneProbe.store(-1);
        QVERIFY(framePlaneProbeCalls.load() >= static_cast<std::size_t>(kMeasuredBatches));
        QCOMPARE(framePlaneProbeAllocations.load(), std::size_t{0});
    }
}
#endif

void GraphicsFramePlaneTests::allocationCounterDetectsOperatorNew()
{
    framePlaneNewCount = 0;
    countFramePlaneNew = true;
    void* const allocation = ::operator new(64U);
    countFramePlaneNew = false;
    const auto observed = framePlaneNewCount;
    ::operator delete(allocation);
    QCOMPARE(observed, std::size_t{1});
}

void GraphicsFramePlaneTests::outboxCommitReusesLinksWithoutAllocating()
{
    Outbox box;
    OutboundLink first, second;
    first.bind(&box, nullptr, OutboundKind::HostInstall);
    second.bind(&box, nullptr, OutboundKind::HostFrame);
    OutboundBatch warmup;
    warmup.push(first); warmup.push(second);
    QCOMPARE(box.commit(warmup), Outbox::CommitStatus::Committed);
    QCOMPARE(box.startNext(), &first); box.complete(first);
    QCOMPARE(box.startNext(), &second); box.complete(second);

    OutboundBatch batch;
    batch.push(first); batch.push(second);
    // Count only the warmed outbox commit, excluding codecs and test assertions.
    framePlaneNewCount = 0;
    countFramePlaneNew = true;
    const auto status = box.commit(batch);
    countFramePlaneNew = false;
    QCOMPARE(framePlaneNewCount, std::size_t{0});
    QCOMPARE(status, Outbox::CommitStatus::Committed);
    QCOMPARE(box.startNext(), &first); box.complete(first);
    QCOMPARE(box.startNext(), &second); box.complete(second);
}

void GraphicsFramePlaneTests::outboxPreservesBatchAndReleaseOrder()
{
    Outbox box;
    OutboundLink install, grant, frame, retire, release, goodbye;
    install.bind(&box, nullptr, OutboundKind::HostInstall);
    grant.bind(&box, nullptr, OutboundKind::HostGrant);
    frame.bind(&box, nullptr, OutboundKind::HostFrame);
    retire.bind(&box, nullptr, OutboundKind::HostRetire);
    release.bind(&box, nullptr, OutboundKind::PeerRelease);
    goodbye.bind(&box, nullptr, OutboundKind::PeerGoodbye);
    OutboundBatch batch;
    batch.push(install); batch.push(grant); batch.push(frame); batch.push(retire); batch.push(release);
    QCOMPARE(box.commit(batch), Outbox::CommitStatus::Committed);
    QCOMPARE(box.commitGoodbyeAndCloseReleaseAdmission(goodbye), Outbox::CommitStatus::Committed);
    for (OutboundLink* expected : {&install, &grant, &frame, &retire, &release, &goodbye}) {
        QCOMPARE(box.startNext(), expected);
        box.complete(*expected);
    }
    QVERIFY(box.startNext() == nullptr);
}

void GraphicsFramePlaneTests::outboxRejectsWholeInvalidBatch()
{
    Outbox box;
    int wakes = 0;
    box.setHooks({[](void* p) noexcept { ++*static_cast<int*>(p); }, &wakes});
    OutboundLink prior, prefix;
    prior.bind(&box, nullptr, OutboundKind::HostInstall);
    prefix.bind(&box, nullptr, OutboundKind::HostGrant);
    QCOMPARE(box.commitSingle(prior), Outbox::CommitStatus::Committed);
    QCOMPARE(box.startNext(), &prior);
    OutboundBatch invalid;
    invalid.push(prefix); invalid.push(prior);
    QCOMPARE(box.commit(invalid), Outbox::CommitStatus::StateViolation);
    QVERIFY(box.hasStateViolation());
    QCOMPARE(box.linkedCount(), std::size_t{0});
    QVERIFY(prefix.isIdle());
    QCOMPARE(wakes, 2);
    box.signalExternalViolation();
    QCOMPARE(wakes, 2);
    std::lock_guard<std::mutex> lock(box.mutex());
    QVERIFY(box.unlinkAllLocked() == &prior);
}

void GraphicsFramePlaneTests::outboxCancelsUnstartedInstall()
{
    Outbox box;
    OutboundLink install;
    install.bind(&box, nullptr, OutboundKind::HostInstall);
    QCOMPARE(box.commitSingle(install), Outbox::CommitStatus::Committed);
    {
        std::lock_guard<std::mutex> lock(box.mutex());
        QVERIFY(box.removeLinkedLocked(install));
    }
    QVERIFY(install.isIdle());
    QVERIFY(box.startNext() == nullptr);
}

// ---------------------------------------------------------------------------------------------------------------
// 1. Handshake
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::handshakeProducerAndReaderSucceed()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-hs", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto producerInvitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 2U}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    QVERIFY(!producerInvitation->childToken().empty());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY2(prod.acc, prod.acc.errorMessage.c_str());
    QVERIFY2(prod.conn, prod.conn.errorMessage.c_str());
    QVERIFY(producerInvitation->isConsumed());
    QCOMPARE(prod.acc.session->peerId(), GraphicsPeerId{101U});
    QCOMPARE(prod.conn.session->peerId(), GraphicsPeerId{101U});
    QCOMPARE(prod.acc.session->epoch(), prod.conn.session->epoch());
    QVERIFY(prod.acc.session->epoch() != 0U);
    QCOMPARE(prod.acc.session->role(), GraphicsPeerRole::Producer);
    QCOMPARE(prod.conn.session->classes().size(), std::size_t{1U});
    QCOMPARE(prod.conn.session->classes()[0].bytes, std::size_t{256U});
    QVERIFY(prod.conn.session->context() != nullptr);

    // After Welcome the host pre-grants every class's slots, installing each backing once.
    QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() == 2U; }));
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{2U});
    QCOMPARE(prod.conn.session->stats().installs, std::uint64_t{2U});
    QCOMPARE(prod.acc.session->stats().installs, std::uint64_t{2U});

    auto readerInvitation = host.createReaderInvitation(202U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader);
    QVERIFY2(reader.acc, reader.acc.errorMessage.c_str());
    QVERIFY2(reader.conn, reader.conn.errorMessage.c_str());
    QCOMPARE(reader.acc.session->peerId(), GraphicsPeerId{202U});
    QCOMPARE(reader.acc.session->epoch(), reader.conn.session->epoch());
    QCOMPARE(reader.acc.session->role(), GraphicsPeerRole::Reader);
    QVERIFY(reader.conn.session->classes().empty());
    QVERIFY(reader.conn.session->context() == nullptr);
    QVERIFY(reader.conn.session->epoch() > prod.conn.session->epoch());
}

// ---------------------------------------------------------------------------------------------------------------
// 2. Rejections
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::handshakeRejectionsNamedAndRegisterNothing()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-rej", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    const auto runCustomHello = [&](const GraphicsPeerRole invitedRole,
                                    const std::function<void(HelloMessage&)>& mutateHello,
                                    const GraphicsPeerRejectReason expectedReason) {
        std::string err;
        auto invitation = (invitedRole == GraphicsPeerRole::Producer)
            ? host.createProducerInvitation(301U, producer, {{256U, 64U, 1U}}, &err)
            : host.createReaderInvitation(302U, &err);
        QVERIFY2(invitation != nullptr, err.c_str());

        std::string endpoint;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        QVERIFY(decodeInvitationToken(invitation->childToken(), &endpoint, &nonce, &err));

        auto future = std::async(std::launch::async, [&]() -> std::optional<RejectMessage> {
            std::string cErr;
            auto channel = Ipc::native::IpcChannel::connectChild(endpoint, &cErr);
            if (!channel) return std::nullopt;
            HelloMessage hello;
            hello.role = invitedRole;
            hello.nonce = nonce;
            hello.osProcessId = selfOsPid();
            mutateHello(hello);
            if (!channel->send(encodeHello(hello), &cErr)) return std::nullopt;
            Ipc::native::IpcChannel::Message reply;
            if (channel->receive(&reply, graphics_test::hangLimitMs, &cErr) != Ipc::native::IpcChannel::ReceiveStatus::Message) return std::nullopt;
            RejectMessage rejection;
            if (!decodeReject(reply.payload, &rejection)) return std::nullopt;
            return rejection;
        });

        const GraphicsConnectionEpoch probeBefore = broker.allocateEpoch().value();
        auto acc = host.accept(*invitation, selfOsPid(), 10000);
        QVERIFY(!acc);
        QCOMPARE(acc.rejectReason, expectedReason);
        QVERIFY(invitation->isConsumed());
        const auto rejection = future.get();
        QVERIFY(rejection.has_value());
        QCOMPARE(rejection->reason, expectedReason);
        QCOMPARE(QString::fromLatin1(rejectReasonName(acc.rejectReason)),
                 QString::fromLatin1(rejectReasonName(expectedReason)));
        // Nothing registered: no epoch consumed, and the broker does not know the epoch the peer would have had.
        const GraphicsConnectionEpoch probeAfter = broker.allocateEpoch().value();
        QCOMPARE(probeAfter, probeBefore + 1U);
        QCOMPARE(broker.grantWriter(301U, probeBefore, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
        QCOMPARE(broker.grantWriter(302U, probeAfter, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
        QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
        QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
        QCOMPARE(host.sessionCount(), std::size_t{0U});
    };

    runCustomHello(GraphicsPeerRole::Producer, [](HelloMessage& h) { h.nonce[0] ^= 0xFFU; }, GraphicsPeerRejectReason::BadNonce);
    runCustomHello(GraphicsPeerRole::Producer, [](HelloMessage& h) { h.protocolVersion = kProtocolVersion + 1U; },
                   GraphicsPeerRejectReason::VersionMismatch);
    runCustomHello(GraphicsPeerRole::Producer, [](HelloMessage& h) { h.protocolVersion = kProtocolVersion - 1U; },
                   GraphicsPeerRejectReason::VersionMismatch);
    runCustomHello(GraphicsPeerRole::Producer, [](HelloMessage& h) { h.role = GraphicsPeerRole::Reader; },
                   GraphicsPeerRejectReason::RoleMismatch);
    runCustomHello(GraphicsPeerRole::Reader, [](HelloMessage& h) { h.role = GraphicsPeerRole::Producer; },
                   GraphicsPeerRejectReason::RoleMismatch);
    runCustomHello(GraphicsPeerRole::Reader, [](HelloMessage& h) { h.osProcessId = selfOsPid() + 1U; },
                   GraphicsPeerRejectReason::ProcessIdMismatch);
    runCustomHello(GraphicsPeerRole::Producer, [](HelloMessage& h) { h.magic ^= 0x1U; }, GraphicsPeerRejectReason::BadMagic);

    // A consumed invitation cannot be replayed: it is refused by name and registers nothing.
    std::string err;
    auto invitation = host.createProducerInvitation(303U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc);
    QVERIFY(connected.conn);
    QVERIFY(invitation->isConsumed());
    const GraphicsConnectionEpoch probeBefore = broker.allocateEpoch().value();
    auto replay = host.accept(*invitation, selfOsPid(), 1000);
    QVERIFY(!replay);
    QCOMPARE(replay.rejectReason, GraphicsPeerRejectReason::InvitationConsumed);
    const GraphicsConnectionEpoch probeAfter = broker.allocateEpoch().value();
    QCOMPARE(probeAfter, probeBefore + 1U);
    QCOMPARE(broker.grantWriter(303U, probeAfter, 256U, 64U).error(), GraphicsLeaseError::WrongEpoch);
}

void GraphicsFramePlaneTests::replayedHelloOnALiveSessionIsAProtocolError()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-replay", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(304U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    std::array<std::uint8_t, kNonceBytes> nonce{};
    std::string endpoint;
    QVERIFY(decodeInvitationToken(invitation->childToken(), &endpoint, &nonce, &err));
    auto raw = connectRaw(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);

    // The same Hello again, now that its nonce is consumed and the session is live.
    HelloMessage hello;
    hello.role = GraphicsPeerRole::Producer;
    hello.nonce = nonce;
    hello.osProcessId = selfOsPid();
    QVERIFY(raw.peer.send(encodeHello(hello)));
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 304U);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
    QCOMPARE(QString::fromLatin1(protocolErrorName(ended->protocolError)),
             QString::fromLatin1(protocolErrorName(GraphicsProtocolError::UnexpectedMessage)));
}

// ---------------------------------------------------------------------------------------------------------------
// 3. Epochs
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::epochsNeverReusedAcrossReconnectsOfSamePeerId()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-epoch", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::vector<GraphicsConnectionEpoch> seenEpochs;
    for (int i = 0; i < 4; ++i) {
        std::string err;
        auto invitation = host.createProducerInvitation(777U, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
        QVERIFY2(connected.acc, connected.acc.errorMessage.c_str());
        QVERIFY2(connected.conn, connected.conn.errorMessage.c_str());

        const GraphicsConnectionEpoch epoch = connected.acc.session->epoch();
        QCOMPARE(connected.conn.session->epoch(), epoch);
        for (const auto previous : seenEpochs) {
            QVERIFY(epoch > previous);
        }
        seenEpochs.push_back(epoch);
        // The same PeerId reconnects under a new epoch; the previous one ends cleanly first.
        connected.conn.session->goodbye();
        QVERIFY(waitUntil([&] { return connected.acc.session->hasEnded() && connected.conn.session->isClosed(); }));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 4. Round trip
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::readerReceivesInstallBeforeFrame()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-order", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string error;
    auto readerInvitation = host.createReaderInvitation(300U, &error);
    QVERIFY2(readerInvitation != nullptr, error.c_str());
    auto reader = connectRaw(host, *readerInvitation, GraphicsPeerRole::Reader);
    QVERIFY(reader.ok);
    auto producerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(producerInvitation != nullptr, error.c_str());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*prod.conn.session, 0x42U));
    Ipc::native::IpcChannel::Message first;
    QCOMPARE(reader.peer.channel->receive(&first, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    InstallMessage install;
    QVERIFY(decodeInstall(first.payload, &install));
    QVERIFY(first.descriptor.has_value());
    Ipc::native::IpcChannel::Message second;
    QCOMPARE(reader.peer.channel->receive(&second, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    FrameMessage frame;
    QVERIFY(decodeFrame(second.payload, &frame));
    QVERIFY(!second.descriptor.has_value());
    QCOMPARE(frame.readerLeases.size(), std::size_t{1});
    QCOMPARE(frame.readerLeases[0].allocationId, install.allocationId);
    const auto& lease = frame.readerLeases[0];
    QVERIFY(reader.peer.send(encodeRelease(ReleaseMessage{lease.leaseId, lease.generation})));
    QVERIFY(waitUntil([&] { return reader.acc.session->stats().releases == 1U; }));
}

void GraphicsFramePlaneTests::calibratedImageGridCrossesMatchedPeers()
{
    QCOMPARE(kProtocolVersion, std::uint32_t{10U});
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"planar-grid", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    hostObserver.retainFrames = true;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(301U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);
    auto producerInvitation = host.createProducerInvitation(101U, producer, {{256U,64U,1U}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() >= 1U; }));
    {
        GraphicsFrameBuilder builder(*session.context());
        const std::uint8_t pixels[]{0,17,30,40};
        auto image = builder.addImage("image",{pixels,2,2,GraphicsPixelFormat::Mono8});
        image.setPhysicalGrid({{10,-5},{.02,.01},{-.01,.03},GraphicsLengthUnit::Millimeter},"stage-A");
        const auto frame = builder.publish();
        QVERIFY2(frame.hasValue(),frame.reason().c_str());
        QCOMPARE(session.publish(frame.value()),GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount()==1U && readerObserver.frameCount()==1U; }));
    const auto verify=[](const GraphicsFrame& frame) {
        QVERIFY(frame.hasResources());
        const auto grid=effectiveImageGrid(frame,"image");
        QVERIFY(grid && grid->referenceId=="stage-A" && grid->grid.lengthUnit==GraphicsLengthUnit::Millimeter);
        QVERIFY(grid->grid.origin==GraphicsPlanarGrid::Point({10,-5})
            && grid->grid.columnStep==GraphicsPlanarGrid::Point({.02,.01})
            && grid->grid.rowStep==GraphicsPlanarGrid::Point({-.01,.03}));
        const auto channel=frame.read(frame.firstImage()->payload.channels[0]);
        QVERIFY(channel.value(0,0)==0.0 && channel.value(1,1)==40.0);
    };
    verify(hostObserver.retainedFrame(0U));
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        verify(readerObserver.retained.front());
        readerObserver.retained.clear();
    }
    hostObserver.dropRetainedFrames();
}

void GraphicsFramePlaneTests::roundTripProducerToHostToReader()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-rt", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);

    constexpr std::size_t kSlots = 3U;
    constexpr std::size_t kBytes = 4096U;
    auto producerInvitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);

    constexpr int kFrames = 60;
    const auto fillFor = [](const int index) { return static_cast<std::uint8_t>((index * 7 + 3) & 0xFF); };
    for (int index = 0; index < kFrames; ++index) {
        QVERIFY2(publishWhenCredited(*prod.conn.session, fillFor(index), kBytes), qPrintable(QString::number(index)));
        QVERIFY(prod.conn.session->stats().mappedBackings <= kSlots); // no mapping growth on the frame path
    }
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == kFrames && readerObserver.frameCount() == kFrames; }));

    std::uint32_t maxGeneration = 0;
    {
        std::lock_guard<std::mutex> hostLock(hostObserver.mutex);
        std::lock_guard<std::mutex> readerLock(readerObserver.mutex);
        for (int index = 0; index < kFrames; ++index) {
            const FrameObservation& atHost = hostObserver.frames[static_cast<std::size_t>(index)];
            const FrameObservation& atReader = readerObserver.frames[static_cast<std::size_t>(index)];
            QCOMPARE(atHost.peerId, GraphicsPeerId{100U});
            QCOMPARE(atHost.bytes, kBytes);
            QCOMPARE(atHost.first, fillFor(index));
            QCOMPARE(atHost.last, fillFor(index));
            // The reader sees exactly the producer's bytes, at the same generation of the same backing.
            QCOMPARE(atReader.bytes, kBytes);
            QCOMPARE(atReader.first, atHost.first);
            QCOMPARE(atReader.last, atHost.last);
            QCOMPARE(atReader.generation, atHost.generation);
            QVERIFY(atHost.generation >= 1U);
            maxGeneration = std::max(maxGeneration, atHost.generation);
        }
    }
    QVERIFY(maxGeneration > 1U); // backings were regranted, not reallocated

    // Each backing's handle crossed the channel exactly once per peer, however many frames used it.
    const GraphicsFramePlaneStats producerHost = prod.acc.session->stats();
    const GraphicsFramePlaneStats producerPeer = prod.conn.session->stats();
    QCOMPARE(producerHost.installs, std::uint64_t{kSlots});
    QCOMPARE(producerPeer.installs, std::uint64_t{kSlots});
    QCOMPARE(producerPeer.mappedBackings, kSlots);
    QVERIFY(producerHost.grants >= static_cast<std::uint64_t>(kFrames));
    QCOMPARE(producerHost.frames, std::uint64_t{kFrames});
    QCOMPARE(producerPeer.frames, std::uint64_t{kFrames});
    const GraphicsFramePlaneStats readerHost = reader.acc.session->stats();
    const GraphicsFramePlaneStats readerPeer = reader.conn.session->stats();
    QCOMPARE(readerHost.installs, readerPeer.installs);
    QVERIFY(readerPeer.installs >= 1U && readerPeer.installs <= kSlots);
    QCOMPARE(readerPeer.frames, std::uint64_t{kFrames});
    QCOMPARE(readerHost.frames, std::uint64_t{kFrames});
    QVERIFY(readerPeer.mappedBackings <= kSlots);

    // Every holder released: no backing stays pinned by a writer, the host consumer or the reader.
    QVERIFY(waitUntil([&] {
        for (GraphicsAllocationId id = 1; id <= kSlots; ++id) {
            const auto state = broker.backingState(id);
            if (!state || (state.value() != GraphicsBackingState::Granted && state.value() != GraphicsBackingState::Idle)) {
                return false;
            }
        }
        return true;
    }));
    // The reader released the lease of every frame it received, once each.
    QVERIFY(waitUntil([&] { return reader.acc.session->stats().releases == static_cast<std::uint64_t>(kFrames); }));
    QCOMPARE(reader.conn.session->stats().releases, std::uint64_t{kFrames});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
}

// ---------------------------------------------------------------------------------------------------------------
// 5. Credits
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::creditsRefillAsynchronouslyAndExhaustionIsImmediateCapacity()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-credit", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 2U; }));

    // Two frames use the two credits without any round trip.
    GraphicsFrame first = makeFilledImageFrame(*session.context(), 0x11U);
    GraphicsFrame second = makeFilledImageFrame(*session.context(), 0x22U);
    QVERIFY(first.isValid() && second.isValid());
    QCOMPARE(session.availableCredits(), std::size_t{0U});

    // An exhausted wallet is Capacity at once: no wait, no copy.
    GraphicsFrameAssembler builder(*session.context());
    const auto refused = builder.reserve<std::uint8_t>(256U, 64U);
    QVERIFY(!refused);
    QCOMPARE(refused.error(), GraphicsFrameError::NoReadyCredit);
    QVERIFY(waitUntil([&] { return session.stats().creditRequests >= 1U; }));

    // Both credits are in flight, so the host has nothing to grant yet.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    QCOMPARE(session.availableCredits(), std::size_t{0U});

    // Publishing and dropping the frames releases the leases; the pending demand is then met asynchronously.
    QCOMPARE(session.publish(first), GraphicsPublishResult::Sent);
    QCOMPARE(session.publish(second), GraphicsPublishResult::Sent);
    first = {};
    second = {};
    QVERIFY(waitUntil([&] {
        GraphicsFrameAssembler retry(*session.context());
        return static_cast<bool>(retry.reserve<std::uint8_t>(256U, 64U));
    }));
    QVERIFY(prod.acc.session->stats().grants >= 3U);
}

// ---------------------------------------------------------------------------------------------------------------
// 6. Writer retention
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::repeatPublishOfHeldFrameHasNoGrantedStorage()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-repeat-publish", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string error;
    auto readerInvitation = host.createReaderInvitation(300U, &error);
    QVERIFY2(readerInvitation != nullptr, error.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);
    auto producerInvitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(producerInvitation != nullptr, error.c_str());
    auto prod = connectPeer(host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 1U; }));
    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x31U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U; }));
    // Republish while held is refused at the peer with NoGrantedStorage.
    QCOMPARE(session.publish(held), GraphicsPublishResult::NoGrantedStorage);
    QCOMPARE(readerObserver.frameCount(), std::size_t{1U});
}

void GraphicsFramePlaneTests::writerRetentionBlocksRegrantWhileTheWorkerHoldsItsFrame()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retain", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 1U; }));

    // The worker publishes and keeps its own frame, which aliases the backing's storage.
    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x31U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    const std::uint32_t heldGeneration = imageBytesRef(held).allocation()->generation();
    QCOMPARE(heldGeneration, std::uint32_t{1U});

    // The host consumer dropped its frame, but the writer lease retains the backing: it is never regranted.
    for (int attempt = 0; attempt < 40; ++attempt) {
        const GraphicsFrame refused = makeFilledImageFrame(*session.context(), 0x77U);
        QVERIFY(!refused.isValid());
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    QCOMPARE(session.availableCredits(), std::size_t{0U});
    QCOMPARE(prod.acc.session->stats().grants, std::uint64_t{1U});
    QCOMPARE(broker.backingState(1U).value(), GraphicsBackingState::Shared);
    QCOMPARE(broker.backingGeneration(1U).value(), std::uint32_t{1U});
    QCOMPARE(imageBytesRef(held)[0], std::uint8_t{0x31U});
    QCOMPARE(imageBytesRef(held)[255], std::uint8_t{0x31U});
    QCOMPARE(imageBytesRef(held).allocation()->generation(), heldGeneration);

    // The last local holder dropping sends Release, and only then does the regrant happen.
    held = {};
    QVERIFY(waitUntil([&] { return prod.acc.session->stats().releases >= 1U; }));
    GraphicsFrame next;
    QVERIFY(waitUntil([&] {
        next = makeFilledImageFrame(*session.context(), 0x77U);
        return next.isValid();
    }));
    QCOMPARE(imageBytesRef(next).allocation()->generation(), std::uint32_t{2U});
    QCOMPARE(session.publish(next), GraphicsPublishResult::Sent);
    QCOMPARE(prod.acc.session->stats().installs, std::uint64_t{1U}); // the regrant reused the installed mapping
}

// ---------------------------------------------------------------------------------------------------------------
// 7. Reader release
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::readerHoldBlocksRegrantUntilReleased()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-reader-hold", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);

    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 1U; }));

    QVERIFY(publishWhenCredited(session, 0x41U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U; }));
    // The worker and the host consumer dropped their frames; only the reader still holds the backing.
    QVERIFY(waitUntil([&] { return broker.activeLeaseCount(1U) == 1U; }));
    for (int attempt = 0; attempt < 40; ++attempt) {
        QVERIFY(!makeFilledImageFrame(*session.context(), 0x77U).isValid());
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    QCOMPARE(prod.acc.session->stats().grants, std::uint64_t{1U});
    QCOMPARE(broker.backingGeneration(1U).value(), std::uint32_t{1U});
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        QCOMPARE(readerObserver.retained.size(), std::size_t{1U});
        QCOMPARE(imageBytesRef(readerObserver.retained[0])[0], std::uint8_t{0x41U});
    }

    // The reader releasing its frame unblocks the regrant.
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] { return reader.acc.session->stats().releases >= 1U; }));
    GraphicsFrame next;
    QVERIFY(waitUntil([&] {
        next = makeFilledImageFrame(*session.context(), 0x77U);
        return next.isValid();
    }));
    QCOMPARE(imageBytesRef(next).allocation()->generation(), std::uint32_t{2U});
    QCOMPARE(session.publish(next), GraphicsPublishResult::Sent);
}

// ---------------------------------------------------------------------------------------------------------------
// 8. Retire
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::retireDropsPeerMappingsAndTheCountStaysBounded()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-retire-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-retire-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitationA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invitationA != nullptr, err.c_str());
    auto a = connectPeer(host, *invitationA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    GraphicsFramePlanePeerSession& sessionA = *a.conn.session;
    QVERIFY(waitUntil([&] { return sessionA.availableCredits() == 2U; }));

    // Many frames over two backings: the mapping count never grows.
    for (int index = 0; index < 30; ++index) {
        QVERIFY(publishWhenCredited(sessionA, static_cast<std::uint8_t>(index)));
        QVERIFY(sessionA.stats().mappedBackings <= 2U);
    }
    // Stop publishing; publish-driven top-up keeps an active producer topped up with Granted-unused credits,
    // so B recovers the shared budget through Reclaim, eviction, and Retire.
    QVERIFY(waitUntil([&] {
        for (GraphicsAllocationId id = 1; id <= 2U; ++id) {
            const auto state = broker.backingState(id);
            if (!state || (state.value() != GraphicsBackingState::Idle && state.value() != GraphicsBackingState::Granted)) {
                return false;
            }
        }
        return true;
    }));
    QCOMPARE(sessionA.stats().mappedBackings, std::size_t{2U});
    QCOMPARE(sessionA.stats().retires, std::uint64_t{0U});

    // A second producer needs the whole budget; the arena frees A's idle backings and A is told to drop them.
    auto invitationB = host.createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invitationB != nullptr, err.c_str());
    auto b = connectPeer(host, *invitationB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return sessionA.stats().retires == 2U; }));
    QCOMPARE(sessionA.stats().mappedBackings, std::size_t{0U});
    QCOMPARE(a.acc.session->stats().retires, std::uint64_t{2U});
    const std::size_t retireHighWater = a.acc.session->stats().retireHighWater;
    QVERIFY(retireHighWater >= 1U);
    qInfo() << "Retire outbox high-water:" << retireHighWater;
    QCOMPARE(b.conn.session->stats().mappedBackings, std::size_t{1U});
    QVERIFY(!sessionA.isClosed());
}

// ---------------------------------------------------------------------------------------------------------------
// 9. Hostile Publish
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::hostilePublishClosesTheSessionWithANamedError()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-hostile", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    const auto expectEnded = [&](const GraphicsPeerId peerId, const GraphicsProtocolError expected) {
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, peerId);
        QVERIFY(ended.has_value());
        QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(QString::fromLatin1(protocolErrorName(ended->protocolError)), QString::fromLatin1(protocolErrorName(expected)));
    };
    const auto connectProducerRaw = [&](const GraphicsPeerId peerId, const std::size_t slotCount) {
        std::string err;
        auto invitation = host.createProducerInvitation(peerId, producer, {{256U, 64U, slotCount}}, &err);
        RawConnected raw;
        if (invitation) raw = connectRaw(host, *invitation, GraphicsPeerRole::Producer);
        if (raw.ok && !raw.peer.pumpGrants(slotCount)) raw.ok = false;
        return raw;
    };
    const auto publishOf = [](const GraphicsGrantLike& grant, const std::string& body) {
        PublishMessage message;
        message.leases = {GraphicsSubmittedLease{grant.allocationId, grant.leaseId, grant.generation}};
        message.frameBodies = {body};
        return encodePublish(message);
    };

    // A lease that belongs to another peer: refused, and the owner's session and lease are untouched.
    auto victim = connectProducerRaw(1001U, 1U);
    auto attacker = connectProducerRaw(1002U, 1U);
    QVERIFY(victim.ok && attacker.ok);
    const GrantMessage victimGrant = victim.peer.grants.front();
    QVERIFY(attacker.peer.send(publishOf(GraphicsGrantLike{victimGrant.allocationId, victimGrant.leaseId, victimGrant.generation},
                                         encodeBodyWithIndex(0U))));
    expectEnded(1002U, GraphicsProtocolError::UnknownLease);
    QCOMPARE(broker.backingState(victimGrant.allocationId).value(), GraphicsBackingState::Granted);
    QVERIFY(!victim.acc.session->hasEnded());
    QVERIFY(!observer.findEvent(GraphicsSessionEvent::Kind::Ended, 1001U).has_value());

    // A lease of the same peer but another epoch: after a reconnect the old epoch's lease id is unknown.
    const GraphicsConnectionEpoch oldEpoch = victim.acc.session->epoch();
    victim.peer.channel->close();
    const auto victimEnded = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 1001U);
    QVERIFY(victimEnded.has_value());
    QCOMPARE(victimEnded->reason, GraphicsSessionEndReason::PeerClosed);
    auto reconnect = connectProducerRaw(1001U, 1U);
    QVERIFY(reconnect.ok);
    QVERIFY(reconnect.acc.session->epoch() > oldEpoch);
    QVERIFY(reconnect.peer.send(publishOf(GraphicsGrantLike{victimGrant.allocationId, victimGrant.leaseId, victimGrant.generation},
                                          encodeBodyWithIndex(0U))));
    QVERIFY(waitUntil([&] { return reconnect.acc.session->hasEnded(); }));
    {
        std::lock_guard<std::mutex> lock(observer.mutex);
        int endedFor1001 = 0;
        for (const auto& event : observer.events) {
            if (event.kind == GraphicsSessionEvent::Kind::Ended && event.peerId == 1001U && event.epoch == reconnect.acc.session->epoch()) {
                QCOMPARE(event.reason, GraphicsSessionEndReason::ProtocolError);
                QCOMPARE(QString::fromLatin1(protocolErrorName(event.protocolError)),
                         QString::fromLatin1(protocolErrorName(GraphicsProtocolError::UnknownLease)));
                ++endedFor1001;
            }
        }
        QCOMPARE(endedFor1001, 1);
    }

    // A storage index outside the message's lease list: the lease was valid and is published, then the body is refused.
    auto indexer = connectProducerRaw(1003U, 1U);
    QVERIFY(indexer.ok);
    const GrantMessage indexGrant = indexer.peer.grants.front();
    QVERIFY(indexer.peer.send(publishOf(GraphicsGrantLike{indexGrant.allocationId, indexGrant.leaseId, indexGrant.generation},
                                        encodeBodyWithIndex(5U))));
    expectEnded(1003U, GraphicsProtocolError::StorageIndexOutOfRange);
    // The broker stays consistent: the epoch is uncertain, its backing is quarantined and is never regranted.
    QVERIFY(waitUntil([&] { return broker.quarantinedBackingCount() >= 1U; }));
    QCOMPARE(broker.grantWriter(1003U, indexer.acc.session->epoch(), 256U, 64U).error(), GraphicsLeaseError::Disconnected);
    QVERIFY(engine.stats().quarantinedBytes >= 256U);

    // A duplicated lease inside one message.
    auto duplicator = connectProducerRaw(1004U, 1U);
    QVERIFY(duplicator.ok);
    const GrantMessage dupGrant = duplicator.peer.grants.front();
    {
        PublishMessage message;
        const GraphicsSubmittedLease lease{dupGrant.allocationId, dupGrant.leaseId, dupGrant.generation};
        message.leases = {lease, lease};
        message.frameBodies = {encodeBodyWithIndex(0U)};
        QVERIFY(duplicator.peer.send(encodePublish(message)));
    }
    expectEnded(1004U, GraphicsProtocolError::DuplicateLease);

    // A lease with the right id but another generation or allocation.
    auto mismatcher = connectProducerRaw(1005U, 1U);
    QVERIFY(mismatcher.ok);
    const GrantMessage mismatchGrant = mismatcher.peer.grants.front();
    QVERIFY(mismatcher.peer.send(publishOf(
        GraphicsGrantLike{mismatchGrant.allocationId, mismatchGrant.leaseId, mismatchGrant.generation + 1U}, encodeBodyWithIndex(0U))));
    expectEnded(1005U, GraphicsProtocolError::LeaseMismatch);

    // A truncated body: the declared length exceeds the bytes sent.
    auto truncator = connectProducerRaw(1006U, 1U);
    QVERIFY(truncator.ok);
    const GrantMessage truncGrant = truncator.peer.grants.front();
    {
        std::string message = publishOf(GraphicsGrantLike{truncGrant.allocationId, truncGrant.leaseId, truncGrant.generation},
                                       encodeBodyWithIndex(0U));
        QVERIFY(message.size() >= 8U);
        message.resize(message.size() - 8U);
        QVERIFY(truncator.peer.send(message));
    }
    expectEnded(1006U, GraphicsProtocolError::MalformedMessage);

    // An oversized body: bytes trail what the message declared.
    auto oversizer = connectProducerRaw(1007U, 1U);
    QVERIFY(oversizer.ok);
    const GrantMessage oversizeGrant = oversizer.peer.grants.front();
    {
        std::string message = publishOf(GraphicsGrantLike{oversizeGrant.allocationId, oversizeGrant.leaseId, oversizeGrant.generation},
                                       encodeBodyWithIndex(0U));
        message.append(std::string(64, 'x'));
        QVERIFY(oversizer.peer.send(message));
    }
    expectEnded(1007U, GraphicsProtocolError::MalformedMessage);

    // An unknown message type.
    auto unknown = connectProducerRaw(1008U, 1U);
    QVERIFY(unknown.ok);
    {
        std::string message;
        message.push_back(char(0xE7));
        message.push_back(char(0x03)); // type 999
        message.append(std::string(2, '\0'));
        QVERIFY(unknown.peer.send(message));
    }
    expectEnded(1008U, GraphicsProtocolError::UnknownMessageType);

    // A message this role may not send (Grant is host-to-peer).
    auto unexpected = connectProducerRaw(1009U, 1U);
    QVERIFY(unexpected.ok);
    QVERIFY(unexpected.peer.send(encodeGrant(GrantMessage{1U, 1U, 1U, 256U, 64U, 4096U, 64U})));
    expectEnded(1009U, GraphicsProtocolError::UnexpectedMessage);
}

// ---------------------------------------------------------------------------------------------------------------
// Goodbye
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::goodbyeReleasesAllUnusedCreditsBeforeClose()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-goodbye-unused", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    std::string error;
    auto invitation = hostHolder.value()->createProducerInvitation(102U, producer, {{256U, 64U, 3U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*hostHolder.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 3U; }));
    peer.conn.session->goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 102U);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->reason, GraphicsSessionEndReason::CleanGoodbye);
    QCOMPARE(peer.acc.session->stats().releases, std::uint64_t{3U});
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
}

void GraphicsFramePlaneTests::goodbyeClosesCleanlyAndLeftoverLeasesAreUncertain()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-goodbye", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    {
        // Clean: everything released first, so the host closes the epoch without a death proof.
        auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
        QVERIFY(prod.acc && prod.conn);
        QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() == 2U; }));
        QVERIFY(publishWhenCredited(*prod.conn.session, 0x10U));
        QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
        prod.conn.session->goodbye();
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 100U);
        QVERIFY(ended.has_value());
        QCOMPARE(ended->reason, GraphicsSessionEndReason::CleanGoodbye);
        QCOMPARE(broker.grantWriter(100U, prod.acc.session->epoch(), 256U, 64U).error(), GraphicsLeaseError::Disconnected);
        QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
        QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
        QVERIFY(waitUntil([&] { return prod.acc.session->hasEnded() && prod.conn.session->isClosed(); }));
        QVERIFY(!prod.acc.session->isEpochDead());
    }
    {
        // Leftover: Goodbye while the worker still holds its published frame -> handled as an uncertain disconnect.
        auto invitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
        QVERIFY(prod.acc && prod.conn);
        QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() == 1U; }));
        GraphicsFrame held = makeFilledImageFrame(*prod.conn.session->context(), 0x20U);
        QVERIFY(held.isValid());
        QCOMPARE(prod.conn.session->publish(held), GraphicsPublishResult::Sent);
        QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
        prod.conn.session->goodbye();
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 101U);
        QVERIFY(ended.has_value());
        QCOMPARE(ended->reason, GraphicsSessionEndReason::LeftoverLeases);
        QVERIFY(broker.quarantinedBackingCount() >= 1U);
        QVERIFY(waitUntil([&] { return prod.conn.session->isClosed(); }));
        QCOMPARE(imageBytesRef(held)[0], std::uint8_t{0x20U}); // the retained frame stays readable
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 10. Disconnect and death (a real peer process)
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::disconnectQuarantinesUntilPinnedProcessExit()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-disconnect", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());

    QProcess process;
    process.setProgram(QString::fromUtf8(GRAPHICS_FRAMEPLANE_TEST_PEER_PATH));
    process.setArguments({QString::fromStdString(invitation->childToken()), QStringLiteral("abandon")});
#ifndef Q_OS_WIN
    std::function<void()> childSetup;
    QVERIFY2(invitation->channel()->childProcessSetup(&childSetup, &err), err.c_str());
    process.setChildProcessModifier(childSetup);
#endif
    auto cleanup = qScopeGuard([&] {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(graphics_test::hangLimitMs);
        }
    });
    process.start();
    QVERIFY2(process.waitForStarted(graphics_test::hangLimitMs), qPrintable(process.errorString()));
    // Pin immediately after spawn, before anything else can reap the process or reuse its pid.
    auto pinned = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(process.processId()), &err);
    QVERIFY2(pinned.hasValue(), err.c_str());

    auto acc = host.accept(*invitation, std::move(pinned).value(), 20000);
    QVERIFY2(acc, acc.errorMessage.c_str());

    // The peer closes its channel without Goodbye but stays alive: EOF alone proves nothing.
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 100U, graphics_test::hangLimitMs);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->reason, GraphicsSessionEndReason::PeerClosed);
    QCOMPARE(process.state(), QProcess::Running);
    QVERIFY(!acc.session->isEpochDead());
    QCOMPARE(observer.frameCount(), std::size_t{1U}); // its published frame reached the host across the process boundary
    {
        std::lock_guard<std::mutex> lock(observer.mutex);
        QCOMPARE(observer.frames[0].first, std::uint8_t{0x5AU});
    }

    // The epoch is uncertain: both backings stay charged and quarantined, and nothing is regranted.
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{2U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{512U});
    QCOMPARE(broker.grantWriter(100U, acc.session->epoch(), 256U, 64U).error(), GraphicsLeaseError::Disconnected);

    // The pinned process exiting is the proof that retires them.
    process.kill();
    QVERIFY(process.waitForFinished(graphics_test::hangLimitMs));
    QVERIFY(waitUntil([&] { return acc.session->isEpochDead(); }, graphics_test::hangLimitMs));
    // The host sets the epoch-dead flag before it emits EpochDead, so wait for the event itself.
    const auto dead = observer.waitEvent(GraphicsSessionEvent::Kind::EpochDead, 100U, graphics_test::hangLimitMs);
    QVERIFY(dead.has_value());
#ifdef Q_OS_WIN
    QVERIFY(dead->exitCodeKnown);
#endif
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
    QCOMPARE(engine.stats().quarantinedBytes, std::size_t{0U});
    QCOMPARE(engine.stats().managedBytes, std::size_t{0U});
}

// ---------------------------------------------------------------------------------------------------------------
// 11. Pinned process
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::pinnedProcessExitProducesValidProofWithExitCode()
{
    QProcess proc;
    proc.setProgram(QString::fromUtf8(GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH));
    proc.setArguments({QStringLiteral("42")});
    auto cleanup = qScopeGuard([&] {
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(graphics_test::hangLimitMs);
        }
    });

    proc.start();
    QVERIFY2(proc.waitForStarted(graphics_test::hangLimitMs), qPrintable(proc.errorString()));
    const auto pid = static_cast<std::uint64_t>(proc.processId());
    QVERIFY(pid != 0U);

    // Pin immediately after spawn before returning to any event loop.
    std::string pinError;
    auto pinRes = GraphicsPeerProcess::pin(pid, &pinError);
    QVERIFY2(pinRes.hasValue(), pinError.c_str());
    auto pinned = std::move(pinRes).value();
    QCOMPARE(pinned->osProcessId(), pid);

    // A running process yields no proof.
    QVERIFY(!pinned->buildDeadEpochProof().has_value());

    QVERIFY(pinned->waitForExit(10000));
    QVERIFY(pinned->hasExited());

    const auto status = pinned->exitStatus();
    QVERIFY(status.has_value());
    QVERIFY(status->exited);
    QVERIFY(!status->terminated);
#ifdef Q_OS_WIN
    QVERIFY(status->exitCode.has_value());
    QCOMPARE(*status->exitCode, std::int64_t{42});
#endif

    const auto proof = pinned->buildDeadEpochProof();
    QVERIFY(proof.has_value());
    QVERIFY(proof->isValid());
    QCOMPARE(proof->osProcessId, pid);
    QCOMPARE(proof->reason, GraphicsEpochDeathReason::ProcessExited);
    if (status->exitCode.has_value()) {
        QCOMPARE(proof->exitCode, *status->exitCode);
    }

    // The wait can be cancelled without an exit.
    auto sleeper = std::make_unique<QProcess>();
    sleeper->setProgram(QString::fromUtf8(GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH));
    sleeper->setArguments({QStringLiteral("0")});
    sleeper->start();
    QVERIFY2(sleeper->waitForStarted(graphics_test::hangLimitMs), qPrintable(sleeper->errorString()));
    auto pinnedSleeper = GraphicsPeerProcess::pin(static_cast<std::uint64_t>(sleeper->processId()), &pinError);
    QVERIFY2(pinnedSleeper.hasValue(), pinError.c_str());
    auto sleeperPin = std::move(pinnedSleeper).value();
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        sleeperPin->cancelWait();
    });
    const bool exitedBeforeCancel = sleeperPin->waitForExit(-1);
    canceller.join();
    if (!exitedBeforeCancel) {
        QVERIFY(!sleeperPin->buildDeadEpochProof().has_value());
    }
    QVERIFY(sleeper->waitForFinished(graphics_test::hangLimitMs));
    QVERIFY(proc.waitForFinished(graphics_test::hangLimitMs));
}

// ---------------------------------------------------------------------------------------------------------------
// 12. Shutdown
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::shutdownDuringTrafficJoinsAndNoCallbackRunsAfterwards()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-shutdown", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    hostObserver.retainFrames = true;
    hostObserver.retainLimit = 2U; // retained frames pin their backings; keep a few so traffic keeps flowing
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    readerObserver.retainLimit = 2U;
    {
        auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
        QVERIFY(hostHolder.hasValue());
        GraphicsFramePlaneHost& host = *hostHolder.value();

        std::string err;
        auto readerInvitation = host.createReaderInvitation(300U, &err);
        QVERIFY2(readerInvitation != nullptr, err.c_str());
        auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
        QVERIFY(reader.acc && reader.conn);
        auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 4U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
        QVERIFY(prod.acc && prod.conn);

        std::atomic<bool> stop{false};
        std::thread traffic([&] {
            std::uint8_t fill = 0;
            while (!stop.load()) {
                GraphicsFrame frame = makeFilledImageFrame(*prod.conn.session->context(), ++fill);
                if (!frame.isValid()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                if (prod.conn.session->publish(frame) != GraphicsPublishResult::Sent) break;
            }
        });
        auto joinTraffic = qScopeGuard([&] {
            stop.store(true);
            if (traffic.joinable()) traffic.join();
        });
        QVERIFY(waitUntil([&] { return hostObserver.frameCount() >= 10U && readerObserver.frameCount() >= 10U; }));

        auto shutdownDone = std::async(std::launch::async, [&] { host.shutdown(); });
        const bool joined = shutdownDone.wait_for(graphics_test::hangLimit) == std::future_status::ready;
        stop.store(true);
        traffic.join();
        QVERIFY(joined);

        // No callback runs after shutdown returns.
        const std::uint64_t after = hostObserver.callbackCount.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        QCOMPARE(hostObserver.callbackCount.load(), after);
        QCOMPARE(host.sessionCount(), std::size_t{0U});
    }

    // Frames delivered before shutdown stay valid after the host, the broker's sessions and the peers are gone.
    broker.shutdown();
    std::lock_guard<std::mutex> lock(hostObserver.mutex);
    QVERIFY(!hostObserver.retained.empty());
    for (const GraphicsFrame& frame : hostObserver.retained) {
        const auto& pixels = imageBytesRef(frame);
        QCOMPARE(pixels[0], pixels[pixels.size() - 1U]);
    }
}

void GraphicsFramePlaneTests::secondHostOnSameBrokerRefusedUntilFirstDestroyed()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-host-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-host-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);

    HostObserver firstObserver;
    std::string err;
    auto firstHostRes = GraphicsFramePlaneHost::create(broker, firstObserver.callbacks(), &err);
    QVERIFY2(firstHostRes.hasValue(), err.c_str());
    std::unique_ptr<GraphicsFramePlaneHost> firstHost = std::move(firstHostRes).value();

    // A second host on the same broker is refused with an explicit reason and does not disrupt the first host.
    HostObserver secondObserver;
    std::string secondErr;
    auto secondHostRes = GraphicsFramePlaneHost::create(broker, secondObserver.callbacks(), &secondErr);
    QVERIFY(!secondHostRes.hasValue());
    QCOMPARE(secondHostRes.error(), GraphicsLeaseError::CallbackAlreadySet);
    QVERIFY(!secondErr.empty());

    // The first host still receives freed-backing notifications and sends Retire to its peers.
    auto invitationA = firstHost->createProducerInvitation(100U, producerA, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitationA != nullptr, err.c_str());
    auto a = connectPeer(*firstHost, *invitationA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x24U));
    QVERIFY(waitUntil([&] { return firstObserver.frameCount() == 1U; }));
    QVERIFY(waitUntil([&] {
        const auto state = broker.backingState(1U);
        return state.hasValue() && state.value() == GraphicsBackingState::Idle;
    }));

    auto invitationB = firstHost->createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invitationB != nullptr, err.c_str());
    auto b = connectPeer(*firstHost, *invitationB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires == 1U; }));
    QCOMPARE(a.acc.session->stats().retires, std::uint64_t{1U});
    QCOMPARE(secondObserver.frameCount(), std::size_t{0U});

    // After the first host is destroyed, a new host can register on the same broker.
    a.conn.session->goodbye();
    b.conn.session->goodbye();
    QVERIFY(waitUntil([&] {
        return a.acc.session->hasEnded() && b.acc.session->hasEnded()
            && a.conn.session->isClosed() && b.conn.session->isClosed();
    }));
    firstHost.reset();

    std::string thirdErr;
    auto thirdHostRes = GraphicsFramePlaneHost::create(broker, secondObserver.callbacks(), &thirdErr);
    QVERIFY2(thirdHostRes.hasValue(), thirdErr.c_str());
    std::unique_ptr<GraphicsFramePlaneHost> thirdHost = std::move(thirdHostRes).value();
    auto invitationC = thirdHost->createProducerInvitation(300U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invitationC != nullptr, err.c_str());
    auto c = connectPeer(*thirdHost, *invitationC, GraphicsPeerRole::Producer);
    QVERIFY(c.acc && c.conn);
    QVERIFY(c.acc.session->epoch() > b.acc.session->epoch());
    QVERIFY(c.acc.session->epoch() > a.acc.session->epoch());
    QVERIFY(waitUntil([&] { return c.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*c.conn.session, 0x55U, 512U));
    QVERIFY(waitUntil([&] { return secondObserver.frameCount() == 1U; }));
}

void GraphicsFramePlaneTests::steadySupplyStaysToppedUpWithoutExcessCreditRequests()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-steady-supply", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kSlots = 4U;
    constexpr std::size_t kBytes = 256U;
    constexpr int kWarmupFrames = 16;
    constexpr int kMeasuredFrames = 2000;
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{kBytes, 64U, kSlots}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == kSlots; }));

    for (int i = 0; i < kWarmupFrames; ++i) {
        QVERIFY2(publishWhenCredited(session, static_cast<std::uint8_t>(i & 0xFF), kBytes),
                 qPrintable(QStringLiteral("warmup frame %1").arg(i)));
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == static_cast<std::size_t>(kWarmupFrames); }));
    // Publish-driven top-up runs before the last warmup frame's Release becomes Idle, leaving >= kSlots - 1 credits.
    QVERIFY(waitUntil([&] { return session.availableCredits() >= kSlots - 1U; }));

    std::uint64_t starvedFailuresAfterWarmup = 0;
    for (int i = 0; i < kMeasuredFrames; ++i) {
        const auto creditDeadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (session.availableCredits() == 0U) {
            if (std::chrono::steady_clock::now() > creditDeadline) {
                QFAIL(qPrintable(QStringLiteral("timed out waiting for top-up credit at frame %1").arg(i)));
            }
            std::this_thread::yield();
        }
        GraphicsFrame frame = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(i & 0xFF), kBytes);
        if (!frame.isValid()) {
            ++starvedFailuresAfterWarmup;
            QVERIFY2(waitUntil([&] {
                frame = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(i & 0xFF), kBytes);
                return frame.isValid();
            }), qPrintable(QStringLiteral("stalled waiting for credit at frame %1").arg(i)));
        }
        QCOMPARE(session.publish(frame), GraphicsPublishResult::Sent);
    }

    QVERIFY(waitUntil([&] {
        return observer.frameCount() == static_cast<std::size_t>(kWarmupFrames + kMeasuredFrames);
    }, graphics_test::hangLimitMs));
    QCOMPARE(starvedFailuresAfterWarmup, std::uint64_t{0U});
    QVERIFY2(session.stats().creditRequests <= std::uint64_t{4U},
             qPrintable(QStringLiteral("creditRequests=%1").arg(session.stats().creditRequests)));
    QVERIFY2(prod.acc.session->stats().creditRequests <= std::uint64_t{4U},
             qPrintable(QStringLiteral("host creditRequests=%1").arg(prod.acc.session->stats().creditRequests)));
}

void GraphicsFramePlaneTests::topUpOnIdleFromAnotherSessionNeedsNoCreditRequest()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-idle-wake-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-idle-wake-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);

    // Producer A fills the 512B budget with two 256B frames retained by the reader.
    auto invA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invA != nullptr, err.c_str());
    auto a = connectPeer(host, *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 2U; }));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x11U));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x22U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 2U; }));
    QVERIFY(waitUntil([&] { return a.acc.session->stats().releases == 2U; }));

    // Producer B connects while the budget is held by the reader (preGrant hits Capacity -> starved without reserve/CreditRequest).
    auto invB = host.createProducerInvitation(200U, producerB, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invB != nullptr, err.c_str());
    auto b = connectPeer(host, *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QCOMPARE(b.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(b.conn.session->stats().creditRequests, std::uint64_t{0U});

    // Reader drops its retained frames -> backings become Idle -> broker wakes starved B to its target with 0 CreditRequests.
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] { return reader.acc.session->stats().releases == 2U; }));
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 2U; }));
    QCOMPARE(broker.grantedCredits(200U, b.acc.session->epoch()), std::size_t{2U});
    QCOMPARE(b.conn.session->stats().creditRequests, std::uint64_t{0U});
    QCOMPARE(b.acc.session->stats().creditRequests, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::pressureDemandSchedulesAtMostOneGrant()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-pressure-demand", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 3U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1401U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    unsigned grants = 0;
    bool resultSeen = false;
    for (;;) {
        Ipc::native::IpcChannel::Message message;
        const auto status = raw.peer.channel->receive(&message, resultSeen ? 300 : 5000, &error);
        if (status == Ipc::native::IpcChannel::ReceiveStatus::Timeout && resultSeen) break;
        QCOMPARE(status, Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::Grant) ++grants;
        if (type == MessageType::ClassDemandResult) {
            ClassDemandResultMessage result;
            QVERIFY(decodeClassDemandResult(message.payload, &result));
            QCOMPARE(result.sequence, std::uint64_t{1U});
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            resultSeen = true;
        }
        QVERIFY(grants <= 1U);
    }
    QCOMPARE(grants, 1U);
}

void GraphicsFramePlaneTests::boundedBaselineWarmUp()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsFramePlaneTestProbe::resetNewBackingTurns();
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"warm-bound", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1453U, producer, {{256U, 64U, 10U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 10U; }));
    QCOMPARE(maxNewBackingsBetweenPumps(), 4U);
    QVERIFY(GraphicsFramePlaneTestProbe::newBackingTurns.load() >= 3U);
#endif
}

void GraphicsFramePlaneTests::newBackingBoundSpansClassesInOneTurn()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsFramePlaneTestProbe::resetNewBackingTurns();
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"turn-bound", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(
        1478U, producer, {{256U, 64U, 10U}, {512U, 64U, 10U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 20U; }));
    // Both baselines share one bound per turn: 20 new backings need at least 5 turns of at most 4.
    QCOMPARE(maxNewBackingsBetweenPumps(), 4U);
    QVERIFY(GraphicsFramePlaneTestProbe::newBackingTurns.load() >= 5U);
#endif
}

void GraphicsFramePlaneTests::explicitDemandBelowBaselineIsBounded()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsFramePlaneTestProbe::resetNewBackingTurns();
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"demand-bound", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 10U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1479U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    QVERIFY(raw.peer.pumpGrants(10U));
    QCOMPARE(raw.peer.installs.size(), std::size_t{10U});
    QCOMPARE(maxNewBackingsBetweenPumps(), 4U);
    QVERIFY(GraphicsFramePlaneTestProbe::newBackingTurns.load() >= 3U);
    QVERIFY(!session->hasEnded());
#endif
}

void GraphicsFramePlaneTests::grantPoolTracksAdmittedWork()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsFramePlaneTestProbe::grantPoolHighWater.store(0);
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"pool-bound", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1454U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    const GraphicsBackingClass cls{64U, 64U, 4096U};
    QVERIFY(peer.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U)));
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() > 0U; }));
    QVERIFY(GraphicsFramePlaneTestProbe::grantPoolHighWater.load() <= 64U);
#endif
}

void GraphicsFramePlaneTests::loweredBaselineShrinksDespiteRecentDemand()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"baseline-lowered", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    std::atomic<bool> prepared{false};
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        // The consumer prepares the baseline on the first demand only, so later demands grow the class.
        if (prepared.exchange(true)) return;
        const GraphicsBackingClass cls{bytes, alignment, 3U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1477U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    const auto reclaimWithin = [&](const int ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < deadline) {
            Ipc::native::IpcChannel::Message message;
            std::string receiveError;
            if (raw.peer.channel->receive(&message, 50, &receiveError) != Ipc::native::IpcChannel::ReceiveStatus::Message) continue;
            MessageType type{};
            if (peekMessageType(message.payload, &type) && type == MessageType::Reclaim) return true;
        }
        return false;
    };

    // The demand only fills the consumer baseline of 3; lowering that baseline right after it shrinks at once.
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    QVERIFY(raw.peer.pumpGrants(3U));
    const GraphicsBackingClass lowered{256U, 64U, 1U};
    QVERIFY(session->setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    QVERIFY(reclaimWithin(5000));
    for (std::size_t i = 1U; i < 3U; ++i) {
        const auto& grant = raw.peer.grants[i];
        QVERIFY(raw.peer.send(encodeRelease(ReleaseMessage{grant.leaseId, grant.generation})));
    }
    QVERIFY(waitUntil([&] { return session->stats().retiredCredits == 2U; }));

    // Growth by a demand is kept through the idle window even when the baseline is set again.
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 2U})));
    QVERIFY(raw.peer.pumpGrants(4U));
    QVERIFY(session->setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    QVERIFY(!reclaimWithin(300));
    QVERIFY(!session->hasEnded());
}

void GraphicsFramePlaneTests::publishedCreditLeavesNoReclaimRequestBehind()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"reclaim-published", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1478U, producer, {{256U, 64U, 3U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    QVERIFY(raw.peer.pumpGrants(3U));
    const auto reclaimed = [&]() -> std::uint64_t {
        const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (std::chrono::steady_clock::now() < deadline) {
            Ipc::native::IpcChannel::Message message;
            std::string receiveError;
            if (raw.peer.channel->receive(&message, 50, &receiveError) != Ipc::native::IpcChannel::ReceiveStatus::Message) continue;
            MessageType type{};
            if (!peekMessageType(message.payload, &type)) return 0U;
            if (type != MessageType::Reclaim) continue;
            ReclaimMessage reclaim;
            return decodeReclaim(message.payload, &reclaim) ? reclaim.count : 0U;
        }
        return 0U;
    };
    const auto setTarget = [&](const std::size_t count) {
        const GraphicsBackingClass cls{256U, 64U, count};
        return bool(raw.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&cls, 1U)));
    };

    // The peer was writing every credit when the target fell: it answers the Reclaim by publishing one of them.
    QVERIFY(setTarget(2U));
    QCOMPARE(reclaimed(), std::uint64_t{1U});
    PublishMessage publish;
    const GrantMessage written = raw.peer.grants[0];
    publish.leases = {GraphicsSubmittedLease{written.allocationId, written.leaseId, written.generation}};
    publish.frameBodies = {encodeBodyWithIndex(0U)};
    QVERIFY(raw.peer.send(encodePublish(publish)));
    QVERIFY(waitUntil([&] { return raw.acc.session->stats().frames == 1U; }));

    // The next shrink asks for its own credit instead of counting the request that the publication satisfied.
    QVERIFY(setTarget(1U));
    QCOMPARE(reclaimed(), std::uint64_t{1U});
    QVERIFY(!raw.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::idleGrowthShrinks()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(200);
    const auto reset = qScopeGuard([] { GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(30000); });
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"idle-shrink", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1454U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    QVERIFY(raw.peer.pumpGrants(1U));
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    QVERIFY(raw.peer.pumpGrants(2U));
    Ipc::native::IpcChannel::Message message;
    MessageType type{};
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
    } while (type != MessageType::Reclaim);
    const auto grant = raw.peer.grants.back();
    QVERIFY(raw.peer.send(encodeRelease(ReleaseMessage{grant.leaseId, grant.generation})));
    QVERIFY(waitUntil([&] { return raw.acc.session->stats().retiredCredits == 1U; }));
    QCOMPARE(engine.stats().managedBytes, std::size_t{256U});
#endif
}

void GraphicsFramePlaneTests::pressureShrinksDemandGrowth()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"pressure-shrink", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1472U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    QVERIFY(raw.peer.pumpGrants(1U));
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    QVERIFY(raw.peer.pumpGrants(2U));
    QTest::qWait(1200);
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    Ipc::native::IpcChannel::Message message;
    MessageType type{};
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
    } while (type != MessageType::Reclaim);
    const auto grant = raw.peer.grants.back();
    QVERIFY(raw.peer.send(encodeRelease(ReleaseMessage{grant.leaseId, grant.generation})));
    QVERIFY(waitUntil([&] { return raw.acc.session->stats().retiredCredits == 1U; }));
    QCOMPARE(engine.stats().managedBytes, std::size_t{256U});
}

void GraphicsFramePlaneTests::demandGrowsAtTarget()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"growth", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1451U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    Ipc::native::IpcChannel::Message message;
    MessageType type{};
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
    } while (type != MessageType::Grant);
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    unsigned installs = 0, grants = 0;
    bool resultSeen = false;
    while (!resultSeen || grants == 0) {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::Install) ++installs;
        if (type == MessageType::Grant) ++grants;
        if (type == MessageType::ClassDemandResult) {
            ClassDemandResultMessage result;
            QVERIFY(decodeClassDemandResult(message.payload, &result));
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            resultSeen = true;
        }
    }
    QCOMPARE(installs, 1U);
    QCOMPARE(grants, 1U);
    QCOMPARE(broker.grantedCredits(1451U, raw.acc.session->epoch()), std::size_t{2U});
}

void GraphicsFramePlaneTests::demandWithPublishedBacking_data()
{
    QTest::addColumn<bool>("retainPublished");
    QTest::newRow("retained-grows-and-shrinks") << true;
    QTest::newRow("released-reuses") << false;
}

void GraphicsFramePlaneTests::demandWithPublishedBacking()
{
    QFETCH(bool, retainPublished);
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    // The shrink timing (and its assertion below) exists only in the probe build; reporting a
    // pass without it would claim coverage that never ran.
    QSKIP("Requires frame-plane probes");
#endif
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(1500);
    const auto reset = qScopeGuard([] { GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(30000); });
#endif
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"published-growth", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1453U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto prod = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& peer = *prod.conn.session;
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    QVERIFY(publishWhenCredited(peer, 0x31U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U && prod.acc.session->stats().releases == 1U; }));
    QCOMPARE(broker.grantedCredits(1453U, prod.acc.session->epoch()), std::size_t{0U});
    if (!retainPublished) {
        observer.dropRetainedFrames();
        QVERIFY(waitUntil([&] {
            const auto state = broker.backingState(1U);
            return state.hasValue() && state.value() == GraphicsBackingState::Idle;
        }));
    }

    QVERIFY(peer.demandClass(256U, 64U));
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    const auto snapshot = prod.acc.session->classSnapshot(256U, 64U);
    QVERIFY(snapshot);
    QCOMPARE(snapshot->appliedSlots, std::size_t{1U});
    QCOMPARE(snapshot->effectiveSlots, retainPublished ? 2U : 1U);
    QCOMPARE(prod.acc.session->stats().installs, retainPublished ? 2U : 1U);
    if (retainPublished) {
        QCOMPARE(imageBytesRef(observer.retainedFrame(0))[0], std::uint8_t{0x31U});
        observer.dropRetainedFrames();
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
        QVERIFY(waitUntil([&] {
            const auto current = prod.acc.session->classSnapshot(256U, 64U);
            return current && current->effectiveSlots == 1U && engine.stats().managedBytes == 256U;
        }));
#endif
    }
}

void GraphicsFramePlaneTests::demandRegrowsAboveRetainedBackingsAfterIdleShrink()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // Two published backings stay retained by the consumer while the demand-grown excess
    // shrinks back to the baseline of one: the retained backings still occupy broker slots
    // above that baseline. A later demand (the warm producer's next credit wait) must
    // re-supply one usable backing above that occupancy, not merely raise the target by
    // one from the shrunk baseline, which the occupied slots would still refuse.
    GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(1500);
    const auto reset = qScopeGuard([] { GraphicsFramePlaneTestProbe::shrinkIdleMilliseconds.store(30000); });
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"shrink-regrowth", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1492U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto prod = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& peer = *prod.conn.session;
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    QVERIFY(publishWhenCredited(peer, 0x31U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U && prod.acc.session->stats().releases == 1U; }));

    QVERIFY(peer.demandClass(256U, 64U));
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    QVERIFY(publishWhenCredited(peer, 0x32U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));

    // No further demand arrives, so the grown excess shrinks back to the baseline of one
    // while both published backings remain retained (and occupy their broker slots).
    QVERIFY(waitUntil([&] {
        const auto current = prod.acc.session->classSnapshot(256U, 64U);
        return current && current->effectiveSlots == 1U;
    }));
    QCOMPARE(peer.availableCreditsFor(256U, 64U), std::size_t{0U});

    // The producer's next wait must be answered with a usable third backing.
    GraphicsCreditWaitDemand waited;
    const auto waitStatus = peer.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit,
        nullptr, 0U, &waited);
    QCOMPARE(waitStatus, GraphicsCreditWaitStatus::Ready);
    {
        // The host schedules the grant before sending the FIFO demand result, so the wait can
        // return Ready while its relied-on demand is still pending: a pending outcome is legal
        // here, but a resolved outcome must not contradict the grant that woke the wait.
        const auto snapshotAtWait = prod.acc.session->classSnapshot(256U, 64U);
        const auto diagnostic = QStringLiteral(
                                    "status=%1 demandOutcomeHasValue=%2 demandOutcome=%3 demandSequence=%4 "
                                    "waitedPeerId=%5 peerId=%6 waitedEpoch=%7 epoch=%8 bytes=%9 alignment=%10 "
                                    "availableCredits=%11 effectiveSlots=%12 appliedSlots=%13")
                                    .arg(static_cast<int>(waitStatus))
                                    .arg(waited.demandOutcome.has_value() ? QStringLiteral("true") : QStringLiteral("false"))
                                    .arg(waited.demandOutcome.has_value()
                                             ? QString::number(static_cast<int>(waited.demandOutcome.value()))
                                             : QStringLiteral("nullopt"))
                                    .arg(waited.demandSequence)
                                    .arg(waited.peerId)
                                    .arg(peer.peerId())
                                    .arg(waited.epoch)
                                    .arg(peer.epoch())
                                    .arg(waited.bytes)
                                    .arg(waited.alignment)
                                    .arg(peer.availableCreditsFor(256U, 64U))
                                    .arg(snapshotAtWait.has_value() ? QString::number(snapshotAtWait->effectiveSlots)
                                                                     : QStringLiteral("none"))
                                    .arg(snapshotAtWait.has_value() ? QString::number(snapshotAtWait->appliedSlots)
                                                                     : QStringLiteral("none"));
        QVERIFY2(waited.demandSequence != 0U && waited.peerId == peer.peerId() && waited.epoch == peer.epoch()
                     && waited.bytes == 256U && waited.alignment == 64U
                     && (!waited.demandOutcome.has_value()
                         || waited.demandOutcome.value() == ClassDemandOutcome::GrantScheduled),
            qPrintable(diagnostic));
    }
    // This wait's own demand may still be pending at Ready; boundedly wait for that exact
    // peer/class/sequence to resolve as GrantScheduled instead of sleeping. No other thread
    // queues a new demand for this class after the wait in this test, so no later sequence
    // can stand in for it.
    QVERIFY(waitUntil([&] {
        const auto state = peer.classDemandObservation(256U, 64U);
        return state && state->resolvedSequence == waited.demandSequence
            && state->resolvedOutcome == std::optional<ClassDemandOutcome>{ClassDemandOutcome::GrantScheduled};
    }));
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    const auto snapshot = prod.acc.session->classSnapshot(256U, 64U);
    QVERIFY(snapshot);
    QCOMPARE(snapshot->effectiveSlots, std::size_t{3U});
    QCOMPARE(imageBytesRef(observer.retainedFrame(0))[0], std::uint8_t{0x31U});
    QCOMPARE(imageBytesRef(observer.retainedFrame(1))[0], std::uint8_t{0x32U});
    QVERIFY(publishWhenCredited(peer, 0x33U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 3U; }));
    QCOMPARE(imageBytesRef(observer.retainedFrame(2))[0], std::uint8_t{0x33U});
    // The host counts one received writer Release per published frame, so it has now received the
    // writer Release for the third backing too (this says nothing about the consumer's retained frames).
    QVERIFY(waitUntil([&] { return prod.acc.session->stats().releases == 3U; }));
    observer.dropRetainedFrames();
    QVERIFY(waitUntil([&] {
        const auto current = prod.acc.session->classSnapshot(256U, 64U);
        return current && current->effectiveSlots == 1U && engine.stats().managedBytes == 256U;
    }));
#endif
}

void GraphicsFramePlaneTests::publishedBackingGrowthRespectsBudgetAndReclaims()
{
    GraphicsEngine engine({512U});
    auto holderProducer = engine.registerProducer({"published-growth", 0U, 512U}).value();
    auto idleProducer = engine.registerProducer({"idle-credit", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto idleInvitation = host.value()->createProducerInvitation(1461U, idleProducer, {{256U, 64U, 1U}}, &error);
    QVERIFY(idleInvitation != nullptr);
    auto idle = connectPeer(*host.value(), *idleInvitation, GraphicsPeerRole::Producer);
    QVERIFY(idle.acc && idle.conn);
    QVERIFY(waitUntil([&] { return idle.conn.session->availableCreditsFor(256U, 64U) == 1U; }));

    auto holderInvitation = host.value()->createProducerInvitation(1462U, holderProducer, {{256U, 64U, 1U}}, &error);
    QVERIFY(holderInvitation != nullptr);
    auto holder = connectPeer(*host.value(), *holderInvitation, GraphicsPeerRole::Producer);
    QVERIFY(holder.acc && holder.conn);
    auto& peer = *holder.conn.session;
    QVERIFY(waitUntil([&] { return peer.availableCreditsFor(256U, 64U) == 1U; }));
    QVERIFY(publishWhenCredited(peer, 0x42U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U && holder.acc.session->stats().releases == 1U; }));

    QVERIFY(peer.demandClass(256U, 64U));
    QVERIFY(waitUntil([&] {
        const auto demand = peer.classDemandObservation(256U, 64U);
        return demand && demand->resolvedSequence == 1U && demand->resolvedOutcome == ClassDemandOutcome::Capacity;
    }));
    const auto snapshot = holder.acc.session->classSnapshot(256U, 64U);
    QVERIFY(snapshot);
    QCOMPARE(snapshot->effectiveSlots, std::size_t{1U});
    QCOMPARE(peer.availableCreditsFor(256U, 64U), std::size_t{0U});
    QVERIFY(waitUntil([&] { return idle.conn.session->stats().reclaims > 0U; }));
    QCOMPARE(imageBytesRef(observer.retainedFrame(0))[0], std::uint8_t{0x42U});
}

void GraphicsFramePlaneTests::demandGrowthCapacity()
{
    GraphicsEngine engine({256U});
    auto producer = engine.registerProducer({"growth-capacity", 0U, 256U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1452U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    Ipc::native::IpcChannel::Message message;
    MessageType type{};
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
    } while (type != MessageType::Grant);
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    ClassDemandResultMessage result;
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    } while (!decodeClassDemandResult(message.payload, &result));
    QCOMPARE(result.outcome, ClassDemandOutcome::Capacity);
    QCOMPARE(broker.grantedCredits(1452U, raw.acc.session->epoch()), std::size_t{1U});
}

void GraphicsFramePlaneTests::demandAtShapeLimit()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"shape-limit", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::vector<GraphicsBackingClass> classes;
    for (std::size_t i = 1; i <= kMaxBackingClasses; ++i) classes.push_back({i * 64U, 64U, 1U});
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1455U, producer, classes, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    QVERIFY(raw.peer.pumpGrants(1U));
    QVERIFY(raw.peer.send(encodeClassDemand({(kMaxBackingClasses + 1U) * 64U, 64U, 1U})));
    Ipc::native::IpcChannel::Message message;
    ClassDemandResultMessage result;
    do {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    } while (!decodeClassDemandResult(message.payload, &result));
    QCOMPARE(result.outcome, ClassDemandOutcome::MetadataLimit);
    QVERIFY(!raw.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::consumerClassesClampToSlotBound()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"slot-bound", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    QVERIFY(host.value()->createProducerInvitation(1456U, producer, {{64U, 64U, kMaxWriterSlots + 1U}}, &error)
        == nullptr);
    auto invitation = host.value()->createProducerInvitation(1456U, producer, {{64U, 64U, 4000U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    const GraphicsBackingClass grown[] = {{64U, 64U, 4090U}, {128U, 64U, 200U}};
    QVERIFY(peer.acc.session->prepareClasses(Span<const GraphicsBackingClass>(grown, 2U)));
    const auto slotsOf = [&](const std::size_t bytes) {
        for (const GraphicsBackingClass& cls : peer.conn.session->classes()) {
            if (cls.bytes == bytes) return cls.slotCount;
        }
        return std::size_t{0U};
    };
    QVERIFY(waitUntil([&] { return slotsOf(128U) != 0U; }));
    QCOMPARE(slotsOf(64U), std::size_t{4090U});
    QCOMPARE(slotsOf(128U), kMaxWriterSlots - 4090U);
    // A lower target never frees declared metadata, so a raise above the remaining slots is still clamped.
    const GraphicsBackingClass lowered{64U, 64U, 1U};
    QVERIFY(peer.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    const GraphicsBackingClass raised{128U, 64U, 300U};
    QVERIFY(peer.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&raised, 1U)));
    QTest::qWait(50);
    QCOMPARE(slotsOf(128U), kMaxWriterSlots - 4090U);
    QVERIFY(!peer.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::consumerShapeBeyondLimitIsRefused()
{
    GraphicsEngine engine({8U * 1024U * 1024U});
    auto producer = engine.registerProducer({"shape-bound", 0U, 8U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const auto& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::vector<GraphicsBackingClass> classes;
    for (std::size_t i = 1; i < kMaxBackingClasses; ++i) classes.push_back({i * 64U, 64U, 1U});
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1457U, producer, classes, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    const GraphicsClassControlOp stopUnknown{32768U, 64U, GraphicsClassControlOp::Kind::Deactivate};
    QVERIFY(peer.acc.session->submitClassControl({&stopUnknown, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 1U; }));
    QCOMPARE(controls.copy().front().outcome, GraphicsClassControlOutcome::Deactivated);
    QVERIFY(!peer.acc.session->classSnapshot(stopUnknown.bytes, stopUnknown.alignment)->active);
    QCOMPARE(peer.conn.session->classState(stopUnknown.bytes, stopUnknown.alignment), GraphicsClassState::NotPrepared);

    const GraphicsBackingClass last{kMaxBackingClasses * 64U, 64U, 1U};
    QVERIFY(peer.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&last, 1U)));
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCreditsFor(last.bytes, last.alignment) > 0U; }));
    const GraphicsBackingClass beyond{(kMaxBackingClasses + 1U) * 64U, 64U, 1U};
    const GraphicsClassControlOp op{beyond.bytes, beyond.alignment, GraphicsClassControlOp::Kind::Raise, beyond.slotCount};
    const auto revision = peer.acc.session->submitClassControl({&op, 1U});
    QVERIFY(revision != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 3U; }));
    const auto result = controls.copy().back();
    QCOMPARE(result.controlRevision, revision);
    QCOMPARE(result.outcome, GraphicsClassControlOutcome::Partial);
    QCOMPARE(result.reason, GraphicsClassControlReason::MetadataLimit);
    QCOMPARE(result.appliedSlots, std::size_t{0U});
    QCOMPARE(peer.conn.session->classes().size(), kMaxBackingClasses);
    QVERIFY(peer.conn.session->classState(beyond.bytes, beyond.alignment) != GraphicsClassState::Refused);
    // Earlier classes keep granting: a raise of an existing shape still reaches the peer.
    const GraphicsBackingClass raised{64U, 64U, 2U};
    QVERIFY(peer.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&raised, 1U)));
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCreditsFor(64U, 64U) >= 2U; }));
    QVERIFY(!peer.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::demandObservationsCarryDecidingOwnerEvidence()
{
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryBudgetSample;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;
    using Cause = GraphicsResourceCause;

    // A real Arena admission call runs under a current critical sample. Provisioning never begins.
    {
        // The 1024-byte floor keeps the 4096-byte demand above the floor, where
        // Critical pressure is attributed as SystemHeadroomPressure.
        auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
        QVERIFY(engine);
        auto producer = engine->registerProducer({"observed-pressure", 0U}).value();
        GraphicsSharedBroker broker(*engine);
        ResourceObserver observations;
        GraphicsFramePlaneHostCallbacks callbacks;
        callbacks.onResourceObservation = [&](const auto& value) { observations.add(value); };
        auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
        QVERIFY(host);
        auto invitation = host.value()->createProducerInvitation(1745U, producer, {{4096U, 64U, 1U}});
        QVERIFY(invitation);
        auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
        QVERIFY(peer.acc && peer.conn);

        MemoryBudgetSample critical;
        critical.count = 1U;
        critical.constraints[0] = {512U * 1024U * 1024U, 0U, false};
        critical.pressure = MemoryPressure::Critical;
        const auto capturedAt = BudgetClock::now();
        SharedArenaAccess::sampleForTesting(*engine, critical, capturedAt);
        QVERIFY(peer.conn.session->demandClass(4096U, 64U));
        QVERIFY(waitUntil([&] { return observations.demand(1U).has_value(); }));
        const auto decision = observations.demand(1U);
        QVERIFY(decision);
        QCOMPARE(decision->transition, GraphicsResourceTransition::DemandResult);
        QCOMPARE(decision->peerId, peer.conn.session->peerId());
        QCOMPARE(decision->epoch, peer.conn.session->epoch());
        QCOMPARE(decision->bytes, std::optional<std::size_t>{4096U});
        QCOMPARE(decision->alignment, std::optional<std::size_t>{64U});
        QCOMPARE(decision->demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
        QCOMPARE(decision->evidence.component, GraphicsResourceComponent::Arena);
        QCOMPARE(decision->evidence.cause, Cause::SystemHeadroomPressure);
        QCOMPARE(decision->evidence.globalMemoryBudgetBytes, std::optional<std::size_t>{1024U});
        QVERIFY(decision->evidence.sample && decision->evidence.sample->valid);
        QVERIFY(decision->evidence.sample->capturedAt == capturedAt);
        QVERIFY(decision->evidence.sample->revision != 0U);
        QVERIFY(waitUntil([&] {
            const auto state = peer.conn.session->classDemandObservation(4096U, 64U);
            return state && state->resolvedSequence == *decision->demandSequence
                && state->resolvedOutcome == decision->demandOutcome;
        }));
    }

    // The same wire session sees a platform refusal on a declared shape and metadata exhaustion on a new one.
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"observed-platform", 0U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const auto& value) { observations.add(value); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host);
    const graphics_backend_testing::ScopedSharedClassFailure fault(256U);
    auto invitation = host.value()->createProducerInvitation(1746U, producer,
        {{256U, 64U, 1U}, {4096U, 64U, kMaxWriterSlots - 1U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(peer.conn.session->demandClass(256U, 64U));
    QVERIFY(waitUntil([&] { return observations.demand(1U).has_value(); }));
    const auto platform = observations.demand(1U);
    QCOMPARE(platform->demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation});
    QCOMPARE(platform->evidence.component, GraphicsResourceComponent::Arena);
    QCOMPARE(platform->evidence.cause, Cause::PlatformAllocation);
    QVERIFY(!platform->evidence.sample);

    QVERIFY(peer.conn.session->demandClass(512U, 64U));
    QVERIFY(waitUntil([&] { return observations.demand(2U).has_value(); }));
    const auto metadata = observations.demand(2U);
    QCOMPARE(metadata->demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::MetadataLimit});
    QCOMPARE(metadata->evidence.component, GraphicsResourceComponent::Host);
    QCOMPARE(metadata->evidence.cause, Cause::MetadataExhaustion);
    QVERIFY(!metadata->evidence.sample);
}

void GraphicsFramePlaneTests::adaptiveCommitmentCapacityRefusalPreservesFrameAndRecovers()
{
#ifndef Q_OS_WIN
    QSKIP("Windows committed shared backing only");
#else
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::SharedArenaAccess;
    using graphics_backend_testing::ScopedSharedClassFailure;

    constexpr std::size_t kBytes = 256U;
    constexpr std::size_t kAlignment = 64U;
    auto engine = SharedArenaAccess::createSampledTestEngine(kBytes);
    QVERIFY(engine);
    // Reserve enough sampled room for the above-floor growth; do not induce OS pressure.
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(8U * GraphicsEngineTest::memoryPageSize()),
                                        BudgetClock::now());
    auto producer = engine->registerProducer({"fp-commitment-capacity", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver frames;
    frames.retainFrames = true;
    ResourceObserver observations;
    auto callbacks = frames.callbacks();
    callbacks.onResourceObservation = [&](const auto& observation) { observations.add(observation); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host);
    auto invitation = host.value()->createProducerInvitation(1747U, producer, {{kBytes, kAlignment, 1U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(kBytes, kAlignment) == 1U; }));
    QVERIFY(publishWhenCredited(session, 0x41U, kBytes));
    QVERIFY(waitUntil([&] { return frames.frameCount() == 1U && peer.acc.session->stats().releases == 1U; }));

    auto retained = frames.retainedFrame(0U);
    QVERIFY(retained.isValid());
    const auto retainedBytesMatch = [&] {
        const auto& pixels = imageBytesRef(retained);
        return pixels.size() == kBytes && std::all_of(pixels.data(), pixels.data() + pixels.size(),
            [](std::uint8_t value) { return value == 0x41U; });
    };
    QVERIFY(retainedBytesMatch());
    const auto before = engine->stats();
    QCOMPARE(before.managedBytes, kBytes);
    const auto creditsBefore = broker.totalGrantedCredits();
    {
        // Fail only this controlled growth demand at committed backing creation, after admission.
        const ScopedSharedClassFailure fault(kBytes, ScopedSharedClassFailure::Kind::CommitmentCapacity);
        QVERIFY(session.demandClass(kBytes, kAlignment));
        QVERIFY(waitUntil([&] {
            const auto demand = session.classDemandObservation(kBytes, kAlignment);
            return demand && demand->resolvedSequence == 1U;
        }));
        const auto result = session.classDemandObservation(kBytes, kAlignment);
        QCOMPARE(result->resolvedOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
        QVERIFY(waitUntil([&] { return observations.demand(1U).has_value(); }));
        const auto refusal = observations.demand(1U);
        QCOMPARE(refusal->transition, GraphicsResourceTransition::DemandResult);
        QCOMPARE(refusal->evidence.component, GraphicsResourceComponent::Arena);
        QCOMPARE(refusal->evidence.cause, GraphicsResourceCause::PlatformAllocation);
        const auto after = engine->stats();
        QCOMPARE(after.managedBytes, before.managedBytes);
        QCOMPARE(after.writableBytes, before.writableBytes);
        QCOMPARE(after.commitmentBytes, before.commitmentBytes);
        QCOMPARE(after.mappedRegions, before.mappedRegions);
        QCOMPARE(broker.totalGrantedCredits(), creditsBefore);
        QVERIFY(retainedBytesMatch());
    }

    // The same growth succeeds under the same budget and session after removing the fault.
    QVERIFY(session.demandClass(kBytes, kAlignment));
    QVERIFY(waitUntil([&] {
        const auto demand = session.classDemandObservation(kBytes, kAlignment);
        return demand && demand->resolvedSequence == 2U;
    }));
    QCOMPARE(session.classDemandObservation(kBytes, kAlignment)->resolvedOutcome,
        std::optional<ClassDemandOutcome>{ClassDemandOutcome::GrantScheduled});
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(kBytes, kAlignment) == 1U; }));
    QVERIFY(publishWhenCredited(session, 0x42U, kBytes));
    QVERIFY(waitUntil([&] { return frames.frameCount() == 2U; }));
    {
        const auto second = frames.retainedFrame(1U);
        QVERIFY(second.isValid());
        QCOMPARE(imageBytesRef(second)[0], std::uint8_t{0x42U});
    }
    QVERIFY(retainedBytesMatch());
    frames.dropRetainedFrames();
    retained = {};
    session.goodbye();
    const auto ended = frames.waitEvent(GraphicsSessionEvent::Kind::Ended, session.peerId());
    QVERIFY(ended);
    QCOMPARE(ended->reason, GraphicsSessionEndReason::CleanGoodbye);
    // Clean close releases the epoch, not the arena's reusable idle cache.
    QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U});
#endif
}

void GraphicsFramePlaneTests::budgetObservationBurstCoalescesOnSessionIo()
{
    using graphics_backend_detail::BrokerBudgetEvent;
    using Kind = GraphicsClassControlOp::Kind;
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"coalesced-pressure", 0U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    std::mutex gateMutex;
    std::condition_variable gate;
    bool entered = false;
    bool released = false;
    std::atomic<unsigned> controls{0U};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const auto&) {
        if (++controls != 1U) return;
        std::unique_lock<std::mutex> lock(gateMutex);
        entered = true;
        gate.notify_all();
        gate.wait(lock, [&] { return released; });
    };
    callbacks.onResourceObservation = [&](const auto& value) { observations.add(value); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host);
    auto invitation = host.value()->createProducerInvitation(1747U, producer, {{256U, 64U, 1U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    const GraphicsClassControlOp marker{256U, 64U, Kind::SetTarget, 1U};
    const auto releaseGate = [&] {
        std::lock_guard<std::mutex> lock(gateMutex);
        released = true;
        gate.notify_all();
    };
    const auto cleanup = qScopeGuard(releaseGate);
    QVERIFY(peer.acc.session->submitClassControl({&marker, 1U}) != 0U);
    {
        std::unique_lock<std::mutex> lock(gateMutex);
        QVERIFY(gate.wait_for(lock, graphics_test::hangLimit, [&] { return entered; }));
    }
    for (std::uint64_t revision = 1U; revision <= 1001U; ++revision) {
        BrokerBudgetEvent event;
        event.revision = revision;
        event.reclaimNeeded = (revision & 1U) != 0U;
        event.capacityAvailable = !event.reclaimNeeded;
        event.evidence.component = GraphicsResourceComponent::Arena;
        event.evidence.sample = GraphicsResourceSample{true, std::chrono::steady_clock::now(), revision};
        broker.deliverBudgetEventForTesting(event);
    }
    QVERIFY(observations.pressureTransitions().empty());
    releaseGate();
    QVERIFY(waitUntil([&] { return observations.pressureTransitions().size() == 1U; }));
    // Wait for the I/O thread to run past the coalesced transition.
    const auto markerRevision = peer.acc.session->submitClassControl({&marker, 1U});
    QVERIFY(markerRevision != 0U);
    QVERIFY(waitUntil([&] { return observations.control(markerRevision).has_value(); }));
    const auto applied = observations.control(markerRevision);
    QCOMPARE(applied->transition, GraphicsResourceTransition::ClassControl);
    QCOMPARE(applied->controlOutcome, std::optional<GraphicsClassControlOutcome>{GraphicsClassControlOutcome::Applied});
    QCOMPARE(applied->appliedSlots, std::optional<std::size_t>{1U});
    const auto transitions = observations.pressureTransitions();
    QCOMPARE(transitions.size(), std::size_t{1U});
    QCOMPARE(transitions.front().transition, GraphicsResourceTransition::PressureEntered);
    QVERIFY(transitions.front().evidence.sample);
    QCOMPARE(transitions.front().evidence.sample->revision, std::uint64_t{1001U});

    BrokerBudgetEvent recovery;
    recovery.revision = 1002U;
    recovery.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(recovery);
    QVERIFY(waitUntil([&] { return observations.pressureTransitions().size() == 2U; }));
    QCOMPARE(observations.pressureTransitions().back().transition, GraphicsResourceTransition::PressureExited);
}

void GraphicsFramePlaneTests::classControlCompletesPerClass()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({32U * 1024U});
    auto producer = engine.registerProducer({"class-control", 0U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    std::optional<graphics_backend_testing::ScopedAllocationFailure> failure;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const auto& result) {
        // Scope the backend fault to the next operation on this I/O thread.
        if (result.outcome == Outcome::Invalid) failure.emplace();
        else if (failure) failure.reset();
        controls.add(result);
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    auto invitation = host.value()->createProducerInvitation(1740U, producer,
        {{256U, 64U, 1U}, {512U, 64U, 1U}, {1024U, 64U, 2U}, {65536U, 64U, kMaxWriterSlots - 9U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    const auto& session = *peer.acc.session;

    const auto initial = session.classSnapshot(1024U, 64U);
    QVERIFY(initial);
    const auto huge = (std::numeric_limits<std::size_t>::max)();
    const GraphicsClassControlOp ops[] = {
        {256U, 64U, Kind::SetTarget, 3U},
        {512U, 64U, Kind::Raise, huge},
        {1024U, 64U, Kind::SetTarget, 0U},
        {1024U, 64U, Kind::SetTarget, 1U},
        {2048U, 64U, Kind::SetTarget, 1U},
    };
    const auto first = peer.acc.session->submitClassControl({ops, 5U});
    QVERIFY(first != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 5U; }));
    const auto results = controls.copy();
    for (std::size_t i = 0U; i < results.size(); ++i) {
        QCOMPARE(results[i].peerId, session.peerId());
        QCOMPARE(results[i].epoch, session.epoch());
        QCOMPARE(results[i].bytes, ops[i].bytes);
        QCOMPARE(results[i].alignment, ops[i].alignment);
        QCOMPARE(results[i].controlRevision, first);
        QCOMPARE(results[i].requestedSlots, ops[i].slotCount);
    }
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QCOMPARE(results[0].previousAppliedSlots, std::size_t{1U});
    QCOMPARE(results[0].appliedSlots, std::size_t{3U});
    QCOMPARE(results[1].outcome, Outcome::Partial);
    QCOMPARE(results[1].reason, GraphicsClassControlReason::MetadataLimit);
    QCOMPARE(results[1].previousAppliedSlots, std::size_t{1U});
    QCOMPARE(results[1].appliedSlots, std::size_t{4U});
    QCOMPARE(results[2].outcome, Outcome::Invalid);
    QCOMPARE(results[2].previousAppliedSlots, std::size_t{2U});
    QCOMPARE(results[2].appliedSlots, std::size_t{2U});
    QCOMPARE(results[3].outcome, Outcome::TransientFailure);
    QCOMPARE(results[3].reason, GraphicsClassControlReason::BrokerFailure);
    QCOMPARE(results[3].previousAppliedSlots, std::size_t{2U});
    QCOMPARE(results[3].appliedSlots, std::size_t{2U});
    QCOMPARE(results[4].outcome, Outcome::Partial);
    QCOMPARE(results[4].appliedSlots, std::size_t{0U});
    QVERIFY(!session.classSnapshot(2048U, 64U));

    const auto preserved = session.classSnapshot(1024U, 64U);
    QVERIFY(preserved && preserved->active);
    QCOMPARE(preserved->effectiveSlots, initial->effectiveSlots);
    QCOMPARE(preserved->appliedSlots, initial->appliedSlots);
    QCOMPARE(preserved->requestedSlots, std::size_t{1U});
    QVERIFY(preserved->observationRevision > initial->observationRevision);
    const auto clamped = session.classSnapshot(512U, 64U);
    QVERIFY(clamped && clamped->active);
    QCOMPARE(clamped->requestedSlots, huge);
    QCOMPARE(clamped->appliedSlots, std::size_t{4U});
    QCOMPARE(clamped->effectiveSlots, std::size_t{4U});
    QCOMPARE(clamped->controlRevision, first);
    QVERIFY(clamped->observationRevision > preserved->observationRevision);
    QVERIFY(!clamped->availableBackings);
    QCOMPARE(clamped->globalMemoryBudgetBytes, std::optional<std::size_t>{32U * 1024U});

    // Deactivation cannot return metadata to the epoch budget. The other class stays intact.
    const GraphicsClassControlOp next[] = {{512U, 64U, Kind::Deactivate}, ops[4]};
    const auto second = peer.acc.session->submitClassControl({next, 2U});
    QVERIFY(second > first);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 7U; }));
    const auto stopped = session.classSnapshot(512U, 64U);
    QVERIFY(stopped && !stopped->active);
    QCOMPARE(stopped->controlRevision, second);
    QCOMPARE(stopped->appliedSlots, std::size_t{0U});
    QCOMPARE(stopped->effectiveSlots, std::size_t{0U});
    QCOMPARE(controls.copy()[5].outcome, Outcome::Deactivated);
    QCOMPARE(controls.copy()[6].outcome, Outcome::Partial);
    QCOMPARE(controls.copy()[6].appliedSlots, std::size_t{0U});
}

void GraphicsFramePlaneTests::classSnapshotReportsFloorBudgetUnderCriticalSample()
{
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryBudgetSample;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    const auto sample = [](const MemoryPressure pressure) {
        MemoryBudgetSample value;
        value.constraints[0] = {64U * 1024U * 1024U, 32U * 1024U * 1024U, false};
        value.constraints[1] = {16U * 1024U * 1024U, 8U * 1024U * 1024U, false};
        value.count = 2U;
        value.pressure = pressure;
        return value;
    };
    auto engine = SharedArenaAccess::createSampledTestEngine(4096U);
    QVERIFY(engine);
    SharedArenaAccess::sampleForTesting(*engine, sample(MemoryPressure::Normal), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-snapshot-budget", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);

    const auto available = prod.acc.session->classSnapshot(256U, 64U);
    QVERIFY(available);
    QVERIFY(available->globalMemoryBudgetBytes.has_value());
    QVERIFY(*available->globalMemoryBudgetBytes > 0U);

    // A critical sample falls back to the Adaptive floor: stats report the floor
    // (never a zero budget), and the snapshot surfaces it as the effective budget.
    // Managed bytes stay reported.
    SharedArenaAccess::sampleForTesting(*engine, sample(MemoryPressure::Critical), BudgetClock::now());
    const auto unavailable = prod.acc.session->classSnapshot(256U, 64U);
    QVERIFY(unavailable);
    QCOMPARE(unavailable->globalMemoryBudgetBytes, std::optional<std::size_t>{4096U});
    QVERIFY(unavailable->globalManagedBytes.has_value());
}

void GraphicsFramePlaneTests::classControlFailureAfterApplyReportsPreviousApplied()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    using Kind = GraphicsClassControlOp::Kind;
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-control-fail", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.acc.session;
    QVERIFY(waitUntil([&] { return prod.conn.session->availableCreditsFor(256U, 64U) == 1U; }));

    // The grow operation applies its target and requested snapshot first; the injected top-up
    // failure then fails the operation. The reported result and the snapshot must keep the
    // previously applied value (1), never the new one (3), even though the session ends.
    armedFramePlaneFault.store(static_cast<int>(GraphicsFramePlaneTestProbe::Fault::HostTopUp));
    const GraphicsClassControlOp grow{256U, 64U, Kind::SetTarget, 3U};
    QVERIFY(session.submitClassControl({&grow, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 1U; }));
    const auto result = controls.copy().front();
    QCOMPARE(result.outcome, GraphicsClassControlOutcome::Closed);
    QCOMPARE(result.previousAppliedSlots, std::size_t{1U});
    QCOMPARE(result.appliedSlots, std::size_t{1U});
    QVERIFY(waitUntil([&] { return session.hasEnded(); }));
    const auto snapshot = session.classSnapshot(256U, 64U);
    QVERIFY(snapshot);
    QCOMPARE(snapshot->appliedSlots, std::size_t{1U});
    QCOMPARE(snapshot->effectiveSlots, std::size_t{1U});
    QCOMPARE(snapshot->requestedSlots, std::size_t{3U});
#endif
}

void GraphicsFramePlaneTests::declarationLimitPartialRemembersRequest()
{
    using Kind = GraphicsClassControlOp::Kind;
    GraphicsEngine engine({64U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-decl-limit", 0U, 64U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    // Fill the 256-shape declaration bound with the invitation classes.
    std::vector<GraphicsBackingClass> classes;
    classes.reserve(kMaxBackingClasses);
    for (std::size_t i = 0; i < kMaxBackingClasses; ++i)
        classes.push_back({256U + i * 64U, 64U, 1U});
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, classes, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.acc.session;

    // An inactive fence record for an undeclared shape, then a positive target for it: the
    // declaration limit refuses it as Partial, and the snapshot must remember the request
    // exactly like the admitted==0 Partial path does.
    const GraphicsClassControlOp deactivate{1024U * 1024U, 64U, Kind::Deactivate, 0U};
    QVERIFY(session.submitClassControl({&deactivate, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 1U; }));
    QCOMPARE(controls.copy().back().outcome, GraphicsClassControlOutcome::Deactivated);
    const auto fenced = session.classSnapshot(1024U * 1024U, 64U);
    QVERIFY(fenced);
    QCOMPARE(fenced->requestedSlots, std::size_t{0U});

    const GraphicsClassControlOp raise{1024U * 1024U, 64U, Kind::SetTarget, 3U};
    QVERIFY(session.submitClassControl({&raise, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 2U; }));
    const auto results = controls.copy();
    const auto& result = results.back();
    QCOMPARE(result.outcome, GraphicsClassControlOutcome::Partial);
    QCOMPARE(result.reason, GraphicsClassControlReason::MetadataLimit);
    QCOMPARE(result.appliedSlots, std::size_t{0U});
    const auto snapshot = session.classSnapshot(1024U * 1024U, 64U);
    QVERIFY(snapshot);
    QCOMPARE(snapshot->requestedSlots, std::size_t{3U});
    QCOMPARE(snapshot->appliedSlots, std::size_t{0U});
}

void GraphicsFramePlaneTests::deactivationAndCutoffRejectStaleDemand()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fenced-demand", 0U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    std::atomic<unsigned> demandCallbacks{0};
    callbacks.onClassControl = [&](const auto& result) { controls.add(result); };
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
        demandCallbacks.fetch_add(1U);
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    auto invitation = host.value()->createProducerInvitation(1741U, producer, {{256U, 64U, 1U}});
    QVERIFY(invitation);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    auto& session = *raw.acc.session;
    QVERIFY(raw.peer.pumpGrants(1U));

    std::string error;
    const auto demand = [&](const std::uint64_t sequence, const ClassDemandOutcome expected,
                            const std::size_t expectedGrants, const std::size_t bytes = 256U) {
        QVERIFY(raw.peer.send(encodeClassDemand({bytes, 64U, sequence})));
        std::size_t grants = 0U;
        for (;;) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            ClassDemandResultMessage result;
            if (decodeClassDemandResult(message.payload, &result)) {
                QCOMPARE(result.sequence, sequence);
                QCOMPARE(result.outcome, expected);
                QCOMPARE(result.bytes, static_cast<std::uint64_t>(bytes));
                QCOMPARE(grants, expectedGrants);
                return;
            }
            GrantMessage grant;
            if (decodeGrant(message.payload, &grant)) ++grants;
        }
    };
    demand(1U, ClassDemandOutcome::GrantScheduled, 1U);
    const auto grown = session.classSnapshot(256U, 64U);
    QVERIFY(grown);
    QCOMPARE(grown->effectiveSlots, std::size_t{2U});
    QCOMPARE(grown->allocatedBackings, std::size_t{2U});

    const GraphicsClassControlOp stop[] = {
        {256U, 64U, Kind::Deactivate, 0U, 4U},
        {512U, 64U, Kind::Deactivate, 0U, 4U},
        {256U, 64U, Kind::Raise, 32U}
    };
    QVERIFY(session.submitClassControl({stop, 3U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 3U; }));
    QCOMPARE(controls.copy()[0].outcome, Outcome::Deactivated);
    QCOMPARE(controls.copy()[2].outcome, Outcome::Stale);
    QCOMPARE(controls.copy()[0].previousAppliedSlots, std::size_t{1U});
    const auto stopped = session.classSnapshot(256U, 64U);
    QVERIFY(stopped && !stopped->active);
    QCOMPARE(stopped->appliedSlots, std::size_t{0U});
    QCOMPARE(stopped->effectiveSlots, std::size_t{0U});
    const auto blocked = broker.grantWriter(session.peerId(), session.epoch(), 256U, 64U);
    QVERIFY(!blocked);
    QCOMPARE(blocked.error(), GraphicsLeaseError::Capacity);
    demand(2U, ClassDemandOutcome::Capacity, 0U);
    demand(3U, ClassDemandOutcome::Capacity, 0U, 512U);
    QCOMPARE(demandCallbacks.load(), 1U);

    const GraphicsClassControlOp staleStart{256U, 64U, Kind::SetTarget, 2U, 3U};
    QVERIFY(session.submitClassControl({&staleStart, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 4U; }));
    QCOMPARE(controls.copy().back().outcome, Outcome::Stale);
    QVERIFY(!session.classSnapshot(256U, 64U)->active);

    // The old granted credits are still held by the raw peer. At target a fresh demand can grow, but the cutoff cannot.
    const GraphicsClassControlOp start{256U, 64U, Kind::SetTarget, 2U, 4U};
    QVERIFY(session.submitClassControl({&start, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 5U; }));
    QCOMPARE(controls.copy()[4].outcome, Outcome::Applied);
    demand(4U, ClassDemandOutcome::Capacity, 0U);
    QCOMPARE(demandCallbacks.load(), 1U);
    const auto restarted = session.classSnapshot(256U, 64U);
    QVERIFY(restarted && restarted->active);
    QCOMPARE(restarted->effectiveSlots, std::size_t{2U});
    demand(5U, ClassDemandOutcome::GrantScheduled, 1U);
    QCOMPARE(demandCallbacks.load(), 2U);
    QCOMPARE(session.classSnapshot(256U, 64U)->effectiveSlots, std::size_t{3U});
    // A different active shape registers its retry timer under an allocation failure.
    const GraphicsClassControlOp activateOther{512U, 64U, Kind::SetTarget, 1U, 4U};
    const GraphicsClassControlOp stopOther{512U, 64U, Kind::Deactivate};
    {
        const graphics_backend_testing::ScopedSharedClassFailure failBacking(512U);
        QVERIFY(session.submitClassControl({&activateOther, 1U}) != 0U);
        QVERIFY(waitUntil([&] { return controls.copy().size() == 6U; }));
        demand(6U, ClassDemandOutcome::PlatformAllocation, 0U, 512U);
        QVERIFY(session.submitClassControl({&stopOther, 1U}) != 0U);
        QVERIFY(waitUntil([&] { return controls.copy().size() == 7U; }));
        QCOMPARE(controls.copy().back().outcome, Outcome::Deactivated);
    }

    const GraphicsClassControlOp unfencedStart{512U, 64U, Kind::SetTarget, 1U, 4U};
    QVERIFY(session.submitClassControl({&unfencedStart, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 8U; }));
    QCOMPARE(controls.copy().back().outcome, Outcome::Stale);
    QVERIFY(!session.classSnapshot(512U, 64U)->active);

    // Budget recovery drives the normal refill path; pass the armed allocation retry deadline as well.
    graphics_backend_detail::BrokerBudgetEvent recovery;
    recovery.revision = 1000000U;
    recovery.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(recovery);
    recovery.revision++;
    recovery.reclaimNeeded = false;
    recovery.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(recovery);
    auto quietUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    while (std::chrono::steady_clock::now() < quietUntil) {
        Ipc::native::IpcChannel::Message message;
        const auto status = raw.peer.channel->receive(&message, 400, &error);
        if (status == Ipc::native::IpcChannel::ReceiveStatus::Timeout) break;
        QCOMPARE(status, Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type == MessageType::Reclaim);
    }
    QCOMPARE(session.classSnapshot(512U, 64U)->allocatedBackings, std::size_t{0U});
    QCOMPARE(session.stats().grants, std::uint64_t{3U});
    QVERIFY(!session.hasEnded());
}

void GraphicsFramePlaneTests::deactivationPreservesWritingAndRetainedBackings()
{
    using Kind = GraphicsClassControlOp::Kind;
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"deactivation-retains-leases", 0U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    ClassControlObserver controls;
    auto callbacks = observer.callbacks();
    callbacks.onClassControl = [&](const auto& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    auto invitation = host.value()->createProducerInvitation(1742U, producer, {{256U, 64U, 4U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCredits() == 4U; }));
    auto retained = makeFilledImageFrame(*worker.context(), 0x5AU);
    auto writing = makeFilledImageFrame(*worker.context(), 0xB4U);
    QVERIFY(retained.isValid() && writing.isValid());
    QCOMPARE(worker.publish(retained), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));

    const auto cutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(cutoff);
    const GraphicsClassControlOp stop{256U, 64U, Kind::Deactivate, 0U, *cutoff};
    QVERIFY(session.submitClassControl({&stop, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 1U; }));
    QCOMPARE(controls.copy().front().outcome, GraphicsClassControlOutcome::Deactivated);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 2U && worker.availableCredits() == 0U;
    }));
    const auto during = session.classSnapshot(256U, 64U);
    QVERIFY(during && !during->active);
    QCOMPARE(during->globalManagedBytes, std::optional<std::size_t>{engine.stats().managedBytes});
    const auto grantsAtStop = session.stats().grants;
    QCOMPARE(imageBytesRef(retained)[255], std::uint8_t{0x5AU});
    QCOMPARE(imageBytesRef(writing)[255], std::uint8_t{0xB4U});

    // Publishing a pre-stop writer and releasing the retained backing both exercise automatic refill wakes.
    QCOMPARE(worker.publish(writing), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
    retained = {};
    writing = {};
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U;
    }));
    graphics_backend_detail::BrokerBudgetEvent recovery;
    recovery.revision = 1000000U;
    broker.deliverBudgetEventForTesting(recovery);
    const GraphicsClassControlOp marker{256U, 64U, Kind::Raise, 8U};
    QVERIFY(session.submitClassControl({&marker, 1U}) != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 2U; }));
    QCOMPARE(controls.copy().back().outcome, GraphicsClassControlOutcome::Stale);
    QCOMPARE(session.stats().grants, grantsAtStop);
    QCOMPARE(worker.availableCredits(), std::size_t{0U});
    const auto denied = broker.grantWriter(session.peerId(), session.epoch(), 256U, 64U);
    QVERIFY(!denied);
    QCOMPARE(denied.error(), GraphicsLeaseError::Capacity);
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::retirementLetsMoreThanClassLimitShapesDeliver()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({8U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-shapes", 0U, 8U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver frames;
    ClassControlObserver controls;
    auto callbacks = frames.callbacks();
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2301U, producer, {}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;

    const std::size_t shapeCount = kMaxBackingClasses + 2U;
    for (std::size_t index = 0; index < shapeCount; ++index) {
        const std::size_t bytes = 128U + index * 64U;
        const std::size_t alignment = 64U;
        const GraphicsClassControlOp setOp{bytes, alignment, Kind::SetTarget, 1U, 0U};
        const auto setRevision = session.submitClassControl({&setOp, 1U});
        QVERIFY(setRevision != 0U);
        std::vector<GraphicsClassControlResult> results;
        QVERIFY(waitForControlResults(controls, setRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Applied);
        QCOMPARE(results[0].appliedSlots, std::size_t{1U});
        QVERIFY(waitUntil([&] { return worker.availableCreditsFor(bytes, alignment) == 1U; }));

        const std::uint8_t fill = static_cast<std::uint8_t>(index & 0xFFU);
        GraphicsFrame frame = makeFilledImageFrame(*worker.context(), fill, bytes);
        QVERIFY(frame.isValid());
        QCOMPARE(worker.publish(frame), GraphicsPublishResult::Sent);
        QVERIFY(waitUntil([&] { return frames.frameCount() == index + 1U; }));
        {
            std::lock_guard<std::mutex> lock(frames.mutex);
            QCOMPARE(frames.frames.back().bytes, bytes);
            QCOMPARE(frames.frames.back().first, fill);
        }
        frame = {};
        QVERIFY(waitUntil([&] { return session.stats().releases == index + 1U; }));

        const GraphicsClassControlOp stopOp{bytes, alignment, Kind::Deactivate, 0U, 0U};
        const auto stopRevision = session.submitClassControl({&stopOp, 1U});
        QVERIFY(stopRevision != 0U);
        QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Deactivated);
        QVERIFY(waitUntil([&] {
            const auto snapshot = session.classSnapshot(bytes, alignment);
            return snapshot && !snapshot->active && snapshot->allocatedBackings == 0U;
        }));

        const GraphicsClassControlOp retireOp{bytes, alignment, Kind::Retire, 0U, 0U};
        const auto retireRevision = session.submitClassControl({&retireOp, 1U});
        QVERIFY(retireRevision != 0U);
        QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Retired);
        QCOMPARE(results[0].reason, GraphicsClassControlReason::None);
        QVERIFY(!session.classSnapshot(bytes, alignment));
        QCOMPARE(worker.classState(bytes, alignment), GraphicsClassState::NotPrepared);
        QVERIFY(worker.classes().empty());
    }
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::retirementReturnsWriterSlotBudget()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    constexpr std::size_t kSlotsPerShape = 2049U;
    constexpr std::size_t kBudget = 32U * 1024U * 1024U;
    QVERIFY(2U * kSlotsPerShape > kMaxWriterSlots);
    GraphicsEngine engine({kBudget});
    auto producer = engine.registerProducer({"fp-retire-slots", 0U, kBudget}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2302U, producer, {}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;

    for (std::size_t index = 0; index < 2U; ++index) {
        const std::size_t bytes = 64U + index * 64U;
        const std::size_t alignment = 64U;
        const GraphicsClassControlOp setOp{bytes, alignment, Kind::SetTarget, kSlotsPerShape, 0U};
        const auto setRevision = session.submitClassControl({&setOp, 1U});
        QVERIFY(setRevision != 0U);
        std::vector<GraphicsClassControlResult> results;
        QVERIFY(waitForControlResults(controls, setRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Applied);
        QCOMPARE(results[0].appliedSlots, kSlotsPerShape);
        QVERIFY(waitUntil([&] { return worker.availableCreditsFor(bytes, alignment) == kSlotsPerShape; }));
        const auto filled = session.classSnapshot(bytes, alignment);
        QVERIFY(filled);
        QCOMPARE(filled->requestedSlots, kSlotsPerShape);
        QCOMPARE(filled->appliedSlots, kSlotsPerShape);
        QCOMPARE(filled->effectiveSlots, kSlotsPerShape);
        QCOMPARE(filled->allocatedBackings, kSlotsPerShape);

        const GraphicsClassControlOp stopOp{bytes, alignment, Kind::Deactivate, 0U, 0U};
        const auto stopRevision = session.submitClassControl({&stopOp, 1U});
        QVERIFY(stopRevision != 0U);
        QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Deactivated);
        QVERIFY(waitUntil([&] {
            const auto snapshot = session.classSnapshot(bytes, alignment);
            return snapshot && !snapshot->active && snapshot->allocatedBackings == 0U
                && worker.availableCreditsFor(bytes, alignment) == 0U;
        }));

        const GraphicsClassControlOp retireOp{bytes, alignment, Kind::Retire, 0U, 0U};
        const auto retireRevision = session.submitClassControl({&retireOp, 1U});
        QVERIFY(retireRevision != 0U);
        QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
        QCOMPARE(results[0].outcome, Outcome::Retired);
        QCOMPARE(results[0].reason, GraphicsClassControlReason::None);
        QVERIFY(!session.classSnapshot(bytes, alignment));
        QVERIFY(worker.classes().empty());
    }
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::retainedFrameKeepsClassUntilReaderReleases()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({2U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-reader", 0U, 2U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver frames;
    ClassControlObserver controls;
    auto callbacks = frames.callbacks();
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    auto readerInvitation = host.value()->createReaderInvitation(2304U, &error);
    QVERIFY2(readerInvitation != nullptr, error.c_str());
    auto reader = connectPeer(*host.value(), *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);
    auto invitation = host.value()->createProducerInvitation(2303U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));

    GraphicsFrame frame = makeFilledImageFrame(*worker.context(), 0x7EU, 256U);
    QVERIFY(frame.isValid());
    QCOMPARE(worker.publish(frame), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return frames.frameCount() == 1U && readerObserver.frameCount() == 1U; }));
    frame = {};
    QVERIFY(waitUntil([&] { return session.stats().releases == 1U; }));

    const GraphicsClassControlOp stopOp{256U, 64U, Kind::Deactivate, 0U, 0U};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);
    const auto held = session.classSnapshot(256U, 64U);
    QVERIFY(held);
    QVERIFY(!held->active);
    QCOMPARE(held->allocatedBackings, std::size_t{1U});

    const GraphicsClassControlOp retireOp{256U, 64U, Kind::Retire, 0U, 0U};
    const auto retireRevision = session.submitClassControl({&retireOp, 1U});
    QVERIFY(retireRevision != 0U);
    QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Stale);
    QCOMPARE(results[0].reason, GraphicsClassControlReason::InUse);
    QVERIFY(session.classSnapshot(256U, 64U));
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        QCOMPARE(readerObserver.retained.size(), std::size_t{1U});
        const auto& pixels = imageBytesRef(readerObserver.retained[0]);
        QCOMPARE(pixels.size(), std::size_t{256U});
        QCOMPARE(pixels[0], std::uint8_t{0x7EU});
        QCOMPARE(pixels[255], std::uint8_t{0x7EU});
    }
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U;
    }));
    const GraphicsClassControlOp retireAgainOp{256U, 64U, Kind::Retire, 0U, 0U};
    const auto retireAgainRevision = session.submitClassControl({&retireAgainOp, 1U});
    QVERIFY(retireAgainRevision != 0U);
    QVERIFY(waitForControlResults(controls, retireAgainRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Retired);
    QVERIFY(!session.classSnapshot(256U, 64U));
    QVERIFY(!session.hasEnded());
    QVERIFY(!reader.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::tokenCapturedAfterFenceKeepsClassForRetirement()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({2U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-token", 0U, 2U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2305U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));

    const auto cutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(cutoff.has_value());
    const GraphicsClassControlOp stopOp{256U, 64U, Kind::Deactivate, 0U, *cutoff};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U
            && worker.availableCreditsFor(256U, 64U) == 0U;
    }));

    const auto token = worker.captureClassDemand(256U, 64U);
    QVERIFY(token);
    const GraphicsClassControlOp retireOp{256U, 64U, Kind::Retire, 0U, 0U};
    const auto retireRevision = session.submitClassControl({&retireOp, 1U});
    QVERIFY(retireRevision != 0U);
    QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Stale);
    QCOMPARE(results[0].reason, GraphicsClassControlReason::InUse);
    const auto kept = session.classSnapshot(256U, 64U);
    QVERIFY(kept && !kept->active);

    const GraphicsClassControlOp startOp{256U, 64U, Kind::SetTarget, 1U, *cutoff};
    const auto startRevision = session.submitClassControl({&startOp, 1U});
    QVERIFY(startRevision != 0U);
    QVERIFY(waitForControlResults(controls, startRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->active && worker.availableCreditsFor(256U, 64U) == 1U;
    }));
    QCOMPARE(worker.demandClass(token), GraphicsClassDemandStatus::Queued);
    QCOMPARE(worker.waitForCredit(token, std::chrono::steady_clock::now() + graphics_test::hangLimit),
        GraphicsCreditWaitStatus::Ready);
    QVERIFY(waitUntil([&] {
        const auto observation = worker.classDemandObservation(256U, 64U);
        return observation && observation->pendingSequence == 0U && observation->resolvedSequence >= 1U;
    }));
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::oldTokenAfterRetirementCancelsAfterEntryReuse()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({4U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-old-token", 0U, 4U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    std::atomic<unsigned> demands512{0U};
    std::atomic<unsigned> demands1024{0U};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t) {
        if (bytes == 512U) demands512.fetch_add(1U);
        if (bytes == 1024U) demands1024.fetch_add(1U);
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2306U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));

    const auto oldToken = worker.captureClassDemand(256U, 64U);
    QVERIFY(oldToken);
    const auto cutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(cutoff.has_value());
    const GraphicsClassControlOp stopOp{256U, 64U, Kind::Deactivate, 0U, *cutoff};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U
            && worker.availableCreditsFor(256U, 64U) == 0U;
    }));
    const GraphicsClassControlOp retireOp{256U, 64U, Kind::Retire, 0U, 0U};
    const auto retireRevision = session.submitClassControl({&retireOp, 1U});
    QVERIFY(retireRevision != 0U);
    QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Retired);
    QVERIFY(!session.classSnapshot(256U, 64U));
    QVERIFY(worker.classes().empty());

    QCOMPARE(worker.demandClass(oldToken), GraphicsClassDemandStatus::Cancelled);
    QCOMPARE(worker.waitForCredit(oldToken, std::chrono::steady_clock::now() + graphics_test::hangLimit),
        GraphicsCreditWaitStatus::Cancelled);
    worker.signalWarmMiss(oldToken);

    const GraphicsClassControlOp setOp{512U, 64U, Kind::SetTarget, 1U, 0U};
    const auto setRevision = session.submitClassControl({&setOp, 1U});
    QVERIFY(setRevision != 0U);
    QVERIFY(waitForControlResults(controls, setRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QVERIFY(waitUntil([&] {
        return worker.availableCreditsFor(512U, 64U) == 1U && !worker.classes().empty();
    }));
    const auto reused = worker.classDemandObservation(512U, 64U);
    QVERIFY(reused);
    QCOMPARE(reused->pendingSequence, std::uint64_t{0U});
    QCOMPARE(reused->resolvedSequence, std::uint64_t{0U});

    QCOMPARE(worker.demandClass(oldToken), GraphicsClassDemandStatus::Cancelled);
    QCOMPARE(worker.waitForCredit(oldToken, std::chrono::steady_clock::now() + graphics_test::hangLimit),
        GraphicsCreditWaitStatus::Cancelled);
    worker.signalWarmMiss(oldToken);

    const GraphicsClassControlOp markerOp{1024U, 64U, Kind::SetTarget, 1U, 0U};
    const auto markerRevision = session.submitClassControl({&markerOp, 1U});
    QVERIFY(markerRevision != 0U);
    QVERIFY(waitForControlResults(controls, markerRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QVERIFY(worker.demandClass(1024U, 64U));
    QVERIFY(waitUntil([&] { return demands1024.load() >= 1U; }));
    QCOMPARE(demands512.load(), 0U);
    const auto stillNew = worker.classDemandObservation(512U, 64U);
    QVERIFY(stillNew);
    QCOMPARE(stillNew->pendingSequence, std::uint64_t{0U});
    QCOMPARE(stillNew->resolvedSequence, std::uint64_t{0U});
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::waiterBlockedDuringRetirementReturnsCancelled()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({2U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-waiter", 0U, 2U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2307U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));

    const auto firstCutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(firstCutoff.has_value());
    const GraphicsClassControlOp stopOp{256U, 64U, Kind::Deactivate, 0U, *firstCutoff};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U
            && worker.availableCreditsFor(256U, 64U) == 0U;
    }));

    const auto token = worker.captureClassDemand(256U, 64U);
    QVERIFY(token);
    auto waiter = std::async(std::launch::async, [&] {
        return worker.waitForCredit(token, std::chrono::steady_clock::now() + graphics_test::hangLimit);
    });
    QVERIFY(waitUntil([&] {
        const auto observation = worker.classDemandObservation(256U, 64U);
        return observation && observation->pendingSequence == 0U && observation->resolvedSequence == 1U;
    }));
    // Its demand ended without a credit, so the waiter stays until the fence: no schedule lets it return earlier.
    QVERIFY(waiter.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);
    const auto secondCutoff = worker.fenceClassDemand(256U, 64U);
    QCOMPARE(secondCutoff, std::optional<std::uint64_t>{1U});

    const GraphicsClassControlOp retireOp{256U, 64U, Kind::Retire, 0U, 0U};
    const auto retireRevision = session.submitClassControl({&retireOp, 1U});
    QVERIFY(retireRevision != 0U);
    QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Retired);
    QVERIFY(!session.classSnapshot(256U, 64U));
    QVERIFY(waiter.wait_for(graphics_test::hangLimit) == std::future_status::ready);
    QCOMPARE(waiter.get(), GraphicsCreditWaitStatus::Cancelled);
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::setTargetDuringPendingRetirementWinsAndReportsStale()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({2U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-pending-target", 0U, 2U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    ClassControlObserver controls;
    auto callbacks = observer.callbacks();
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2308U, producer, {}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    auto& session = *raw.acc.session;
    std::vector<GraphicsClassControlResult> results;

    const GraphicsClassControlOp stopOp{512U, 64U, Kind::Deactivate, 0U, 0U};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);

    const GraphicsClassControlOp retireOp{512U, 64U, Kind::Retire, 0U, 0U};
    const auto retireRevision = session.submitClassControl({&retireOp, 1U});
    QVERIFY(retireRevision != 0U);
    Ipc::native::IpcChannel::Message message;
    MessageType type{};
    for (;;) {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error),
            Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::ClassRetire) break;
    }
    ClassRetireMessage retireWire;
    QVERIFY(decodeClassRetire(message.payload, &retireWire));
    QCOMPARE(retireWire.bytes, std::uint64_t{512U});
    QCOMPARE(retireWire.alignment, std::uint64_t{64U});
    QCOMPARE(retireWire.revision, retireRevision);
    QVERIFY(controls.forRevision(retireRevision).empty());

    const GraphicsClassControlOp startOp{512U, 64U, Kind::SetTarget, 1U, 0U};
    const auto startRevision = session.submitClassControl({&startOp, 1U});
    QVERIFY(startRevision > retireRevision);
    QVERIFY(waitForControlResults(controls, startRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QVERIFY(controls.forRevision(retireRevision).empty());

    bool sawUpdate = false;
    bool sawGrant = false;
    for (std::size_t received = 0; received < 8U && !(sawUpdate && sawGrant); ++received) {
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error),
            Ipc::native::IpcChannel::ReceiveStatus::Message);
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::ClassUpdate) {
            ClassUpdateMessage update;
            QVERIFY(decodeClassUpdate(message.payload, &update));
            QCOMPARE(update.classes.size(), std::size_t{1U});
            QCOMPARE(update.classes[0].bytes, std::size_t{512U});
            QCOMPARE(update.classes[0].alignment, std::size_t{64U});
            QCOMPARE(update.classes[0].slotCount, std::size_t{1U});
            sawUpdate = true;
        } else if (type == MessageType::Grant) {
            GrantMessage grant;
            QVERIFY(decodeGrant(message.payload, &grant));
            QCOMPARE(grant.classBytes, std::uint64_t{512U});
            QCOMPARE(grant.alignment, std::uint64_t{64U});
            sawGrant = true;
        }
    }
    QVERIFY(sawUpdate);
    QVERIFY(sawGrant);
    QVERIFY(raw.peer.send(encodeClassRetired({512U, 64U, retireRevision, true})));
    QVERIFY(waitForControlResults(controls, retireRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Stale);
    const auto snapshot = session.classSnapshot(512U, 64U);
    QVERIFY(snapshot);
    QVERIFY(snapshot->active);
    QCOMPARE(snapshot->requestedSlots, std::size_t{1U});
    QCOMPARE(snapshot->appliedSlots, std::size_t{1U});
    QCOMPARE(snapshot->effectiveSlots, std::size_t{1U});
    QVERIFY(!session.hasEnded());
}

void GraphicsFramePlaneTests::setTargetDuringPendingRetirementDeliversFromRealPeer()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({2U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retire-target-peer", 0U, 2U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver frames;
    ClassControlObserver controls;
    auto callbacks = frames.callbacks();
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2311U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    auto& worker = *peer.conn.session;
    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));

    const auto cutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(cutoff.has_value());
    const GraphicsClassControlOp stopOp{256U, 64U, Kind::Deactivate, 0U, *cutoff};
    const auto stopRevision = session.submitClassControl({&stopOp, 1U});
    QVERIFY(stopRevision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Deactivated);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->allocatedBackings == 0U && worker.availableCreditsFor(256U, 64U) == 0U;
    }));

    // One batch: the I/O thread applies both operations before it can read the reply of the peer, so the target
    // always arrives while the retirement is pending, and the peer forgets the class before it is declared again.
    const auto freshCutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(freshCutoff.has_value());
    const std::array<GraphicsClassControlOp, 2U> ops{{
        {256U, 64U, Kind::Retire, 0U, 0U},
        {256U, 64U, Kind::SetTarget, 1U, *freshCutoff}}};
    const auto revision = session.submitClassControl({ops.data(), ops.size()});
    QVERIFY(revision != 0U);
    QVERIFY(waitForControlResults(controls, revision, 2U, &results));
    QCOMPARE(results[0].outcome, Outcome::Applied);
    QCOMPARE(results[0].appliedSlots, std::size_t{1U});
    QCOMPARE(results[1].outcome, Outcome::Stale);
    QCOMPARE(results[1].reason, GraphicsClassControlReason::InUse);

    QVERIFY(waitUntil([&] { return worker.availableCreditsFor(256U, 64U) == 1U; }));
    GraphicsFrame frame = makeFilledImageFrame(*worker.context(), 0x5AU, 256U);
    QVERIFY(frame.isValid());
    QCOMPARE(worker.publish(frame), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return frames.frameCount() == 1U; }));
    const auto snapshot = session.classSnapshot(256U, 64U);
    QVERIFY(snapshot);
    QVERIFY(snapshot->active);
    QCOMPARE(snapshot->appliedSlots, std::size_t{1U});
    QVERIFY(!session.hasEnded());
    QVERIFY(!worker.isClosed());
}

void GraphicsFramePlaneTests::activeClassLimitStillRefusesThe257thShape()
{
    using Kind = GraphicsClassControlOp::Kind;
    using Outcome = GraphicsClassControlOutcome;
    GraphicsEngine engine({16U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-active-limit", 0U, 16U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::vector<GraphicsBackingClass> classes;
    classes.reserve(kMaxBackingClasses);
    for (std::size_t index = 1U; index <= kMaxBackingClasses; ++index) {
        classes.push_back({index * 64U, 64U, 1U});
    }
    std::string error;
    auto invitation = host.value()->createProducerInvitation(2309U, producer, classes, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& session = *peer.acc.session;
    const std::size_t beyondBytes = (kMaxBackingClasses + 1U) * 64U;
    const GraphicsClassControlOp setOp{beyondBytes, 64U, Kind::SetTarget, 1U, 0U};
    const auto revision = session.submitClassControl({&setOp, 1U});
    QVERIFY(revision != 0U);
    std::vector<GraphicsClassControlResult> results;
    QVERIFY(waitForControlResults(controls, revision, 1U, &results));
    QCOMPARE(results[0].outcome, Outcome::Partial);
    QCOMPARE(results[0].reason, GraphicsClassControlReason::MetadataLimit);
    QCOMPARE(results[0].appliedSlots, std::size_t{0U});
    QVERIFY(!session.classSnapshot(beyondBytes, 64U));
    QCOMPARE(peer.conn.session->classes().size(), kMaxBackingClasses);
    QVERIFY(!session.hasEnded());
}

void GraphicsFramePlaneTests::classRetireCodecMalformedAndProtocolVersion()
{
    QCOMPARE(kProtocolVersion, std::uint32_t{10U});
    const ClassRetireMessage retire{256U, 64U, 7U};
    const PlaneBytes retireBytes = encodeClassRetire(retire);
    QVERIFY(!retireBytes.empty());
    ClassRetireMessage decodedRetire;
    QVERIFY(decodeClassRetire(retireBytes, &decodedRetire));
    QCOMPARE(decodedRetire.bytes, retire.bytes);
    QCOMPARE(decodedRetire.alignment, retire.alignment);
    QCOMPARE(decodedRetire.revision, retire.revision);
    for (std::size_t cut = 0U; cut < retireBytes.size(); ++cut) {
        ClassRetireMessage truncated;
        QVERIFY(!decodeClassRetire(PlaneBytesView(retireBytes.data(), cut), &truncated));
    }
    std::string trailing = retireBytes;
    trailing.push_back('\0');
    QVERIFY(!decodeClassRetire(trailing, &decodedRetire));
    QVERIFY(!decodeClassRetire(encodeClassRetire({0U, 64U, 7U}), &decodedRetire));
    QVERIFY(!decodeClassRetire(encodeClassRetire({256U, 48U, 7U}), &decodedRetire));
    QVERIFY(!decodeClassRetire(encodeClassRetire({256U, 64U, 0U}), &decodedRetire));
    QVERIFY(!decodeClassRetire(encodeClassRetired({256U, 64U, 7U, true}), &decodedRetire));

    const ClassRetiredMessage retired{512U, 64U, 9U, true};
    const PlaneBytes retiredBytes = encodeClassRetired(retired);
    ClassRetiredMessage decodedRetired;
    QVERIFY(decodeClassRetired(retiredBytes, &decodedRetired));
    QCOMPARE(decodedRetired.bytes, retired.bytes);
    QCOMPARE(decodedRetired.alignment, retired.alignment);
    QCOMPARE(decodedRetired.revision, retired.revision);
    QCOMPARE(decodedRetired.forgotten, retired.forgotten);
    const ClassRetiredMessage kept{512U, 64U, 10U, false};
    QVERIFY(decodeClassRetired(encodeClassRetired(kept), &decodedRetired));
    QCOMPARE(decodedRetired.forgotten, false);
    std::string inlineRetired(29U, '\0');
    const std::size_t inlineBytes = encodeClassRetiredInline(
        inlineRetired.data(), retired.bytes, retired.alignment, retired.revision, retired.forgotten);
    QCOMPARE(inlineBytes, std::size_t{29U});
    QCOMPARE(inlineRetired, retiredBytes);
    for (std::size_t cut = 0U; cut < retiredBytes.size(); ++cut) {
        ClassRetiredMessage truncated;
        QVERIFY(!decodeClassRetired(PlaneBytesView(retiredBytes.data(), cut), &truncated));
    }
    std::string retiredTrailing = retiredBytes;
    retiredTrailing.push_back('\0');
    QVERIFY(!decodeClassRetired(retiredTrailing, &decodedRetired));
    std::string badForgotten = retiredBytes;
    badForgotten[28] = 2;
    QVERIFY(!decodeClassRetired(badForgotten, &decodedRetired));
    QVERIFY(!decodeClassRetired(encodeClassRetired({0U, 64U, 9U, true}), &decodedRetired));
    QVERIFY(!decodeClassRetired(encodeClassRetired({512U, 48U, 9U, true}), &decodedRetired));
    QVERIFY(!decodeClassRetired(encodeClassRetired({512U, 64U, 0U, true}), &decodedRetired));
    QVERIFY(!decodeClassRetired(encodeClassRetire({512U, 64U, 9U}), &decodedRetired));
}

void GraphicsFramePlaneTests::classRetiredProtocolErrors()
{
    using Kind = GraphicsClassControlOp::Kind;
    // An unsolicited ClassRetired is a protocol error.
    {
        GraphicsEngine engine({1024U * 1024U});
        auto producer = engine.registerProducer({"fp-retired-unexpected", 0U, 1024U * 1024U}).value();
        GraphicsSharedBroker broker(engine);
        HostObserver observer;
        auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
        QVERIFY(host.hasValue());
        std::string error;
        auto invitation = host.value()->createProducerInvitation(2310U, producer, {}, &error);
        QVERIFY2(invitation != nullptr, error.c_str());
        auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
        QVERIFY(raw.ok);
        QVERIFY(raw.peer.send(encodeClassRetired({256U, 64U, 1U, true})));
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, raw.acc.session->peerId());
        QVERIFY(ended);
        QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(ended->protocolError, GraphicsProtocolError::MalformedMessage);
    }
    // A reply with another revision than the pending retirement is a protocol error.
    {
        GraphicsEngine engine({1024U * 1024U});
        auto producer = engine.registerProducer({"fp-retired-mismatch", 0U, 1024U * 1024U}).value();
        GraphicsSharedBroker broker(engine);
        HostObserver observer;
        ClassControlObserver controls;
        auto callbacks = observer.callbacks();
        callbacks.onClassControl = [&](const GraphicsClassControlResult& result) { controls.add(result); };
        auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
        QVERIFY(host.hasValue());
        std::string error;
        auto invitation = host.value()->createProducerInvitation(2311U, producer, {}, &error);
        QVERIFY2(invitation != nullptr, error.c_str());
        auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
        QVERIFY(raw.ok);
        auto& session = *raw.acc.session;
        const GraphicsClassControlOp stopOp{512U, 64U, Kind::Deactivate, 0U, 0U};
        const auto stopRevision = session.submitClassControl({&stopOp, 1U});
        QVERIFY(stopRevision != 0U);
        std::vector<GraphicsClassControlResult> results;
        QVERIFY(waitForControlResults(controls, stopRevision, 1U, &results));
        QCOMPARE(results[0].outcome, GraphicsClassControlOutcome::Deactivated);
        const GraphicsClassControlOp retireOp{512U, 64U, Kind::Retire, 0U, 0U};
        const auto retireRevision = session.submitClassControl({&retireOp, 1U});
        QVERIFY(retireRevision != 0U);
        Ipc::native::IpcChannel::Message message;
        MessageType type{};
        for (;;) {
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error),
                Ipc::native::IpcChannel::ReceiveStatus::Message);
            QVERIFY(peekMessageType(message.payload, &type));
            if (type == MessageType::ClassRetire) break;
        }
        ClassRetireMessage retireWire;
        QVERIFY(decodeClassRetire(message.payload, &retireWire));
        QVERIFY(raw.peer.send(encodeClassRetired(
            {retireWire.bytes, retireWire.alignment, retireWire.revision + 1U, true})));
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, session.peerId());
        QVERIFY(ended);
        QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(ended->protocolError, GraphicsProtocolError::MalformedMessage);
    }
    // A malformed ClassRetire is a protocol error on the producer.
    {
        RawHostPeer raw;
        QVERIFY(raw.connect());
        std::string error;
        QVERIFY(raw.channel->send(encodeClassRetire({0U, 64U, 1U}), &error));
        QVERIFY(waitUntil([&] {
            std::lock_guard<std::mutex> lock(raw.mutex);
            return raw.ended.has_value();
        }));
        std::lock_guard<std::mutex> lock(raw.mutex);
        QCOMPARE(raw.ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(raw.ended->protocolError, GraphicsProtocolError::MalformedMessage);
    }
}

void GraphicsFramePlaneTests::coldAdmissionFenceCancelsPausedCall()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires the cold demand admission gate");
#else
    using Kind = GraphicsClassControlOp::Kind;
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"paused-cold-admission", 0U}).value();
    GraphicsSharedBroker broker(engine);
    std::atomic<unsigned> demands{0U};
    std::atomic<bool> markerReceived{false};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, const std::size_t bytes, std::size_t) {
        if (bytes == 256U) ++demands;
        if (bytes == 512U) markerReceived.store(true);
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    auto invitation = host.value()->createProducerInvitation(1743U, producer, {{256U, 64U, 1U}});
    QVERIFY(invitation);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto& worker = *peer.conn.session;
    auto& session = *peer.acc.session;
    QVERIFY(waitUntil([&] { return worker.availableCredits() == 1U; }));
    auto oldWriting = makeFilledImageFrame(*worker.context(), 0x11U);
    QVERIFY(oldWriting.isValid());
    const auto oldToken = worker.captureClassDemand(256U, 64U);
    QVERIFY(oldToken);
    std::atomic<bool> cancel{false};
    GraphicsFramePlaneTestProbe::coldDemandEntered.store(false);
    GraphicsFramePlaneTestProbe::coldDemandGate.store(true);
    auto oldCall = std::async(std::launch::async, [&] {
        return worker.waitForCredit(oldToken, std::chrono::steady_clock::now() + graphics_test::hangLimit, &cancel);
    });
    const auto releaseGate = qScopeGuard([] { GraphicsFramePlaneTestProbe::coldDemandGate.store(false); });
    QVERIFY(waitUntil([] { return GraphicsFramePlaneTestProbe::coldDemandEntered.load(); }));

    cancel.store(true);
    const auto cutoff = worker.fenceClassDemand(256U, 64U);
    QVERIFY(cutoff);
    QCOMPARE(*cutoff, std::uint64_t{0U});
    const GraphicsClassControlOp stop{256U, 64U, Kind::Deactivate, 0U, *cutoff};
    const auto stopRevision = session.submitClassControl({&stop, 1U});
    QVERIFY(stopRevision != 0U);
    const GraphicsClassControlOp start{256U, 64U, Kind::SetTarget, 2U, *cutoff};
    const auto revision = session.submitClassControl({&start, 1U});
    QVERIFY(revision > stopRevision);
    QVERIFY(waitUntil([&] {
        const auto snapshot = session.classSnapshot(256U, 64U);
        return snapshot && snapshot->controlRevision == revision && snapshot->active && snapshot->appliedSlots == 2U
            && worker.availableCredits() == 1U;
    }));
    GraphicsFramePlaneTestProbe::coldDemandGate.store(false);
    QCOMPARE(oldCall.get(), GraphicsCreditWaitStatus::Cancelled);
    QCOMPARE(worker.demandClass(oldToken), GraphicsClassDemandStatus::Cancelled);
    // A marker demand crosses the same FIFO. It prevents a second fence from masking an old queued issuance.
    QVERIFY(worker.demandClass(512U, 64U));
    QVERIFY(waitUntil([&] { return markerReceived.load(); }));
    const auto after = worker.fenceClassDemand(256U, 64U);
    QCOMPARE(after, std::optional<std::uint64_t>{*cutoff + 1U});
    QCOMPARE(demands.load(), 0U);

    auto newWriting = makeFilledImageFrame(*worker.context(), 0x22U);
    QVERIFY(newWriting.isValid());
    const auto newToken = worker.captureClassDemand(256U, 64U);
    QCOMPARE(worker.waitForCredit(newToken, std::chrono::steady_clock::now() + graphics_test::hangLimit),
        GraphicsCreditWaitStatus::Ready);
    QCOMPARE(demands.load(), 1U);
#endif
}

void GraphicsFramePlaneTests::warmMissSignalCoalescesWithoutLockOrAllocation()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires the allocation counter and class lock gate");
#else
    RawHostPeer raw;
    QVERIFY(raw.connect());
    std::string error;
    QVERIFY(raw.channel->send(encodeClassUpdate({{{4096U, 64U, 1U}}}), &error));
    auto& worker = *raw.peer.session;
    QVERIFY(waitUntil([&] { return worker.classState(4096U, 64U) == GraphicsClassState::Cold; }));
    const auto token = worker.captureClassDemand(4096U, 64U);
    QVERIFY(token);
    const auto missed = worker.tryBeginFrame(4096U);
    QVERIFY(!missed);
    QCOMPARE(missed.error(), GraphicsFrameError::NoReadyCredit);
    GraphicsFramePlaneTestProbe::demandScanEntered.store(false);
    GraphicsFramePlaneTestProbe::demandScanGate.store(true);

    // Wake the peer so its I/O thread holds the same class lock as cold demand admission.
    auto gate = qScopeGuard([] { GraphicsFramePlaneTestProbe::demandScanGate.store(false); });
    QVERIFY(worker.fenceClassDemand(8192U, 64U));
    QVERIFY(waitUntil([] { return GraphicsFramePlaneTestProbe::demandScanEntered.load(); }));
    auto signalResult = std::async(std::launch::async, [&] {
        framePlaneNewCount = 0U;
        countFramePlaneNew = true;
        for (unsigned i = 0U; i < 2000U; ++i) worker.signalWarmMiss(token);
        countFramePlaneNew = false;
        return framePlaneNewCount;
    });
    const bool lockIndependent = signalResult.wait_for(graphics_test::hangLimit) == std::future_status::ready;
    GraphicsFramePlaneTestProbe::demandScanGate.store(false);
    QVERIFY(lockIndependent);
    QCOMPARE(signalResult.get(), std::size_t{0U});

    Ipc::native::IpcChannel::Message message;
    ClassDemandMessage demand;
    const auto readDemand = [&] {
        return raw.channel->receive(&message, graphics_test::hangLimitMs, &error) == Ipc::native::IpcChannel::ReceiveStatus::Message
            && decodeClassDemand(message.payload, &demand);
    };
    QVERIFY(readDemand());
    QCOMPARE(demand.sequence, std::uint64_t{1U});
    const auto firstRead = std::chrono::steady_clock::now();
    QVERIFY(raw.channel->send(encodeClassDemandResult({4096U, 64U, 1U, ClassDemandOutcome::Capacity}), &error));
    for (unsigned i = 0U; i < 2000U; ++i) worker.signalWarmMiss(token);
    QVERIFY(readDemand());
    // Use a lower bound with transport/scheduling slack. A fast reply must not start a per-frame demand loop.
    QVERIFY(std::chrono::steady_clock::now() - firstRead >= std::chrono::milliseconds(200));
    QCOMPARE(demand.sequence, std::uint64_t{2U});
    worker.signalWarmMiss(token);
    const auto cutoff = worker.fenceClassDemand(4096U, 64U);
    QVERIFY(cutoff);
    QCOMPARE(*cutoff, std::uint64_t{2U});
    worker.signalWarmMiss(token);
    QVERIFY(raw.channel->send(encodeClassDemandResult({4096U, 64U, 2U, ClassDemandOutcome::Capacity}), &error));

    // A different class still progresses, and seeing its exact next sequence also proves the old signal was cleared.
    const auto other = worker.captureClassDemand(8192U, 64U);
    QCOMPARE(worker.demandClass(other), GraphicsClassDemandStatus::Queued);
    QVERIFY(readDemand());
    QCOMPARE(demand.bytes, std::uint64_t{8192U});
    QCOMPARE(demand.sequence, std::uint64_t{3U});
    QCOMPARE(raw.channel->receive(&message, 300, &error), Ipc::native::IpcChannel::ReceiveStatus::Timeout);
#endif
}

void GraphicsFramePlaneTests::peerRejectsUnexpectedDemandResults()
{
    for (const bool duplicate : {false, true}) {
        RawHostPeer raw;
        QVERIFY(raw.connect());
        std::string error;
        ClassDemandResultMessage result{4096U, 64U, 1U, ClassDemandOutcome::Capacity};
        if (duplicate) {
            QVERIFY(raw.peer.session->demandClass(4096U, 64U));
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            ClassDemandMessage demand;
            QVERIFY(decodeClassDemand(message.payload, &demand));
            result.sequence = demand.sequence;
            QVERIFY(raw.channel->send(encodeClassDemandResult(result), &error));
            QVERIFY(waitUntil([&] { return raw.peer.session->classState(4096U, 64U) == GraphicsClassState::NotPrepared; }));
        }
        QVERIFY(raw.channel->send(encodeClassDemandResult(result), &error));
        QVERIFY(waitUntil([&] { std::lock_guard<std::mutex> lock(raw.mutex); return raw.ended.has_value(); }));
        std::lock_guard<std::mutex> lock(raw.mutex);
        QCOMPARE(raw.ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(raw.ended->protocolError, GraphicsProtocolError::MalformedMessage);
    }
}

void GraphicsFramePlaneTests::unrelatedClassUpdateKeepsDemandPending()
{
    RawHostPeer raw;
    QVERIFY(raw.connect());
    std::string error;
    QVERIFY(raw.peer.session->demandClass(4096U, 64U));
    Ipc::native::IpcChannel::Message message;
    QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
    ClassDemandMessage demand;
    QVERIFY(decodeClassDemand(message.payload, &demand));
    const auto pending = raw.peer.session->classDemandObservation(4096U, 64U);
    QVERIFY(pending);
    QCOMPARE(pending->pendingSequence, demand.sequence);
    QCOMPARE(pending->resolvedSequence, std::uint64_t{0U});
    QVERIFY(!pending->resolvedOutcome);
    QVERIFY(!raw.peer.session->classDemandObservation(1024U, 64U));
    QVERIFY(raw.channel->send(encodeClassUpdate(ClassUpdateMessage{{{2048U, 64U, 1U}}}), &error));
    QVERIFY(waitUntil([&] { return raw.peer.session->classState(2048U, 64U) == GraphicsClassState::Cold; }));
    QCOMPARE(raw.peer.session->classState(4096U, 64U), GraphicsClassState::Demanded);
    QVERIFY(raw.channel->send(encodeClassDemandResult({4096U, 64U, demand.sequence, ClassDemandOutcome::Capacity}), &error));
    QVERIFY(waitUntil([&] { return raw.peer.session->classState(4096U, 64U) == GraphicsClassState::NotPrepared; }));
    const auto resolved = raw.peer.session->classDemandObservation(4096U, 64U);
    QVERIFY(resolved);
    QCOMPARE(resolved->pendingSequence, std::uint64_t{0U});
    QCOMPARE(resolved->resolvedSequence, demand.sequence);
    QCOMPARE(resolved->resolvedOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    QVERIFY(!raw.peer.session->isClosed());
}

void GraphicsFramePlaneTests::retryEligibleSessionCloseRecovery()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"closed-retry", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1470U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    {
        const graphics_backend_testing::ScopedSharedClassFailure failure(4096U);
        QVERIFY(raw.peer.send(encodeClassDemand({4096U, 64U, 1U})));
        Ipc::native::IpcChannel::Message message;
        ClassDemandResultMessage result;
        do {
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        } while (!decodeClassDemandResult(message.payload, &result));
        QCOMPARE(result.outcome, ClassDemandOutcome::PlatformAllocation);
        session->close();
        QVERIFY(waitUntil([&] { return session->hasEnded(); }));
    }
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    auto nextInvitation = host.value()->createProducerInvitation(1471U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(nextInvitation != nullptr);
    auto next = connectPeer(*host.value(), *nextInvitation, GraphicsPeerRole::Producer);
    QVERIFY(next.acc && next.conn);
    QVERIFY(waitUntil([&] { return next.conn.session->availableCreditsFor(256U, 64U) == 1U; }));
}

void GraphicsFramePlaneTests::budgetRecoveryAfterSessionClose()
{
    GraphicsEngine engine({256U});
    auto producer = engine.registerProducer({"fp-closed-recovery", 0U, 256U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1305U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 1U; }));
    GraphicsFrame held = makeFilledImageFrame(*peer.conn.session->context(), 0x62U);
    QVERIFY(held.isValid());
    QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(100)), GraphicsCreditWaitStatus::Timeout);
    peer.acc.session->close();
    QVERIFY(waitUntil([&] { return peer.acc.session->hasEnded(); }));
    held = {};
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return peer.conn.session->isClosed(); }));
}

void GraphicsFramePlaneTests::pressurePreservesReservedWriterUntilPublish()
{
    GraphicsEngine engine({512U});
    auto producer = engine.registerProducer({"fp-pressure-reserved", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1304U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 2U; }));
    GraphicsFrame held = makeFilledImageFrame(*peer.conn.session->context(), 0x61U);
    QVERIFY(held.isValid());
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return peer.conn.session->stats().reclaims > 0U && peer.conn.session->availableCredits() == 0U; }));
    QCOMPARE(peer.conn.session->publish(held), GraphicsPublishResult::Sent);
    held = {};
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U && peer.acc.session->stats().releases >= 1U; }));
    QTest::qWait(300);
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{0U});
}

void GraphicsFramePlaneTests::idleCapacityDoesNotEndBudgetPressure()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-pressure-holder", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-pressure-idle", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    auto readerInvitation = host.value()->createReaderInvitation(1301U, &error);
    QVERIFY(readerInvitation != nullptr);
    auto reader = connectPeer(*host.value(), *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);
    auto invA = host.value()->createProducerInvitation(1302U, producerA, {{256U, 64U, 1U}}, &error);
    QVERIFY(invA != nullptr);
    auto a = connectPeer(*host.value(), *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x51U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U && a.acc.session->stats().releases == 1U; }));
    auto invB = host.value()->createProducerInvitation(1303U, producerB, {{256U, 64U, 1U}}, &error);
    QVERIFY(invB != nullptr);
    auto b = connectPeer(*host.value(), *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return b.conn.session->stats().reclaims > 0U && b.conn.session->availableCredits() == 0U; }));
    { std::lock_guard<std::mutex> lock(readerObserver.mutex); readerObserver.retained.clear(); }
    QVERIFY(waitUntil([&] { return reader.acc.session->stats().releases == 1U; }));
    QTest::qWait(300);
    QCOMPARE(b.conn.session->availableCredits(), std::size_t{0U});
    event.revision++;
    event.reclaimNeeded = false;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
}

void GraphicsFramePlaneTests::budgetPressureReclaimsAndRecoveryRefills()
{
    GraphicsEngine engine({1024U});
    auto producer = engine.registerProducer({"fp-budget-event", 0U, 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(101U, producer, {{256U, 64U, 2U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 2U; }));

    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return peer.conn.session->stats().reclaims > 0U; }));
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 0U; }));
    QTest::qWait(300);
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{0U});

    event.revision++;
    event.reclaimNeeded = false;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 2U; }));
}

void GraphicsFramePlaneTests::pressureFreesReturnedIdleBackings()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-pressure-free", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    // The class holds its target (4 of 4), so lowering targets alone would free nothing.
    auto invitation = host.value()->createProducerInvitation(1480U, producer, {{256U, 64U, 4U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 4U; }));
    GraphicsFrame held = makeFilledImageFrame(*peer.conn.session->context(), 0x62U);
    QVERIFY(held.isValid());
    QCOMPARE(engine.stats().managedBytes, std::size_t{4U * 256U});

    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    broker.deliverBudgetEventForTesting(event);
    // The three idle credits come back through Reclaim and their memory is freed; the reserved writer is kept.
    QVERIFY(waitUntil([&] { return engine.stats().managedBytes == 256U; }));
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{3U * 256U});
    QVERIFY(!peer.acc.session->hasEnded());
    QCOMPARE(peer.conn.session->publish(held), GraphicsPublishResult::Sent);
    held = {};
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    // Once the published frame is released under pressure, its backing is freed too.
    QVERIFY(waitUntil([&] { return engine.stats().managedBytes == 0U; }));

    event.revision++;
    event.reclaimNeeded = false;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 4U; }));
    QVERIFY(!peer.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::pressureRetireBoundedByEventTarget()
{
    // A pressure event carrying a 1024 target bounds broker retire by bytes: with 2048 of
    // idle charge only the 1024 excess is freed, and a second call at the target frees
    // nothing. The old keep=0 retire freed every idle backing.
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-pressure-target", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    QVERIFY(broker.registerPeer(101U, 1U, producer, {{256U, 64U, 8U}}).hasValue());
    std::vector<GraphicsWriterGrant> grants;
    for (unsigned int i = 0U; i < 8U; ++i) {
        auto grant = broker.grantWriter(101U, 1U, 256U, 64U);
        QVERIFY(grant.hasValue());
        grants.push_back(grant.value());
    }
    QCOMPARE(engine.stats().managedBytes, std::size_t{2048U});

    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.reclaimNeeded = true;
    event.reclaimTarget = 1024U;
    event.reclaimExcess = 1024U;
    broker.deliverBudgetEventForTesting(event);
    QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{1024U});
    QCOMPARE(broker.reclaimExcessBytes(), std::size_t{1024U});

    // Still in use: nothing frees, everything stays pending for a later call.
    const auto inUse = broker.retireExcessBackings(101U, 1U, true);
    QVERIFY(inUse.hasValue());
    QCOMPARE(inUse.value().retiredBackings, std::size_t{0U});
    QCOMPARE(inUse.value().pendingExcess, std::size_t{8U});

    for (const auto& grant : grants)
        QVERIFY(broker.releaseLease(grant.leaseId, grant.generation, 101U, 1U).hasValue());
    QCOMPARE(engine.stats().managedBytes, std::size_t{2048U});
    QCOMPARE(engine.stats().idleBytes, std::size_t{2048U});

    const auto retired = broker.retireExcessBackings(101U, 1U, true);
    QVERIFY(retired.hasValue());
    QCOMPARE(retired.value().retiredBackings, std::size_t{4U});
    QCOMPARE(retired.value().retiredBytes, std::size_t{1024U});
    QCOMPARE(retired.value().pendingExcess, std::size_t{0U});
    QCOMPARE(engine.stats().managedBytes, std::size_t{1024U});
    QCOMPARE(broker.classBackingCount(101U, 1U, 256U, 64U), std::size_t{4U});
    QCOMPARE(broker.reclaimExcessBytes(), std::size_t{0U});

    const auto again = broker.retireExcessBackings(101U, 1U, true);
    QVERIFY(again.hasValue());
    QCOMPARE(again.value().retiredBackings, std::size_t{0U});
    QCOMPARE(engine.stats().managedBytes, std::size_t{1024U});
}

void GraphicsFramePlaneTests::floorCriticalReclaimsOnlyAboveFloor()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    // Floor 1024, eight 256-byte credits charge 2048 with the sampled room exactly spent.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-critical-reclaim", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1601U, producer, {{256U, 64U, 8U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 8U; }));
    QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});

    // Critical closes above-floor admission, so reclaim is raised down to the floor:
    // reclaim 1024 of excess. Four credits (the at-floor half) are neither reclaimed
    // nor freed, and refill above the floor stays refused while Critical persists.
    // (Under Critical, idle retention is closed, so returned broker blocks may be freed
    // directly by the arena instead of through the host retire path; the deterministic
    // invariants are the settled charge, the remaining credits and the one Reclaim.)
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8, MemoryPressure::Critical),
                                        BudgetClock::now());
    QVERIFY(waitUntil([&] {
        return peer.conn.session->availableCredits() == 4U && engine->stats().managedBytes == 1024U;
    }));
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{1U});
    QTest::qWait(300);
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{4U});
    QCOMPARE(engine->stats().managedBytes, std::size_t{1024U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{1U});
}

void GraphicsFramePlaneTests::floorWarningCoveringDoesNotReclaim()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    // Floor 1024, eight 256-byte credits charge 2048 with the sampled room exactly spent.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-warning-covering", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1604U, producer, {{256U, 64U, 8U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 8U; }));
    QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});
    const auto footprint = engine->stats().commitmentBytes;

    // Warning with an open, covering sample and charge == B: the state still admits the
    // current obligations, so no Reclaim is sent and nothing is retired or freed.
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(footprint, MemoryPressure::Warning),
                                        BudgetClock::now());
    QCOMPARE(engine->stats().globalBudgetBytes, std::size_t{2048U});
    QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{2048U});
    QCOMPARE(broker.reclaimExcessBytes(), std::size_t{0U});
    QTest::qWait(300);
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{8U});
    QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});
    QCOMPARE(peer.acc.session->stats().retiredCredits, std::uint64_t{0U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{0U});
    QCOMPARE(peer.acc.session->stats().reclaims, std::uint64_t{0U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::floorWarningRepeatedDropsDoNotChurn()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    // Floor 1024, eight 256-byte credits charge 2048 with the sampled room exactly spent.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-warning-drops", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1605U, producer, {{256U, 64U, 8U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 8U; }));
    QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});
    const auto footprint = engine->stats().commitmentBytes;

    // Repeated Warning samples: the frozen ceiling drops step by step toward the charge
    // (each sample still covers it), so no sample reclaims and nothing churns.
    auto previousBudget = engine->stats().globalBudgetBytes;
    for (const std::size_t extra : {8192U, 4096U, 0U}) {
        SharedArenaAccess::sampleForTesting(
            *engine, floorTestBudget(footprint + extra, MemoryPressure::Warning), BudgetClock::now());
        const auto budget = engine->stats().globalBudgetBytes;
        QVERIFY(budget < previousBudget);
        QVERIFY(budget >= 2048U);
        QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{budget});
        QCOMPARE(broker.reclaimExcessBytes(), std::size_t{0U});
        previousBudget = budget;
        QTest::qWait(100);
        QCOMPARE(peer.conn.session->availableCredits(), std::size_t{8U});
        QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});
        QCOMPARE(peer.acc.session->stats().retiredCredits, std::uint64_t{0U});
        QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{0U});
    }
    QCOMPARE(previousBudget, std::size_t{2048U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{0U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::floorWarningCeilingBelowChargeReclaimsToBudget()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    // Floor 1024, eight 256-byte credits charge 2048. The host I/O thread is parked in the
    // frame callback below while the staging samples are applied, so it cannot reclaim to
    // the floor on the staging sample before the covering Warning sample lands.
    struct FrameLatch final
    {
        std::atomic<bool> entered{false};
        std::atomic<bool> release{false};
        std::atomic<bool> armed{true};
    };
    const auto latch = std::make_shared<FrameLatch>();
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-warning-budget", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto callbacks = observer.callbacks();
    callbacks.onFrame = [latch](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView) {
        if (latch->armed.exchange(false, std::memory_order_acq_rel)) {
            latch->entered.store(true, std::memory_order_release);
            for (int i = 0; i < 30000 && !latch->release.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    auto host = GraphicsFramePlaneHost::create(broker, callbacks);
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1606U, producer, {{256U, 64U, 8U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 8U; }));
    QCOMPARE(engine->stats().managedBytes, std::size_t{2048U});
    const auto footprint = engine->stats().commitmentBytes;
    QVERIFY(footprint > 512U);

    // Park the host I/O thread by publishing one frame (uses one of the eight credits).
    GraphicsFrame held = makeFilledImageFrame(*peer.conn.session->context(), 0x63U);
    QVERIFY(held.isValid());
    QCOMPARE(peer.conn.session->publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return latch->entered.load(std::memory_order_acquire); }));

    // Stage a raw ceiling of 1536 below the charge: a Normal sample 512 bytes short of the
    // footprint no longer covers, so the target is the floor at this moment, but every
    // backing is granted and the parked host cannot reclaim yet.
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(footprint - 512U), BudgetClock::now());
    QCOMPARE(engine->stats().globalBudgetBytes, std::size_t{1536U});
    QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{1024U});

    // A covering Warning sample freezes the ceiling at 1536: admission stays open and the
    // sample covers, but charge 2048 exceeds B=1536, so reclaim targets B, not the floor.
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(footprint, MemoryPressure::Warning),
                                        BudgetClock::now());
    QCOMPARE(engine->stats().globalBudgetBytes, std::size_t{1536U});
    QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{1536U});
    QCOMPARE(broker.reclaimExcessBytes(), std::size_t{512U});
    latch->release.store(true, std::memory_order_release);

    // Only the 512 excess above B is reclaimed and freed; the host settles at B with six
    // backings left, one still held by the parked frame, so five credits are available.
    QVERIFY(waitUntil([&] {
        return peer.acc.session->stats().retiredCredits == 2U && engine->stats().managedBytes == 1536U;
    }));
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{5U});
    QCOMPARE(peer.acc.session->stats().retiredCredits, std::uint64_t{2U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{512U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{1U});
    QVERIFY(broker.reclaimTargetBytes() == std::optional<std::size_t>{1536U});
    QCOMPARE(broker.reclaimExcessBytes(), std::size_t{0U});

    // Settled at B: further covering Warning samples reclaim nothing and churn nothing.
    const auto settledFootprint = engine->stats().commitmentBytes;
    for (unsigned int i = 0U; i < 3U; ++i) {
        SharedArenaAccess::sampleForTesting(
            *engine, floorTestBudget(settledFootprint, MemoryPressure::Warning), BudgetClock::now());
        QTest::qWait(100);
    }
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{5U});
    QCOMPARE(engine->stats().managedBytes, std::size_t{1536U});
    QCOMPARE(peer.acc.session->stats().retiredCredits, std::uint64_t{2U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{512U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{1U});
    held = {};
}

void GraphicsFramePlaneTests::floorRefillUnderCriticalAfterSettling()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room8 = 8U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-critical", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1602U, producer, {{256U, 64U, 8U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 8U; }));

    // Critical settles at the floor (2048 -> 1024); pressure clears without a recovery sample.
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8, MemoryPressure::Critical),
                                        BudgetClock::now());
    QVERIFY(waitUntil([&] {
        return peer.conn.session->availableCredits() == 4U && engine->stats().managedBytes == 1024U;
    }));

    // Shrink to two credits, then a Critical sample at charge 512 (below the floor):
    // nothing is reclaimed or freed for pressure. (As in the Critical reclaim test above,
    // frees under Critical may bypass the host retire counter, so the settled charge and
    // credits are the invariants here.)
    const GraphicsBackingClass lowered{256U, 64U, 2U};
    QVERIFY(peer.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    QVERIFY(waitUntil([&] {
        return peer.conn.session->availableCredits() == 2U && engine->stats().managedBytes == 512U;
    }));
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room8, MemoryPressure::Critical),
                                        BudgetClock::now());
    QTest::qWait(300);
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{2U});
    QCOMPARE(engine->stats().managedBytes, std::size_t{512U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{2U});

    // Refill to the floor still works under the Critical sample (Fixed semantics):
    // pressure settled at the floor and never re-armed below it.
    const GraphicsBackingClass raised{256U, 64U, 4U};
    QVERIFY(peer.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&raised, 1U)));
    QVERIFY(waitUntil([&] {
        return peer.conn.session->availableCredits() == 4U && engine->stats().managedBytes == 1024U;
    }));
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{2U});
}

void GraphicsFramePlaneTests::steadyWarningAtFloorDoesNotChurn()
{
    if (GraphicsEngine::adaptiveSupport() == GraphicsEngine::AdaptiveSupport::Unsupported)
        QSKIP("Adaptive shared provisioning is unsupported on this platform");
    using graphics_backend_detail::BudgetClock;
    using graphics_backend_detail::MemoryPressure;
    using graphics_backend_detail::SharedArenaAccess;

    // Four credits charge exactly the 1024 floor with the sampled room spent.
    auto engine = SharedArenaAccess::createSampledTestEngine(1024U);
    QVERIFY(engine);
    const std::size_t room4 = 4U * GraphicsEngineTest::memoryPageSize();
    SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room4), BudgetClock::now());
    auto producer = engine->registerProducer({"fp-floor-steady", 0U}).value();
    GraphicsSharedBroker broker(*engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1603U, producer, {{256U, 64U, 4U}}, &error);
    QVERIFY2(invitation != nullptr, error.c_str());
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 4U; }));
    QCOMPARE(engine->stats().managedBytes, std::size_t{1024U});

    // Steady Warning samples at the floor raise no reclaim, and raising the target
    // above the floor is refused by admission without re-arming reclaim: no retire
    // or regrant churn over several samples.
    for (unsigned int i = 0U; i < 3U; ++i) {
        SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room4, MemoryPressure::Warning),
                                            BudgetClock::now());
        QTest::qWait(100);
    }
    const GraphicsBackingClass raised{256U, 64U, 8U};
    QVERIFY(peer.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&raised, 1U)));
    for (unsigned int i = 0U; i < 3U; ++i) {
        SharedArenaAccess::sampleForTesting(*engine, floorTestBudget(room4, MemoryPressure::Warning),
                                            BudgetClock::now());
        QTest::qWait(100);
    }
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{4U});
    QCOMPARE(engine->stats().managedBytes, std::size_t{1024U});
    QCOMPARE(peer.acc.session->stats().retiredCredits, std::uint64_t{0U});
    QCOMPARE(peer.acc.session->stats().retiredBytes, std::uint64_t{0U});
    QCOMPARE(peer.acc.session->stats().reclaims, std::uint64_t{0U});
    QCOMPARE(peer.conn.session->stats().reclaims, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::largeDeclarationWithoutGrantsAllocatesLittle()
{
    // The budget holds one backing, so a large declaration on top of it grants nothing more.
    GraphicsEngine engine({256U});
    auto producer = engine.registerProducer({"fp-large-declaration", 0U, 256U}).value();
    GraphicsSharedBroker broker(engine);
    auto host = GraphicsFramePlaneHost::create(broker, {});
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1481U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    QVERIFY(waitUntil([&] { return peer.conn.session->availableCredits() == 1U; }));
    const auto declaredSlots = [&] {
        for (const GraphicsBackingClass& cls : peer.conn.session->classes()) {
            if (cls.bytes == 256U) return cls.slotCount;
        }
        return std::size_t{0U};
    };

    allNewBytes.store(0U);
    countAllNewBytes.store(true);
    const GraphicsBackingClass large{256U, 64U, 4000U};
    QVERIFY(peer.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&large, 1U)));
    const bool declared = waitUntil([&] { return declaredSlots() == 4000U; });
    countAllNewBytes.store(false);
    QVERIFY(declared);
    // Declaring 4000 slots is metadata on both sides; nothing is sized for credits that were never granted.
    const std::size_t allocated = allNewBytes.load();
    QVERIFY2(allocated < 1024U * 1024U, qPrintable(QStringLiteral("allocated %1 bytes").arg(allocated)));
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{1U});
    QCOMPARE(peer.conn.session->stats().installs, std::uint64_t{1U});
    QVERIFY(!peer.acc.session->hasEnded());
}

void GraphicsFramePlaneTests::reclaimRecoversUnusedCreditsUnderBudgetPressure()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-reclaim-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-reclaim-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invA != nullptr, err.c_str());
    auto a = connectPeer(host, *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 2U; }));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x33U));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x44U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() >= 1U; }));

    // B demands the full 512B budget without calling reserve() (no CreditRequest).
    auto invB = host.createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invB != nullptr, err.c_str());
    auto b = connectPeer(host, *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);

    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires == 2U; }));
    QVERIFY(a.acc.session->stats().reclaims >= 1U);
    QVERIFY(a.conn.session->stats().reclaims >= 1U);
    QCOMPARE(a.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(a.conn.session->stats().mappedBackings, std::size_t{0U});
    QVERIFY(!a.conn.session->isClosed());
    QVERIFY(!a.acc.session->hasEnded());
    QCOMPARE(b.conn.session->stats().creditRequests, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::reclaimPreservesReservedCredits()
{
    GraphicsEngine engine({768U});
    auto producerA = engine.registerProducer({"fp-reclaim-res-a", 0U, 768U}).value();
    auto producerB = engine.registerProducer({"fp-reclaim-res-b", 0U, 768U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 3U}}, &err);
    QVERIFY2(invA != nullptr, err.c_str());
    auto a = connectPeer(host, *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 3U; }));

    // Reserve one credit (not yet published) while leaving two unreserved in A's wallet.
    GraphicsFrame reservedFrame = makeFilledImageFrame(*a.conn.session->context(), 0x7AU, 256U);
    QVERIFY(reservedFrame.isValid());
    QCOMPARE(a.conn.session->availableCredits(), std::size_t{2U});

    // B needs 512B; A's 2 unreserved credits must be reclaimed while reservedFrame stays intact.
    auto invB = host.createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invB != nullptr, err.c_str());
    auto b = connectPeer(host, *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);

    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires == 2U; }));
    QCOMPARE(a.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(a.conn.session->stats().mappedBackings, std::size_t{1U});

    QCOMPARE(a.conn.session->publish(reservedFrame), GraphicsPublishResult::Sent);
    reservedFrame = {};
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    std::lock_guard<std::mutex> lock(observer.mutex);
    QCOMPARE(observer.frames[0].first, std::uint8_t{0x7AU});
}

void GraphicsFramePlaneTests::goodbyeWithGrantInFlightCleanlyClosesRepeatedly()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-goodbye-race", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr int kIterations = 200;
    for (int iter = 0; iter < kIterations; ++iter) {
        std::string err;
        auto invitation = host.createProducerInvitation(100U + static_cast<GraphicsPeerId>(iter), producer,
            {{256U, 64U, 2U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());

        std::mutex peerEventMutex;
        std::optional<GraphicsSessionEvent> peerEnded;
        GraphicsPeerOptions peerOptions;
        peerOptions.onSessionEvent = [&](const GraphicsSessionEvent& event) {
            if (event.kind == GraphicsSessionEvent::Kind::Ended) {
                std::lock_guard<std::mutex> lock(peerEventMutex);
                peerEnded = event;
            }
        };
        auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer, std::move(peerOptions));
        QVERIFY2(prod.acc && prod.conn, qPrintable(QStringLiteral("iter %1").arg(iter)));
        const GraphicsPeerId peerId = prod.acc.session->peerId();
        QVERIFY(waitUntil([&] { return prod.conn.session->availableCredits() >= 1U; }));

        {
            GraphicsFrame frame = makeFilledImageFrame(*prod.conn.session->context(), static_cast<std::uint8_t>(iter & 0xFF), 256U);
            QVERIFY(frame.isValid());
            QCOMPARE(prod.conn.session->publish(frame), GraphicsPublishResult::Sent);
        }
        // Immediately initiate Goodbye while publish-driven topUp() on the host may put a Grant in flight.
        prod.conn.session->goodbye();

        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, peerId);
        QVERIFY2(ended.has_value(), qPrintable(QStringLiteral("iter %1 missing host Ended").arg(iter)));
        QCOMPARE(ended->reason, GraphicsSessionEndReason::CleanGoodbye);
        QCOMPARE(ended->protocolError, GraphicsProtocolError::None);
        QVERIFY(waitUntil([&] { return prod.acc.session->hasEnded() && prod.conn.session->isClosed(); }));
        QCOMPARE(broker.totalGrantedCredits(), std::size_t{0U});
        {
            std::lock_guard<std::mutex> lock(peerEventMutex);
            if (peerEnded.has_value()) {
                QCOMPARE(peerEnded->protocolError, GraphicsProtocolError::None);
            }
        }
    }
}

void GraphicsFramePlaneTests::activeProducerYieldsPublishTopUpWhileOtherStarved()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producerA = engine.registerProducer({"fp-yield-a", 0U, 1024U * 1024U}).value();
    auto producerB = engine.registerProducer({"fp-yield-b", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string err;
    auto readerInvitation = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto reader = connectPeer(host, *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);

    auto invA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 4U}}, &err);
    QVERIFY2(invA != nullptr, err.c_str());
    auto a = connectPeer(host, *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 4U; }));

    auto invB = host.createProducerInvitation(200U, producerB, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invB != nullptr, err.c_str());
    auto b = connectPeer(host, *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));

    // B publishes its 1 slot; the reader retains it so B's slot stays occupied.
    QVERIFY(publishWhenCredited(*b.conn.session, 0x10U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U; }));
    QVERIFY(waitUntil([&] { return b.acc.session->stats().releases == 1U; }));

    // B attempts reserve() -> fails with Capacity -> sends CreditRequest, marking B starved on the host.
    GraphicsFrameAssembler bRetry(*b.conn.session->context());
    QVERIFY(!bRetry.reserve<std::uint8_t>(256U, 64U));
    QVERIFY(waitUntil([&] { return b.acc.session->stats().creditRequests >= 1U; }));

    // While B is starved, A's publish-driven top-up must yield and grant nothing.
    const std::uint64_t aGrantsBefore = a.acc.session->stats().grants;
    QVERIFY(publishWhenCredited(*a.conn.session, 0x20U));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x21U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 3U && a.acc.session->stats().releases >= 2U; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QCOMPARE(a.acc.session->stats().grants, aGrantsBefore);
    QCOMPARE(a.conn.session->availableCredits(), std::size_t{2U});

    // Reader drops retained frames -> B is woken by BecameIdle and clears its starved flag.
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));

    // Once no other session is starved, A's next Publish resumes topping up up to its active pipeline target.
    QVERIFY(publishWhenCredited(*a.conn.session, 0x22U));
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() >= 3U; }));
    QVERIFY(a.acc.session->stats().grants > aGrantsBefore);
}

void GraphicsFramePlaneTests::publishRouteBytesSizesAndFanOut()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-route-bytes", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex routeMutex;
    std::vector<std::vector<std::uint8_t>> hostRoutes;
    std::vector<std::vector<std::uint8_t>> readerRoutes;
    std::vector<GraphicsSessionEvent> events;

    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(routeMutex);
        const auto rb = batch.routeBytes();
        hostRoutes.emplace_back(rb.begin(), rb.end());
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        std::lock_guard<std::mutex> lock(routeMutex);
        events.push_back(event);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto readerInv = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInv != nullptr, err.c_str());
    GraphicsPeerOptions readerOpts;
    readerOpts.onFrame = [&](GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(routeMutex);
        const auto rb = batch.routeBytes();
        readerRoutes.emplace_back(rb.begin(), rb.end());
    };
    auto reader = connectPeer(host, *readerInv, GraphicsPeerRole::Reader, std::move(readerOpts));
    QVERIFY(reader.acc && reader.conn);

    auto prodInv = host.createProducerInvitation(100U, producer, {{256U, 64U, 4U}}, &err);
    QVERIFY2(prodInv != nullptr, err.c_str());
    auto prod = connectPeer(host, *prodInv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 4U; }));

    // 0 bytes, 1 byte, and max 4096 bytes all succeed and reach both host and reader verbatim.
    std::vector<std::uint8_t> maxRoute(kMaxRouteBytes, std::uint8_t{0xA5U});
    const std::uint8_t oneByte = 0x7FU;
    {
        GraphicsFrame f0 = makeFilledImageFrame(*session.context(), 0x10U);
        QCOMPARE(session.publish(f0), GraphicsPublishResult::Sent);
        GraphicsFrame f1 = makeFilledImageFrame(*session.context(), 0x20U);
        QCOMPARE(session.publish(f1, Span<const std::uint8_t>(&oneByte, 1U)), GraphicsPublishResult::Sent);
        GraphicsFrame fMax = makeFilledImageFrame(*session.context(), 0x30U);
        QCOMPARE(session.publish(fMax, Span<const std::uint8_t>(maxRoute.data(), maxRoute.size())),
                 GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(routeMutex);
        return hostRoutes.size() == 3U && readerRoutes.size() == 3U;
    }));
    {
        std::lock_guard<std::mutex> lock(routeMutex);
        QCOMPARE(hostRoutes[0].size(), std::size_t{0});
        QCOMPARE(hostRoutes[1], std::vector<std::uint8_t>{oneByte});
        QCOMPARE(hostRoutes[2], maxRoute);
        QCOMPARE(readerRoutes, hostRoutes);
    }

    // 4097 bytes is rejected upfront without closing the session.
    {
        QVERIFY(waitUntil([&] { return session.availableCredits() >= 1U; }));
        GraphicsFrame fTooBig = makeFilledImageFrame(*session.context(), 0x40U);
        std::vector<std::uint8_t> over(kMaxRouteBytes + 1U, 0x11U);
        QCOMPARE(session.publish(fTooBig, Span<const std::uint8_t>(over.data(), over.size())),
                 GraphicsPublishResult::RouteTooLarge);
        QVERIFY(!session.isClosed());
        QVERIFY(!prod.acc.session->hasEnded());
    }

    // Oversized route bytes from a hostile raw wire trigger GraphicsProtocolError::RouteTooLarge.
    auto badInv = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(badInv != nullptr, err.c_str());
    auto raw = connectRaw(host, *badInv, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok && raw.peer.pumpGrants(1U));
    const GrantMessage g = raw.peer.grants.front();
    std::vector<std::uint8_t> hostileWire;
    const GraphicsSubmittedLease sub{g.allocationId, g.leaseId, g.generation};
    std::vector<std::uint8_t> hugeRoute(kMaxRouteBytes + 1U, 0x22U);
    beginPublishMessage(hostileWire, &sub, 1U, hugeRoute.data(), hugeRoute.size(), 1U);
    const std::size_t off = beginPublishFrame(hostileWire);
    const std::string body = encodeBodyWithIndex(0U);
    hostileWire.insert(hostileWire.end(), reinterpret_cast<const std::uint8_t*>(body.data()),
                       reinterpret_cast<const std::uint8_t*>(body.data()) + body.size());
    finishPublishFrame(hostileWire, off, static_cast<std::size_t>(body.size()));
    QVERIFY(raw.peer.send(std::string(reinterpret_cast<const char*>(hostileWire.data()),
                                     static_cast<qsizetype>(hostileWire.size()))));
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(routeMutex);
        for (const auto& ev : events) {
            if (ev.peerId == 101U && ev.kind == GraphicsSessionEvent::Kind::Ended) return true;
        }
        return false;
    }));
    {
        std::lock_guard<std::mutex> lock(routeMutex);
        bool checked = false;
        for (const auto& ev : events) {
            if (ev.peerId == 101U && ev.kind == GraphicsSessionEvent::Kind::Ended) {
                QCOMPARE(ev.reason, GraphicsSessionEndReason::ProtocolError);
                QCOMPARE(ev.protocolError, GraphicsProtocolError::RouteTooLarge);
                checked = true;
            }
        }
        QVERIFY(checked);
    }
}

void GraphicsFramePlaneTests::publishBatchAtomicAndBadLeaseRejection()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-batch", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex mutex;
    std::size_t hostBatchSize = 0;
    std::vector<std::uint8_t> hostRoute;
    std::vector<std::uint8_t> hostFirstPixels;
    std::size_t readerBatchSize = 0;
    std::vector<std::uint8_t> readerFirstPixels;
    std::vector<GraphicsSessionEvent> events;

    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        hostBatchSize = batch.size();
        hostRoute.assign(batch.routeBytes().begin(), batch.routeBytes().end());
        for (const GraphicsFrame& f : batch) {
            hostFirstPixels.push_back(imageBytesRef(f)[0]);
        }
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& ev) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(ev);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto readerInv = host.createReaderInvitation(300U, &err);
    QVERIFY2(readerInv != nullptr, err.c_str());
    GraphicsPeerOptions readerOpts;
    readerOpts.onFrame = [&](GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        readerBatchSize = batch.size();
        for (const GraphicsFrame& f : batch) {
            readerFirstPixels.push_back(imageBytesRef(f)[0]);
        }
    };
    auto reader = connectPeer(host, *readerInv, GraphicsPeerRole::Reader, std::move(readerOpts));
    QVERIFY(reader.acc && reader.conn);

    auto prodInv = host.createProducerInvitation(100U, producer, {{256U, 64U, 4U}}, &err);
    QVERIFY2(prodInv != nullptr, err.c_str());
    auto prod = connectPeer(host, *prodInv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 4U; }));

    // Empty / oversized batch rejected upfront.
    QCOMPARE(session.publishBatch(Span<const GraphicsFrame* const>{}), GraphicsPublishResult::InvalidBatch);

    const std::array<std::uint8_t, 4U> routeTag{0x11U, 0x22U, 0x33U, 0x44U};
    {
        GraphicsFrame f0 = makeFilledImageFrame(*session.context(), 0xA1U);
        GraphicsFrame f1 = makeFilledImageFrame(*session.context(), 0xB2U);
        GraphicsFrame f2 = makeFilledImageFrame(*session.context(), 0xC3U);
        // An oversized batch is rejected before any lease is taken, so f0 stays publishable.
        const std::vector<const GraphicsFrame*> oversized(GraphicsFrameWire::kMaxFrames + 1U, &f0);
        QCOMPARE(session.publishBatch(Span<const GraphicsFrame* const>(oversized.data(), oversized.size())),
                 GraphicsPublishResult::InvalidBatch);
        QVERIFY(!session.isClosed());
        const GraphicsFrame* ptrs[3] = {&f0, &f1, &f2};
        QCOMPARE(session.publishBatch(
                     Span<const GraphicsFrame* const>(ptrs, 3U),
                     Span<const std::uint8_t>(routeTag.data(), routeTag.size())),
                 GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return hostBatchSize == 3U && readerBatchSize == 3U;
    }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        const std::vector<std::uint8_t> expectedPixels{0xA1U, 0xB2U, 0xC3U};
        const std::vector<std::uint8_t> expectedRoute(routeTag.begin(), routeTag.end());
        QCOMPARE(hostFirstPixels, expectedPixels);
        QCOMPARE(readerFirstPixels, expectedPixels);
        QCOMPARE(hostRoute, expectedRoute);
    }

    // Batch carrying 1 valid lease + 1 unknown lease fails atomically without publishing or delivering frame.
    auto badInv = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(badInv != nullptr, err.c_str());
    auto raw = connectRaw(host, *badInv, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok && raw.peer.pumpGrants(1U));
    const GrantMessage g = raw.peer.grants.front();
    PublishMessage badBatch;
    badBatch.leases = {
        GraphicsSubmittedLease{g.allocationId, g.leaseId, g.generation},
        GraphicsSubmittedLease{g.allocationId, g.leaseId + 9999U, g.generation}};
    badBatch.frameBodies = {encodeBodyWithIndex(0U), encodeBodyWithIndex(0U)};
    QVERIFY(raw.peer.send(encodePublish(badBatch)));
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& ev : events) {
            if (ev.peerId == 101U && ev.kind == GraphicsSessionEvent::Kind::Ended) return true;
        }
        return false;
    }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(hostFirstPixels.size(), std::size_t{3U});
        QCOMPARE(readerFirstPixels.size(), std::size_t{3U});
        QCOMPARE(broker.backingState(g.allocationId).value(), GraphicsBackingState::Retiring);
        QVERIFY(broker.quarantinedBackingCount() >= 1U);
    }

    // A raw wire Publish whose frame count is 0 or above kMaxFrames ends the session with InvalidBatch.
    const auto expectInvalidBatch = [&](const GraphicsPeerId peerId, const std::size_t frameCount) {
        auto inv = host.createProducerInvitation(peerId, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(inv != nullptr, err.c_str());
        auto hostile = connectRaw(host, *inv, GraphicsPeerRole::Producer);
        QVERIFY(hostile.ok && hostile.peer.pumpGrants(1U));
        const GrantMessage grant = hostile.peer.grants.front();
        const GraphicsSubmittedLease sub{grant.allocationId, grant.leaseId, grant.generation};
        std::vector<std::uint8_t> wire;
        beginPublishMessage(wire, &sub, 1U, nullptr, 0U, frameCount);
        QVERIFY(hostile.peer.send(std::string(reinterpret_cast<const char*>(wire.data()),
                                             static_cast<qsizetype>(wire.size()))));
        QVERIFY(waitUntil([&] {
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& ev : events) {
                if (ev.peerId == peerId && ev.kind == GraphicsSessionEvent::Kind::Ended) return true;
            }
            return false;
        }));
        std::lock_guard<std::mutex> lock(mutex);
        bool checked = false;
        for (const auto& ev : events) {
            if (ev.peerId == peerId && ev.kind == GraphicsSessionEvent::Kind::Ended) {
                QCOMPARE(ev.reason, GraphicsSessionEndReason::ProtocolError);
                QCOMPARE(ev.protocolError, GraphicsProtocolError::InvalidBatch);
                checked = true;
            }
        }
        QVERIFY(checked);
        QCOMPARE(hostFirstPixels.size(), std::size_t{3U});
        QCOMPARE(readerFirstPixels.size(), std::size_t{3U});
    };
    expectInvalidBatch(102U, 0U);
    if (QTest::currentTestFailed()) return;
    expectInvalidBatch(103U, GraphicsFrameWire::kMaxFrames + 1U);
}

void GraphicsFramePlaneTests::pendingDemandClosesWaiter()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-demand-close", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::atomic<bool> entered{false}, release{false};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
        entered.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1237U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    auto waiter = std::async(std::launch::async, [&] {
        return peer.conn.session->waitForCredit(4096U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit);
    });
    const bool callbackEntered = waitUntil([&] { return entered.load(std::memory_order_acquire); });
    if (!callbackEntered) { release.store(true, std::memory_order_release); }
    QVERIFY(callbackEntered);
    QCOMPARE(peer.conn.session->classState(4096U, 64U), GraphicsClassState::Demanded);
    peer.acc.session->close();
    const auto ready = waiter.wait_for(graphics_test::hangLimit);
    release.store(true, std::memory_order_release);
    QCOMPARE(ready, std::future_status::ready);
    QCOMPARE(waiter.get(), GraphicsCreditWaitStatus::Closed);
}

void GraphicsFramePlaneTests::demandCallbackRefusalResolvesSequence()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-demand-refusal", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> hostSession;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        (void)hostSession->refuseClass(bytes, alignment, "unsupported");
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1238U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    hostSession = peer.acc.session;
    QCOMPARE(peer.conn.session->waitForCredit(4096U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Refused);
    QCOMPARE(peer.conn.session->classState(4096U, 64U), GraphicsClassState::Refused);
    // A subsequent demand for another shape proves the matching result did not end the session.
    QCOMPARE(peer.conn.session->waitForCredit(8192U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Refused);
}

void GraphicsFramePlaneTests::grantedDemandThenSelfDependentWait()
{
    GraphicsEngine engine({256U});
    auto producer = engine.registerProducer({"fp-demand-held", 0U, 256U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1240U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    session = peer.acc.session;
    using Clock = std::chrono::steady_clock;
    QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit), GraphicsCreditWaitStatus::Ready);
    QVERIFY(peer.conn.session->availableCreditsFor(256U, 64U) > 0U);
    GraphicsFrame held = makeFilledImageFrame(*peer.conn.session->context(), 0x42U);
    QVERIFY(held.isValid());
    QCOMPARE(peer.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit, nullptr, 1U), GraphicsCreditWaitStatus::SelfDependent);
}

void GraphicsFramePlaneTests::noGrowthIsScopedToTheObservingAttempt()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-no-growth-scope", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1476U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto peer = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(peer.acc && peer.conn);
    session = peer.acc.session;
    using Clock = std::chrono::steady_clock;
    QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit),
        GraphicsCreditWaitStatus::Ready);
    {
        // First attempt: it holds the only credit and its growth demand gets a no-growth result.
        const graphics_backend_testing::ScopedSharedClassFailure failure(256U);
        GraphicsFrameAssembler builder(*peer.conn.session->context());
        auto region = builder.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(region.hasValue());
        QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit, nullptr, 1U),
            GraphicsCreditWaitStatus::SelfDependent);
        QCOMPARE(peer.conn.session->creditProgress(256U, 64U, 1U), GraphicsCreditProgress::SelfDependent);
    }
    // The attempt dropped its credit and the allocation recovered. A separate attempt on the same shape and epoch is
    // not bound by the earlier result: it asks again with a new sequence and the class grows.
    GraphicsFrameAssembler builder(*peer.conn.session->context());
    auto region = builder.reserve<std::uint8_t>(256U, 64U);
    QVERIFY(region.hasValue());
    QCOMPARE(peer.conn.session->creditProgress(256U, 64U, 1U), GraphicsCreditProgress::WaitIndependent);
    QCOMPARE(peer.conn.session->waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit, nullptr, 1U),
        GraphicsCreditWaitStatus::Ready);
    QVERIFY(peer.conn.session->availableCreditsFor(256U, 64U) > 0U);
}

void GraphicsFramePlaneTests::capacityDemandRefillsAfterReaderRelease()
{
    GraphicsEngine engine({256U});
    auto producerA = engine.registerProducer({"fp-capacity-holder", 0U, 256U}).value();
    auto producerB = engine.registerProducer({"fp-capacity-demand", 0U, 256U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    ResourceObserver observations;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const auto& value) { observations.add(value); };
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    auto readerInvitation = host.value()->createReaderInvitation(1241U, &error);
    QVERIFY(readerInvitation != nullptr);
    auto reader = connectPeer(*host.value(), *readerInvitation, GraphicsPeerRole::Reader, readerObserver.options());
    QVERIFY(reader.acc && reader.conn);
    auto invA = host.value()->createProducerInvitation(1242U, producerA, {{256U, 64U, 1U}}, &error);
    QVERIFY(invA != nullptr);
    auto a = connectPeer(*host.value(), *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*a.conn.session, 0x11U));
    QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U && a.acc.session->stats().releases == 1U; }));
    auto invB = host.value()->createProducerInvitation(1243U, producerB, {}, &error);
    QVERIFY(invB != nullptr);
    auto raw = connectRaw(*host.value(), *invB, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{256U, 64U, 1U})));
    bool gotCapacity = false;
    for (int i = 0; i < 4 && !gotCapacity; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        ClassDemandResultMessage result;
        if (decodeClassDemandResult(message.payload, &result)) {
            QCOMPARE(result.sequence, std::uint64_t{1U});
            QCOMPARE(result.outcome, ClassDemandOutcome::Capacity);
            gotCapacity = true;
        }
    }
    QVERIFY(gotCapacity);
    QVERIFY(waitUntil([&] { return observations.demand(1U).has_value(); }));
    auto retainedDecision = observations.demand(1U);
    QCOMPARE(retainedDecision->peerId, raw.acc.session->peerId());
    QCOMPARE(retainedDecision->evidence.cause, GraphicsResourceCause::RetainedBackingShortage);
    QCOMPARE(retainedDecision->evidence.component, GraphicsResourceComponent::Arena);
    { std::lock_guard<std::mutex> lock(readerObserver.mutex); readerObserver.retained.clear(); }
    bool installed = false, granted = false;
    for (int i = 0; i < 5 && !granted; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type != MessageType::ClassDemandResult);
        if (type == MessageType::Install) installed = true;
        if (type == MessageType::Grant) { QVERIFY(installed); granted = true; }
    }
    QVERIFY(granted);
    QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{256U, 64U, 2U})));
    ClassDemandResultMessage result;
    bool gotSecondResult = false;
    for (int i = 0; i < 5 && !gotSecondResult; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        gotSecondResult = decodeClassDemandResult(message.payload, &result);
    }
    QVERIFY(gotSecondResult);
    QCOMPARE(result.sequence, std::uint64_t{2U});
    QCOMPARE(result.outcome, ClassDemandOutcome::Capacity);
}

void GraphicsFramePlaneTests::allocationRetrySpacing()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    using namespace std::chrono;
    GraphicsFramePlaneTestProbe::retryAttemptCount.store(0);
    GraphicsFramePlaneTestProbe::retryProbeBytes.store(4096U);
    const auto reset = qScopeGuard([] { GraphicsFramePlaneTestProbe::retryProbeBytes.store(0); });
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"retry-spacing", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1473U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    {
        const graphics_backend_testing::ScopedSharedClassFailure failure(4096U);
        const auto start = steady_clock::now();
        QVERIFY(raw.peer.send(encodeClassDemand({4096U, 64U, 1U})));
        Ipc::native::IpcChannel::Message message;
        ClassDemandResultMessage result;
        do {
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        } while (!decodeClassDemandResult(message.payload, &result));
        QCOMPARE(result.outcome, ClassDemandOutcome::PlatformAllocation);
        QTRY_VERIFY_WITH_TIMEOUT(GraphicsFramePlaneTestProbe::retryAttemptCount.load() >= 4U, graphics_test::hangLimitMs);
        const auto first = steady_clock::time_point(nanoseconds(GraphicsFramePlaneTestProbe::retryAttemptNs[0].load()));
        QVERIFY(first - start >= milliseconds(200));
        for (unsigned i = 1; i < 4U; ++i) {
            const auto gap = nanoseconds(GraphicsFramePlaneTestProbe::retryAttemptNs[i].load()
                - GraphicsFramePlaneTestProbe::retryAttemptNs[i - 1].load());
            QVERIFY(gap >= milliseconds(i == 1 ? 450 : 900));
        }
    }
    bool installed = false, granted = false;
    while (!granted) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type != MessageType::ClassRefused);
        QVERIFY(type != MessageType::ClassDemandResult);
        if (type == MessageType::Install) installed = true;
        if (type == MessageType::Grant) { QVERIFY(installed); granted = true; }
    }
#endif
}

void GraphicsFramePlaneTests::recoveryDuringRetryRegistration()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"registration-race", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1475U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    GraphicsFramePlaneTestProbe::retryRevisionRechecks.store(0);
    GraphicsFramePlaneTestProbe::retryRegistrationEntered.store(false);
    GraphicsFramePlaneTestProbe::retryRegistrationGate.store(true);
    const auto reset = qScopeGuard([] { GraphicsFramePlaneTestProbe::retryRegistrationGate.store(false); });
    std::optional<graphics_backend_testing::ScopedSharedClassFailure> failure;
    failure.emplace(256U);
    QVERIFY(raw.peer.send(encodeClassDemand({256U, 64U, 1U})));
    QTRY_VERIFY_WITH_TIMEOUT(GraphicsFramePlaneTestProbe::retryRegistrationEntered.load(), graphics_test::hangLimitMs);
    failure.reset();
    graphics_backend_detail::BrokerBudgetEvent event;
    event.revision = 1000000U;
    event.capacityAvailable = true;
    broker.deliverBudgetEventForTesting(event);
    GraphicsFramePlaneTestProbe::retryRegistrationGate.store(false);
    bool resultSeen = false, installed = false, granted = false;
    for (int i = 0; i < 8 && (!resultSeen || !granted); ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::ClassDemandResult) {
            ClassDemandResultMessage result;
            QVERIFY(decodeClassDemandResult(message.payload, &result));
            QCOMPARE(result.outcome, ClassDemandOutcome::PlatformAllocation);
            resultSeen = true;
        }
        if (type == MessageType::Install) installed = true;
        if (type == MessageType::Grant) { QVERIFY(installed); granted = true; }
    }
    QVERIFY(resultSeen);
    QVERIFY(granted);
    QCOMPARE(GraphicsFramePlaneTestProbe::retryRevisionRechecks.load(), 1U);
#endif
}

void GraphicsFramePlaneTests::allocationFailureRetriesWithoutAnotherDemand()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retry-allocation", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1239U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    {
        const graphics_backend_testing::ScopedSharedClassFailure failure(4096U);
        QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{4096U, 64U, 1U})));
        // Leave the terminal result unread for a simulated caller deadline.
        QTest::qWait(100);
        ClassDemandResultMessage result;
        bool received = false;
        for (int i = 0; i < 3 && !received; ++i) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            received = decodeClassDemandResult(message.payload, &result);
        }
        QVERIFY(received);
        QCOMPARE(result.sequence, std::uint64_t{1U});
        QCOMPARE(result.outcome, ClassDemandOutcome::PlatformAllocation);
        QTest::qWait(300);
    }
    bool installed = false, granted = false;
    for (int i = 0; i < 3 && !granted; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type != MessageType::ClassDemandResult);
        QVERIFY(type != MessageType::ClassRefused);
        if (type == MessageType::Install) installed = true;
        if (type == MessageType::Grant) { QVERIFY(installed); granted = true; }
    }
    QVERIFY(granted);
    // Refill is unsolicited and must not answer sequence 1 again. The next
    // explicitly issued demand uses a greater sequence and remains valid.
    QVERIFY(raw.peer.send(encodeClassDemand({4096U, 64U, 2U})));
    bool nextResult = false;
    for (int i = 0; i < 5 && !nextResult; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        ClassDemandResultMessage result;
        if (decodeClassDemandResult(message.payload, &result)) {
            QCOMPARE(result.sequence, std::uint64_t{2U});
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            nextResult = true;
        }
    }
    QVERIFY(nextResult);
}

void GraphicsFramePlaneTests::backingStoreFailureRetriesWithoutAnotherDemand()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-retry-backing-store", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1239U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    {
        const graphics_backend_testing::ScopedSharedClassFailure failure(
            4096U, graphics_backend_testing::ScopedSharedClassFailure::Kind::BackingStoreCapacity);
        QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{4096U, 64U, 1U})));
        ClassDemandResultMessage result;
        bool received = false;
        for (int i = 0; i < 3 && !received; ++i) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            received = decodeClassDemandResult(message.payload, &result);
        }
        QVERIFY(received);
        QCOMPARE(result.sequence, std::uint64_t{1U});
        QCOMPARE(result.outcome, ClassDemandOutcome::Capacity);
        // No Arena capacity wake comes for an external backing-store shortage: only the timed retry can recover it.
        QTest::qWait(300);
    }
    bool installed = false, granted = false;
    for (int i = 0; i < 3 && !granted; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type != MessageType::ClassDemandResult);
        QVERIFY(type != MessageType::ClassRefused);
        QVERIFY(type != MessageType::Reclaim);
        if (type == MessageType::Install) installed = true;
        if (type == MessageType::Grant) { QVERIFY(installed); granted = true; }
    }
    QVERIFY(granted);
    // Refill is unsolicited and must not answer sequence 1 again. The next
    // explicitly issued demand uses a greater sequence and remains valid.
    QVERIFY(raw.peer.send(encodeClassDemand({4096U, 64U, 2U})));
    bool nextResult = false;
    for (int i = 0; i < 5 && !nextResult; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        ClassDemandResultMessage result;
        if (decodeClassDemandResult(message.payload, &result)) {
            QCOMPARE(result.sequence, std::uint64_t{2U});
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            nextResult = true;
        }
    }
    QVERIFY(nextResult);
}

void GraphicsFramePlaneTests::demandAllocationFailureIsTransient()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-demand-allocation", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1236U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    {
        const graphics_backend_testing::ScopedSharedClassFailure failure(4096U);
        QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{4096U, 64U, 1U})));
        bool gotResult = false;
        for (int i = 0; i < 3 && !gotResult; ++i) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            MessageType type{};
            QVERIFY(peekMessageType(message.payload, &type));
            QVERIFY(type != MessageType::ClassRefused);
            if (type == MessageType::ClassDemandResult) {
                ClassDemandResultMessage result;
                QVERIFY(decodeClassDemandResult(message.payload, &result));
                QCOMPARE(result.outcome, ClassDemandOutcome::PlatformAllocation);
                gotResult = true;
            }
        }
        QVERIFY(gotResult);
    }
    QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{4096U, 64U, 2U})));
    bool gotResult = false;
    for (int i = 0; i < 4 && !gotResult; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        QVERIFY(type != MessageType::ClassRefused);
        if (type == MessageType::ClassDemandResult) {
            ClassDemandResultMessage result;
            QVERIFY(decodeClassDemandResult(message.payload, &result));
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            gotResult = true;
        }
    }
    QVERIFY(gotResult);
}

void GraphicsFramePlaneTests::demandGrantPrecedesResult()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-demand-grant", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    std::shared_ptr<GraphicsFramePlaneHostSession> session;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t bytes, std::size_t alignment) {
        const GraphicsBackingClass cls{bytes, alignment, 1U};
        (void)session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    };
    auto host = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1235U, producer, {}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    session = raw.acc.session;
    QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{256U, 64U, 1U})));
    bool sawInstall = false, sawGrant = false, sawResult = false;
    for (int i = 0; i < 4 && !sawResult; ++i) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        MessageType type{};
        QVERIFY(peekMessageType(message.payload, &type));
        if (type == MessageType::Install) sawInstall = true;
        if (type == MessageType::Grant) { QVERIFY(sawInstall); sawGrant = true; }
        if (type == MessageType::ClassDemandResult) {
            ClassDemandResultMessage result;
            QVERIFY(decodeClassDemandResult(message.payload, &result));
            QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
            QVERIFY(sawGrant);
            sawResult = true;
        }
    }
    QVERIFY(sawResult);
}

void GraphicsFramePlaneTests::demandResultsAndSequenceValidation()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-demand-sequence", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto host = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(host.hasValue());
    std::string error;
    auto invitation = host.value()->createProducerInvitation(1234U, producer, {{256U, 64U, 1U}}, &error);
    QVERIFY(invitation != nullptr);
    auto raw = connectRaw(*host.value(), *invitation, GraphicsPeerRole::Producer);
    QVERIFY(raw.ok);
    QVERIFY(raw.peer.pumpGrants(1U));
    for (std::uint64_t sequence = 1; sequence <= 2; ++sequence) {
        // A demand on a class at its target grows it by one backing; growth traffic (ClassUpdate, Install, Grant)
        // precedes the one result the sequence receives.
        QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{256U, 64U, sequence})));
        ClassDemandResultMessage result;
        bool received = false;
        for (int i = 0; i < 8 && !received; ++i) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.peer.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            received = decodeClassDemandResult(message.payload, &result);
        }
        QVERIFY(received);
        QCOMPARE(result.sequence, sequence);
        QCOMPARE(result.outcome, ClassDemandOutcome::GrantScheduled);
    }
    QVERIFY(raw.peer.send(encodeClassDemand(ClassDemandMessage{256U, 64U, 2U})));
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 1234U);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->protocolError, GraphicsProtocolError::MalformedMessage);
}

void GraphicsFramePlaneTests::demandV5Codec()
{
    ClassDemandMessage demand{4096U, 64U, 7U}, decoded;
    QVERIFY(decodeClassDemand(encodeClassDemand(demand), &decoded));
    QCOMPARE(decoded.sequence, std::uint64_t{7U});
    demand.sequence = 0U;
    QVERIFY(!decodeClassDemand(encodeClassDemand(demand), &decoded));
    ClassDemandResultMessage result{4096U, 64U, 7U, ClassDemandOutcome::PlatformAllocation}, parsed;
    QVERIFY(decodeClassDemandResult(encodeClassDemandResult(result), &parsed));
    QCOMPARE(parsed.outcome, ClassDemandOutcome::PlatformAllocation);
    QCOMPARE(parsed.sequence, std::uint64_t{7U});
    result.sequence = 0U;
    QVERIFY(!decodeClassDemandResult(encodeClassDemandResult(result), &parsed));
    result.sequence = 7U;
    result.outcome = static_cast<ClassDemandOutcome>(255U);
    QVERIFY(!decodeClassDemandResult(encodeClassDemandResult(result), &parsed));
}

void GraphicsFramePlaneTests::liveClassDemandPrepareClassesAndRefuse()
{
    GraphicsEngine engine({4U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-live-class", 0U, 4U * 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);

    std::mutex mutex;
    struct DemandRecord { GraphicsPeerId peerId; std::size_t bytes; std::size_t alignment; };
    std::vector<DemandRecord> demands;
    std::vector<GraphicsFrame> hostFrames;
    std::shared_ptr<GraphicsFramePlaneHostSession> hostSessionRef;

    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const auto& result) { controls.add(result); };
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const GraphicsFrame& f : batch) {
            hostFrames.push_back(f);
        }
    };
    callbacks.onClassDemand = [&](const GraphicsPeerId peerId, GraphicsConnectionEpoch,
                                  const std::size_t bytes, const std::size_t alignment) {
        std::lock_guard<std::mutex> lock(mutex);
        demands.push_back(DemandRecord{peerId, bytes, alignment});
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    // Start Producer with empty initial classes.
    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    hostSessionRef = prod.acc.session;

    QVERIFY(session.classes().empty());
    QCOMPARE(session.classState(1024U, 64U), GraphicsClassState::NotPrepared);

    // Repeating demandClass for the same shape coalesces to <=1 message in flight.
    QVERIFY(session.demandClass(1024U, 64U));
    QVERIFY(session.demandClass(1024U, 64U));
    QCOMPARE(session.classState(1024U, 64U), GraphicsClassState::Demanded);
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return demands.size() == 1U;
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(demands.size(), std::size_t{1U});
        QCOMPARE(demands[0].bytes, std::size_t{1024U});
        QCOMPARE(demands[0].alignment, std::size_t{64U});
    }

    // Host prepares the demanded class (slotCount = 2). State advances Cold -> Ready and grants arrive.
    const GraphicsBackingClass prepared{1024U, 64U, 2U};
    QVERIFY(hostSessionRef->prepareClasses(Span<const GraphicsBackingClass>(&prepared, 1U)));
    QVERIFY(waitUntil([&] {
        return session.classState(1024U, 64U) == GraphicsClassState::Ready
            && session.availableCreditsFor(1024U, 64U) == 2U;
    }));
    QVERIFY(publishWhenCredited(session, 0x55U, 1024U));
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return hostFrames.size() == 1U;
    }));

    // Raising slotCount grows live credits; calling with a smaller slotCount never shrinks.
    const GraphicsBackingClass grown{1024U, 64U, 4U};
    const GraphicsBackingClass shrinkAttempt{1024U, 64U, 1U};
    QVERIFY(hostSessionRef->prepareClasses(Span<const GraphicsBackingClass>(&grown, 1U)));
    QVERIFY(hostSessionRef->prepareClasses(Span<const GraphicsBackingClass>(&shrinkAttempt, 1U)));
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(1024U, 64U) >= 3U; }));
    const auto clsList = session.classes();
    QCOMPARE(clsList.size(), std::size_t{1U});
    QCOMPARE(clsList[0].slotCount, std::size_t{4U});

    // Demand another shape and refuse it from the host -> sticky Refused.
    QVERIFY(session.demandClass(8192U, 64U));
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return demands.size() == 2U;
    }));
    QVERIFY(hostSessionRef->refuseClass(8192U, 64U, "policy limit"));
    QVERIFY(waitUntil([&] { return session.classState(8192U, 64U) == GraphicsClassState::Refused; }));
    QCOMPARE(session.classRefusalReason(8192U, 64U), std::string("policy limit"));
    QVERIFY(!session.demandClass(8192U, 64U));
    const GraphicsClassControlOp rejectedPrep{8192U, 64U, GraphicsClassControlOp::Kind::Raise, 1U};
    const auto revision = hostSessionRef->submitClassControl({&rejectedPrep, 1U});
    QVERIFY(revision != 0U);
    QVERIFY(waitUntil([&] {
        const auto results = controls.copy();
        return !results.empty() && results.back().controlRevision == revision;
    }));
    QCOMPARE(controls.copy().back().outcome, GraphicsClassControlOutcome::Invalid);
    QCOMPARE(controls.copy().back().reason, GraphicsClassControlReason::Refused);
}

void GraphicsFramePlaneTests::ungrantableClassIsRefusedPerClassAndOthersKeepWorking()
{
    GraphicsEngine engine({4U * 1024U * 1024U});
    auto producer = engine.registerProducer({"fp-ungrantable", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ClassControlObserver controls;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onClassControl = [&](const auto& result) { controls.add(result); };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    auto& hostSession = *prod.acc.session;

    // Over budget: larger than the producer maximum, so no release can ever make it fit.
    constexpr std::size_t kTooLarge = 2U * 1024U * 1024U;
    QVERIFY(session.demandClass(kTooLarge, 64U));
    const GraphicsClassControlOp both[] = {
        {kTooLarge, 64U, GraphicsClassControlOp::Kind::Raise, 1U},
        {1024U, 64U, GraphicsClassControlOp::Kind::Raise, 2U}};
    const auto revision = hostSession.submitClassControl({both, 2U});
    QVERIFY(revision != 0U);
    QVERIFY(waitUntil([&] { return controls.copy().size() == 2U; }));
    const auto results = controls.copy();
    QCOMPARE(results[0].controlRevision, revision);
    QCOMPARE(results[0].outcome, GraphicsClassControlOutcome::Unsupported);
    QCOMPARE(results[1].controlRevision, revision);
    QCOMPARE(results[1].outcome, GraphicsClassControlOutcome::Applied);
    QCOMPARE(results[1].appliedSlots, std::size_t{2U});
    QVERIFY(waitUntil([&] { return session.classState(kTooLarge, 64U) == GraphicsClassState::Refused; }));
    QVERIFY(!session.classRefusalReason(kTooLarge, 64U).empty());
    QCOMPARE(session.waitForCredit(kTooLarge, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Refused);
    // The other class in the same call is prepared and granted.
    QVERIFY(waitUntil([&] {
        return session.classState(1024U, 64U) == GraphicsClassState::Ready
            && session.availableCreditsFor(1024U, 64U) == 2U;
    }));
    QVERIFY(publishWhenCredited(session, 0x42U, 1024U));

    // A transient allocation failure must not permanently refuse the class.
    constexpr std::size_t kUnmappable = 4096U;
    QVERIFY(session.demandClass(kUnmappable, 64U));
    {
        const graphics_backend_testing::ScopedSharedClassFailure failMapping(kUnmappable);
        const GraphicsBackingClass unmappable{kUnmappable, 64U, 1U};
        QVERIFY(hostSession.prepareClasses(Span<const GraphicsBackingClass>(&unmappable, 1U)));
        QVERIFY(waitUntil([&] { return session.classState(kUnmappable, 64U) == GraphicsClassState::Cold; }));
        QVERIFY(session.classRefusalReason(kUnmappable, 64U).empty());
    }
    // The session, the peer and the earlier class are unaffected.
    QVERIFY(session.classState(1024U, 64U) != GraphicsClassState::Refused);
    QVERIFY(publishWhenCredited(session, 0x43U, 1024U));
    QVERIFY(session.demandClass(kUnmappable, 64U));
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(kUnmappable, 64U) > 0U; }));
}

void GraphicsFramePlaneTests::largeClassIsGrantedUnderBudgetWhenLargeMemoryIsEnabled()
{
    if constexpr (sizeof(void*) < 8U) QSKIP("A class above 1 GiB needs a 64-bit address space.");
    if (qEnvironmentVariableIntValue("GRAPHICSENGINE_TEST_LARGE_MEMORY") == 0) {
        QSKIP("Set GRAPHICSENGINE_TEST_LARGE_MEMORY=1 to map a real 1.25 GiB class.");
    }
    constexpr std::size_t kGiB = 1024ULL * 1024ULL * 1024ULL;
    constexpr std::size_t kLargeClass = kGiB + kGiB / 4U;
    GraphicsEngine engine({2U * kGiB});
    auto producer = engine.registerProducer({"fp-large-class", 0U, 2U * kGiB}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;

    const GraphicsBackingClass large{kLargeClass, 64U, 1U};
    QVERIFY(prod.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&large, 1U)));
    QCOMPARE(session.waitForCredit(kLargeClass, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Ready);
    QVERIFY(session.classState(kLargeClass, 64U) != GraphicsClassState::Refused);
}

void GraphicsFramePlaneTests::waitForCreditAndTypedErrors()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-wait", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;

    // ClassNotPrepared before any class is prepared.
    QCOMPARE(GraphicsFrameContextAccess::beginFrame(session.frameSource(), 256U).error(), GraphicsFrameError::ClassNotPrepared);

    // Timeout while unprepared.
    QCOMPARE(session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(30)),
             GraphicsCreditWaitStatus::Timeout);

    // Wakes on cancellation flag.
    std::atomic<bool> cancel{false};
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancel.store(true, std::memory_order_release);
    });
    const auto joinCanceller = qScopeGuard([&] {
        if (canceller.joinable()) canceller.join();
    });
    QCOMPARE(session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit, &cancel),
             GraphicsCreditWaitStatus::Cancelled);
    canceller.join();

    // Wakes Ready when host prepares & grants asynchronously.
    std::thread granter([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const GraphicsBackingClass cls{256U, 64U, 1U};
        (void)prod.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U));
    });
    const auto joinGranter = qScopeGuard([&] {
        if (granter.joinable()) granter.join();
    });
    QCOMPARE(session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Ready);
    granter.join();

    // Exhaust the single credit -> pinned + immediate NoReadyCredit without waiting.
    {
        auto ctx = GraphicsFrameContextAccess::beginFrame(session.frameSource(), 256U);
        QVERIFY(ctx.hasValue());
        QCOMPARE(session.classState(256U, 64U), GraphicsClassState::Pinned);
        QCOMPARE(GraphicsFrameContextAccess::beginFrame(session.frameSource(), 256U).error(), GraphicsFrameError::NoReadyCredit);
        QCOMPARE(session.context()->allocate(256U, 64U).error(), GraphicsFrameError::NoReadyCredit);
    }

    // Wakes Refused when host calls refuseClass.
    std::thread refuser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        (void)prod.acc.session->refuseClass(4096U, 64U, "denied");
    });
    const auto joinRefuser = qScopeGuard([&] {
        if (refuser.joinable()) refuser.join();
    });
    QCOMPARE(session.waitForCredit(4096U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Refused);
    refuser.join();
    QCOMPARE(GraphicsFrameContextAccess::beginFrame(session.frameSource(), 4096U).error(), GraphicsFrameError::ClassRefused);

    // Wakes Closed when session closes, and subsequent beginFrame returns Disconnected.
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        session.close();
    });
    const auto joinCloser = qScopeGuard([&] {
        if (closer.joinable()) closer.join();
    });
    QCOMPARE(session.waitForCredit(1024U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit),
             GraphicsCreditWaitStatus::Closed);
    closer.join();
    QCOMPARE(GraphicsFrameContextAccess::beginFrame(session.frameSource(), 256U).error(), GraphicsFrameError::Disconnected);
}

void GraphicsFramePlaneTests::coldDemandBeforeDeclarationCarriesItsDecision()
{
    // The discovery callback only schedules the declaration, which lands after the demand was read, as when the
    // owner posts it to another thread. The demand is answered by the turn that runs once the class exists, so the
    // waiting producer relies on a decision that carries the real cause: the 4 KiB global budget cannot hold one
    // 8 KiB backing although the producer cap could.
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-parked-demand", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    std::atomic<bool> discovered{false};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& value) { observations.add(value); };
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
        discovered.store(true, std::memory_order_release);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string err;
    auto inv = host.createProducerInvitation(102U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;

    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(8192U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(1500),
            nullptr, 0U, &waited);
    });
    QVERIFY(waitUntil([&] { return discovered.load(std::memory_order_acquire); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    QVERIFY(!observations.demand(1U));
    const GraphicsBackingClass cls{8192U, 64U, 1U};
    QVERIFY(prod.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U)));
    waiter.join();

    QCOMPARE(status, GraphicsCreditWaitStatus::Timeout);
    QVERIFY(waited.demandSequence != 0U);
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    const auto decision = observations.demand(waited.demandSequence);
    QVERIFY(decision);
    QCOMPARE(decision->transition, GraphicsResourceTransition::DemandResult);
    QCOMPARE(decision->demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    QCOMPARE(decision->evidence.cause, GraphicsResourceCause::ConfiguredLimit);
    QCOMPARE(decision->bytes, std::optional<std::size_t>{8192U});
}

void GraphicsFramePlaneTests::parkedDemandTopsUpWithoutGrowth()
{
    // The declaration that answers a parked demand leaves the top-up to the demand's own turn, exactly as a demand
    // that finds its class declared: the class fills its declared target and does not grow past it.
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-parked-no-growth", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    std::atomic<bool> discovered{false};
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& value) { observations.add(value); };
    callbacks.onClassDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {
        discovered.store(true, std::memory_order_release);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string err;
    auto inv = host.createProducerInvitation(104U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;

    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Timeout;
    std::thread waiter([&] {
        status = session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit,
            nullptr, 0U, &waited);
    });
    QVERIFY(waitUntil([&] { return discovered.load(std::memory_order_acquire); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const GraphicsBackingClass cls{256U, 64U, 1U};
    QVERIFY(prod.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U)));
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Ready);
    QVERIFY(waitUntil([&] { return observations.demand(1U).has_value(); }));
    QCOMPARE(observations.demand(1U)->demandOutcome,
        std::optional<ClassDemandOutcome>{ClassDemandOutcome::GrantScheduled});
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    QCOMPARE(session.availableCreditsFor(256U, 64U), std::size_t{1U});
}

void GraphicsFramePlaneTests::parkedDemandWithoutDeclarationAnswersAtDeadline()
{
    // A discovery owner that never declares leaves the demand without a decision to wait for: after the bounded
    // deadline it is answered exactly as before, Capacity with no proven cause, and the wait relies on that answer.
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-parked-deadline", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& value) { observations.add(value); };
    callbacks.onClassDemand = [](GraphicsPeerId, GraphicsConnectionEpoch, std::size_t, std::size_t) {};
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string err;
    auto inv = host.createProducerInvitation(103U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;

    GraphicsCreditWaitDemand waited;
    const auto started = std::chrono::steady_clock::now();
    QCOMPARE(session.waitForCredit(256U, 64U, started + std::chrono::milliseconds(4000), nullptr, 0U, &waited),
        GraphicsCreditWaitStatus::Timeout);
    QVERIFY(waited.demandSequence != 0U);
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    const auto decision = observations.demand(waited.demandSequence);
    QVERIFY(decision);
    QCOMPARE(decision->evidence.cause, GraphicsResourceCause::Unknown);
}

void GraphicsFramePlaneTests::waitForCreditReportsReliedDemand()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-waited-demand", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& value) { observations.add(value); };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    const auto now = [] { return std::chrono::steady_clock::now(); };

    // A wait cancelled before it queues anything, and a wait on an empty token, base their outcome on no demand.
    {
        GraphicsCreditWaitDemand waited;
        std::atomic<bool> cancel{true};
        QCOMPARE(session.waitForCredit(256U, 64U, now() + graphics_test::hangLimit, &cancel, 0U, &waited),
            GraphicsCreditWaitStatus::Cancelled);
        QCOMPARE(waited.demandSequence, std::uint64_t{0});
        QVERIFY(!waited.demandOutcome);
        const GraphicsClassDemandToken empty;
        QCOMPARE(session.waitForCredit(empty, now() + graphics_test::hangLimit, nullptr, 0U, &waited),
            GraphicsCreditWaitStatus::InvalidInput);
        QCOMPARE(waited.demandSequence, std::uint64_t{0});
    }

    // Two concurrent waits for one class coalesce onto a single demand: each reports that very sequence, and it is
    // the sequence the host observation carries for the same peer, epoch, exact class and outcome.
    GraphicsCreditWaitDemand waitedA;
    GraphicsCreditWaitDemand waitedB;
    GraphicsCreditWaitStatus statusA = GraphicsCreditWaitStatus::Ready;
    GraphicsCreditWaitStatus statusB = GraphicsCreditWaitStatus::Ready;
    std::thread waiterA([&] {
        statusA = session.waitForCredit(256U, 64U, now() + std::chrono::milliseconds(600), nullptr, 0U, &waitedA);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::thread waiterB([&] {
        statusB = session.waitForCredit(256U, 64U, now() + std::chrono::milliseconds(600), nullptr, 0U, &waitedB);
    });
    waiterA.join();
    waiterB.join();
    QCOMPARE(statusA, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(statusB, GraphicsCreditWaitStatus::Timeout);
    QVERIFY(waitedA.demandSequence != 0U);
    QCOMPARE(waitedB.demandSequence, waitedA.demandSequence);
    QCOMPARE(waitedA.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    QCOMPARE(waitedB.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    QCOMPARE(waitedA.peerId, session.peerId());
    QCOMPARE(waitedA.epoch, session.epoch());
    QCOMPARE(waitedA.bytes, std::size_t{256});
    QCOMPARE(waitedA.alignment, std::size_t{64});
    const auto sequence = waitedA.demandSequence;
    QVERIFY(waitUntil([&] { return observations.demand(sequence).has_value(); }));
    const auto decision = observations.demand(sequence);
    QVERIFY(decision);
    QCOMPARE(decision->peerId, waitedA.peerId);
    QCOMPARE(decision->epoch, waitedA.epoch);
    QCOMPARE(decision->bytes, std::optional<std::size_t>{waitedA.bytes});
    QCOMPARE(decision->alignment, std::optional<std::size_t>{waitedA.alignment});
    QCOMPARE(decision->demandOutcome, waitedA.demandOutcome);

    // A further wait finds that resolved no-growth result still current for its reservation: it sends no demand
    // (no later host observation exists) and reports the sequence it actually relied on.
    {
        GraphicsCreditWaitDemand waited;
        QCOMPARE(session.waitForCredit(256U, 64U, now() + std::chrono::milliseconds(150), nullptr, 0U, &waited),
            GraphicsCreditWaitStatus::Timeout);
        QCOMPARE(waited.demandSequence, sequence);
        QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
        QVERIFY(!observations.demand(sequence + 1U).has_value());
    }

    // After a fence the next wait queues its own demand and reports that new sequence, matched by its observation.
    QVERIFY(session.fenceClassDemand(256U, 64U).has_value());
    {
        GraphicsCreditWaitDemand waited;
        QCOMPARE(session.waitForCredit(256U, 64U, now() + std::chrono::milliseconds(400), nullptr, 0U, &waited),
            GraphicsCreditWaitStatus::Timeout);
        QCOMPARE(waited.demandSequence, sequence + 1U);
        QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
        QVERIFY(waitUntil([&] { return observations.demand(sequence + 1U).has_value(); }));
    }

    // A wait that finds a credit already available relies on no demand.
    {
        const GraphicsBackingClass cls{512U, 64U, 1U};
        QVERIFY(prod.acc.session->prepareClasses(Span<const GraphicsBackingClass>(&cls, 1U)));
        QVERIFY(waitUntil([&] { return session.availableCreditsFor(512U, 64U) == 1U; }));
        GraphicsCreditWaitDemand waited;
        QCOMPARE(session.waitForCredit(512U, 64U, now() + graphics_test::hangLimit, nullptr, 0U, &waited),
            GraphicsCreditWaitStatus::Ready);
        QCOMPARE(waited.demandSequence, std::uint64_t{0});
        QVERIFY(!waited.demandOutcome);
    }
}

void GraphicsFramePlaneTests::waitForCreditDoesNotAdoptLaterDemandAfterSupersededTicket()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-waited-ticket", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    ResourceObserver observations;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& value) { observations.add(value); };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    const auto resolvedSequence = [&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state ? state->resolvedSequence : std::uint64_t{0};
    };

    // Stage the interleaving deterministically. The refresh gate lets the waiting thread pass its first loop-top
    // check (which queues its own demand) and freezes it before the next refresh, so it cannot observe its own
    // demand's assignment. While it is frozen, its demand is assigned and resolves, then a second thread's demand
    // for the same class and generation is assigned and resolves in front of it. Releasing the gate must not let
    // the frozen wait adopt the later demand: its ticket was superseded unseen, so it reports no sequence.
    const auto laterToken = session.captureClassDemand(256U, 64U);
    QVERIFY(laterToken);
    GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(1);
    const auto releaseGate = qScopeGuard([] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    });
    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(1500),
            nullptr, 0U, &waited);
    });
    // On an early test failure, release the gate and join, so a joinable thread is never destroyed.
    const auto joinWaiter = qScopeGuard([&] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        if (waiter.joinable()) waiter.join();
    });
    QVERIFY(waitUntil([] { return GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load(); }));
    QVERIFY(waitUntil([&] { return resolvedSequence() == 1U; }));
    QVERIFY(session.demandClass(laterToken) == GraphicsClassDemandStatus::Queued);
    QVERIFY(waitUntil([&] { return resolvedSequence() == 2U; }));
    QVERIFY(waitUntil([&] { return observations.demand(1U).has_value() && observations.demand(2U).has_value(); }));

    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waited.demandSequence, std::uint64_t{0});
    QVERIFY(!waited.demandOutcome);
#endif
}

void GraphicsFramePlaneTests::waitForCreditRefusedReportsNoDemand()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-wait-refused", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    auto& hostSession = *prod.acc.session;

    // Resolve one demand first, so a wait coalesces onto its resolved no-growth result.
    QVERIFY(session.demandClass(256U, 64U));
    QVERIFY(waitUntil([&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state && state->resolvedSequence == 1U && state->pendingSequence == 0U;
    }));

    // Freeze the waiter at its second loop-top refresh (after it captured reliance on sequence 1
    // and slept), then refuse the class while it is frozen. A Refused wait must report no demand
    // sequence, as the header promises.
    GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(1);
    const auto releaseGate = qScopeGuard([] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    });
    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + graphics_test::hangLimit,
            nullptr, 0U, &waited);
    });
    // On an early test failure, release the gate and join, so a joinable thread is never destroyed.
    const auto joinWaiter = qScopeGuard([&] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        if (waiter.joinable()) waiter.join();
    });
    // Wake the waiter until it freezes at its second loop-top refresh gate. The thread may start late (it does
    // on Windows), so a single wake can arrive before its first capture and be lost harmlessly; keep waking.
    for (int attempt = 0; attempt < 1000
        && !GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load(); ++attempt) {
        session.notifyCreditWaiters();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    QVERIFY(GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load());
    QVERIFY(hostSession.refuseClass(256U, 64U, "test refusal"));
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Refused);
    QCOMPARE(waited.demandSequence, std::uint64_t{0});
    QVERIFY(!waited.demandOutcome);
#endif
}

void GraphicsFramePlaneTests::waitForCreditReportsResolvedDemandWhileLaterDemandPending()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // Mutation-audit staging for refreshRelied's pending branch: waiter A relies on its own
    // demand (ticket T1). While A is frozen before its next refresh, seq1 resolves Capacity
    // (lastResolvedTicket=T1) and a later demand B is assigned seq2 and stays pending
    // (pendingTicket=T2). Releasing A must report its resolved seq1/Capacity; the pending
    // branch must not adopt seq2 (which a `pendingTicket != reliedTicket` mutant would).
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    const auto receiveDemand = [&](const std::uint64_t expectedSequence) {
        std::string error;
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        ClassDemandMessage demand;
        QVERIFY(decodeClassDemand(message.payload, &demand));
        QCOMPARE(demand.sequence, expectedSequence);
        QCOMPARE(demand.bytes, std::uint64_t{256U});
        QCOMPARE(demand.alignment, std::uint64_t{64U});
    };
    const auto sendCapacityResult = [&](const std::uint64_t sequence) {
        std::string error;
        const ClassDemandResultMessage result{256U, 64U, sequence, ClassDemandOutcome::Capacity};
        QVERIFY2(raw.channel->send(encodeClassDemandResult(result), &error), error.c_str());
    };

    GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(1);
    const auto releaseGate = qScopeGuard([] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    });
    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(1500),
            nullptr, 0U, &waited);
    });
    // On an early test failure, release the gate and join, so a joinable thread is never destroyed.
    const auto joinWaiter = qScopeGuard([&] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        if (waiter.joinable()) waiter.join();
    });

    // A queues seq1 and freezes at its second loop-top refresh; resolve seq1 as Capacity.
    QVERIFY(waitUntil([] { return GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load(); }));
    receiveDemand(1U);
    sendCapacityResult(1U);
    QVERIFY(waitUntil([&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state && state->resolvedSequence == 1U && state->pendingSequence == 0U;
    }));

    // B's demand becomes seq2 and stays pending: its result is held back (never sent).
    QVERIFY(session.demandClass(256U, 64U));
    receiveDemand(2U);
    QVERIFY(waitUntil([&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state && state->pendingSequence == 2U;
    }));

    // Release A: it times out (no credit ever arrives) and must report seq1/Capacity.
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waited.demandSequence, std::uint64_t{1U});
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
#endif
}

void GraphicsFramePlaneTests::waitForCreditRecapturesStandInDemandBeforeQueueingOwn()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // A wait that has queued no demand of its own relies on the class's current stand-in demand,
    // re-evaluated on each wake. Staging: the main thread's demand is seq1 pending, so the waiter
    // coalesces onto it (requested stays false) and sleeps; a nudge wakes it into its second
    // loop-top refresh gate, where it freezes before re-evaluating. While frozen, seq1 resolves
    // Capacity and a later demand from another thread becomes seq2 pending. On release the
    // waiter re-evaluates: seq2 is now the demand standing in for its own, so seq2 -- not the
    // seq1 it first captured -- is the sequence it reports when it times out. (Pinning the
    // relied ticket to the first capture would report seq1 here.) Once a wait queues its own
    // demand this re-capture stops; that case is pinned by
    // waitForCreditDoesNotAdoptLaterDemandAfterSupersededTicket above.
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    std::string error;
    const auto receiveDemand = [&](const std::uint64_t expectedSequence) {
        Ipc::native::IpcChannel::Message message;
        QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
        ClassDemandMessage demand;
        QVERIFY(decodeClassDemand(message.payload, &demand));
        QCOMPARE(demand.sequence, expectedSequence);
        QCOMPARE(demand.bytes, std::uint64_t{256U});
        QCOMPARE(demand.alignment, std::uint64_t{64U});
    };
    const auto sendCapacityResult = [&](const std::uint64_t sequence) {
        const ClassDemandResultMessage result{256U, 64U, sequence, ClassDemandOutcome::Capacity};
        QVERIFY2(raw.channel->send(encodeClassDemandResult(result), &error), error.c_str());
    };

    QVERIFY(session.demandClass(256U, 64U));
    receiveDemand(1U);

    GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(1);
    const auto releaseGate = qScopeGuard([] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.store(false);
    });
    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(256U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(2500),
            nullptr, 0U, &waited);
    });
    // On an early test failure, release the gate and join, so a joinable thread is never destroyed.
    const auto joinWaiter = qScopeGuard([&] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        if (waiter.joinable()) waiter.join();
    });

    // Wake the waiter until it freezes at its second loop-top refresh gate: notifications sent
    // before its first capture (onto seq1 pending) are lost harmlessly, and the first one after
    // that capture wakes it into the gate, still before any re-evaluation.
    for (int attempt = 0; attempt < 1000
        && !GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load(); ++attempt) {
        session.notifyCreditWaiters();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    QVERIFY(GraphicsFramePlaneTestProbe::creditWaitRefreshEntered.load());

    // Seq1 resolves Capacity while the waiter is frozen before re-evaluating.
    sendCapacityResult(1U);
    QVERIFY(waitUntil([&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state && state->resolvedSequence == 1U && state->pendingSequence == 0U;
    }));

    // A later demand queued by another thread becomes seq2 and stays pending (result held back).
    QVERIFY(session.demandClass(256U, 64U));
    receiveDemand(2U);
    QVERIFY(waitUntil([&] {
        const auto state = session.classDemandObservation(256U, 64U);
        return state && state->pendingSequence == 2U && state->resolvedSequence == 1U;
    }));

    // Release the waiter and resolve seq2: re-evaluation on wake makes seq2 its relied-on demand.
    GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
    sendCapacityResult(2U);
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waited.demandSequence, std::uint64_t{2U});
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
#endif
}

void GraphicsFramePlaneTests::frameSourceSingleCreditSuballocationAndOverflow()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-framesrc", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver hostObserver;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    auto inv = host.createProducerInvitation(100U, producer, {{4096U, 64U, 2U}, {65536U, 64U, 1U}}, &err);
    QVERIFY2(inv != nullptr, err.c_str());
    auto prod = connectPeer(host, *inv, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    auto& session = *prod.conn.session;
    QVERIFY(waitUntil([&] {
        return session.availableCreditsFor(4096U, 64U) == 2U
            && session.availableCreditsFor(65536U, 64U) == 1U;
    }));

    // Request 2048 bytes -> reserves ONE credit from the smallest fitting class (4096U), not 65536U.
    auto ctxRes = GraphicsFrameContextAccess::beginFrame(session.frameSource(), 2048U);
    QVERIFY(ctxRes.hasValue());
    QCOMPARE(session.availableCreditsFor(4096U, 64U), std::size_t{1U});
    QCOMPARE(session.availableCreditsFor(65536U, 64U), std::size_t{1U});

    GraphicsFrameAssembler builder(ctxRes.value());
    auto regA = builder.reserve<std::uint8_t>(1024U, 64U);
    QVERIFY(regA.hasValue());
    std::fill(regA.value().begin(), regA.value().end(), 0x6AU);
    ImageSamples{1024, 1, GraphicsPixelFormat::Mono8}.addTo(builder, builder.seal(std::move(regA).value()), "ch0");

    auto heights = builder.reserve<float>(16U * 8U, 64U);
    QVERIFY(heights.hasValue());
    std::fill(heights.value().begin(), heights.value().end(), 1.5F);
    RangeFrame range;
    range.width = 16;
    range.height = 8;
    GraphicsResourceSamples(builder, "rng0", {}, 16, 8)
        .add(builder.seal(std::move(heights).value()), GraphicsChannelRole::CoordinateC, range.z.samples);
    builder.addRange("rng0", std::move(range));

    // Attempting to exceed sampleBytes (2048) returns Capacity immediately, leaving builder valid.
    auto overflow = builder.reserve<std::uint8_t>(1024U, 64U);
    QVERIFY(!overflow);
    QCOMPARE(overflow.error(), GraphicsFrameError::Capacity);

    auto frameRes = std::move(builder).publish();
    QVERIFY(frameRes.hasValue());
    const GraphicsFrame& built = frameRes.value();
    QCOMPARE(imageBytesRef(built).allocation().get(),
             samplesOf(built, built.ranges()[0].payload.z.samples).allocation().get());
    QCOMPARE(session.publish(built), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return hostObserver.frameCount() == 1U; }));
}

void GraphicsFramePlaneTests::installMappingFailureIsPerClassProvisioningFailure()
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"fp-mapfail", 0U, 4096U}).value();
    GraphicsSharedBroker broker(engine);
    auto hostHolder = GraphicsFramePlaneHost::create(broker);
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();

    std::string err;
    std::mutex eventMutex;
    std::optional<GraphicsSessionEvent> readerEnded;
    std::mutex observationMutex;
    std::vector<GraphicsFrameResourceObservation> peerObservations;
    GraphicsPeerOptions opts;
    opts.onSessionEvent = [&](const GraphicsSessionEvent& ev) {
        if (ev.kind == GraphicsSessionEvent::Kind::Ended) {
            std::lock_guard<std::mutex> lock(eventMutex);
            readerEnded = ev;
        }
    };
    opts.onResourceObservation = [&](const GraphicsFrameResourceObservation& observation) {
        std::lock_guard<std::mutex> lock(observationMutex);
        peerObservations.push_back(observation);
    };
    // Drive the reader session with a fake host sending an Install whose mappedBytes exceeds the region size.
    auto hostChan = Ipc::native::IpcChannel::createHost(&err);
    QVERIFY2(hostChan != nullptr, err.c_str());
    std::array<std::uint8_t, kNonceBytes> nonce{};
    QVERIFY(generateNonce128(nonce, &err));
    const std::string token = encodeInvitationToken(hostChan->childEndpoint(), nonce);

    std::optional<GraphicsPeerConnectResult> connectRes;
    std::thread peerThread([&] {
        connectRes.emplace(GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Reader, std::move(opts)));
    });
    const auto joinPeerThread = qScopeGuard([&] {
        if (peerThread.joinable()) peerThread.join();
    });
    QVERIFY(hostChan->waitForPeer(QCoreApplication::applicationPid(), graphics_test::hangLimitMs, &err));
    Ipc::native::IpcChannel::Message helloMsg;
    QCOMPARE(hostChan->receive(&helloMsg, graphics_test::hangLimitMs, &err), Ipc::native::IpcChannel::ReceiveStatus::Message);
    HelloMessage hello;
    QVERIFY(decodeHello(helloMsg.payload, &hello));
    WelcomeMessage welcome;
    welcome.peerId = 400U;
    welcome.epoch = 1U;
    welcome.domainId = 1U;
    QVERIFY(hostChan->send(encodeWelcome(welcome), &err));
    peerThread.join();
    QVERIFY(connectRes.has_value() && *connectRes);

    Ipc::native::Error regionError;
    auto region = Ipc::NativeSharedRegion::create(4096, &regionError);
    QVERIFY2(region != nullptr, err.c_str());
    Ipc::RegionDescriptor desc = region->exportReadOnlyDescriptor(&regionError);
    QVERIFY(desc.valid());

    // Claim mappedBytes far larger than the actual section size so mapBacking fails cleanly.
    InstallMessage badInstall;
    badInstall.allocationId = 1U;
    badInstall.mappedBytes = 1024ULL * 1024ULL * 1024ULL;
    badInstall.payloadOffset = 64U;
    badInstall.payloadCapacity = 256U;
    badInstall.alignment = 64U;
    QVERIFY(hostChan->sendReadOnlyDescriptor(encodeInstall(badInstall), desc, &err));

    // One unmappable backing is a typed per-class provisioning failure, not session death: the
    // session stays alive, the backing is not counted as mapped, and the failure is reported with
    // peer/platform-allocation evidence for its exact class.
    QVERIFY(waitUntil([&] {
        return connectRes.has_value() && *connectRes
            && connectRes->session->stats().installFailures == 1U;
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    QVERIFY(!connectRes->session->isClosed());
    {
        std::lock_guard<std::mutex> lock(eventMutex);
        QVERIFY(!readerEnded.has_value());
    }
    QCOMPARE(connectRes->session->stats().installs, std::uint64_t{0U});
    QCOMPARE(connectRes->session->stats().mappedBackings, std::size_t{0U});
    {
        std::lock_guard<std::mutex> lock(observationMutex);
        QCOMPARE(peerObservations.size(), std::size_t{1U});
        const auto& observation = peerObservations.front();
        QCOMPARE(observation.transition, GraphicsResourceTransition::InstallFailed);
        QCOMPARE(observation.evidence.component, GraphicsResourceComponent::Peer);
        QCOMPARE(observation.evidence.cause, GraphicsResourceCause::PlatformAllocation);
        QCOMPARE(observation.bytes, std::optional<std::size_t>{256U});
        QCOMPARE(observation.alignment, std::optional<std::size_t>{64U});
        QCOMPARE(observation.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation});
    }

    // A later good install still works on the same session.
    InstallMessage goodInstall;
    goodInstall.allocationId = 2U;
    goodInstall.mappedBytes = 4096U;
    goodInstall.payloadOffset = 64U;
    goodInstall.payloadCapacity = 256U;
    goodInstall.alignment = 64U;
    Ipc::RegionDescriptor goodDesc = region->exportReadOnlyDescriptor(&regionError);
    QVERIFY(goodDesc.valid());
    QVERIFY(hostChan->sendReadOnlyDescriptor(encodeInstall(goodInstall), goodDesc, &err));
    QVERIFY(waitUntil([&] { return connectRes->session->stats().mappedBackings == 1U; }));
    QVERIFY(!connectRes->session->isClosed());
}

void GraphicsFramePlaneTests::installMappingFailureLeavesOtherClassesWorking()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-mapfail-peer", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::mutex observationMutex;
    std::vector<GraphicsFrameResourceObservation> peerObservations;
    GraphicsPeerOptions peerOptions;
    peerOptions.onResourceObservation = [&](const GraphicsFrameResourceObservation& observation) {
        std::lock_guard<std::mutex> lock(observationMutex);
        peerObservations.push_back(observation);
    };

    // The second 512-byte backing the peer is asked to map fails deterministically; every other
    // mapping (including the first 512-byte backing and both 256-byte backings) succeeds.
    const graphics_backend_testing::ScopedMapBackingFailure failSecond512(512U, 2U);
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}, {512U, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer, peerOptions);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *prod.acc.session;

    QVERIFY(waitUntil([&] {
        return session.stats().installFailures == 1U && session.stats().mappedBackings == 3U
            && session.availableCreditsFor(256U, 64U) == 2U
            && session.availableCreditsFor(512U, 64U) == 1U;
    }));
    // The session survives on both sides; the failed backing is counted nowhere on the peer.
    QVERIFY(!session.isClosed());
    QVERIFY(!hostSession.hasEnded());
    QCOMPARE(session.stats().installs, std::uint64_t{3U});

    // The failed class reports a typed provisioning failure through its demand observation.
    QVERIFY(session.demandClass(512U, 64U));
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->pendingSequence == 0U
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation}
            && observation->provisioningEvidence
            && observation->provisioningEvidence->component == GraphicsResourceComponent::Peer
            && observation->provisioningEvidence->cause == GraphicsResourceCause::PlatformAllocation;
    }));
    {
        const auto observation = session.classDemandObservation(512U, 64U);
        QVERIFY(observation.has_value());
        QCOMPARE(observation->provisioningFailedBackings, std::size_t{1U});
    }
    {
        std::lock_guard<std::mutex> lock(observationMutex);
        QCOMPARE(peerObservations.size(), std::size_t{1U});
        const auto& failure = peerObservations.front();
        QCOMPARE(failure.transition, GraphicsResourceTransition::InstallFailed);
        QCOMPARE(failure.bytes, std::optional<std::size_t>{512U});
        QCOMPARE(failure.alignment, std::optional<std::size_t>{64U});
        QCOMPARE(failure.evidence.component, GraphicsResourceComponent::Peer);
        QCOMPARE(failure.evidence.cause, GraphicsResourceCause::PlatformAllocation);
        QCOMPARE(failure.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation});
    }

    // No retry churn for the failed backing: the host never reinstalls it, its lease stays
    // outstanding and charged host-side, and the one demand above produced at most the single
    // E2 growth backing for the class (which maps fine). After settling, nothing moves again.
    QVERIFY(waitUntil([&] { return session.stats().mappedBackings == 4U; }));
    QCOMPARE(session.availableCreditsFor(512U, 64U), 2U);
    const std::uint64_t installsAfterDemand = hostSession.stats().installs;
    QVERIFY(installsAfterDemand == 4U || installsAfterDemand == 5U);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    QCOMPARE(hostSession.stats().installs, installsAfterDemand);
    QCOMPARE(session.stats().installFailures, std::uint64_t{1U});
    QCOMPARE(session.classDemandObservation(512U, 64U)->provisioningFailedBackings, std::size_t{1U});
    QVERIFY(!session.isClosed());
    QVERIFY(!hostSession.hasEnded());

    // The other class keeps working end to end, and the failed class's one successfully mapped
    // credit is still usable.
    QVERIFY(publishWhenCredited(session, 0x5BU, 256U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    QVERIFY(publishWhenCredited(session, 0x5CU, 512U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
}

void GraphicsFramePlaneTests::installFailureWaitReportsPlatformAllocation()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // The host resolved the demand as GrantScheduled, but the install for that class then failed
    // to map on this peer. A wait that relies on the resolved demand must report the effective
    // outcome PlatformAllocation (not the host's GrantScheduled) for that very sequence: downstream
    // consumers turn this outcome into resource incidents.
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    std::string error;
    Ipc::native::Error regionError;
    auto region = Ipc::NativeSharedRegion::create(4096, &regionError);
    QVERIFY2(region != nullptr, error.c_str());

    const auto receiveDemand = [&](const std::uint64_t expectedSequence) {
        for (;;) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            ClassDemandMessage demand;
            if (!decodeClassDemand(message.payload, &demand)) continue;
            QCOMPARE(demand.sequence, expectedSequence);
            QCOMPARE(demand.bytes, std::uint64_t{512U});
            QCOMPARE(demand.alignment, std::uint64_t{64U});
            return;
        }
    };
    const auto sendInstall = [&](const GraphicsAllocationId allocationId) {
        InstallMessage install;
        install.allocationId = allocationId;
        install.access = GraphicsBackingAccess::Writable;
        install.mappedBytes = 4096U;
        install.payloadOffset = 64U;
        install.payloadCapacity = 512U;
        install.alignment = 64U;
        const Ipc::RegionDescriptor descriptor = region->exportWritableDescriptor(&regionError);
        QVERIFY(descriptor.valid());
        QVERIFY2(raw.channel->sendWithDescriptor(encodeInstall(install), descriptor, &error), error.c_str());
    };
    const auto failInstall = [&](const GraphicsAllocationId allocationId, const std::uint64_t expectedFailures) {
        const graphics_backend_testing::ScopedMapBackingFailure failFirst512(512U, 1U);
        sendInstall(allocationId);
        QVERIFY(waitUntil([&] { return session.stats().installFailures == expectedFailures; }));
    };

    QVERIFY(session.demandClass(512U, 64U));
    receiveDemand(1U);
    QVERIFY(raw.channel->send(encodeClassDemandResult({512U, 64U, 1U, ClassDemandOutcome::GrantScheduled}), &error));
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->resolvedSequence == 1U && observation->pendingSequence == 0U;
    }));

    failInstall(10U, 1U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U
            && observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation};
    }));
    QVERIFY(!session.isClosed());

    // No credit ever arrives, yet the wait based its outcome on sequence 1: it must carry the
    // provisioning failure as that demand's effective outcome.
    GraphicsCreditWaitDemand waited;
    QCOMPARE(session.waitForCredit(512U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(400),
                 nullptr, 0U, &waited),
        GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waited.demandSequence, std::uint64_t{1U});
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation});
    QCOMPARE(waited.peerId, session.peerId());
    QCOMPARE(waited.epoch, session.epoch());
    QCOMPARE(waited.bytes, std::size_t{512U});
    QCOMPARE(waited.alignment, std::size_t{64U});
    QVERIFY(!session.isClosed());
#endif
}

void GraphicsFramePlaneTests::installFailureNoGrowthUntilReservationSerialChanges()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // A current provisioning failure counts as a no-growth outcome even when the host answered
    // GrantScheduled: while the admission generation and reservation serial are unchanged it
    // suppresses a new demand and makes a wait holding every credit SelfDependent. Submitting a
    // reserved credit of the class changes the serial, so the next wait demands again.
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    std::string error;
    Ipc::native::Error regionError;
    auto region = Ipc::NativeSharedRegion::create(4096, &regionError);
    QVERIFY2(region != nullptr, error.c_str());

    const auto receiveDemand = [&](const std::uint64_t expectedSequence) {
        for (;;) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            ClassDemandMessage demand;
            if (!decodeClassDemand(message.payload, &demand)) continue;
            QCOMPARE(demand.sequence, expectedSequence);
            QCOMPARE(demand.bytes, std::uint64_t{512U});
            QCOMPARE(demand.alignment, std::uint64_t{64U});
            return;
        }
    };
    const auto sendInstall = [&](const GraphicsAllocationId allocationId) {
        InstallMessage install;
        install.allocationId = allocationId;
        install.access = GraphicsBackingAccess::Writable;
        install.mappedBytes = 4096U;
        install.payloadOffset = 64U;
        install.payloadCapacity = 512U;
        install.alignment = 64U;
        const Ipc::RegionDescriptor descriptor = region->exportWritableDescriptor(&regionError);
        QVERIFY(descriptor.valid());
        QVERIFY2(raw.channel->sendWithDescriptor(encodeInstall(install), descriptor, &error), error.c_str());
    };
    const auto sendGrant = [&](const GraphicsAllocationId allocationId, const GraphicsLeaseId leaseId,
                               const std::uint32_t generation) {
        GrantMessage grant;
        grant.allocationId = allocationId;
        grant.leaseId = leaseId;
        grant.generation = generation;
        grant.classBytes = 512U;
        grant.alignment = 64U;
        grant.mappedBytes = 4096U;
        grant.payloadOffset = 64U;
        QVERIFY2(raw.channel->send(encodeGrant(grant), &error), error.c_str());
    };

    QVERIFY(raw.channel->send(encodeClassUpdate({{{512U, 64U, 2U}}}), &error));
    QVERIFY(waitUntil([&] { return session.classState(512U, 64U) == GraphicsClassState::Cold; }));
    sendInstall(11U);
    sendInstall(12U);
    sendGrant(11U, 601U, 1U);
    sendGrant(12U, 602U, 2U);
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(512U, 64U) == 2U; }));

    QVERIFY(session.demandClass(512U, 64U));
    receiveDemand(1U);
    QVERIFY(raw.channel->send(encodeClassDemandResult({512U, 64U, 1U, ClassDemandOutcome::GrantScheduled}), &error));
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->resolvedSequence == 1U && observation->pendingSequence == 0U;
    }));

    {
        const graphics_backend_testing::ScopedMapBackingFailure failFirst512(512U, 1U);
        sendInstall(10U);
        QVERIFY(waitUntil([&] { return session.stats().installFailures == 1U; }));
    }
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U;
    }));

    // Hold every credit of the class as this invocation's own unsubmitted outputs.
    GraphicsFrame heldA = makeFilledImageFrame(*session.context(), 0x61U, 512U);
    GraphicsFrame heldB = makeFilledImageFrame(*session.context(), 0x62U, 512U);
    QVERIFY(heldA.isValid());
    QVERIFY(heldB.isValid());
    QCOMPARE(session.availableCreditsFor(512U, 64U), std::size_t{0U});

    // Still the same generation and reservation serial: the provisioning failure is the current
    // no-growth result, so a wait holding all credits cannot end before this invocation finishes.
    QCOMPARE(session.creditProgress(512U, 64U, 2U), GraphicsCreditProgress::SelfDependent);
    GraphicsCreditWaitDemand waited;
    QCOMPARE(session.waitForCredit(512U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(1500),
                 nullptr, 2U, &waited),
        GraphicsCreditWaitStatus::SelfDependent);
    QCOMPARE(waited.demandSequence, std::uint64_t{1U});
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation});

    // Submitting both reserved credits changes the reservation serial: the failure no longer
    // describes the current reservation, so the next wait queues and relies on a fresh demand.
    QCOMPARE(session.publish(heldA), GraphicsPublishResult::Sent);
    QCOMPARE(session.publish(heldB), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return session.stats().frames == 2U; }));

    GraphicsCreditWaitDemand waitedAfterSerial;
    GraphicsCreditWaitStatus statusAfterSerial = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        statusAfterSerial = session.waitForCredit(512U, 64U,
            std::chrono::steady_clock::now() + std::chrono::milliseconds(1200), nullptr, 0U, &waitedAfterSerial);
    });
    const auto joinWaiter = qScopeGuard([&] {
        if (waiter.joinable()) waiter.join();
    });
    receiveDemand(2U);
    QVERIFY(raw.channel->send(encodeClassDemandResult({512U, 64U, 2U, ClassDemandOutcome::Capacity}), &error));
    waiter.join();
    QCOMPARE(statusAfterSerial, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waitedAfterSerial.demandSequence, std::uint64_t{2U});
    QCOMPARE(waitedAfterSerial.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});
    QVERIFY(!session.isClosed());
#endif
}

void GraphicsFramePlaneTests::installFailureRetireClearsRecordForReuse()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // Retire clears a failed backing's record: its class accounting drops, the same allocation id
    // can be installed again, and a Retire after that second install is the last valid one (the
    // next names nothing installed and ends the session as UnknownBacking).
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    std::string error;
    Ipc::native::Error regionError;
    auto region = Ipc::NativeSharedRegion::create(4096, &regionError);
    QVERIFY2(region != nullptr, error.c_str());

    const auto sendInstall = [&](const GraphicsAllocationId allocationId) {
        InstallMessage install;
        install.allocationId = allocationId;
        install.access = GraphicsBackingAccess::Writable;
        install.mappedBytes = 4096U;
        install.payloadOffset = 64U;
        install.payloadCapacity = 512U;
        install.alignment = 64U;
        const Ipc::RegionDescriptor descriptor = region->exportWritableDescriptor(&regionError);
        QVERIFY(descriptor.valid());
        QVERIFY2(raw.channel->sendWithDescriptor(encodeInstall(install), descriptor, &error), error.c_str());
    };
    const auto sendRetire = [&](const GraphicsAllocationId allocationId) {
        RetireMessage retire;
        retire.allocationId = allocationId;
        retire.access = GraphicsBackingAccess::Writable;
        QVERIFY2(raw.channel->send(encodeRetire(retire), &error), error.c_str());
    };

    {
        const graphics_backend_testing::ScopedMapBackingFailure failFirst512(512U, 1U);
        sendInstall(10U);
        QVERIFY(waitUntil([&] { return session.stats().installFailures == 1U; }));
    }
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U
            && observation->provisioningEvidence.has_value();
    }));
    QCOMPARE(session.stats().mappedBackings, std::size_t{0U});
    QVERIFY(!session.isClosed());

    sendRetire(10U);
    QVERIFY(waitUntil([&] { return session.stats().retires == 1U; }));
    {
        const auto observation = session.classDemandObservation(512U, 64U);
        QVERIFY(observation.has_value());
        QCOMPARE(observation->provisioningFailedBackings, std::size_t{0U});
        QVERIFY(!observation->provisioningEvidence.has_value());
    }
    QVERIFY(!session.isClosed());

    // The record is gone, so the same id installs cleanly now that the probe scope has ended.
    sendInstall(10U);
    QVERIFY(waitUntil([&] {
        return session.stats().mappedBackings == 1U && session.stats().installs == 1U;
    }));
    QCOMPARE(session.stats().installFailures, std::uint64_t{1U});
    QVERIFY(!session.isClosed());

    sendRetire(10U);
    QVERIFY(waitUntil([&] {
        return session.stats().retires == 2U && session.stats().mappedBackings == 0U;
    }));
    QVERIFY(!session.isClosed());

    // Nothing of this id remains installed or failed: this Retire is an UnknownBacking failure.
    sendRetire(10U);
    QVERIFY(waitUntil([&] { return session.isClosed(); }));
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(raw.mutex);
        return raw.ended.has_value();
    }));
    {
        std::lock_guard<std::mutex> lock(raw.mutex);
        QCOMPARE(raw.ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(raw.ended->protocolError, GraphicsProtocolError::UnknownBacking);
    }
#endif
}

void GraphicsFramePlaneTests::installFailureFenceClearsUntilNewFailure()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires frame-plane probes");
#else
    // Fencing starts a new admission generation with no provisioning-failure claim: the class
    // reports the host's last outcome again and demands afresh, until a new failed install
    // re-records the failure under the new generation. The old failed backings stay counted in
    // provisioningFailedBackings throughout, even while no claim stands.
    RawHostPeer raw;
    QVERIFY(raw.connect());
    auto& session = *raw.peer.session;
    std::string error;
    Ipc::native::Error regionError;
    auto region = Ipc::NativeSharedRegion::create(4096, &regionError);
    QVERIFY2(region != nullptr, error.c_str());

    const auto receiveDemand = [&](const std::uint64_t expectedSequence) {
        for (;;) {
            Ipc::native::IpcChannel::Message message;
            QCOMPARE(raw.channel->receive(&message, graphics_test::hangLimitMs, &error), Ipc::native::IpcChannel::ReceiveStatus::Message);
            ClassDemandMessage demand;
            if (!decodeClassDemand(message.payload, &demand)) continue;
            QCOMPARE(demand.sequence, expectedSequence);
            QCOMPARE(demand.bytes, std::uint64_t{512U});
            QCOMPARE(demand.alignment, std::uint64_t{64U});
            return;
        }
    };
    const auto sendInstall = [&](const GraphicsAllocationId allocationId) {
        InstallMessage install;
        install.allocationId = allocationId;
        install.access = GraphicsBackingAccess::Writable;
        install.mappedBytes = 4096U;
        install.payloadOffset = 64U;
        install.payloadCapacity = 512U;
        install.alignment = 64U;
        const Ipc::RegionDescriptor descriptor = region->exportWritableDescriptor(&regionError);
        QVERIFY(descriptor.valid());
        QVERIFY2(raw.channel->sendWithDescriptor(encodeInstall(install), descriptor, &error), error.c_str());
    };
    const auto failInstall = [&](const GraphicsAllocationId allocationId, const std::uint64_t expectedFailures) {
        const graphics_backend_testing::ScopedMapBackingFailure failFirst512(512U, 1U);
        sendInstall(allocationId);
        QVERIFY(waitUntil([&] { return session.stats().installFailures == expectedFailures; }));
    };

    QVERIFY(session.demandClass(512U, 64U));
    receiveDemand(1U);
    QVERIFY(raw.channel->send(encodeClassDemandResult({512U, 64U, 1U, ClassDemandOutcome::GrantScheduled}), &error));
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->resolvedSequence == 1U && observation->pendingSequence == 0U;
    }));

    failInstall(10U, 1U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U
            && observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation};
    }));

    // The fence a consumer installs before Deactivate/reactivation clears the claim at once: the
    // evidence and the outcome replacement go, but the fenced backing stays counted until Retire.
    QVERIFY(session.fenceClassDemand(512U, 64U).has_value());
    {
        const auto observation = session.classDemandObservation(512U, 64U);
        QVERIFY(observation.has_value());
        QCOMPARE(observation->resolvedSequence, std::uint64_t{1U});
        QCOMPARE(observation->resolvedOutcome,
            std::optional<ClassDemandOutcome>{ClassDemandOutcome::GrantScheduled});
        QCOMPARE(observation->provisioningFailedBackings, std::size_t{1U});
        QVERIFY(!observation->provisioningEvidence.has_value());
    }

    // The new generation demands afresh instead of relying on the fenced run's resolved demand.
    GraphicsCreditWaitDemand waited;
    GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Ready;
    std::thread waiter([&] {
        status = session.waitForCredit(512U, 64U, std::chrono::steady_clock::now() + std::chrono::milliseconds(1200),
            nullptr, 0U, &waited);
    });
    // On an early test failure, release the gate and join, so a joinable thread is never destroyed.
    const auto joinWaiter = qScopeGuard([&] {
        GraphicsFramePlaneTestProbe::creditWaitRefreshPasses.store(-1);
        if (waiter.joinable()) waiter.join();
    });
    receiveDemand(2U);
    QVERIFY(raw.channel->send(encodeClassDemandResult({512U, 64U, 2U, ClassDemandOutcome::Capacity}), &error));
    waiter.join();
    QCOMPARE(status, GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(waited.demandSequence, std::uint64_t{2U});
    QCOMPARE(waited.demandOutcome, std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity});

    // A new failure under the new generation re-records the claim; the fenced backing stays counted.
    failInstall(11U, 2U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 2U
            && observation->provisioningEvidence.has_value()
            && observation->provisioningEvidence->component == GraphicsResourceComponent::Peer
            && observation->provisioningEvidence->cause == GraphicsResourceCause::PlatformAllocation
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation};
    }));
    QVERIFY(!session.isClosed());

    const auto sendRetire = [&](const GraphicsAllocationId allocationId) {
        RetireMessage retire;
        retire.allocationId = allocationId;
        retire.access = GraphicsBackingAccess::Writable;
        QVERIFY2(raw.channel->send(encodeRetire(retire), &error), error.c_str());
    };

    // Retiring the new claim's own backing ends the claim even though the fenced-out backing 10
    // remains held and counted: the count drops to 1, the evidence goes, and the host outcome shows.
    sendRetire(11U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U
            && !observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity};
    }));

    // A second cycle pins the opposite retire order: two failures under one claim, a fence, then a
    // new failure under the next claim. Retiring a fenced-out backing must not end the new claim,
    // and retiring the new claim's own backing must end it while fenced-out backings remain counted.
    failInstall(12U, 3U);
    failInstall(13U, 4U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 3U
            && observation->provisioningEvidence.has_value();
    }));
    QVERIFY(session.fenceClassDemand(512U, 64U).has_value());
    {
        const auto observation = session.classDemandObservation(512U, 64U);
        QVERIFY(observation.has_value());
        QCOMPARE(observation->provisioningFailedBackings, std::size_t{3U});
        QVERIFY(!observation->provisioningEvidence.has_value());
    }
    failInstall(14U, 5U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 4U
            && observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation};
    }));

    sendRetire(12U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 3U
            && observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::PlatformAllocation};
    }));

    sendRetire(14U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 2U
            && !observation->provisioningEvidence.has_value()
            && observation->resolvedOutcome
                == std::optional<ClassDemandOutcome>{ClassDemandOutcome::Capacity};
    }));

    sendRetire(13U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 1U
            && !observation->provisioningEvidence.has_value();
    }));
    sendRetire(10U);
    QVERIFY(waitUntil([&] {
        const auto observation = session.classDemandObservation(512U, 64U);
        return observation && observation->provisioningFailedBackings == 0U
            && !observation->provisioningEvidence.has_value();
    }));
    QVERIFY(!session.isClosed());
#endif
}

// ---------------------------------------------------------------------------------------------------------------
// 12. Class target lowering (setClassTargets)
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::loweringTheTargetReturnsIdleCreditsAndFreesTheirBacking()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-lower-idle", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 4U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *prod.acc.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 4U; }));
    QCOMPARE(hostSession.stats().installs, std::uint64_t{4U});
    const std::size_t managedBefore = engine.stats().managedBytes;
    QVERIFY(managedBefore > 0U);

    const GraphicsBackingClass lowered{256U, 64U, 2U};
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    QVERIFY(waitUntil([&] {
        return hostSession.stats().retiredCredits == 2U && session.availableCredits() == 2U
            && session.stats().mappedBackings == 2U;
    }));

    const GraphicsFramePlaneStats stats = hostSession.stats();
    QCOMPARE(stats.retiredBytes, std::uint64_t{2U * 256U});
    QCOMPARE(stats.retirePending, std::size_t{0U});
    QVERIFY(stats.reclaims >= 1U);
    QVERIFY(waitUntil([&] { return session.stats().retires == 2U; }));
    QCOMPARE(broker.grantedCredits(hostSession.peerId(), hostSession.epoch()), std::size_t{2U});
    // The two freed backings left the global accounting and were not granted again.
    QCOMPARE(engine.stats().managedBytes * 2U, managedBefore);
    QCOMPARE(hostSession.stats().grants, std::uint64_t{4U});
    QVERIFY(!session.isClosed());

    QVERIFY(publishWhenCredited(session, 0x5AU));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
}

void GraphicsFramePlaneTests::inUseCreditAtLoweringIsRetiredAfterItsLastReleaseAndNeverRegranted()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-lower-inuse", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *prod.acc.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 2U; }));

    // The worker publishes and keeps its frame: the writer lease retains that backing, so it is in use.
    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x31U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    GraphicsAllocationId inUseId = 0;
    for (GraphicsAllocationId id = 1U; id <= 2U; ++id) {
        const auto state = broker.backingState(id);
        if (state && state.value() == GraphicsBackingState::Shared) inUseId = id;
    }
    QVERIFY(inUseId != 0U);

    const GraphicsBackingClass lowered{256U, 64U, 1U};
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    QVERIFY(waitUntil([&] { return hostSession.stats().retirePending == 1U; }));
    // Nothing is revoked while the credit is in use: the backing stays intact and the producer keeps its idle credit.
    QCOMPARE(hostSession.stats().retiredCredits, std::uint64_t{0U});
    QCOMPARE(session.availableCredits(), std::size_t{1U});
    QVERIFY(broker.backingState(inUseId).hasValue());
    QCOMPARE(imageBytesRef(held)[0], std::uint8_t{0x31U});
    QCOMPARE(imageBytesRef(held)[255], std::uint8_t{0x31U});

    // Its last release retires it instead of regranting it.
    held = {};
    QVERIFY(waitUntil([&] { return hostSession.stats().retiredCredits == 1U && hostSession.stats().retirePending == 0U; }));
    QVERIFY(waitUntil([&] { return !broker.backingState(inUseId).hasValue(); }));
    QVERIFY(waitUntil([&] { return session.stats().mappedBackings == 1U; }));
    QCOMPARE(session.availableCredits(), std::size_t{1U});
    QCOMPARE(hostSession.stats().grants, std::uint64_t{2U});
    QCOMPARE(hostSession.stats().retiredBytes, std::uint64_t{256U});
    QVERIFY(!session.isClosed());
}

void GraphicsFramePlaneTests::producerKeepsTheTargetCreditsInSteadyStateAfterLowering()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-lower-steady", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    constexpr std::size_t kTarget = 3U;
    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 5U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *prod.acc.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 5U; }));

    // Traffic keeps flowing while the target is lowered.
    const GraphicsBackingClass lowered{256U, 64U, kTarget};
    for (int index = 0; index < 20; ++index) {
        QVERIFY(publishWhenCredited(session, static_cast<std::uint8_t>(index)));
    }
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U)));
    for (int index = 20; index < 60; ++index) {
        QVERIFY(publishWhenCredited(session, static_cast<std::uint8_t>(index)));
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == 60U; }));
    QVERIFY(waitUntil([&] {
        return hostSession.stats().retiredCredits == 2U && hostSession.stats().retirePending == 0U;
    }));

    // Exactly the target's worth of backings remain: nothing was freed below it, nothing is granted above it.
    QVERIFY(waitUntil([&] { return session.stats().mappedBackings == kTarget; }));
    QVERIFY(waitUntil([&] { return session.availableCredits() >= kTarget - 1U; }));
    QVERIFY(session.availableCredits() <= kTarget);
    for (int index = 0; index < 20; ++index) {
        QVERIFY(publishWhenCredited(session, static_cast<std::uint8_t>(index)));
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == 80U; }));
    QVERIFY(waitUntil([&] { return session.availableCredits() >= kTarget - 1U; }));
    QVERIFY(session.availableCredits() <= kTarget);
    QCOMPARE(hostSession.stats().retiredCredits, std::uint64_t{2U});
    QCOMPARE(session.stats().mappedBackings, kTarget);
    QVERIFY(!session.isClosed());
}

void GraphicsFramePlaneTests::raisingTheTargetAfterLoweringRegrowsAlsoWhileRetirementsArePending()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-lower-regrow", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(100U, producer, {{256U, 64U, 4U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto prod = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(prod.acc && prod.conn);
    GraphicsFramePlanePeerSession& session = *prod.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *prod.acc.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 4U; }));

    const GraphicsBackingClass two{256U, 64U, 2U};
    const GraphicsBackingClass four{256U, 64U, 4U};
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&two, 1U)));
    QVERIFY(waitUntil([&] { return hostSession.stats().retiredCredits == 2U && session.availableCredits() == 2U; }));

    // Raising again regrows through the normal prepare path; the retired backings are replaced by new ones.
    QVERIFY(hostSession.prepareClasses(Span<const GraphicsBackingClass>(&four, 1U)));
    QVERIFY(waitUntil([&] { return session.availableCredits() == 4U; }));
    QCOMPARE(hostSession.stats().grants, std::uint64_t{6U});
    QCOMPARE(hostSession.stats().installs, std::uint64_t{6U});

    // Lower again while a credit is in use, so one retirement stays pending, then raise before it completes.
    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x31U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&two, 1U)));
    QVERIFY(waitUntil([&] {
        return hostSession.stats().retiredCredits == 3U && hostSession.stats().retirePending == 1U
            && session.availableCredits() == 2U;
    }));
    QVERIFY(hostSession.setClassTargets(Span<const GraphicsBackingClass>(&four, 1U)));
    QVERIFY(waitUntil([&] { return session.availableCredits() == 3U && hostSession.stats().retirePending == 0U; }));

    // The in-use credit is no longer above the target, so its last release keeps it instead of retiring it.
    const std::uint64_t releasesBefore = hostSession.stats().releases;
    held = {};
    QVERIFY(waitUntil([&] { return hostSession.stats().releases > releasesBefore; }));
    QVERIFY(publishWhenCredited(session, 0x62U));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
    QVERIFY(waitUntil([&] { return session.availableCredits() >= 3U; }));
    QCOMPARE(hostSession.stats().retiredCredits, std::uint64_t{3U});
    QVERIFY(!session.isClosed());
}

void GraphicsFramePlaneTests::loweringRacingAFairnessReclaimStaysConsistent()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-lower-race-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-lower-race-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invA = host.createProducerInvitation(100U, producerA, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invA != nullptr, err.c_str());
    auto a = connectPeer(host, *invA, GraphicsPeerRole::Producer);
    QVERIFY(a.acc && a.conn);
    QVERIFY(waitUntil([&] { return a.conn.session->availableCredits() == 2U; }));

    // B demands the whole budget, which makes the broker ask A for a fairness Reclaim, while A's target is lowered.
    auto invB = host.createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invB != nullptr, err.c_str());
    const GraphicsBackingClass lowered{256U, 64U, 1U};
    auto lowerFuture = std::async(std::launch::async, [&] {
        return a.acc.session->setClassTargets(Span<const GraphicsBackingClass>(&lowered, 1U));
    });
    auto b = connectPeer(host, *invB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(lowerFuture.get());

    // Whatever the order, every backing of A is freed exactly once and the counts stay consistent.
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().retires == 2U; }));
    QVERIFY(waitUntil([&] { return a.conn.session->stats().mappedBackings == 0U; }));
    QVERIFY(a.acc.session->stats().retiredCredits <= 1U);
    QCOMPARE(a.conn.session->availableCredits(), std::size_t{0U});
    QCOMPARE(broker.grantedCredits(a.acc.session->peerId(), a.acc.session->epoch()), std::size_t{0U});
    QVERIFY(!a.conn.session->isClosed());
    QVERIFY(!a.acc.session->hasEnded());
    QVERIFY(!b.conn.session->isClosed());
}

// ---------------------------------------------------------------------------------------------------------------
// 13. One authenticated peer holding Write and Read capability together (bidirectional peer)
// ---------------------------------------------------------------------------------------------------------------

namespace {

#ifdef Q_OS_WIN
/** The page protection the OS reports for the view that contains @p address (0 when the query fails). */
unsigned long pageProtection(const void* const address)
{
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) == 0U) return 0UL;
    return static_cast<unsigned long>(info.Protect);
}
#endif

/** One engine, broker and host with a bidirectional peer connected in this process. */
struct DualRig
{
    explicit DualRig(const char* const name, const std::size_t creditCount)
        : engine({1024U * 1024U})
        , producer(engine.registerProducer({name, 0U, 1024U * 1024U}).value())
        , broker(engine)
        , slotCount(creditCount)
    {
        readerObserver.retainFrames = true;
        hostObserver.retainFrames = true;
        auto created = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
        if (!created.hasValue()) return;
        host = std::move(created).value();
    }

    /** Invites, connects and waits for the initial credits. */
    bool connectDual(const GraphicsPeerId peerId = 100U)
    {
        if (!host) return false;
        std::string err;
        auto invitation = host->createReadWriteInvitation(peerId, producer, {{256U, 64U, slotCount}}, &err);
        if (!invitation || invitation->role() != GraphicsPeerRole::ReadWrite) return false;
        dual = connectPeer(*host, *invitation, GraphicsPeerRole::ReadWrite, readerObserver.options());
        if (!dual.acc || !dual.conn) return false;
        return waitUntil([&] { return dual.conn.session->availableCredits() == slotCount; });
    }

    GraphicsFramePlanePeerSession& session() { return *dual.conn.session; }
    GraphicsFramePlaneHostSession& hostSession() { return *dual.acc.session; }

    GraphicsEngine engine;
    GraphicsProducer producer;
    GraphicsSharedBroker broker;
    std::size_t slotCount = 1U;
    HostObserver hostObserver;
    ReaderObserver readerObserver;
    std::unique_ptr<GraphicsFramePlaneHost> host;
    Connected dual;
};

/** The broker identity of the storage a host-retained frame references (the frame's first image). */
GraphicsBrokerBackingIdentity brokerIdentityOf(GraphicsSharedBroker& broker, const GraphicsFrame& frame)
{
    const auto identity = broker.identifyLocalView(*imageBytesRef(frame).allocation().get());
    return identity.hasValue() ? identity.value() : GraphicsBrokerBackingIdentity{};
}

} // namespace

void GraphicsFramePlaneTests::bidirectionalInstallAndRetireCodecCarryTheAccessRight()
{
    InstallMessage install;
    install.allocationId = 7U;
    install.mappedBytes = 4096U;
    install.payloadOffset = 64U;
    install.payloadCapacity = 256U;
    install.alignment = 64U;
    install.access = GraphicsBackingAccess::Writable;
    InstallMessage decoded;
    QVERIFY(decodeInstall(encodeInstall(install), &decoded));
    QCOMPARE(decoded.access, GraphicsBackingAccess::Writable);
    install.access = GraphicsBackingAccess::ReadOnly;
    QVERIFY(decodeInstall(encodeInstall(install), &decoded));
    QCOMPARE(decoded.access, GraphicsBackingAccess::ReadOnly);

    // The host's inline encoder produces the same bytes as the checked codec.
    std::array<char, kMaxControlWireBytes> inlineBuffer{};
    const std::size_t inlineBytes = encodeInstallInline(
        inlineBuffer.data(), 7U, 4096U, 64U, 256U, 64U, static_cast<std::uint32_t>(GraphicsBackingAccess::ReadOnly));
    QCOMPARE(std::string(inlineBuffer.data(), static_cast<qsizetype>(inlineBytes)), encodeInstall(install));

    // An unknown access code is malformed, not a default.
    std::string bad = encodeInstall(install);
    bad[bad.size() - 4] = 9;
    QVERIFY(!decodeInstall(bad, &decoded));
    bad[bad.size() - 4] = 0;
    QVERIFY(!decodeInstall(bad, &decoded));

    RetireMessage retire;
    retire.allocationId = 7U;
    retire.access = GraphicsBackingAccess::ReadOnly;
    RetireMessage retireDecoded;
    QVERIFY(decodeRetire(encodeRetire(retire), &retireDecoded));
    QCOMPARE(retireDecoded.access, GraphicsBackingAccess::ReadOnly);
    const std::size_t retireBytes = encodeRetireInline(
        inlineBuffer.data(), 7U, static_cast<std::uint32_t>(GraphicsBackingAccess::ReadOnly));
    QCOMPARE(std::string(inlineBuffer.data(), static_cast<qsizetype>(retireBytes)), encodeRetire(retire));
    std::string badRetire = encodeRetire(retire);
    badRetire[badRetire.size() - 4] = 3;
    QVERIFY(!decodeRetire(badRetire, &retireDecoded));

    // The capability bits are what the roles say they are.
    QVERIFY(roleCanWrite(GraphicsPeerRole::Producer) && !roleCanRead(GraphicsPeerRole::Producer));
    QVERIFY(!roleCanWrite(GraphicsPeerRole::Reader) && roleCanRead(GraphicsPeerRole::Reader));
    QVERIFY(roleCanWrite(GraphicsPeerRole::ReadWrite) && roleCanRead(GraphicsPeerRole::ReadWrite));
    HelloMessage hello;
    hello.role = GraphicsPeerRole::ReadWrite;
    HelloMessage helloDecoded;
    QVERIFY(decodeHello(encodeHello(hello), &helloDecoded));
    QCOMPARE(helloDecoded.role, GraphicsPeerRole::ReadWrite);
}

void GraphicsFramePlaneTests::bidirectionalCapabilitiesAreImmutableAtTheHandshake()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-dual-handshake", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    // A peer cannot widen or narrow the capabilities its invitation fixed.
    const GraphicsPeerRole mismatches[] = {GraphicsPeerRole::Producer, GraphicsPeerRole::Reader};
    for (const GraphicsPeerRole hello : mismatches) {
        std::string err;
        auto invitation = host.createReadWriteInvitation(100U, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        auto connected = connectPeer(host, *invitation, hello);
        QVERIFY(!connected.acc);
        QCOMPARE(connected.acc.rejectReason, GraphicsPeerRejectReason::RoleMismatch);
        QVERIFY(!connected.conn);
    }
    std::string err;
    auto producerInvitation = host.createProducerInvitation(101U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    auto widened = connectPeer(host, *producerInvitation, GraphicsPeerRole::ReadWrite);
    QVERIFY(!widened.acc);
    QCOMPARE(widened.acc.rejectReason, GraphicsPeerRejectReason::RoleMismatch);
    auto readerInvitation = host.createReaderInvitation(102U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto readerWidened = connectPeer(host, *readerInvitation, GraphicsPeerRole::ReadWrite);
    QVERIFY(!readerWidened.acc);
    QCOMPARE(readerWidened.acc.rejectReason, GraphicsPeerRejectReason::RoleMismatch);
    QCOMPARE(host.sessionCount(), std::size_t{0U});

    // The accepted bidirectional session reports both capabilities on both ends, on one peer id and one epoch.
    auto invitation = host.createReadWriteInvitation(103U, producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto dual = connectPeer(host, *invitation, GraphicsPeerRole::ReadWrite);
    QVERIFY(dual.acc && dual.conn);
    QCOMPARE(dual.acc.session->role(), GraphicsPeerRole::ReadWrite);
    QCOMPARE(dual.conn.session->role(), GraphicsPeerRole::ReadWrite);
    QCOMPARE(dual.conn.session->peerId(), GraphicsPeerId{103U});
    QCOMPARE(dual.conn.session->peerId(), dual.acc.session->peerId());
    QCOMPARE(dual.conn.session->epoch(), dual.acc.session->epoch());
    QCOMPARE(host.sessionCount(), std::size_t{1U});
    QVERIFY(waitUntil([&] { return dual.conn.session->availableCredits() == 1U; }));
}

void GraphicsFramePlaneTests::bidirectionalPeerHoldsWriterAndReaderLeasesReleasedWriterFirst()
{
    exerciseBidirectionalHolders(true);
}

void GraphicsFramePlaneTests::bidirectionalPeerHoldsWriterAndReaderLeasesReleasedReaderFirst()
{
    exerciseBidirectionalHolders(false);
}

/**
 * Self-output replay: the peer publishes a frame and the host offers that same frame back to the same session. The
 * session ends up holding a writer lease and a reader lease of one backing at once, with a writable mapping and a
 * separate read-only mapping, and the backing is not regranted until both leases end, in either order.
 */
void GraphicsFramePlaneTests::exerciseBidirectionalHolders(const bool releaseWriterFirst)
{
    DualRig rig("fp-dual-hold", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFramePlaneHostSession& hostSession = rig.hostSession();

    // The peer writes and publishes a frame and keeps it, so its writer lease retains the backing.
    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x61U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    GraphicsFrame hostFrame = rig.hostObserver.retainedFrame(0U); // the host retains the published frame it offers back
    const GraphicsBrokerBackingIdentity identity = brokerIdentityOf(rig.broker, hostFrame);
    const GraphicsAllocationId allocationId = identity.allocationId;
    const std::uint32_t generation = identity.generation;
    QVERIFY(allocationId != 0U);
    QCOMPARE(generation, std::uint32_t{1U});
    QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));
    QCOMPARE(hostSession.stats().installs, std::uint64_t{1U}); // the writable install only

    // Offer the same backing back to the same session: a reader lease joins the writer lease.
    QCOMPARE(hostSession.offerFrame(hostFrame, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    QCOMPARE(rig.broker.activeLeaseCount(allocationId), std::size_t{2U});
    QCOMPARE(hostSession.stats().installs, std::uint64_t{2U}); // plus one read-only install of the same backing
    QCOMPARE(session.stats().mappedBackings, std::size_t{2U}); // two mappings: one per access right
    QCOMPARE(session.stats().grants, std::uint64_t{1U});

    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(rig.readerObserver.retained.size(), std::size_t{1U});
        const auto& readPixels = imageBytesRef(rig.readerObserver.retained[0]);
        const auto& writePixels = imageBytesRef(held);
        // The Reader view is its own mapping of the backing, not the writable one the peer also holds.
        QVERIFY(readPixels.data() != writePixels.data());
        QCOMPARE(readPixels[0], std::uint8_t{0x61U});
        QCOMPARE(readPixels[255], std::uint8_t{0x61U});
        QCOMPARE(readPixels.allocation()->generation(), writePixels.allocation()->generation());
#ifdef Q_OS_WIN
        QCOMPARE(pageProtection(readPixels.data()), static_cast<unsigned long>(PAGE_READONLY));
        QCOMPARE(pageProtection(writePixels.data()), static_cast<unsigned long>(PAGE_READWRITE));
#endif
    }

    const auto expectNoRegrant = [&] {
        for (int attempt = 0; attempt < 30; ++attempt) {
            QVERIFY(!makeFilledImageFrame(*session.context(), 0x77U).isValid());
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        QCOMPARE(session.availableCredits(), std::size_t{0U});
        QCOMPARE(session.stats().grants, std::uint64_t{1U});
        QCOMPARE(rig.broker.backingGeneration(allocationId).value(), generation);
    };
    expectNoRegrant();

    const auto dropReader = [&] {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        rig.readerObserver.retained.clear();
    };
    if (releaseWriterFirst) {
        held = {};
        QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));
        expectNoRegrant(); // the reader lease alone still blocks the regrant
        {
            // The offered frame is intact while only the read-only mapping remains.
            std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
            QCOMPARE(imageBytesRef(rig.readerObserver.retained[0])[0], std::uint8_t{0x61U});
        }
        dropReader();
    } else {
        dropReader();
        QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));
        expectNoRegrant(); // the writer lease alone still blocks the regrant
        QCOMPARE(imageBytesRef(held)[0], std::uint8_t{0x61U});
        held = {};
    }
    // The host's own retained frame is a holder too; the last holder ending is what regrants the backing, as generation 2.
    hostFrame = {};
    rig.hostObserver.dropRetainedFrames();
    GraphicsFrame next;
    QVERIFY(waitUntil([&] {
        next = makeFilledImageFrame(*session.context(), 0x77U);
        return next.isValid();
    }));
    QCOMPARE(imageBytesRef(next).allocation()->generation(), std::uint32_t{2U});
    QCOMPARE(session.publish(next), GraphicsPublishResult::Sent);
    // The regrant reused both installed mappings: nothing was mapped again.
    QCOMPARE(hostSession.stats().installs, std::uint64_t{2U});
    QCOMPARE(session.stats().mappedBackings, std::size_t{2U});
}

void GraphicsFramePlaneTests::repeatedOffersOfTheSameBackingReuseTheReadOnlyMapping()
{
    DualRig rig("fp-dual-repeat", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFramePlaneHostSession& hostSession = rig.hostSession();

    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x62U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame hostFrame = rig.hostObserver.retainedFrame(0U);
    const GraphicsAllocationId allocationId = brokerIdentityOf(rig.broker, hostFrame).allocationId;
    QVERIFY(allocationId != 0U);
    QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));

    // Three offers of one backing and generation overlap: each has its own offer id, record and Reader lease, all of them
    // over the one read-only mapping the peer got with the first.
    GraphicsOfferId ids[3] = {};
    for (GraphicsOfferId& id : ids) {
        const GraphicsOfferResult result = hostSession.offerFrame(hostFrame, {});
        QCOMPARE(result.status, GraphicsOfferStatus::Enqueued);
        QVERIFY(result.offerId != 0U);
        id = result.offerId;
    }
    QVERIFY(ids[1] != ids[0] && ids[2] != ids[1] && ids[2] != ids[0]);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 3U; }));
    QCOMPARE(rig.broker.activeLeaseCount(allocationId), std::size_t{4U}); // the writer lease and three reader leases
    QCOMPARE(hostSession.stats().installs, std::uint64_t{2U});            // the writable install and ONE read-only install
    QCOMPARE(session.stats().mappedBackings, std::size_t{2U});
    QCOMPARE(hostSession.liveOffers(), std::size_t{3U});
    const void* firstReadMapping = nullptr;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(rig.readerObserver.retained.size(), std::size_t{3U});
        firstReadMapping = imageBytesRef(rig.readerObserver.retained[0]).data();
        for (const GraphicsFrame& frame : rig.readerObserver.retained) {
            QCOMPARE(static_cast<const void*>(imageBytesRef(frame).data()), firstReadMapping);
            QCOMPARE(imageBytesRef(frame)[0], std::uint8_t{0x62U});
        }
    }

    // Release the middle offer first: only its lease ends, the others keep the backing, and the host hears about that offer only.
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        rig.readerObserver.retained.erase(rig.readerObserver.retained.begin() + 1);
    }
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    {
        std::lock_guard<std::mutex> lock(rig.hostObserver.mutex);
        QCOMPARE(rig.hostObserver.releasedOffers[0], ids[1]);
    }
    QCOMPARE(rig.broker.activeLeaseCount(allocationId), std::size_t{3U});
    QCOMPARE(hostSession.liveOffers(), std::size_t{2U});

    // Re-offer while the other two are still live and one more release is in flight: the mapping is still the same one.
    const GraphicsOfferResult again = hostSession.offerFrame(hostFrame, {});
    QCOMPARE(again.status, GraphicsOfferStatus::Enqueued);
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        rig.readerObserver.retained.erase(rig.readerObserver.retained.begin()); // the first offer, released after the re-offer
    }
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 4U; }));
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 2U; }));
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        for (const GraphicsFrame& frame : rig.readerObserver.retained) {
            QCOMPARE(static_cast<const void*>(imageBytesRef(frame).data()), firstReadMapping);
        }
    }
    QCOMPARE(hostSession.stats().installs, std::uint64_t{2U});

    // After every offer was released the backing is still held only by the writer, and the next offer reuses the mapping.
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        rig.readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 4U; }));
    QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));
    QCOMPARE(hostSession.liveOffers(), std::size_t{0U});
    QCOMPARE(hostSession.stats().offers, std::uint64_t{4U});
    QCOMPARE(hostSession.stats().offersReleased, std::uint64_t{4U});
    QCOMPARE(hostSession.offerFrame(hostFrame, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 5U; }));
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(rig.readerObserver.retained.size(), std::size_t{1U});
        QCOMPARE(static_cast<const void*>(imageBytesRef(rig.readerObserver.retained[0]).data()), firstReadMapping);
    }
    QCOMPARE(hostSession.stats().installs, std::uint64_t{2U});
    QCOMPARE(session.stats().mappedBackings, std::size_t{2U});
}

void GraphicsFramePlaneTests::staleGenerationAndNonReaderOffersAreRefused()
{
    DualRig rig("fp-dual-stale", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFramePlaneHostSession& hostSession = rig.hostSession();

    GraphicsFrame first = makeFilledImageFrame(*session.context(), 0x63U);
    QVERIFY(first.isValid());
    QCOMPARE(session.publish(first), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame ownFrame = rig.hostObserver.retainedFrame(0U);
    const GraphicsBrokerBackingIdentity ownIdentity = brokerIdentityOf(rig.broker, ownFrame);
    QCOMPARE(ownIdentity.generation, std::uint32_t{1U});

    // The current generation of a retained frame is offered fine, and the retained frame is what keeps that generation
    // from ever being regranted: a backing can only be stale for a frame whose epoch lost it, never by reuse.
    first = {};
    QCOMPARE(hostSession.offerFrame(ownFrame, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(imageBytesRef(rig.readerObserver.retained[0])[0], std::uint8_t{0x63U});
        QCOMPARE(imageBytesRef(rig.readerObserver.retained[0]).allocation()->generation(), std::uint32_t{1U});
    }
    QCOMPARE(rig.broker.backingGeneration(ownIdentity.allocationId).value(), std::uint32_t{1U});

    // A producer-only session has no Read capability and is never offered a frame.
    std::string err;
    auto producerInvitation = rig.host->createProducerInvitation(200U, rig.producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(producerInvitation != nullptr, err.c_str());
    auto deviceLike = connectPeer(*rig.host, *producerInvitation, GraphicsPeerRole::Producer);
    QVERIFY(deviceLike.acc && deviceLike.conn);
    QVERIFY(waitUntil([&] { return deviceLike.conn.session->availableCredits() == 1U; }));
    QCOMPARE(deviceLike.acc.session->offerFrame(ownFrame, {}).status, GraphicsOfferStatus::NotReader);
    QCOMPARE(deviceLike.acc.session->stats().installs, std::uint64_t{1U}); // its own writable install only

    // A frame of a device whose epoch ended uncertain is this broker's but no longer current: refused as stale, never
    // copied, and it leaves no lease, install or frame behind.
    QVERIFY(publishWhenCredited(*deviceLike.conn.session, 0x64U));
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 2U; }));
    const GraphicsFrame deviceFrame = rig.hostObserver.retainedFrame(1U);
    const GraphicsAllocationId deviceBacking = brokerIdentityOf(rig.broker, deviceFrame).allocationId;
    QVERIFY(deviceBacking != 0U);
    deviceLike.acc.session->close();
    QVERIFY(waitUntil([&] { return deviceLike.acc.session->hasEnded(); }));
    QVERIFY(waitUntil([&] { return rig.broker.backingState(deviceBacking).hasValue()
                                   && rig.broker.backingState(deviceBacking).value() == GraphicsBackingState::Retiring; }));
    const std::uint64_t installsBefore = hostSession.stats().installs;
    const std::size_t leasesBefore = rig.broker.activeLeaseCount(deviceBacking);
    QCOMPARE(hostSession.offerFrame(deviceFrame, {}).status, GraphicsOfferStatus::StaleBacking);
    QCOMPARE(rig.broker.activeLeaseCount(deviceBacking), leasesBefore);
    QCOMPARE(hostSession.stats().installs, installsBefore);
    QCOMPARE(hostSession.liveOffers(), std::size_t{1U}); // only the earlier good offer
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QCOMPARE(rig.readerObserver.frameCount(), std::size_t{1U});
}

/** A device releases its buffers when it stops. The frame that the host still shows can be processed all the same. */
void GraphicsFramePlaneTests::keptFrameOfAReleasedBufferSetIsOffered()
{
    constexpr std::size_t kSlotBytes = 4096U;
    DualRig rig("fp-dual-released-set", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    std::string err;
    auto invitation = rig.host->createProducerInvitation(200U, rig.producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto device = connectPeer(*rig.host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(device.acc && device.conn);

    auto created = device.conn.session->createBufferSet(kSlotBytes, 4096U, 2U, [](std::size_t) {});
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    {
        auto context = set->beginSlot(0U);
        QVERIFY(static_cast<bool>(context));
        GraphicsFrameBuilder builder(context.value());
        std::memset(set->data(0U), 0x66, kSlotBytes);
        builder.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
        const auto built = builder.publish();
        QVERIFY(built);
        QCOMPARE(device.conn.session->publish(built.value()), GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    GraphicsFrame kept = rig.hostObserver.retainedFrame(0U);
    const GraphicsAllocationId backing = brokerIdentityOf(rig.broker, kept).allocationId;
    QVERIFY(backing != 0U);

    set->release();
    set.reset();
    QVERIFY(waitUntil([&] { return rig.broker.backingState(backing).hasValue()
                                   && rig.broker.backingState(backing).value() == GraphicsBackingState::Retiring; }));
    QCOMPARE(rig.hostSession().offerFrame(kept, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));

    // The reader has the samples without a copy, also after the host dropped the frame. Then the buffer is freed.
    kept = {};
    rig.hostObserver.dropRetainedFrames();
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        const auto samples = imageBytesRef(rig.readerObserver.retained[0]);
        QVERIFY(samples.size() == kSlotBytes && samples[0] == 0x66U && samples[kSlotBytes - 1U] == 0x66U);
    }
    QVERIFY(rig.broker.backingState(backing).hasValue());
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        rig.readerObserver.retained.clear();
    }
    QVERIFY(waitUntil([&] { return rig.broker.backingState(backing).error() == GraphicsLeaseError::UnknownBacking; }));
}

void GraphicsFramePlaneTests::offerRefusalsAreTypedAndLeaveNothingBehind()
{
    DualRig rig("fp-dual-refusals", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFramePlaneHostSession& hostSession = rig.hostSession();

    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x65U);
    QVERIFY(held.isValid());
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame goodFrame = rig.hostObserver.retainedFrame(0U);
    const GraphicsAllocationId allocationId = brokerIdentityOf(rig.broker, goodFrame).allocationId;
    QVERIFY(waitUntil([&] { return rig.broker.activeLeaseCount(allocationId) == 1U; }));
    const std::uint64_t installs = hostSession.stats().installs;

    // Malformed requests are refused before any broker lease exists.
    QCOMPARE(hostSession.offerFrame(GraphicsFrame{}, {}).status, GraphicsOfferStatus::InvalidFrame);
    QCOMPARE(hostSession.offerFrames(Span<const GraphicsFrame>{}, {}).status, GraphicsOfferStatus::InvalidFrame);
    const std::vector<std::uint8_t> tooLong(kMaxRouteBytes + 1U, 0x7U);
    QCOMPARE(hostSession.offerFrame(goodFrame, Span<const std::uint8_t>(tooLong)).status, GraphicsOfferStatus::CorrelationTooLarge);
    const std::vector<GraphicsFrame> tooMany(GraphicsFrameWire::kMaxFrames + 1U, goodFrame);
    QCOMPARE(hostSession.offerFrames(Span<const GraphicsFrame>(tooMany), {}).status, GraphicsOfferStatus::InvalidFrame);

    // Storage the broker does not know (a Local heap frame) is refused when the caller gave no materializer.
    GraphicsFrame heapFrame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x66U);
    QVERIFY(heapFrame.isValid());
    QCOMPARE(hostSession.offerFrame(heapFrame, {}).status, GraphicsOfferStatus::NeedsMaterialization);

    QCOMPARE(rig.broker.activeLeaseCount(allocationId), std::size_t{1U});
    QCOMPARE(hostSession.stats().installs, installs);
    QCOMPARE(hostSession.liveOffers(), std::size_t{0U});
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QCOMPARE(rig.readerObserver.frameCount(), std::size_t{0U});

    // The exact bound of the correlation is accepted and arrives untouched.
    const std::vector<std::uint8_t> correlation(kMaxRouteBytes, 0xA5U);
    QCOMPARE(hostSession.offerFrame(goodFrame, Span<const std::uint8_t>(correlation)).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
    QCOMPARE(rig.readerObserver.routes.back().size(), correlation.size());
    QVERIFY(rig.readerObserver.routes.back() == correlation);
}

void GraphicsFramePlaneTests::deviceFrameOfferedToTheBidirectionalPeerIsReadOnlyAndNotBroadcast()
{
    DualRig rig("fp-dual-device", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& worker = rig.session();

    // A plain remote consumer and a device-like producer share the host with the bidirectional worker. The consumer keeps
    // the device frame, which is what keeps the backing at generation 1 while the host offers it on.
    ReaderObserver consumerObserver;
    consumerObserver.retainFrames = true;
    std::string err;
    auto readerInvitation = rig.host->createReaderInvitation(300U, &err);
    QVERIFY2(readerInvitation != nullptr, err.c_str());
    auto consumer = connectPeer(*rig.host, *readerInvitation, GraphicsPeerRole::Reader, consumerObserver.options());
    QVERIFY(consumer.acc && consumer.conn);
    auto deviceInvitation = rig.host->createProducerInvitation(200U, rig.producer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(deviceInvitation != nullptr, err.c_str());
    auto device = connectPeer(*rig.host, *deviceInvitation, GraphicsPeerRole::Producer);
    QVERIFY(device.acc && device.conn);
    QVERIFY(waitUntil([&] { return device.conn.session->availableCredits() == 1U; }));

    QVERIFY(publishWhenCredited(*device.conn.session, 0x65U));
    QVERIFY(waitUntil([&] { return consumerObserver.frameCount() == 1U; })); // legacy fan-out still reaches the consumer
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    QCOMPARE(rig.readerObserver.frameCount(), std::size_t{0U}); // the worker is never broadcast to
    QCOMPARE(rig.hostSession().stats().frames, std::uint64_t{0U});

    // The host offers the device frame to exactly the worker: a read-only mapping beside the worker's writable ones.
    const GraphicsFrame deviceFrame = rig.hostObserver.retainedFrame(0U);
    QCOMPARE(rig.hostSession().offerFrame(deviceFrame, {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    QCOMPARE(worker.stats().mappedBackings, std::size_t{2U}); // its own writable credit + the device backing read-only
    GraphicsFrame ownOutput = makeFilledImageFrame(*worker.context(), 0x66U);
    QVERIFY(ownOutput.isValid());
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        const auto& deviceView = imageBytesRef(rig.readerObserver.retained[0]);
        QCOMPARE(deviceView[0], std::uint8_t{0x65U});
#ifdef Q_OS_WIN
        QCOMPARE(pageProtection(deviceView.data()), static_cast<unsigned long>(PAGE_READONLY));
        QCOMPARE(pageProtection(imageBytesRef(ownOutput).data()), static_cast<unsigned long>(PAGE_READWRITE));
#endif
    }
    // Producer-only behavior is unchanged: the device session holds writable installs only and was not offered anything.
    QCOMPARE(device.acc.session->stats().installs, std::uint64_t{1U});
    QCOMPARE(device.conn.session->stats().mappedBackings, std::size_t{1U});
    QCOMPARE(consumer.conn.session->stats().mappedBackings, std::size_t{1U});
    QCOMPARE(consumer.acc.session->role(), GraphicsPeerRole::Reader);
}

void GraphicsFramePlaneTests::retireDropsBothMappingsOfABackingMappedWritableAndReadOnly()
{
    GraphicsEngine engine({512U});
    auto producerA = engine.registerProducer({"fp-dual-retire-a", 0U, 512U}).value();
    auto producerB = engine.registerProducer({"fp-dual-retire-b", 0U, 512U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    ReaderObserver readerObserver;
    readerObserver.retainFrames = true;
    std::string err;
    auto invitation = host.createReadWriteInvitation(100U, producerA, {{256U, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto dual = connectPeer(host, *invitation, GraphicsPeerRole::ReadWrite, readerObserver.options());
    QVERIFY(dual.acc && dual.conn);
    GraphicsFramePlanePeerSession& session = *dual.conn.session;
    QVERIFY(waitUntil([&] { return session.availableCredits() == 2U; }));

    // One backing ends up mapped twice, writable and read-only, beside a second backing mapped writable only.
    {
        GraphicsFrame frame = makeFilledImageFrame(*session.context(), 0x71U);
        QVERIFY(frame.isValid());
        QCOMPARE(session.publish(frame), GraphicsPublishResult::Sent);
        QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
        QCOMPARE(dual.acc.session->offerFrame(observer.retainedFrame(0U), {}).status, GraphicsOfferStatus::Enqueued);
        QVERIFY(waitUntil([&] { return readerObserver.frameCount() == 1U; }));
    }
    observer.dropRetainedFrames(); // the host's retained frame is a holder; the arena frees the backing only after it ended
    QCOMPARE(session.stats().mappedBackings, std::size_t{3U});
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }
    // Every holder is gone; both backings are idle or granted and still installed.
    QVERIFY(waitUntil([&] {
        for (GraphicsAllocationId id = 1; id <= 2U; ++id) {
            const auto state = broker.backingState(id);
            if (!state || (state.value() != GraphicsBackingState::Idle && state.value() != GraphicsBackingState::Granted)) {
                return false;
            }
        }
        return true;
    }));
    QCOMPARE(session.stats().retires, std::uint64_t{0U});

    // A second producer needs the whole budget: the arena frees both backings and the peer drops all three mappings,
    // the doubly mapped backing once per access right.
    auto invitationB = host.createProducerInvitation(200U, producerB, {{512U, 64U, 1U}}, &err);
    QVERIFY2(invitationB != nullptr, err.c_str());
    auto b = connectPeer(host, *invitationB, GraphicsPeerRole::Producer);
    QVERIFY(b.acc && b.conn);
    QVERIFY(waitUntil([&] { return b.conn.session->availableCredits() == 1U; }));
    QVERIFY(waitUntil([&] { return session.stats().retires == 3U; }));
    QCOMPARE(session.stats().mappedBackings, std::size_t{0U});
    QCOMPARE(dual.acc.session->stats().retires, std::uint64_t{3U});
    QVERIFY(!session.isClosed());
    QVERIFY(!dual.acc.session->hasEnded());
}

// ---------------------------------------------------------------------------------------------------------------
// 14. Targeted offer with Host materialization (#672 P5 S4a-2)
// ---------------------------------------------------------------------------------------------------------------

namespace {

constexpr GraphicsPeerId kMaterializerPeer = 900U;
constexpr const char* kHostProducerName = "fp-mat-host";

GraphicsProducerStats producerStatsOf(GraphicsEngine& engine, const char* const name)
{
    for (const GraphicsProducerStats& stats : engine.stats().producers) {
        if (stats.name == name) return stats;
    }
    return {};
}

/** The distinct backings a frame references. */
struct BackingCounter final
{
    std::vector<const GraphicsAllocation*> seen;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, const std::size_t, const std::size_t) noexcept
    {
        if (span.empty()) return;
        const GraphicsAllocation* const allocation = span.allocation().get();
        if (std::find(seen.begin(), seen.end(), allocation) == seen.end()) seen.push_back(allocation);
    }
};

std::size_t uniqueBackingsOf(const GraphicsFrame& frame)
{
    BackingCounter counter;
    graphics_frame_detail::forEachSpan(frame, counter);
    return counter.seen.size();
}

using FramePlaneTest::makeAliasedImageFrame;
using FramePlaneTest::makeReferencingFrame;
using FramePlaneTest::addMonoImage;

/** Two images with two distinct backings of different sizes. */
GraphicsFrame makeTwoBackingFrame(GraphicsFrameContext& context, const std::size_t firstBytes, const std::size_t secondBytes)
{
    GraphicsFrameAssembler builder(context);
    const std::size_t sizes[] = {firstBytes, secondBytes};
    for (std::size_t index = 0; index < 2U; ++index) {
        auto region = builder.reserve<std::uint8_t>(sizes[index], 64U);
        if (!region) return {};
        std::fill(region.value().begin(), region.value().end(), static_cast<std::uint8_t>(0x30U + index));
        ImageSamples{static_cast<int>(sizes[index]), 1, GraphicsPixelFormat::Mono8}
            .addTo(builder, builder.seal(std::move(region).value()), index == 0U ? "first" : "second");
    }
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

/** One engine, broker and host with an explicit host producer, its materializer and a targeted-only remote reader. */
struct MaterializeRig
{
    explicit MaterializeRig(const std::size_t budget, const std::size_t hostBudget,
        std::function<void(const GraphicsFrameResourceObservation&)> resourceObserver = {})
        : engine({budget})
        , hostProducer(engine.registerProducer({kHostProducerName, 0U, hostBudget}).value())
        , broker(engine)
    {
        hostObserver.retainFrames = true;
        readerObserver.retainFrames = true;
        auto callbacks = hostObserver.callbacks();
        callbacks.onResourceObservation = std::move(resourceObserver);
        auto created = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
        if (!created.hasValue()) return;
        host = std::move(created).value();
        auto registered = GraphicsHostMaterializer::create(*host, hostProducer, kMaterializerPeer);
        if (registered.hasValue()) materializer = std::move(registered).value();
    }

    bool connectReader(const GraphicsPeerId peerId = 300U)
    {
        if (!host) return false;
        std::string err;
        auto invitation = host->createOfferedReaderInvitation(peerId, &err);
        if (!invitation) return false;
        reader = connectPeer(*host, *invitation, GraphicsPeerRole::Reader, readerObserver.options());
        return reader.acc && reader.conn;
    }

    GraphicsFramePlaneHostSession& session() { return *reader.acc.session; }

    void dropReaderFrames()
    {
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        readerObserver.retained.clear();
    }

    /** The backing the materializer's most recently used representation lives in, or 0. */
    GraphicsAllocationId placedBacking() const
    {
        const auto representations = materializer->representations();
        return representations.empty() ? 0U : representations.back().allocationId;
    }

    GraphicsEngine engine;
    GraphicsProducer hostProducer;
    GraphicsSharedBroker broker;
    HostObserver hostObserver;
    ReaderObserver readerObserver;
    std::unique_ptr<GraphicsFramePlaneHost> host;
    std::unique_ptr<GraphicsHostMaterializer> materializer;
    Connected reader;
};

} // namespace

void GraphicsFramePlaneTests::queuedReaderOfferGoodbye()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Requires deterministic Host pump gate.");
#else
    using namespace GraphicsFramePlaneTestProbe;
    for (const bool fullySent : {false, true}) {
        constexpr GraphicsPeerId peerId = 300U;
        MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
        QVERIFY(rig.host != nullptr && rig.materializer != nullptr);
        std::string err;
        auto invitation = rig.host->createOfferedReaderInvitation(peerId, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        if (!fullySent) {
            hostBeforePumpPeer.store(peerId);
            hostBeforePump.close();
        }
        RawConnected reader;
        const auto resetGate = qScopeGuard([] {
            hostBeforePump.open();
            hostBeforePumpPeer.store(0U);
        });
        reader = connectRaw(*rig.host, *invitation, GraphicsPeerRole::Reader);
        QVERIFY(reader.ok);
        if (!fullySent) QVERIFY(waitUntil([] { return hostBeforePump.entered.load(); }));
        GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x77U, 4096U);
        QVERIFY(frame.isValid());
        QCOMPARE(reader.acc.session->offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
        if (fullySent) {
            // A reader that actually received its Frame, but did not send Release, must still be uncertain.
            Ipc::native::IpcChannel::Message msg;
            QCOMPARE(reader.peer.channel->receive(&msg, graphics_test::hangLimitMs, &err), Ipc::native::IpcChannel::ReceiveStatus::Message);
            InstallMessage install;
            QVERIFY(decodeInstall(msg.payload, &install));
            msg.descriptor.reset();
            QCOMPARE(reader.peer.channel->receive(&msg, graphics_test::hangLimitMs, &err), Ipc::native::IpcChannel::ReceiveStatus::Message);
            MessageType type{};
            QCOMPARE(peekMessageHeader(msg.payload, &type), MessageHeaderStatus::Ok);
            QCOMPARE(type, MessageType::Frame);
        }
        QVERIFY(reader.peer.send(encodeGoodbye()));
        hostBeforePump.open();
        const auto ended = rig.hostObserver.waitEvent(GraphicsSessionEvent::Kind::Ended, peerId);
        QVERIFY(ended.has_value());
        QCOMPARE(ended->reason, fullySent ? GraphicsSessionEndReason::LeftoverLeases : GraphicsSessionEndReason::CleanGoodbye);
        if (!fullySent) {
            QCOMPARE(reader.acc.session->stats().frames, std::uint64_t{0U});
            QCOMPARE(rig.broker.quarantinedBackingCount(), std::size_t{0U});
            rig.materializer->evictAll();
            QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
        } else {
            QVERIFY(rig.broker.quarantinedBackingCount() >= 1U);
        }
    }
#endif
}

void GraphicsFramePlaneTests::heapFrameIsMaterializedOnceIntoBrokerVisibleStorageChargedToTheHostProducer()
{
    MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlaneHostSession& session = rig.session();

    // The source is Managed heap storage of the host producer, charged to it as managed bytes: not broker-visible.
    GraphicsFrame frame = makeFilledImageFrame(rig.hostProducer.context(), 0x5AU, 4096U);
    QVERIFY(frame.isValid());
    QCOMPARE(uniqueBackingsOf(frame), std::size_t{1U});
    const GraphicsProducerStats hostBefore = producerStatsOf(rig.engine, kHostProducerName);
    const GraphicsEngineStats engineBefore = rig.engine.stats();
    QVERIFY(hostBefore.managedBytes >= 4096U);
    QCOMPARE(hostBefore.mappedRegions, std::size_t{0U});
    QCOMPARE(rig.materializer->producerId(), hostBefore.id);
    QCOMPARE(rig.materializer->peerId(), kMaterializerPeer);

    const GraphicsOfferResult first = session.offerFrame(frame, {}, rig.materializer.get());
    QCOMPARE(first.status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));

    // One copy of the one unique extent, charged to the host producer and the global budget, exactly once.
    const GraphicsMaterializeStats afterFirst = rig.materializer->stats();
    QCOMPARE(afterFirst.materializedBackings, std::uint64_t{1U});
    QCOMPARE(afterFirst.copiedBytes, std::uint64_t{4096U});
    QCOMPARE(afterFirst.reuseHits, std::uint64_t{0U});
    QCOMPARE(afterFirst.liveRepresentations, std::size_t{1U});
    QCOMPARE(afterFirst.liveChargedBytes, std::size_t{4096U});
    QCOMPARE(afterFirst.producerId, hostBefore.id);
    const GraphicsProducerStats hostAfter = producerStatsOf(rig.engine, kHostProducerName);
    const GraphicsEngineStats engineAfter = rig.engine.stats();
    QCOMPARE(hostAfter.managedBytes - hostBefore.managedBytes, std::size_t{4096U});
    QCOMPARE(engineAfter.managedBytes - engineBefore.managedBytes, std::size_t{4096U});
    QCOMPARE(hostAfter.mappedRegions, std::size_t{1U}); // the one broker-visible Shared backing
    QCOMPARE(hostAfter.grantedCredits, std::size_t{0U}); // no class credit, no writer wallet of any peer is charged

    // The destination is a real broker backing: registered, sealed at generation 1, held by the representation and the reader.
    const GraphicsAllocationId backing = rig.placedBacking();
    QVERIFY(backing != 0U);
    QCOMPARE(rig.broker.backingState(backing).value(), GraphicsBackingState::Shared);
    QCOMPARE(rig.broker.backingGeneration(backing).value(), std::uint32_t{1U});
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{2U}); // the representation's writer lease + the offer's reader lease
    QCOMPARE(session.stats().installs, std::uint64_t{1U});

    const void* remoteMapping = nullptr;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        const auto& pixels = imageBytesRef(rig.readerObserver.retained[0]);
        QCOMPARE(pixels.size(), std::size_t{4096U});
        QCOMPARE(pixels[0], std::uint8_t{0x5AU});
        QCOMPARE(pixels[4095], std::uint8_t{0x5AU});
        remoteMapping = pixels.data();
        qInfo().noquote() << QStringLiteral("[S4a-2 evidence] materialized: host producer id %1, backing %2 generation %3, "
                                            "charged %4 bytes (producer managed +%5, global managed +%6), copies %7, copied bytes %8")
                                 .arg(afterFirst.producerId).arg(backing).arg(rig.broker.backingGeneration(backing).value())
                                 .arg(afterFirst.liveChargedBytes)
                                 .arg(hostAfter.managedBytes - hostBefore.managedBytes)
                                 .arg(engineAfter.managedBytes - engineBefore.managedBytes)
                                 .arg(afterFirst.materializedBackings).arg(afterFirst.copiedBytes);
    }

    // The same frame offered again, while the first offer is still held: no copy, no new charge, another lease.
    const GraphicsOfferResult second = session.offerFrame(frame, {}, rig.materializer.get());
    QCOMPARE(second.status, GraphicsOfferStatus::Enqueued);
    QVERIFY(second.offerId != first.offerId);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 2U; }));
    const GraphicsMaterializeStats afterSecond = rig.materializer->stats();
    QCOMPARE(afterSecond.materializedBackings, std::uint64_t{1U});
    QCOMPARE(afterSecond.copiedBytes, std::uint64_t{4096U});
    QCOMPARE(afterSecond.reuseHits, std::uint64_t{1U});
    QCOMPARE(producerStatsOf(rig.engine, kHostProducerName).managedBytes, hostAfter.managedBytes);
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{3U});
    QCOMPARE(session.stats().installs, std::uint64_t{1U});
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(static_cast<const void*>(imageBytesRef(rig.readerObserver.retained[1]).data()), remoteMapping);
    }

    // Both offers released: the representation still holds the backing, so the next offer needs no copy either.
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 2U; }));
    QCOMPARE(rig.broker.activeLeaseCount(backing), std::size_t{1U});
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U});
    QCOMPARE(session.offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 3U; }));
    QCOMPARE(rig.materializer->stats().reuseHits, std::uint64_t{2U});
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{1U});
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 3U; }));

    // The source is released by its owner: the representation goes at the next sweep, and with no remote holder left the
    // backing is idle, so the next frame of that size regrants it instead of allocating or mapping again.
    frame = {};
    QCOMPARE(rig.materializer->trim(), std::size_t{1U});
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
    QCOMPARE(rig.materializer->stats().evictions, std::uint64_t{1U});
    QVERIFY(waitUntil([&] { return rig.broker.backingState(backing).hasValue()
                                   && rig.broker.backingState(backing).value() == GraphicsBackingState::Idle; }));
    GraphicsFrame next = makeFilledImageFrame(GraphicsFrameContext::local(), 0x6BU, 4096U);
    QVERIFY(next.isValid());
    const std::size_t mappedBefore = rig.engine.stats().mappedRegions;
    QCOMPARE(session.offerFrame(next, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 4U; }));
    QCOMPARE(rig.engine.stats().mappedRegions, mappedBefore);
    QCOMPARE(rig.broker.backingGeneration(backing).value(), std::uint32_t{2U});
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(imageBytesRef(rig.readerObserver.retained.back())[0], std::uint8_t{0x6BU});
        QCOMPARE(static_cast<const void*>(imageBytesRef(rig.readerObserver.retained.back()).data()), remoteMapping);
    }
    QCOMPARE(session.stats().installs, std::uint64_t{1U}); // the regranted backing kept its read-only mapping

    // Everything released: nothing stays writable or published, no credit is outstanding.
    rig.dropReaderFrames();
    next = {};
    rig.materializer->evictAll();
    QVERIFY(waitUntil([&] { return rig.broker.backingState(backing).hasValue()
                                   && rig.broker.backingState(backing).value() == GraphicsBackingState::Idle; }));
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
    QCOMPARE(rig.engine.stats().grantedCredits, std::size_t{0U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
}

void GraphicsFramePlaneTests::materializationKeepsAliasesOffsetsAndMetadataAndCopiesOnlyTheReferencedExtent()
{
    MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlaneHostSession& session = rig.session();

    GraphicsFrame frame = makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    QCOMPARE(frame.images().size(), std::size_t{2U});
    QCOMPARE(uniqueBackingsOf(frame), std::size_t{1U});

    // One unique extent: only the hull of the two images is copied (768 of the 1024 source bytes), once.
    QCOMPARE(session.offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    const GraphicsMaterializeStats stats = rig.materializer->stats();
    QCOMPARE(stats.materializedBackings, std::uint64_t{1U});
    QCOMPARE(stats.copiedBytes, std::uint64_t{768U});
    QCOMPARE(stats.liveChargedBytes, std::size_t{768U});
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        const GraphicsFrame& received = rig.readerObserver.retained[0];
        QCOMPARE(received.images().size(), std::size_t{2U});
        const auto& low = received.images()[0];
        const auto& high = received.images()[1];
        QCOMPARE(QString::fromStdString(low.descriptor.id), QStringLiteral("low"));
        QCOMPARE(QString::fromStdString(high.descriptor.id), QStringLiteral("high"));
        QCOMPARE(low.payload.width, 256);
        QCOMPARE(high.payload.width, 256);
        QCOMPARE(imageFormat(imageHandle(received, 0U)), GraphicsPixelFormat::Mono8);
        const auto& lowBytes = imageBytesRef(received, 0U);
        const auto& highBytes = imageBytesRef(received, 1U);
        // The alias survived: both views are ranges of one remote backing, 512 bytes apart as in the source.
        QVERIFY(lowBytes.allocation() == highBytes.allocation());
        QCOMPARE(static_cast<std::ptrdiff_t>(highBytes.data() - lowBytes.data()), std::ptrdiff_t{512});
        QCOMPARE(lowBytes[0], std::uint8_t{0x11U});
        QCOMPARE(lowBytes[255], std::uint8_t{0x11U});
        QCOMPARE(highBytes[0], std::uint8_t{0x22U});
        QCOMPARE(highBytes[255], std::uint8_t{0x22U});
    }

    // Two frames of one offer that share a backing share one lease and one copy.
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    const GraphicsFrame frames[] = {frame, frame};
    QCOMPARE(session.offerFrames(Span<const GraphicsFrame>(frames), {}, rig.materializer.get()).status,
             GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 3U; })); // one batch, two frames
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{1U});
    QCOMPARE(rig.materializer->stats().reuseHits, std::uint64_t{1U});
    QCOMPARE(rig.broker.activeLeaseCount(rig.placedBacking()), std::size_t{2U}); // writer + ONE reader lease for both frames
}

void GraphicsFramePlaneTests::sharedBackingsAreOfferedDirectlyWithoutCopyOrCharge()
{
    MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlaneHostSession& session = rig.session();

    // A device-like producer peer publishes a frame whose backing is broker-visible Shared already.
    std::string err;
    auto deviceInvitation = rig.host->createProducerInvitation(200U, rig.hostProducer, {{256U, 64U, 1U}}, &err);
    QVERIFY2(deviceInvitation != nullptr, err.c_str());
    auto device = connectPeer(*rig.host, *deviceInvitation, GraphicsPeerRole::Producer);
    QVERIFY(device.acc && device.conn);
    QVERIFY(waitUntil([&] { return device.conn.session->availableCredits() == 1U; }));
    QVERIFY(publishWhenCredited(*device.conn.session, 0xABU));
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame deviceFrame = rig.hostObserver.retainedFrame(0U);
    const GraphicsBrokerBackingIdentity identity = brokerIdentityOf(rig.broker, deviceFrame);
    QVERIFY(identity.allocationId != 0U);
    const GraphicsProducerStats hostBefore = producerStatsOf(rig.engine, kHostProducerName);

    // Offered with a materializer at hand: still no copy, no charge, one Reader lease on the device's own backing.
    QCOMPARE(session.offerFrame(deviceFrame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    const GraphicsMaterializeStats stats = rig.materializer->stats();
    QCOMPARE(stats.materializedBackings, std::uint64_t{0U});
    QCOMPARE(stats.copiedBytes, std::uint64_t{0U});
    QCOMPARE(stats.reuseHits, std::uint64_t{0U});
    QCOMPARE(stats.liveChargedBytes, std::size_t{0U});
    const GraphicsProducerStats hostAfter = producerStatsOf(rig.engine, kHostProducerName);
    QCOMPARE(hostAfter.managedBytes, hostBefore.managedBytes);
    QCOMPARE(hostAfter.mappedRegions, hostBefore.mappedRegions);
    // The device let go of its writer lease when it dropped its frame; the host's own local view pins the backing, and the
    // offer added exactly one Reader lease of this session.
    QCOMPARE(rig.broker.activeLeaseCount(identity.allocationId), std::size_t{1U});
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(imageBytesRef(rig.readerObserver.retained[0])[0], std::uint8_t{0xABU});
    }
    // The same offer again, overlapping, is a second lease and still no copy.
    QCOMPARE(session.offerFrame(deviceFrame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 2U; }));
    QCOMPARE(rig.broker.activeLeaseCount(identity.allocationId), std::size_t{2U});
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::materializationRefusalsAreTypedAndCleanUpProvisionalStorage()
{
    // Capacity: a frame that can never fit the host producer's budget is refused and nothing stays allocated.
    {
        std::mutex observationMutex;
        std::optional<GraphicsFrameResourceObservation> failure;
        MaterializeRig rig(64U * 1024U, 2048U, [&](const auto& observation) {
            std::lock_guard<std::mutex> lock(observationMutex);
            failure = observation;
        });
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.materializer != nullptr);
        QVERIFY(rig.connectReader());
        GraphicsFrame big = makeFilledImageFrame(GraphicsFrameContext::local(), 0x01U, 4096U);
        QVERIFY(big.isValid());
        QCOMPARE(rig.session().offerFrame(big, {}, rig.materializer.get()).status, GraphicsOfferStatus::MaterializationCapacity);
        QVERIFY(waitUntil([&] {
            std::lock_guard<std::mutex> lock(observationMutex);
            return failure.has_value();
        }));
        {
            std::lock_guard<std::mutex> lock(observationMutex);
            QCOMPARE(failure->transition, GraphicsResourceTransition::MaterializationFailed);
            QCOMPARE(failure->peerId, rig.materializer->peerId());
            QCOMPARE(failure->epoch, rig.materializer->epoch());
            QVERIFY(!failure->bytes && !failure->alignment);
            QCOMPARE(failure->evidence.cause, GraphicsResourceCause::ConfiguredLimit);
            QCOMPARE(failure->materializationOutcome,
                std::optional<GraphicsOfferStatus>{GraphicsOfferStatus::MaterializationCapacity});
        }
        const GraphicsMaterializeStats stats = rig.materializer->stats();
        QCOMPARE(stats.capacityRefusals, std::uint64_t{1U});
        QCOMPARE(stats.materializedBackings, std::uint64_t{0U});
        QCOMPARE(stats.liveRepresentations, std::size_t{0U});
        QCOMPARE(producerStatsOf(rig.engine, kHostProducerName).managedBytes, std::size_t{0U});
        QCOMPARE(rig.session().liveOffers(), std::size_t{0U});
        QCOMPARE(rig.session().stats().installs, std::uint64_t{0U});
    }

    // A frame with two backings where only the first fits: the first is rolled back, the representation count and the bytes
    // go back, and the budget is usable at once by the next frame.
    {
        MaterializeRig rig(64U * 1024U, 2048U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.materializer != nullptr);
        QVERIFY(rig.connectReader());
        GraphicsFrame twoBackings = makeTwoBackingFrame(GraphicsFrameContext::local(), 1024U, 4096U);
        QVERIFY(twoBackings.isValid());
        QCOMPARE(uniqueBackingsOf(twoBackings), std::size_t{2U});
        QCOMPARE(rig.session().offerFrame(twoBackings, {}, rig.materializer.get()).status,
                 GraphicsOfferStatus::MaterializationCapacity);
        const GraphicsMaterializeStats stats = rig.materializer->stats();
        QCOMPARE(stats.materializedBackings, std::uint64_t{1U}); // the first extent was copied before the second refused
        QCOMPARE(stats.liveRepresentations, std::size_t{0U});    // and rolled back
        QCOMPARE(stats.evictions, std::uint64_t{1U});
        QCOMPARE(stats.capacityRefusals, std::uint64_t{1U});
        QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
        QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
        QCOMPARE(rig.session().stats().installs, std::uint64_t{0U});
        GraphicsFrame fits = makeFilledImageFrame(GraphicsFrameContext::local(), 0x02U, 2048U);
        QVERIFY(fits.isValid());
        QCOMPARE(rig.session().offerFrame(fits, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    }

    // Allocation: the destination mapping cannot be created.
    {
        MaterializeRig rig(64U * 1024U, 64U * 1024U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.materializer != nullptr);
        QVERIFY(rig.connectReader());
        GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x03U, 1000U);
        QVERIFY(frame.isValid());
        {
            graphics_backend_testing::ScopedSharedClassFailure failure(1000U);
            QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status,
                     GraphicsOfferStatus::MaterializationAllocation);
        }
        QCOMPARE(rig.materializer->stats().allocationRefusals, std::uint64_t{1U});
        QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
        QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
        // The failure is not sticky: the same frame is materialized once the fault is gone.
        QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
        QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{1U});
    }

    // Copy: the destination cannot be written, or cannot be sealed. Each leaves no lease and no charge behind.
    for (const auto stage : {graphics_backend_testing::ScopedWriteStageFailure::Stage::View,
                             graphics_backend_testing::ScopedWriteStageFailure::Stage::Publish}) {
        MaterializeRig rig(64U * 1024U, 64U * 1024U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.materializer != nullptr);
        QVERIFY(rig.connectReader());
        GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x04U, 1000U);
        QVERIFY(frame.isValid());
        {
            graphics_backend_testing::ScopedWriteStageFailure failure(stage);
            QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::MaterializationCopy);
        }
        QCOMPARE(rig.materializer->stats().copyRefusals, std::uint64_t{1U});
        QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
        QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
        QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
        QCOMPARE(rig.session().stats().installs, std::uint64_t{0U});
        QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    }

    // Registration: the materializer's host peer is no longer an active writer of the broker.
    {
        MaterializeRig rig(64U * 1024U, 64U * 1024U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.materializer != nullptr);
        QVERIFY(rig.connectReader());
        QVERIFY(rig.broker.markEpochDisconnectedUncertain(rig.materializer->peerId(), rig.materializer->epoch()).hasValue());
        GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x05U, 1000U);
        QVERIFY(frame.isValid());
        QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status,
                 GraphicsOfferStatus::MaterializationRegistration);
        QCOMPARE(rig.materializer->stats().registrationRefusals, std::uint64_t{1U});
        QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
        QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
    }
}

void GraphicsFramePlaneTests::materializedRepresentationsAreEvictedUnderTheSameBudgetsAndReusedOnlyWhileValid()
{
    // The host producer's budget holds exactly two 4 KiB destinations.
    MaterializeRig rig(64U * 1024U, 8192U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlaneHostSession& session = rig.session();
    GraphicsFrame a = makeFilledImageFrame(GraphicsFrameContext::local(), 0xA1U, 4096U);
    GraphicsFrame b = makeFilledImageFrame(GraphicsFrameContext::local(), 0xB2U, 4096U);
    GraphicsFrame c = makeFilledImageFrame(GraphicsFrameContext::local(), 0xC3U, 4096U);
    QVERIFY(a.isValid() && b.isValid() && c.isValid());

    QCOMPARE(session.offerFrame(a, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QCOMPARE(session.offerFrame(b, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 2U; }));
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{2U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{8192U});

    // Both destinations are held by the reader: a third one has no room and evicts nothing it must not.
    QCOMPARE(session.offerFrame(c, {}, rig.materializer.get()).status, GraphicsOfferStatus::MaterializationCapacity);
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{2U});
    QCOMPARE(rig.materializer->stats().evictions, std::uint64_t{0U});
    QCOMPARE(rig.materializer->stats().capacityRefusals, std::uint64_t{1U});

    // Once the reader let go of a, a is the least recently used idle representation: it is released to make room for c.
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 2U; }));
    QCOMPARE(session.offerFrame(c, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 3U; }));
    QCOMPARE(rig.materializer->stats().evictions, std::uint64_t{1U});
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{3U});
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{2U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{8192U});
    QVERIFY(rig.engine.stats().managedBytes <= 8192U);

    // a was evicted, so offering it again is a new copy (not a reuse), whose content is right.
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 3U; }));
    const std::uint64_t reuseBefore = rig.materializer->stats().reuseHits;
    QCOMPARE(session.offerFrame(a, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 4U; }));
    QCOMPARE(rig.materializer->stats().reuseHits, reuseBefore);
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{4U});
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        QCOMPARE(imageBytesRef(rig.readerObserver.retained.back())[0], std::uint8_t{0xA1U});
    }

    // A representation whose destination was lost (its epoch ended) is dropped and copied again, and counted as such.
    rig.dropReaderFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 4U; }));
    QVERIFY(rig.broker.markEpochDisconnectedUncertain(rig.materializer->peerId(), rig.materializer->epoch()).hasValue());
    QCOMPARE(session.offerFrame(a, {}, rig.materializer.get()).status, GraphicsOfferStatus::MaterializationRegistration);
    QVERIFY(rig.materializer->stats().rematerialized >= 1U);
}

void GraphicsFramePlaneTests::sessionEndingDuringMaterializationAndOfferLeavesConsistentAccounting()
{
    MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlaneHostSession& session = rig.session();
    GraphicsFrame frame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x77U, 4096U);
    QVERIFY(frame.isValid());

    std::atomic<bool> stop{false};
    std::atomic<int> unexpected{0};
    std::atomic<int> enqueued{0};
    auto offers = std::async(std::launch::async, [&] {
        while (!stop.load()) {
            const GraphicsOfferStatus status = session.offerFrame(frame, {}, rig.materializer.get()).status;
            if (status == GraphicsOfferStatus::Enqueued) {
                enqueued.fetch_add(1);
            } else if (status != GraphicsOfferStatus::SessionEnded && status != GraphicsOfferStatus::Refused) {
                unexpected.fetch_add(1);
            }
            if (session.hasEnded()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    QVERIFY(waitUntil([&] { return enqueued.load() >= 3; }));
    session.close();
    offers.wait();
    stop.store(true);
    QCOMPARE(unexpected.load(), 0);
    QVERIFY(waitUntil([&] { return session.hasEnded(); }));

    // Once ended, an offer is refused typed and does not even materialize.
    const std::uint64_t materializedBefore = rig.materializer->stats().materializedBackings;
    GraphicsFrame other = makeFilledImageFrame(GraphicsFrameContext::local(), 0x78U, 8192U);
    QCOMPARE(session.offerFrame(other, {}, rig.materializer.get()).status, GraphicsOfferStatus::SessionEnded);
    QCOMPARE(rig.materializer->stats().materializedBackings, materializedBefore);

    // The representation placed for the dead session is not a leak: the host still owns it and gives it back on demand.
    QVERIFY(rig.materializer->stats().liveRepresentations <= 1U);
    rig.materializer->evictAll();
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
    QCOMPARE(rig.engine.stats().writableBytes, std::size_t{0U});
}


// ---------------------------------------------------------------------------------------------------------------
// 15. Reader views: verified domain and lease provenance (#672 P5 S4a-2)
// ---------------------------------------------------------------------------------------------------------------

void GraphicsFramePlaneTests::readerViewsCarryVerifiedDomainAndLeaseProvenanceAndAuthorizeOnlyOfferedExtents()
{
    MaterializeRig rig(1024U * 1024U, 1024U * 1024U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.materializer != nullptr);
    QVERIFY(rig.connectReader());
    GraphicsFramePlanePeerSession& peer = *rig.reader.conn.session;

    // Two images that are ranges [0, 256) and [512, 768) of one backing: the offer's extents are exactly those two.
    GraphicsFrame frame = makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(frame.isValid());
    QCOMPARE(rig.session().offerFrame(frame, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    GraphicsFrame received;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        received = rig.readerObserver.retained[0];
    }
    const GraphicsSpan<std::uint8_t> low = imageBytesRef(received);
    const GraphicsSpan<std::uint8_t> high = imageBytesRef(received, 1);
    const GraphicsAllocationRef allocation = low.allocation();
    QVERIFY(allocation.get() == high.allocation().get());

    // The view carries this peer's admission domain, never 0, and the lease it belongs to.
    QVERIFY(peer.domainId() != 0U);
    QCOMPARE(allocation->domainId(), peer.domainId());
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(allocation.get());
    QVERIFY(shared != nullptr);
    QVERIFY(shared->isReadOnlyView());
    const GraphicsSharedProvenance provenance = shared->provenance();
    QCOMPARE(static_cast<int>(provenance.kind), static_cast<int>(GraphicsSharedProvenance::Kind::PeerReadLease));
    QCOMPARE(provenance.issuerId, peer.epoch());
    QCOMPARE(provenance.allocationId, rig.placedBacking());
    QCOMPARE(provenance.generation, std::uint32_t{1U});
    QVERIFY(provenance.leaseId != 0U);

    // Only bytes inside the offered extents are authorized, down to the byte.
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data(), 256U), GraphicsBorrowCheck::Authorized);
    QCOMPARE(peer.checkBorrowedSpan(allocation, high.data(), 256U), GraphicsBorrowCheck::Authorized);
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data() + 10, 20U), GraphicsBorrowCheck::Authorized);
    QCOMPARE(peer.checkBorrowedSpan(allocation, high.data() + 255, 1U), GraphicsBorrowCheck::Authorized);
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data(), 768U), GraphicsBorrowCheck::OutsideOfferedExtents);  // spans the gap
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data() + 256, 8U), GraphicsBorrowCheck::OutsideOfferedExtents); // in the gap
    QCOMPARE(peer.checkBorrowedSpan(allocation, high.data() + 250, 10U), GraphicsBorrowCheck::OutsideOfferedExtents);
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data(), 0U), GraphicsBorrowCheck::OutsideOfferedExtents);
    QCOMPARE(peer.checkBorrowedSpan(allocation, nullptr, 16U), GraphicsBorrowCheck::OutsideOfferedExtents);

    // The lease names the whole backing but the offer only part of it: a second offer of the same backing with a different
    // extent has its own lease and its own authorization.
    GraphicsFrame lowOnly;
    {
        GraphicsFrameAssembler builder(rig.hostProducer.context());
        auto region = builder.reserve<std::uint8_t>(256U, 64U);
        QVERIFY(region.hasValue());
        std::fill(region.value().begin(), region.value().end(), std::uint8_t{0x44U});
        ImageSamples{256, 1, GraphicsPixelFormat::Mono8}.addTo(builder, builder.seal(std::move(region).value()), "other");
        lowOnly = std::move(builder).publish().value();
    }
    QCOMPARE(rig.session().offerFrame(lowOnly, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 2U; }));
    GraphicsSpan<std::uint8_t> otherPixels;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        otherPixels = imageBytesRef(rig.readerObserver.retained[1]);
    }
    QCOMPARE(peer.checkBorrowedSpan(otherPixels.allocation(), otherPixels.data(), 256U), GraphicsBorrowCheck::Authorized);
    // A span of the first backing is not authorized through the second view and vice versa: the check follows the view's lease.
    QVERIFY(otherPixels.allocation().get() != allocation.get());
    QCOMPARE(peer.checkBorrowedSpan(otherPixels.allocation(), low.data(), 16U), GraphicsBorrowCheck::OutsideOfferedExtents);

    // Another peer and epoch never authorizes it, even with the same domain-less appearance.
    GraphicsFramePlanePeerSession* otherPeer = nullptr;
    ReaderObserver otherObserver;
    std::string err;
    auto otherInvitation = rig.host->createOfferedReaderInvitation(301U, &err);
    QVERIFY2(otherInvitation != nullptr, err.c_str());
    auto other = connectPeer(*rig.host, *otherInvitation, GraphicsPeerRole::Reader, otherObserver.options());
    QVERIFY(other.acc && other.conn);
    otherPeer = other.conn.session.get();
    QVERIFY(otherPeer->domainId() != peer.domainId());
    QCOMPARE(otherPeer->checkBorrowedSpan(allocation, low.data(), 256U), GraphicsBorrowCheck::ForeignPeer);

    // Storage this peer never bound for an offer carries no provenance at all: a Local heap frame, the host's own view.
    GraphicsFrame localFrame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x01U, 256U);
    QVERIFY(localFrame.isValid());
    const GraphicsSpan<std::uint8_t> localPixels = imageBytesRef(localFrame);
    QCOMPARE(peer.checkBorrowedSpan(localPixels.allocation(), localPixels.data(), 256U), GraphicsBorrowCheck::NotOffered);
    QCOMPARE(peer.checkBorrowedSpan(GraphicsAllocationRef{}, localPixels.data(), 256U), GraphicsBorrowCheck::NotOffered);

    // Importing the received frame into a Managed context is an import of a foreign domain, copied and not re-bound: the
    // view's bytes belong to a lease, not to the engine that happens to hold the frame.
    GraphicsImportReport report;
    auto imported = rig.hostProducer.importFrame(received, {}, &report);
    QVERIFY(imported.hasValue());
    QCOMPARE(report.materializedFor(GraphicsMaterializeReason::ForeignDomain), std::size_t{1U});
    QCOMPARE(report.reboundBackings, std::size_t{0U});

    // A session that ended authorizes nothing, though its views are still alive.
    peer.close();
    QVERIFY(waitUntil([&] { return peer.isClosed(); }));
    QCOMPARE(peer.checkBorrowedSpan(allocation, low.data(), 256U), GraphicsBorrowCheck::LeaseNotLive);
}

void GraphicsFramePlaneTests::selfOutputReplayViewIsReadOnlyAuthorizedAndTheWritableMappingIsNot()
{
    DualRig rig("fp-dual-provenance", 1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connectDual());
    GraphicsFramePlanePeerSession& session = rig.session();

    GraphicsFrame held = makeFilledImageFrame(*session.context(), 0x67U);
    QVERIFY(held.isValid());
    const GraphicsSpan<std::uint8_t> writable = imageBytesRef(held);
    QCOMPARE(session.publish(held), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    QCOMPARE(rig.hostSession().offerFrame(rig.hostObserver.retainedFrame(0U), {}).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    GraphicsSpan<std::uint8_t> view;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        view = imageBytesRef(rig.readerObserver.retained[0]);
    }

    // The replay is a separate read-only view bound to the Reader lease; the writable output keeps its own mapping and has
    // no provenance, so replaying one's own output grants nothing for the writable allocation.
    QVERIFY(view.data() != writable.data());
    QCOMPARE(view.allocation()->domainId(), session.domainId());
    QCOMPARE(session.checkBorrowedSpan(view.allocation(), view.data(), 256U), GraphicsBorrowCheck::Authorized);
    QCOMPARE(session.checkBorrowedSpan(writable.allocation(), writable.data(), 256U), GraphicsBorrowCheck::NotOffered);
    QCOMPARE(view[0], std::uint8_t{0x67U});
    QCOMPARE(view.allocation()->generation(), writable.allocation()->generation());
}


#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
namespace {
void armFault(const GraphicsFramePlaneTestProbe::Fault fault)
{
    armedFramePlaneFault.store(static_cast<int>(fault));
}
} // namespace
#endif

// ---------------------------------------------------------------------------------------------------------------
// 15. Publication transactions (#672 P5 S4a-3)
// ---------------------------------------------------------------------------------------------------------------

namespace {

constexpr GraphicsPeerId kTxnWorkerPeer = 100U;

/** One engine, broker and host with a materializer and one ReadWrite worker peer that the host offers frames to. */
struct TxnRig
{
    explicit TxnRig(const std::size_t creditCount, const std::size_t transactionRecords = kProposedMaxTransactionRecords)
        : engine({4U * 1024U * 1024U})
        , hostProducer(engine.registerProducer({kHostProducerName, 0U, 2U * 1024U * 1024U}).value())
        , workerProducer(engine.registerProducer({"fp-txn-worker", 0U, 1024U * 1024U}).value())
        , broker(engine)
        , slotCount(creditCount)
        , maxTransactionRecords(transactionRecords)
    {
        hostObserver.retainFrames = true;
        hostObserver.captureRoutes = true;
        readerObserver.retainFrames = true;
        auto created = GraphicsFramePlaneHost::create(broker, hostObserver.callbacks());
        if (!created.hasValue()) return;
        host = std::move(created).value();
        auto registered = GraphicsHostMaterializer::create(*host, hostProducer, kMaterializerPeer);
        if (registered.hasValue()) materializer = std::move(registered).value();
    }

    bool connect(const GraphicsPeerId peerId = kTxnWorkerPeer)
    {
        if (!host || !materializer) return false;
        std::string err;
        auto invitation = host->createReadWriteInvitation(peerId, workerProducer, {{256U, 64U, slotCount}}, &err);
        if (!invitation) return false;
        GraphicsPeerOptions options = readerObserver.options();
        options.maxTransactionRecords = maxTransactionRecords;
        dual = connectPeer(*host, *invitation, GraphicsPeerRole::ReadWrite, std::move(options));
        if (!dual.acc || !dual.conn) return false;
        return waitUntil([&] { return dual.conn.session->availableCredits() == slotCount; });
    }

    GraphicsFramePlanePeerSession& session() { return *dual.conn.session; }
    GraphicsFramePlaneHostSession& hostSession() { return *dual.acc.session; }

    /** Offers a heap frame of the host producer (materialized once) and returns what the worker received for it. */
    bool offerHeapFrame(GraphicsFrame* const source, const std::size_t bytes, const std::uint8_t fill, GraphicsFrame* const received)
    {
        const std::size_t before = readerObserver.frameCount();
        *source = makeFilledImageFrame(hostProducer.context(), fill, bytes);
        if (!source->isValid()) return false;
        if (hostSession().offerFrame(*source, {}, materializer.get()).status != GraphicsOfferStatus::Enqueued) return false;
        if (!waitUntil([&] { return readerObserver.frameCount() == before + 1U; })) return false;
        std::lock_guard<std::mutex> lock(readerObserver.mutex);
        *received = readerObserver.retained.back();
        return true;
    }

    GraphicsFrame hostFrame(const std::size_t index) { return hostObserver.retainedFrame(index); }

    GraphicsAllocationId placedBacking() const
    {
        const auto representations = materializer->representations();
        return representations.empty() ? 0U : representations.back().allocationId;
    }

    GraphicsEngine engine;
    GraphicsProducer hostProducer;
    GraphicsProducer workerProducer;
    GraphicsSharedBroker broker;
    std::size_t slotCount = 1U;
    std::size_t maxTransactionRecords = kProposedMaxTransactionRecords;
    HostObserver hostObserver;
    ReaderObserver readerObserver;
    std::unique_ptr<GraphicsFramePlaneHost> host;
    std::unique_ptr<GraphicsHostMaterializer> materializer;
    Connected dual;
};

/**
 * Asks the host for a credit the way a producer does: a reserve that finds the class empty requests one. (waitForCredit()
 * alone never asks, which is why a bounded wait is only meaningful while an independent holder can still return a credit.)
 */
void kickCredit(GraphicsFramePlanePeerSession& session)
{
    if (session.availableCreditsFor(256U, 64U) != 0U) return;
    auto reserved = GraphicsFrameContextAccess::beginFrame(session.frameSource(), 256U); // fails on an empty class, which is what requests a credit
    (void)reserved;
}

GraphicsPublishResult publishTxn(
    GraphicsFramePlanePeerSession& session,
    std::initializer_list<const GraphicsFrame*> frames,
    const std::vector<std::uint8_t>& route = {})
{
    const std::vector<const GraphicsFrame*> list(frames);
    return session.publishTransaction(
        Span<const GraphicsFrame* const>(list.data(), list.size()), Span<const std::uint8_t>(route.data(), route.size()));
}

#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
void armFault(GraphicsFramePlaneTestProbe::Fault fault);
#endif

} // namespace

void GraphicsFramePlaneTests::zeroWriterTransactionForwardsAnOfferedBackingWithoutCredit()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();

    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
    const GraphicsAllocationId backing = rig.placedBacking();
    QVERIFY(backing != 0U);
    const std::size_t creditsBefore = session.availableCredits();
    QCOMPARE(creditsBefore, std::size_t{2U});

    // show(get()): the received frame is the whole result. No writer credit, no copy, one bounded outbox record.
    const std::vector<std::uint8_t> route = {0x10U, 0x20U, 0x30U, 0x40U};
    QCOMPARE(publishTxn(session, {&received}, route), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    QCOMPARE(session.availableCredits(), creditsBefore);

    GraphicsFrame result = rig.hostFrame(0U);
    QVERIFY(result.isValid());
    const auto& pixels = imageBytesRef(result);
    QCOMPARE(pixels.size(), std::size_t{4096U});
    QCOMPARE(pixels[0], std::uint8_t{0x5AU});
    QCOMPARE(pixels[4095], std::uint8_t{0x5AU});
    const GraphicsBrokerBackingIdentity identity = brokerIdentityOf(rig.broker, result);
    QCOMPARE(identity.allocationId, backing); // the host holds the original materialized backing, not a new allocation
    QCOMPARE(identity.generation, std::uint32_t{1U});
    {
        std::lock_guard<std::mutex> lock(rig.hostObserver.mutex);
        QCOMPARE(rig.hostObserver.routes.size(), std::size_t{1U});
        QCOMPARE(rig.hostObserver.routes[0], route); // the manifest bytes travel with the batch, opaque to the plane
    }

    const GraphicsFramePlaneStats hostStats = rig.hostSession().stats();
    QCOMPARE(hostStats.transactions, std::uint64_t{1U});
    QCOMPARE(hostStats.transactionReaderRefs, std::uint64_t{1U});
    QCOMPARE(hostStats.transactionPublishedRefs, std::uint64_t{0U});
    QCOMPARE(session.stats().transactionsSent, std::uint64_t{1U});
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{1U});
    QCOMPARE(rig.materializer->stats().copiedBytes, std::uint64_t{4096U});
    qInfo().noquote() << QStringLiteral("[S4a-3 evidence] reference-only: credits %1 -> %2, host backing %3 == materialized backing %4, "
                                       "route bytes %5, transactions %6")
                            .arg(creditsBefore).arg(session.availableCredits()).arg(identity.allocationId).arg(backing)
                            .arg(route.size()).arg(hostStats.transactions);

    // Everything released: the worker's lease, the offer and the host's retained result each end exactly once.
    result = {};
    received = {};
    rig.readerObserver.retained.clear();
    rig.hostObserver.dropRetainedFrames();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    source = {};
    QCOMPARE(rig.materializer->trim(), std::size_t{1U});
    QVERIFY(waitUntil([&] { return rig.broker.backingState(backing).hasValue()
                                   && rig.broker.backingState(backing).value() == GraphicsBackingState::Idle; }));
    QCOMPARE(rig.engine.stats().publishedBytes, std::size_t{0U});
}

void GraphicsFramePlaneTests::mixedTransactionSealsOneWriterAndKeepsReferencesAndAliasesAcrossFrames()
{
    TxnRig rig(3U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();

    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
    const GraphicsAllocationId inputBacking = rig.placedBacking();
    GraphicsSpan<std::uint8_t> input = imageBytesRef(received);

    // Frame A: the offered input as it is plus one new image written on a granted credit. Frame B: only the same input
    // again. The batch seals exactly one writer backing and names the input once per frame, over one storage entry.
    GraphicsFrame frameA = makeReferencingFrame(*session.context(), {input}, 0x77);
    GraphicsFrame frameB = makeReferencingFrame(*session.context(), {input}, -1);
    QVERIFY(frameA.isValid());
    QVERIFY(frameB.isValid());
    QCOMPARE(imageBytesRef(frameA).allocation().get(), input.allocation().get()); // admitted by provenance, not copied
    QCOMPARE(session.availableCredits(), std::size_t{2U}); // frame A holds one reserved credit
    QCOMPARE(publishTxn(session, {&frameA, &frameB}, {0x01U}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 2U; }));

    GraphicsFrame hostA = rig.hostFrame(0U);
    GraphicsFrame hostB = rig.hostFrame(1U);
    QCOMPARE(hostA.images().size(), std::size_t{2U});
    const auto& referenceA = imageBytesRef(hostA);
    const auto& writtenA = imageBytesRef(hostA, 1);
    const auto& referenceB = imageBytesRef(hostB);
    QCOMPARE(referenceA[0], std::uint8_t{0x5AU});
    QCOMPARE(writtenA[0], std::uint8_t{0x77U});
    // Aliasing is preserved across frames of one transaction: both reference the very same host reference of the input.
    QCOMPARE(referenceA.data(), referenceB.data());
    QCOMPARE(referenceA.allocation().get(), referenceB.allocation().get());
    QCOMPARE(brokerIdentityOf(rig.broker, hostA).allocationId, inputBacking);
    QVERIFY(brokerIdentityOf(rig.broker, hostA).allocationId != 0U);
    const auto writerIdentity = rig.broker.identifyLocalView(*writtenA.allocation().get());
    QVERIFY(writerIdentity.hasValue());
    QVERIFY(writerIdentity.value().allocationId != inputBacking); // the new image is a new backing
    const GraphicsFramePlaneStats hostStats = rig.hostSession().stats();
    QCOMPARE(hostStats.transactions, std::uint64_t{1U});
    QCOMPARE(hostStats.transactionReaderRefs, std::uint64_t{1U}); // one entry, however many frames name it

    QCOMPARE(session.availableCredits(), std::size_t{2U});

    // Dropping every holder returns the writer credit and the input's leases, each exactly once.
    hostA = {};
    hostB = {};
    input = {};
    frameA = {};
    frameB = {};
    received = {};
    rig.readerObserver.retained.clear();
    rig.hostObserver.dropRetainedFrames();
    // (The host refills a session's wallet on demand, so the proof of the canonical release is the backing going idle below.)
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    source = {};
    (void)rig.materializer->trim();
    QVERIFY(waitUntil([&] { return rig.engine.stats().publishedBytes == 0U; }));
}

void GraphicsFramePlaneTests::alreadyPublishedReferencesNeedNoSecondSealAndOldFramesStillRefuseRepublication()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();

    GraphicsFrame first = makeFilledImageFrame(*session.context(), 0x33U);
    QVERIFY(first.isValid());
    QCOMPARE(session.publish(first), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    // The device path is unchanged: the same frame cannot be published again as a writer batch.
    QCOMPARE(session.publish(first), GraphicsPublishResult::NoGrantedStorage);
    const GraphicsBrokerBackingIdentity firstIdentity = brokerIdentityOf(rig.broker, rig.hostFrame(0U));
    QVERIFY(firstIdentity.allocationId != 0U);
    QCOMPARE(session.availableCredits(), std::size_t{1U});

    // A new frame that references the published backing consumes no credit and seals nothing.
    GraphicsSpan<std::uint8_t> published = imageBytesRef(first);
    GraphicsFrame reference = makeReferencingFrame(*session.context(), {published}, -1);
    QVERIFY(reference.isValid());
    QCOMPARE(imageBytesRef(reference).allocation().get(), published.allocation().get());
    QCOMPARE(publishTxn(session, {&reference}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 2U; }));
    QCOMPARE(session.availableCredits(), std::size_t{1U});
    {
        const GraphicsFrame hostReference = rig.hostFrame(1U);
        QCOMPARE(brokerIdentityOf(rig.broker, hostReference).allocationId, firstIdentity.allocationId);
        QCOMPARE(imageBytesRef(hostReference)[0], std::uint8_t{0x33U});
    }
    QCOMPARE(rig.hostSession().stats().transactionPublishedRefs, std::uint64_t{1U});

    // Mixed: the published backing again plus one new writer.
    GraphicsFrame mixed = makeReferencingFrame(*session.context(), {published}, 0x44);
    QVERIFY(mixed.isValid());
    QCOMPARE(publishTxn(session, {&mixed}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 3U; }));
    QCOMPARE(imageBytesRef(rig.hostFrame(2U), 1)[0], std::uint8_t{0x44U});
    QCOMPARE(rig.hostSession().stats().transactionPublishedRefs, std::uint64_t{2U});

    // The lease stays held by the worker until its last frame drops: release happens once, after the last reference.
    published = {};
    first = {};
    reference = {};
    mixed = {};
    rig.hostObserver.dropRetainedFrames();
    QVERIFY(waitUntil([&] { kickCredit(session); return session.availableCreditsFor(256U, 64U) == 2U; }));
    QVERIFY(!rig.hostSession().hasEnded());
}

/** The host checks the structure of a transaction before it maps any samples, so it must not read triangle indices then. */
void GraphicsFramePlaneTests::transactionWithASurfaceArrives()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();

    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));

    GraphicsFrameAssembler builder(*session.context());
    auto region = builder.reserve<std::uint8_t>(48U, 64U);
    QVERIFY(region.hasValue());
    const std::array<float, 9> points{0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F};
    const std::array<std::uint32_t, 3> corners{0U, 1U, 2U};
    std::memcpy(region.value().data(), points.data(), sizeof(points));
    std::memcpy(region.value().data() + sizeof(points), corners.data(), sizeof(corners));
    const GraphicsSpan<std::uint8_t> block = builder.seal(std::move(region).value());
    SurfaceMeshData surface;
    surface.pointCount = 3U;
    GraphicsResourceSamples(builder, "surface", {}, surface)
        .addXyz(GraphicsFrameAssembler::slice<float>(block, 0U, points.size()).value(), surface);
    addGraphicsTriangles(builder, "surface", {},
                         GraphicsFrameAssembler::slice<std::uint32_t>(block, sizeof(points), corners.size()).value(), surface);
    builder.addSurface("surface", surface);
    FramePlaneTest::addMonoImage(builder, "input", imageBytesRef(received));
    auto frame = builder.publish();
    QVERIFY(frame.hasValue());

    QCOMPARE(publishTxn(session, {&frame.value()}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame result = rig.hostFrame(0U);
    QCOMPARE(result.surfaces().size(), std::size_t{1U});
    const auto triangles = surfaceSamples(result).triangles;
    QCOMPARE(triangles.size(), corners.size());
    QVERIFY(std::equal(triangles.begin(), triangles.end(), corners.begin()));
}

void GraphicsFramePlaneTests::transactionRefusalsAreTypedAndLeaveFramesAndCreditsUntouched()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();

    // The aliased offer: the worker may reference bytes [0, 256) and [512, 768) of the backing and nothing else.
    GraphicsFrame aliased = makeAliasedImageFrame(rig.hostProducer.context());
    QVERIFY(aliased.isValid());
    QCOMPARE(rig.hostSession().offerFrame(aliased, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    GraphicsFrame received;
    {
        std::lock_guard<std::mutex> lock(rig.readerObserver.mutex);
        received = rig.readerObserver.retained[0];
    }
    const GraphicsAllocationRef view = imageBytesRef(received).allocation();
    const std::size_t transactionsBefore = rig.hostSession().stats().transactions;

    // Bytes inside the backing but outside the offered extents: a typed refusal, nothing consumed or sent.
    auto outside = GraphicsSharedAllocation::importReadOnlyBytes(view, 300U, 16U, 1U);
    QVERIFY(outside.hasValue());
    GraphicsFrame outsideFrame = makeReferencingFrame(*session.context(), {outside.value()}, -1);
    QVERIFY(outsideFrame.isValid());
    QCOMPARE(publishTxn(session, {&outsideFrame}), GraphicsPublishResult::ReferenceNotAuthorized);

    // Local heap storage is not shareable and is never published as it is.
    GraphicsFrame localFrame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x01U, 256U);
    QVERIFY(localFrame.isValid());
    QCOMPARE(publishTxn(session, {&localFrame}), GraphicsPublishResult::NotShareable);

    // One bad frame refuses the whole batch and the writer credit of the good one is still unsealed and publishable.
    GraphicsFrame good = makeFilledImageFrame(*session.context(), 0x55U);
    QVERIFY(good.isValid());
    QCOMPARE(session.availableCredits(), std::size_t{1U});
    QCOMPARE(publishTxn(session, {&good, &localFrame}), GraphicsPublishResult::NotShareable);
    QCOMPARE(session.availableCredits(), std::size_t{1U});
    QCOMPARE(rig.hostObserver.frameCount(), std::size_t{0U});

    // Structural refusals.
    QCOMPARE(session.publishTransaction(Span<const GraphicsFrame* const>(), Span<const std::uint8_t>()), GraphicsPublishResult::InvalidBatch);
    const std::vector<std::uint8_t> hugeRoute(kMaxRouteBytes + 1U, 0x07U);
    QCOMPARE(publishTxn(session, {&good}, hugeRoute), GraphicsPublishResult::RouteTooLarge);
    QCOMPARE(session.stats().transactionsAborted >= 3U, true); // the early structural refusals are not counted

    // The untouched frame still publishes, once, and the refused attempts left no host trace.
    QCOMPARE(publishTxn(session, {&good}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    QCOMPARE(rig.hostSession().stats().transactions, transactionsBefore); // a pure writer transaction is not a reference transaction
    // A backing that is published is a legitimate reference now: the same frame names it again as a Published entry.
    QCOMPARE(publishTxn(session, {&good}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 2U; }));
    QCOMPARE(rig.hostSession().stats().transactionPublishedRefs, std::uint64_t{1U});
}

void GraphicsFramePlaneTests::transactionFaultsAtEveryBoundaryNeverShowAPartialTransactionOrLeak()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Fault injection points exist only in the probe build (GraphicsEngineFramePlaneZeroAllocTests).");
#else
    using Fault = GraphicsFramePlaneTestProbe::Fault;

    // Peer-side faults: the sender sees a typed result and every frame, credit and lease is as it was or releases canonically.
    {
        TxnRig rig(2U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.connect());
        GraphicsFramePlanePeerSession& session = rig.session();
        GraphicsFrame source;
        GraphicsFrame received;
        QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
        GraphicsSpan<std::uint8_t> input = imageBytesRef(received);

        GraphicsFrame mixed = makeReferencingFrame(*session.context(), {input}, 0x77);
        QVERIFY(mixed.isValid());
        QCOMPARE(session.availableCredits(), std::size_t{1U});

        armFault(Fault::PeerBeforeSeal);
        QCOMPARE(publishTxn(session, {&mixed}), GraphicsPublishResult::Aborted);
        QCOMPARE(session.availableCredits(), std::size_t{1U});
        armFault(Fault::PeerSeal);
        QCOMPARE(publishTxn(session, {&mixed}), GraphicsPublishResult::NoGrantedStorage);
        QCOMPARE(session.availableCredits(), std::size_t{1U});
        QCOMPARE(rig.hostObserver.frameCount(), std::size_t{0U});
        QCOMPARE(session.stats().transactionsAborted, std::uint64_t{2U});

        // Nothing was sealed by either refusal: the same frame still publishes.
        QCOMPARE(publishTxn(session, {&mixed}), GraphicsPublishResult::Sent);
        QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));

        // The outbox refuses after the seal: the credits are sealed, nothing is sent, and dropping the frame releases them.
        GraphicsFrame second = makeReferencingFrame(*session.context(), {input}, 0x78);
        QVERIFY(second.isValid());
        armFault(Fault::PeerEnqueue);
        QCOMPARE(publishTxn(session, {&second}), GraphicsPublishResult::SealedNotSent);
        QCOMPARE(rig.hostObserver.frameCount(), std::size_t{1U});
        QCOMPARE(publishTxn(session, {&second}), GraphicsPublishResult::NoGrantedStorage); // submit-once: the seal is spent
        second = {};
        mixed = {};
        input = {};
        rig.hostObserver.dropRetainedFrames();
        // Canonical release, no rollback of sealed bytes: both writer leases (the sent one and the sealed-not-sent one) end.
        QVERIFY(waitUntil([&] { return session.stats().releases == 2U && rig.hostSession().stats().releases == 2U; }));
        QVERIFY(!rig.hostSession().hasEnded());
        QVERIFY(!session.isClosed());
        received = {};
        rig.readerObserver.retained.clear();
        QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    }

    // Host-side faults: the batch never reaches the product, the session ends as an uncertain disconnect, and the
    // input's accounting is intact and releasable afterwards.
    const struct { Fault fault; GraphicsProtocolError error; const char* name; } hostFaults[] = {
        {Fault::HostReceive, GraphicsProtocolError::MalformedMessage, "receive"},
        {Fault::HostDecode, GraphicsProtocolError::FrameDecodeFailed, "decode"},
        {Fault::HostRetain, GraphicsProtocolError::FrameDecodeFailed, "host-retain"},
        {Fault::HostCommit, GraphicsProtocolError::FrameDecodeFailed, "commit"}};
    for (const auto& entry : hostFaults) {
        TxnRig rig(2U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.connect());
        GraphicsFramePlanePeerSession& session = rig.session();
        GraphicsFrame source;
        GraphicsFrame received;
        QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
        const GraphicsAllocationId inputBacking = rig.placedBacking();
        GraphicsFrame mixed = makeReferencingFrame(*session.context(), {imageBytesRef(received)}, 0x77);
        QVERIFY(mixed.isValid());

        armFault(entry.fault);
        QCOMPARE(publishTxn(session, {&mixed}), GraphicsPublishResult::Sent); // the sender cannot know
        const auto ended = rig.hostObserver.waitEvent(GraphicsSessionEvent::Kind::Ended, kTxnWorkerPeer);
        QVERIFY2(ended.has_value(), entry.name);
        QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(QString::fromLatin1(protocolErrorName(ended->protocolError)), QString::fromLatin1(protocolErrorName(entry.error)));
        QCOMPARE(rig.hostObserver.frameCount(), std::size_t{0U}); // no partial visibility at any boundary
        QCOMPARE(rig.hostSession().stats().transactions, std::uint64_t{0U});
        QVERIFY(waitUntil([&] { return rig.broker.quarantinedBackingCount() >= 1U; })); // uncertain: held until verified exit

        // The epoch is uncertain, so the worker's leases are quarantined, not released: the offered input stays held and
        // accounted until a verified process exit (the process tests prove the release after the pinned exit). Teardown of
        // everything the test still holds must be clean.
        mixed = {};
        received = {};
        rig.readerObserver.retained.clear();
        source = {};
        QVERIFY(rig.broker.backingState(inputBacking).hasValue());
        rig.materializer->evictAll();
        QVERIFY2(rig.broker.backingState(inputBacking).hasValue()
                     && rig.broker.backingState(inputBacking).value() != GraphicsBackingState::Idle, entry.name);
        QVERIFY(rig.broker.quarantinedBackingCount() >= 1U);
    }
#endif
}

void GraphicsFramePlaneTests::hostRefusesHostileTransactionsBeforeSealingAnything()
{
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-hostile-txn", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    const auto expectEnded = [&](const GraphicsPeerId peerId, const GraphicsProtocolError expected) {
        const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, peerId);
        QVERIFY(ended.has_value());
        QCOMPARE(ended->reason, GraphicsSessionEndReason::ProtocolError);
        QCOMPARE(QString::fromLatin1(protocolErrorName(ended->protocolError)), QString::fromLatin1(protocolErrorName(expected)));
    };
    const auto connectProducerRaw = [&](const GraphicsPeerId peerId, const std::size_t slotCount) {
        std::string err;
        auto invitation = host.createProducerInvitation(peerId, producer, {{256U, 64U, slotCount}}, &err);
        RawConnected raw;
        if (invitation) raw = connectRaw(host, *invitation, GraphicsPeerRole::Producer);
        if (raw.ok && !raw.peer.pumpGrants(slotCount)) raw.ok = false;
        return raw;
    };
    const auto ref = [](const GrantMessage& grant, const StorageRole role) {
        return PublishStorageRef{GraphicsSubmittedLease{grant.allocationId, grant.leaseId, grant.generation}, role};
    };
    const auto publish = [](std::vector<PublishStorageRef> refs, const std::string& body) {
        PublishMessage message;
        message.leases = std::move(refs);
        message.frameBodies = {body};
        return encodePublish(message);
    };

    // Writer + a Published reference to a lease this session never held: refused before the writer is sealed.
    {
        auto raw = connectProducerRaw(1101U, 2U);
        QVERIFY(raw.ok);
        const GrantMessage writer = raw.peer.grants[0];
        GrantMessage bogus = raw.peer.grants[1];
        bogus.leaseId += 7777U;
        QVERIFY(raw.peer.send(publish({ref(writer, StorageRole::Writer), ref(bogus, StorageRole::Published)}, encodeBodyWithIndex(0U))));
        expectEnded(1101U, GraphicsProtocolError::PublishedReferenceRejected);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{0U}); // never sealed
    }
    // A Published reference to a grant that is not published yet: the role contradicts the host's record.
    {
        auto raw = connectProducerRaw(1102U, 2U);
        QVERIFY(raw.ok);
        const GrantMessage writer = raw.peer.grants[0];
        const GrantMessage unpublished = raw.peer.grants[1];
        QVERIFY(raw.peer.send(publish({ref(writer, StorageRole::Writer), ref(unpublished, StorageRole::Published)}, encodeBodyWithIndex(0U))));
        expectEnded(1102U, GraphicsProtocolError::StorageRoleMismatch);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{0U});
    }
    // A Reader reference on a session that holds no Reader lease at all.
    {
        auto raw = connectProducerRaw(1103U, 2U);
        QVERIFY(raw.ok);
        const GrantMessage writer = raw.peer.grants[0];
        GrantMessage invented = raw.peer.grants[1];
        invented.leaseId += 31337U;
        QVERIFY(raw.peer.send(publish({ref(writer, StorageRole::Writer), ref(invented, StorageRole::Reader)}, encodeBodyWithIndex(0U))));
        expectEnded(1103U, GraphicsProtocolError::ReaderReferenceRejected);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{0U});
    }
    // A valid published reference, but a frame body that names storage outside the table: caught by the structural
    // prevalidation, so the writer of the same message is never sealed (a pure writer batch is the device path and is not).
    {
        auto raw = connectProducerRaw(1104U, 2U);
        QVERIFY(raw.ok);
        const GrantMessage published = raw.peer.grants[0];
        const GrantMessage writer = raw.peer.grants[1];
        QVERIFY(raw.peer.send(publish({ref(published, StorageRole::Writer)}, encodeBodyWithIndex(0U))));
        QVERIFY(waitUntil([&] { return raw.acc.session->stats().writersSealed == 1U; }));
        QVERIFY(raw.peer.send(publish({ref(writer, StorageRole::Writer), ref(published, StorageRole::Published)}, encodeBodyWithIndex(5U))));
        expectEnded(1104U, GraphicsProtocolError::StorageIndexOutOfRange);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{1U}); // only the earlier plain publish: this batch sealed nothing
    }
    // The same lease named as Writer and Published in one message.
    {
        auto raw = connectProducerRaw(1105U, 1U);
        QVERIFY(raw.ok);
        const GrantMessage grant = raw.peer.grants[0];
        QVERIFY(raw.peer.send(publish({ref(grant, StorageRole::Writer), ref(grant, StorageRole::Published)}, encodeBodyWithIndex(0U))));
        expectEnded(1105U, GraphicsProtocolError::DuplicateLease);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{0U});
    }
    // An unknown role code is a malformed message, never a default role.
    {
        auto raw = connectProducerRaw(1106U, 1U);
        QVERIFY(raw.ok);
        const GrantMessage grant = raw.peer.grants[0];
        std::string message = publish({ref(grant, StorageRole::Writer)}, encodeBodyWithIndex(0U));
        // The role is the last u32 of the 24-byte storage entry that follows the 16-byte header.
        message[16 + 20] = char(9);
        QVERIFY(raw.peer.send(message));
        expectEnded(1106U, GraphicsProtocolError::MalformedMessage);
        QCOMPARE(raw.acc.session->stats().writersSealed, std::uint64_t{0U});
    }
    QCOMPARE(observer.frameCount(), std::size_t{1U}); // only the one plain publish of the control case reached the product callback
}

void GraphicsFramePlaneTests::previousProtocolVersionIsRefusedWithATypedRejectAndNoLegacyPath()
{
    QCOMPARE(kProtocolVersion, std::uint32_t{10U});
    GraphicsEngine engine({1024U * 1024U});
    auto producer = engine.registerProducer({"fp-version", 0U, 1024U * 1024U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    for (const std::uint32_t version : {kProtocolVersion - 1U, kProtocolVersion - 2U, kProtocolVersion + 1U}) {
        std::string err;
        auto invitation = host.createProducerInvitation(1200U + version, producer, {{256U, 64U, 1U}}, &err);
        QVERIFY2(invitation != nullptr, err.c_str());
        std::string endpoint;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        QVERIFY(decodeInvitationToken(invitation->childToken(), &endpoint, &nonce, &err));
        auto future = std::async(std::launch::async, [endpoint, nonce, version]() -> std::optional<RejectMessage> {
            std::string peerError;
            auto channel = Ipc::native::IpcChannel::connectChild(endpoint, &peerError);
            if (!channel) return std::nullopt;
            HelloMessage hello;
            hello.role = GraphicsPeerRole::Producer;
            hello.nonce = nonce;
            hello.osProcessId = selfOsPid();
            hello.protocolVersion = version;
            if (!channel->send(encodeHello(hello), &peerError)) return std::nullopt;
            Ipc::native::IpcChannel::Message reply;
            if (channel->receive(&reply, graphics_test::hangLimitMs, &peerError) != Ipc::native::IpcChannel::ReceiveStatus::Message) return std::nullopt;
            RejectMessage reject;
            if (!decodeReject(reply.payload, &reject)) return std::nullopt;
            return reject;
        });
        const auto accepted = host.accept(*invitation, selfOsPid(), 10000);
        const auto reject = future.get();
        QVERIFY(!accepted);
        QCOMPARE(accepted.rejectReason, GraphicsPeerRejectReason::VersionMismatch);
        QVERIFY(reject.has_value());
        QCOMPARE(reject->reason, GraphicsPeerRejectReason::VersionMismatch);
    }
    QCOMPARE(broker.quarantinedBackingCount(), std::size_t{0U}); // a refused version registered nothing
}

void GraphicsFramePlaneTests::creditProgressRefusesSelfDependentWaitsAndNeverBlocksTheWarmReserve()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();
    using Clock = std::chrono::steady_clock;

    // Warm reserve never waits: with free credits the answer is Ready and building a frame is immediate.
    QCOMPARE(session.creditProgress(256U, 64U, 0U), GraphicsCreditProgress::Ready);
    const auto warmStart = Clock::now();
    GraphicsFrame one = makeFilledImageFrame(*session.context(), 0x11U);
    QVERIFY(one.isValid());
    const auto warmElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - warmStart);
    QVERIFY2(warmElapsed.count() < 1000, "a warm reserve took a second");

    // Growth is elastic now: make every new backing of this class fail so a demand ends with a no-growth result and the
    // self-dependence and bounded-wait rules below are observable.
    std::optional<graphics_backend_testing::ScopedSharedClassFailure> noGrowth;
    noGrowth.emplace(256U);
    // Hold every credit of the class as this invocation's own unsubmitted outputs.
    GraphicsFrame two = makeFilledImageFrame(*session.context(), 0x22U);
    QVERIFY(two.isValid());
    QCOMPARE(session.availableCredits(), std::size_t{0U});
    // A third output cannot wait on a credit that only this invocation's own outputs can free.
    GraphicsFrame third = makeFilledImageFrame(*session.context(), 0x33U);
    QVERIFY(!third.isValid());
    QCOMPARE(session.creditProgress(256U, 64U, 2U), GraphicsCreditProgress::WaitIndependent);
    QCOMPARE(session.waitForCredit(256U, 64U, Clock::now() + graphics_test::hangLimit, nullptr, 2U),
             GraphicsCreditWaitStatus::SelfDependent);
    // Without the caller's own count the class cannot tell its holders apart: it may be another thread's work, so it waits
    // (and, here, nobody ever returns a credit: the bounded deadline ends it).
    QCOMPARE(session.creditProgress(256U, 64U, 0U), GraphicsCreditProgress::WaitIndependent);
    QCOMPARE(session.waitForCredit(256U, 64U, Clock::now() + std::chrono::milliseconds(50), nullptr, 0U), GraphicsCreditWaitStatus::Timeout);
    QCOMPARE(session.creditProgress(256U, 64U, 1U), GraphicsCreditProgress::WaitIndependent); // one credit is someone else's
    noGrowth.reset();

    // Publishing one output hands its credit to the host: an independent holder now exists, and waiting is meaningful.
    QCOMPARE(publishTxn(session, {&one}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    QCOMPARE(session.creditProgress(256U, 64U, 1U), GraphicsCreditProgress::WaitIndependent);
    one = {};
    rig.hostObserver.dropRetainedFrames();
    // A bounded wait returns once an independent holder (the host, after the release) hands the credit back; the failed
    // reserve inside the wait loop is what asks for it, as a producer's own retry does.
    GraphicsCreditWaitStatus waited = GraphicsCreditWaitStatus::Timeout;
    for (int attempt = 0; attempt < 200 && waited != GraphicsCreditWaitStatus::Ready; ++attempt) {
        kickCredit(session);
        waited = session.waitForCredit(256U, 64U, Clock::now() + std::chrono::milliseconds(50), nullptr, 1U);
    }
    QCOMPARE(waited, GraphicsCreditWaitStatus::Ready);

    // A typed failure drops every provisional output and returns all their credits through the canonical release.
    two = {};
    // Both credits are usable again at once: the provisional one was never submitted and comes back with its frame, and the
    // published one was released through the canonical path and regranted on demand.
    GraphicsFrame recovered = makeFilledImageFrame(*session.context(), 0x43U);
    QVERIFY(recovered.isValid());
    GraphicsFrame recoveredToo;
    QVERIFY(waitUntil([&] { recoveredToo = makeFilledImageFrame(*session.context(), 0x45U); return recoveredToo.isValid(); }));
    recovered = {};
    recoveredToo = {};
    QVERIFY(waitUntil([&] { return session.availableCreditsFor(256U, 64U) >= 1U; }));
    GraphicsFrame again = makeFilledImageFrame(*session.context(), 0x44U); // the next invocation recovers
    QVERIFY(again.isValid());
    QCOMPARE(session.creditProgress(1U << 20U, 64U, 0U), GraphicsCreditProgress::ColdClass);
    QCOMPARE(session.creditProgress(0U, 64U, 0U), GraphicsCreditProgress::InvalidInput);
}

void GraphicsFramePlaneTests::materializationCacheDoesNotKeepItsHeapSourceAliveAndNeverMatchesAReusedAddress()
{
    TxnRig rig(1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());

    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U});
    const GraphicsAllocationLifeRef sourceLife = imageBytesRef(source).allocation()->life();
    QVERIFY(sourceLife.alive());

    // The owner releases the heap source: its life ends at once, with no sweep, because the cache holds it only weakly (the
    // arena may keep the idle block for regrant, but nothing the cache does keeps the source referenced).
    source = {};
    QVERIFY2(!sourceLife.alive(), "the cache kept the heap source referenced");
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U}); // the Shared copy stays until a sweep or lookup

    // A new allocation, possibly at the same address and of the same shape, never matches the expired entry.
    GraphicsFrame next;
    GraphicsFrame nextReceived;
    const std::uint64_t hitsBefore = rig.materializer->stats().reuseHits;
    received = {};
    rig.readerObserver.retained.clear();
    QVERIFY(rig.offerHeapFrame(&next, 4096U, 0x6BU, &nextReceived));
    QCOMPARE(rig.materializer->stats().reuseHits, hitsBefore); // a copy, never a stale reuse
    QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{2U});
    QCOMPARE(imageBytesRef(nextReceived)[0], std::uint8_t{0x6BU});
    QCOMPARE(imageBytesRef(nextReceived)[4095], std::uint8_t{0x6BU});
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U}); // the expired entry was dropped at the lookup
}

void GraphicsFramePlaneTests::transactionOutboxIsBoundedAndRefusesWhenEveryRecordIsInFlight()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Stalling the peer pump needs the probe build (GraphicsEngineFramePlaneZeroAllocTests).");
#else
    TxnRig rig(1U, 1U); // one record: the smallest bound
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));

    {
        std::lock_guard<std::mutex> lock(peerGateMutex);
        peerGateEntered = false;
        peerGateClosed = true;
    }
    const auto openGate = qScopeGuard([] {
        { std::lock_guard<std::mutex> lock(peerGateMutex); peerGateClosed = false; }
        peerGateCondition.notify_all();
    });
    QCOMPARE(publishTxn(session, {&received}), GraphicsPublishResult::Sent);
    {
        std::unique_lock<std::mutex> lock(peerGateMutex);
        QVERIFY(peerGateCondition.wait_for(lock, graphics_test::hangLimit, [] { return peerGateEntered; }));
    }
    // The one record is in flight (committed, not yet written): the next transaction is refused, nothing grew, nothing leaked.
    QCOMPARE(publishTxn(session, {&received}), GraphicsPublishResult::OutboxFull);
    QCOMPARE(session.stats().transactionRecordsCreated, std::size_t{1U});
    QCOMPARE(session.stats().transactionRecordsPeak, std::size_t{1U});
    QCOMPARE(session.stats().transactionsAborted, std::uint64_t{1U});
    QCOMPARE(rig.hostObserver.frameCount(), std::size_t{0U});
    { std::lock_guard<std::mutex> lock(peerGateMutex); peerGateClosed = false; }
    peerGateCondition.notify_all();
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 1U; }));
    // The completed record is reused, never replaced: the same bounded storage serves the next transaction.
    QCOMPARE(publishTxn(session, {&received}), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == 2U; }));
    QCOMPARE(session.stats().transactionRecordsCreated, std::size_t{1U});
#endif
}

void GraphicsFramePlaneTests::concurrentTransactionsStayWithinTheBoundedRecordsAndAllArrive()
{
    TxnRig rig(1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));

    constexpr int kThreads = 4;
    constexpr int kPerThread = 100;
    std::atomic<int> sent{0};
    std::atomic<int> refused{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                for (;;) {
                    const GraphicsPublishResult result = publishTxn(session, {&received}, {static_cast<std::uint8_t>(i)});
                    if (result == GraphicsPublishResult::Sent) {
                        ++sent;
                        break;
                    }
                    if (result != GraphicsPublishResult::OutboxFull) return;
                    ++refused;
                    std::this_thread::yield();
                }
            }
        });
    }
    for (auto& thread : threads) thread.join();
    QCOMPARE(sent.load(), kThreads * kPerThread);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == static_cast<std::size_t>(kThreads * kPerThread); }, graphics_test::hangLimitMs));
    const GraphicsFramePlaneStats stats = session.stats();
    QVERIFY(stats.transactionRecordsCreated <= kProposedMaxTransactionRecords);
    QVERIFY(stats.transactionRecordsPeak <= kProposedMaxTransactionRecords);
    QCOMPARE(rig.hostSession().stats().transactions, static_cast<std::uint64_t>(kThreads * kPerThread));
    qInfo().noquote() << QStringLiteral("[S4a-3 evidence] transaction outbox: %1 threads x %2 reference-only transactions, records created %3, "
                                        "peak in flight %4, outbox-full refusals %5 (bound %6)")
                             .arg(kThreads).arg(kPerThread).arg(stats.transactionRecordsCreated).arg(stats.transactionRecordsPeak)
                             .arg(refused.load()).arg(kProposedMaxTransactionRecords);
    received = {};
    rig.readerObserver.retained.clear();
    rig.hostObserver.dropRetainedFrames();
}

void GraphicsFramePlaneTests::measureCreditWaitAndLiveOfferBoundsForTheProposals()
{
    using Clock = std::chrono::steady_clock;
    const auto percentile = [](std::vector<double> values, const double p) {
        std::sort(values.begin(), values.end());
        return values[static_cast<std::size_t>(p * static_cast<double>(values.size() - 1U))];
    };

    // (1) Credit wait: how long a release-to-regrant and a cold first grant take, in process, to size the wait deadline.
    {
        TxnRig rig(1U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.connect());
        GraphicsFramePlanePeerSession& session = rig.session();
        std::vector<double> regrantMs;
        for (int i = 0; i < 300; ++i) {
            GraphicsFrame frame = makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(i), 256U);
            QVERIFY(frame.isValid());
            QCOMPARE(session.publish(frame), GraphicsPublishResult::Sent);
            QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == static_cast<std::size_t>(i + 1); }));
            rig.hostObserver.dropRetainedFrames();
            const auto start = Clock::now();
            frame = {};
            GraphicsCreditWaitStatus waited = GraphicsCreditWaitStatus::Timeout;
            while (waited != GraphicsCreditWaitStatus::Ready && Clock::now() - start < graphics_test::hangLimit) {
                kickCredit(session);
                waited = session.waitForCredit(256U, 64U, Clock::now() + std::chrono::milliseconds(20));
            }
            QCOMPARE(waited, GraphicsCreditWaitStatus::Ready);
            regrantMs.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        std::vector<double> coldMs;
        // The product answers a demand by preparing the class; the plane never does it by itself. This is the handler's cost.
        rig.hostObserver.onDemand = [&](GraphicsPeerId, GraphicsConnectionEpoch, const std::size_t bytes, const std::size_t alignment) {
            const GraphicsBackingClass wanted{bytes, alignment, 1U};
            (void)rig.hostSession().prepareClasses(Span<const GraphicsBackingClass>(&wanted, 1U));
        };
        for (int i = 0; i < 20; ++i) {
            const std::size_t shape = 512U + static_cast<std::size_t>(i) * 256U;
            const auto start = Clock::now();
            (void)session.demandClass(shape, 64U);
            GraphicsCreditWaitStatus status = GraphicsCreditWaitStatus::Timeout;
            while (status == GraphicsCreditWaitStatus::Timeout && Clock::now() - start < graphics_test::hangLimit) {
                { auto asked = GraphicsFrameContextAccess::beginFrame(session.frameSource(), shape); (void)asked; } // the failed reserve asks for the first credit
                status = session.waitForCredit(shape, 64U, Clock::now() + std::chrono::milliseconds(20));
            }
            if (status == GraphicsCreditWaitStatus::Ready) {
                coldMs.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            } else {
                qInfo().noquote() << QStringLiteral("[S4a-3 evidence] cold class %1 bytes: wait status %2, class state %3, refusal '%4'")
                                         .arg(shape).arg(static_cast<int>(status)).arg(static_cast<int>(session.classState(shape, 64U)))
                                         .arg(QString::fromStdString(session.classRefusalReason(shape, 64U)));
            }
        }
        qInfo().noquote() << QStringLiteral("[S4a-3 evidence] release->regrant (in process, %1 samples): p50 %2 ms, p95 %3 ms, p99 %4 ms, max %5 ms")
                                 .arg(regrantMs.size()).arg(percentile(regrantMs, 0.50), 0, 'f', 3).arg(percentile(regrantMs, 0.95), 0, 'f', 3)
                                 .arg(percentile(regrantMs, 0.99), 0, 'f', 3).arg(percentile(regrantMs, 1.0), 0, 'f', 3);
        if (!coldMs.empty()) {
            qInfo().noquote() << QStringLiteral("[S4a-3 evidence] cold class first grant (in process, %1 samples): p50 %2 ms, p95 %3 ms, max %4 ms")
                                     .arg(coldMs.size()).arg(percentile(coldMs, 0.50), 0, 'f', 3).arg(percentile(coldMs, 0.95), 0, 'f', 3)
                                     .arg(percentile(coldMs, 1.0), 0, 'f', 3);
        }
    }

    // (2) Live offers: what one live offer costs, so the per-session bound can be tied to the in-flight work of a worker.
    {
        TxnRig rig(1U);
        QVERIFY(rig.host != nullptr);
        QVERIFY(rig.connect());
        GraphicsFrame source = makeFilledImageFrame(rig.hostProducer.context(), 0x5AU, 4096U);
        QVERIFY(source.isValid());
        QCOMPARE(rig.hostSession().offerFrame(source, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
        QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
        constexpr int kOffers = 1000;
        countFramePlaneNew = true;
        framePlaneNewCount = 0;
        const auto start = Clock::now();
        for (int i = 0; i < kOffers; ++i) {
            QCOMPARE(rig.hostSession().offerFrame(source, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
        }
        const double offerMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        countFramePlaneNew = false;
        const std::size_t allocationsOnOfferThread = framePlaneNewCount;
        QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == static_cast<std::size_t>(kOffers + 1); }, graphics_test::hangLimitMs));
        QCOMPARE(rig.hostSession().liveOffers(), static_cast<std::size_t>(kOffers + 1));
        qInfo().noquote() << QStringLiteral("[S4a-3 evidence] live offers: %1 live offers of one materialized backing took %2 ms to enqueue "
                                            "(%3 us each) with %4 allocations on the offering thread (%5 per offer); %6 live offers held")
                                 .arg(kOffers).arg(offerMs, 0, 'f', 2).arg(offerMs * 1000.0 / kOffers, 0, 'f', 1)
                                 .arg(allocationsOnOfferThread).arg(static_cast<double>(allocationsOnOfferThread) / kOffers, 0, 'f', 2)
                                 .arg(rig.hostSession().liveOffers());
        rig.readerObserver.retained.clear();
        QVERIFY(waitUntil([&] { return rig.hostSession().liveOffers() == 0U; }, graphics_test::hangLimitMs));
    }
}

void GraphicsFramePlaneTests::transactionLimitsAreTheWireLimitsAndRefuseTypedNeverClamp()
{
    TxnRig rig(1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());
    GraphicsFramePlanePeerSession& session = rig.session();
    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 4096U, 0x5AU, &received));
    const GraphicsSpan<std::uint8_t> input = imageBytesRef(received);

    // Frames per batch: exactly kMaxFrames fit, one more is a typed refusal and sends nothing.
    GraphicsFrame reference = makeReferencingFrame(*session.context(), {input}, -1);
    QVERIFY(reference.isValid());
    std::vector<const GraphicsFrame*> frames(GraphicsFrameWire::kMaxFrames, &reference);
    QCOMPARE(session.publishTransaction(Span<const GraphicsFrame* const>(frames.data(), frames.size()), Span<const std::uint8_t>()),
             GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == GraphicsFrameWire::kMaxFrames; }));
    frames.push_back(&reference);
    QCOMPARE(session.publishTransaction(Span<const GraphicsFrame* const>(frames.data(), frames.size()), Span<const std::uint8_t>()),
             GraphicsPublishResult::InvalidBatch);
    QCOMPARE(rig.hostObserver.frameCount(), GraphicsFrameWire::kMaxFrames);
    rig.hostObserver.dropRetainedFrames();

    // Route bytes (the manifest carrier): exactly kMaxRouteBytes fit, one more is a typed refusal.
    std::vector<std::uint8_t> route(kMaxRouteBytes, 0x5CU);
    QCOMPARE(publishTxn(session, {&reference}, route), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == GraphicsFrameWire::kMaxFrames + 1U; }));
    {
        std::lock_guard<std::mutex> lock(rig.hostObserver.mutex);
        QCOMPARE(rig.hostObserver.routes.back(), route);
    }
    route.push_back(0x5CU);
    QCOMPARE(publishTxn(session, {&reference}, route), GraphicsPublishResult::RouteTooLarge);

    // Images per frame: the old Script view allowed 1024 images in one view; all of them, aliasing one backing, fit.
    std::vector<GraphicsSpan<std::uint8_t>> many(1024U, input);
    GraphicsFrame manyImages = makeReferencingFrame(*session.context(), many, -1);
    QVERIFY(manyImages.isValid());
    QCOMPARE(manyImages.images().size(), std::size_t{1024U});
    QCOMPARE(publishTxn(session, {&manyImages}, std::vector<std::uint8_t>(kMaxRouteBytes, 0x01U)), GraphicsPublishResult::Sent);
    const std::size_t before = rig.hostObserver.frameCount();
    QVERIFY(waitUntil([&] { return rig.hostObserver.frameCount() == before + 1U; }));
    GraphicsFrame hostMany = rig.hostFrame(rig.hostObserver.retained.size() - 1U);
    QCOMPARE(hostMany.images().size(), std::size_t{1024U});
    QCOMPARE(imageBytesRef(hostMany, 1023).data(), imageBytesRef(hostMany).data()); // one entry, 1024 aliases

    // Strings: one id of kMaxStringBytes fits. No frame has a longer one, so none can fail here.
    // The longest id is the one of the component with the samples, which has a suffix.
    const std::size_t longestId = GraphicsFrameWire::kMaxStringBytes - graphics_frame_detail::kAddedSamples.size();
    const std::size_t creditsBefore = session.availableCredits();
    GraphicsFrame longId;
    {
        GraphicsFrameAssembler builder(*session.context());
        addMonoImage(builder, std::string(longestId, 'n'), input);
        auto built = std::move(builder).publish();
        QVERIFY(built.hasValue());
        longId = std::move(built).value();
    }
    QCOMPARE(publishTxn(session, {&longId}), GraphicsPublishResult::Sent);
    {
        GraphicsFrameAssembler builder(*session.context());
        addMonoImage(builder, std::string(longestId + 1U, 'n'), input);
        QCOMPARE(std::move(builder).publish().error(), GraphicsFrameError::InvalidInput);
    }
    QCOMPARE(session.availableCredits(), creditsBefore);
    qInfo().noquote() << QStringLiteral("[S4a-3 evidence] wire limits at the transaction boundary: %1 frames/batch, %2 route bytes, "
                                        "1024 images/frame (aliasing one entry), %3-byte string, %4 storage entries/message")
                             .arg(GraphicsFrameWire::kMaxFrames).arg(kMaxRouteBytes).arg(GraphicsFrameWire::kMaxStringBytes)
                             .arg(GraphicsFrameWire::kMaxStorageRefs);
}

void GraphicsFramePlaneTests::foreignBrokerMaterializerIsRefusedWithoutTouchingEitherBroker()
{
    TxnRig rigA(1U);
    TxnRig rigB(1U);
    QVERIFY(rigA.host != nullptr && rigB.host != nullptr);
    QVERIFY(rigA.connect() && rigB.connect());

    const GraphicsFrame source = makeFilledImageFrame(rigA.hostProducer.context(), 0x42U, 256U);
    QVERIFY(source.isValid());
    const GraphicsOfferResult heapRes = rigA.hostSession().offerFrame(source, {}, rigB.materializer.get());
    QCOMPARE(heapRes.status, GraphicsOfferStatus::MaterializationRegistration);
    QCOMPARE(heapRes.offerId, GraphicsOfferId{0U});
    QCOMPARE(rigB.materializer->stats().liveRepresentations, std::size_t{0U});
    QCOMPARE(rigB.materializer->stats().materializedBackings, std::uint64_t{0U});
    QCOMPARE(rigA.hostSession().liveOffers(), std::size_t{0U});
    QCOMPARE(rigA.readerObserver.frameCount(), std::size_t{0U});

    const GraphicsFrame peerFrame = makeFilledImageFrame(*rigA.session().context(), 0x43U, 256U);
    QVERIFY(peerFrame.isValid());
    QCOMPARE(rigA.session().publish(peerFrame), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rigA.hostObserver.frameCount() == 1U; }));
    const GraphicsFrame directFrame = rigA.hostFrame(0U);
    QVERIFY(directFrame.isValid());

    const GraphicsOfferResult directRes = rigA.hostSession().offerFrame(directFrame, {}, rigB.materializer.get());
    QCOMPARE(directRes.status, GraphicsOfferStatus::MaterializationRegistration);
    QCOMPARE(directRes.offerId, GraphicsOfferId{0U});
    QCOMPARE(rigA.hostSession().liveOffers(), std::size_t{0U});
}

void GraphicsFramePlaneTests::failedBatchRollsBackProvisionalMaterialization()
{
    TxnRig rig(1U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());

    GraphicsFrame cachedSource = makeFilledImageFrame(rig.hostProducer.context(), 0x5AU, 256U);
    QVERIFY(cachedSource.isValid());
    QCOMPARE(rig.hostSession().offerFrame(cachedSource, {}, rig.materializer.get()).status, GraphicsOfferStatus::Enqueued);
    QVERIFY(waitUntil([&] { return rig.readerObserver.frameCount() == 1U; }));
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U});

    {
        // The first frame of the batch gets a representation. The second one is larger than the budget of the producer.
        const GraphicsFrame fitting = makeFilledImageFrame(rig.hostProducer.context(), 0x66U, 256U);
        const GraphicsFrame oversized = makeFilledImageFrame(GraphicsFrameContext::local(), 0x77U, 3U * 1024U * 1024U);
        QVERIFY(fitting.isValid() && oversized.isValid());
        const GraphicsFrame batch[] = {cachedSource, fitting, oversized};
        const GraphicsOfferResult batchRes = rig.hostSession().offerFrames(
            Span<const GraphicsFrame>(batch, 3U), Span<const std::uint8_t>(), rig.materializer.get());
        QCOMPARE(batchRes.status, GraphicsOfferStatus::MaterializationCapacity);
        QCOMPARE(batchRes.offerId, GraphicsOfferId{0U});
        QCOMPARE(rig.materializer->stats().materializedBackings, std::uint64_t{2U});
        QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{1U});
        QCOMPARE(rig.hostSession().liveOffers(), std::size_t{1U});
        QCOMPARE(rig.readerObserver.frameCount(), std::size_t{1U});
    }

    rig.readerObserver.retained.clear();
    QVERIFY(waitUntil([&] { return rig.hostObserver.releasedOfferCount() == 1U; }));
    cachedSource = {};
    QCOMPARE(rig.materializer->trim(), std::size_t{1U});
    QCOMPARE(rig.materializer->stats().liveRepresentations, std::size_t{0U});
    QCOMPARE(rig.materializer->stats().liveChargedBytes, std::size_t{0U});
}

void GraphicsFramePlaneTests::foreignSessionWriterBackingIsRefusedEvenWithMatchingPublishedLeaseId()
{
    TxnRig rigA(1U);
    TxnRig rigB(1U);
    QVERIFY(rigA.host != nullptr && rigB.host != nullptr);
    QVERIFY(rigA.connect() && rigB.connect());
    QVERIFY(rigA.session().domainId() != rigB.session().domainId());
    QVERIFY(rigA.session().domainId() != rigA.hostProducer.context().domainId());

    const GraphicsFrame frameA = makeFilledImageFrame(*rigA.session().context(), 0x11U, 256U);
    QVERIFY(frameA.isValid());
    QCOMPARE(rigA.session().publish(frameA), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rigA.hostObserver.frameCount() == 1U; }));

    const GraphicsFrame frameB = makeFilledImageFrame(*rigB.session().context(), 0x22U, 256U);
    QVERIFY(frameB.isValid());
    QCOMPARE(publishTxn(rigA.session(), {&frameB}), GraphicsPublishResult::NotShareable);

    QCOMPARE(rigB.session().publish(frameB), GraphicsPublishResult::Sent);
    QVERIFY(waitUntil([&] { return rigB.hostObserver.frameCount() == 1U; }));
    QCOMPARE(publishTxn(rigA.session(), {&frameB}), GraphicsPublishResult::NotShareable);

    GraphicsFrame sourceB;
    GraphicsFrame receivedB;
    QVERIFY(rigB.offerHeapFrame(&sourceB, 256U, 0x33U, &receivedB));
    const GraphicsSpan<std::uint8_t> pixelsB = imageBytesRef(receivedB);
    QCOMPARE(rigA.session().checkBorrowedSpan(pixelsB.allocation(), pixelsB.data(), 256U), GraphicsBorrowCheck::ForeignPeer);
    QCOMPARE(publishTxn(rigA.session(), {&receivedB}), GraphicsPublishResult::ReferenceNotAuthorized);
    QCOMPARE(rigA.hostObserver.frameCount(), std::size_t{1U});
    QCOMPARE(rigA.session().stats().transactionsSent, std::uint64_t{0U});
}

void GraphicsFramePlaneTests::frameSourceContextEnforcesBorrowAuthorityAndRejectsExternalAdmission()
{
    TxnRig rig(2U);
    QVERIFY(rig.host != nullptr);
    QVERIFY(rig.connect());

    GraphicsFrame source;
    GraphicsFrame received;
    QVERIFY(rig.offerHeapFrame(&source, 256U, 0x71U, &received));

    auto scopedLocal = GraphicsFrameContextAccess::beginFrame(rig.session().frameSource(), 256U);
    QVERIFY(scopedLocal.hasValue());
    GraphicsFrameContext localImportCtx = std::move(scopedLocal).value();
    const GraphicsFrame localFrame = makeFilledImageFrame(GraphicsFrameContext::local(), 0x55U, 256U);
    QVERIFY(localFrame.isValid());

    GraphicsImportReport localReport;
    auto importedLocal = importGraphicsFrame(localImportCtx, localFrame, {}, &localReport);
    QVERIFY(importedLocal.hasValue());
    QCOMPARE(localReport.sameFrame, false);
    QCOMPARE(localReport.materializedBackings, std::size_t{1U});
    QCOMPARE(localReport.materializedFor(GraphicsMaterializeReason::NotShareable), std::size_t{1U});
    QCOMPARE(imageBytesRef(importedLocal.value())[0], std::uint8_t{0x55U});
    QCOMPARE(imageBytesRef(importedLocal.value())[255], std::uint8_t{0x55U});

    auto scopedRef = GraphicsFrameContextAccess::beginFrame(rig.session().frameSource(), 256U);
    QVERIFY(scopedRef.hasValue());
    GraphicsFrameContext refCtx = std::move(scopedRef).value();
    GraphicsImportReport refReport;
    auto importedRef = importGraphicsFrame(refCtx, received, {}, &refReport);
    QVERIFY(importedRef.hasValue());
    QCOMPARE(refReport.sameFrame, true);
    QCOMPARE(refReport.materializedBackings, std::size_t{0U});

    GraphicsFrameAssembler builder(refCtx);
    auto adopted = builder.adopt(std::vector<std::uint8_t>(16U, 0x33U));
    QVERIFY(!adopted.hasValue());
    QCOMPARE(adopted.error(), GraphicsFrameError::InvalidInput);
}

void GraphicsFramePlaneTests::fixedBufferSetRoundTripPressureAndRelease()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 6U});
    auto producer = engine.registerProducer({"fp-fixed-roundtrip", 0U, kSlotBytes * 6U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3101U, producer, {{kSlotBytes, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    std::mutex retMutex;
    std::condition_variable retCv;
    std::vector<std::size_t> returnedSlots;
    std::atomic<bool> blockNextCallback{false};
    std::promise<void> callbackEntered;
    std::promise<void> allowCallbackExit;
    auto allowExitFuture = allowCallbackExit.get_future().share();
    bool callbackEnteredSignalled = false;
    GraphicsFixedBufferSet* setPtr = nullptr;
    std::atomic<bool> callbackCalledSessionWithoutDeadlock{false};

    auto created = peer.createBufferSet(kSlotBytes, 4096U, 3U, [&](const std::size_t slot) {
        const auto s = peer.stats();
        if (setPtr && setPtr->data(slot) != nullptr && s.grants >= 3U) {
            callbackCalledSessionWithoutDeadlock.store(true, std::memory_order_release);
        }
        if (blockNextCallback.exchange(false, std::memory_order_acq_rel)) {
            if (!callbackEnteredSignalled) {
                callbackEnteredSignalled = true;
                callbackEntered.set_value();
            }
            allowExitFuture.wait();
        }
        {
            std::lock_guard<std::mutex> lock(retMutex);
            returnedSlots.push_back(slot);
        }
        retCv.notify_all();
    });
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    setPtr = set.get();
    QCOMPARE(set->size(), std::size_t{3U});
    QCOMPARE(set->bytes(), kSlotBytes);
    QCOMPARE(set->alignment(), std::size_t{4096U});

    std::array<void*, 3> initialAddrs{};
    for (std::size_t i = 0; i < 3U; ++i) {
        initialAddrs[i] = set->data(i);
        QVERIFY(initialAddrs[i] != nullptr);
        QCOMPARE(static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(initialAddrs[i]) % 4096U), std::size_t{0U});
    }

    const auto snaps0 = hostSession.bufferSetSnapshots();
    QCOMPARE(snaps0.size(), std::size_t{1U});
    QCOMPARE(snaps0[0].setId, set->id());
    QCOMPARE(snaps0[0].bufferCount, std::size_t{3U});
    QCOMPARE(snaps0[0].withProducer, std::size_t{3U});
    QCOMPARE(snaps0[0].withReaders, std::size_t{0U});

    const auto buildSlotFrame = [&](const std::size_t slot, const std::uint8_t pattern) -> GraphicsFrame {
        auto ctxRes = set->beginSlot(slot);
        if (!ctxRes) return {};
        std::memset(set->data(slot), pattern, kSlotBytes);
        GraphicsFrameAssembler assembler(ctxRes.value());
        auto reserved = assembler.reserve<std::uint8_t>(kSlotBytes, 64U);
        if (!reserved) return {};
        const auto sealed = assembler.seal(std::move(reserved).value());
        ImageSamples{64, 64, GraphicsPixelFormat::Mono8}.addTo(assembler, sealed, "image");
        auto frameRes = std::move(assembler).publish();
        return frameRes ? std::move(frameRes).value() : GraphicsFrame{};
    };

    // resetSlot() renews a slot locally when the built frame was never published.
    {
        GraphicsFrame discarded = buildSlotFrame(0U, 0x11U);
        QVERIFY(discarded.isValid());
        discarded = {};
        QVERIFY(set->resetSlot(0U));
    }

    // Publish slot 0, verify Host receives exact pattern and snapshot reports withReaders == 1.
    GraphicsFrame frame0 = buildSlotFrame(0U, 0x22U);
    QVERIFY(frame0.isValid());
    QCOMPARE(imageBytesRef(frame0).data(), static_cast<const std::uint8_t*>(initialAddrs[0]));
    QCOMPARE(peer.publish(frame0), GraphicsPublishResult::Sent);
    frame0 = {};
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    QCOMPARE(imageBytesRef(observer.retainedFrame(0)).data()[0], std::uint8_t{0x22U});

    const auto snaps1 = hostSession.bufferSetSnapshots();
    QCOMPARE(snaps1.size(), std::size_t{1U});
    QCOMPARE(snaps1[0].withProducer, std::size_t{2U});
    QCOMPARE(snaps1[0].withReaders, std::size_t{1U});

    // Drop retained frame -> slot 0 returns to producer at exact same address without holding GE locks.
    observer.dropRetainedFrames();
    {
        std::unique_lock<std::mutex> lock(retMutex);
        QVERIFY(retCv.wait_for(lock, graphics_test::hangLimit, [&] { return returnedSlots.size() == 1U; }));
        QCOMPARE(returnedSlots[0], std::size_t{0U});
    }
    QVERIFY(callbackCalledSessionWithoutDeadlock.load(std::memory_order_acquire));
    QCOMPARE(set->data(0U), initialAddrs[0]);

    // Reuse slot 0 with a new pattern and publish slot 1 while holding slot 1 on Host across set->release().
    GraphicsFrame frame0Again = buildSlotFrame(0U, 0x33U);
    QVERIFY(frame0Again.isValid());
    QCOMPARE(peer.publish(frame0Again), GraphicsPublishResult::Sent);
    frame0Again = {};
    GraphicsFrame frame1 = buildSlotFrame(1U, 0x44U);
    QVERIFY(frame1.isValid());
    QCOMPARE(peer.publish(frame1), GraphicsPublishResult::Sent);
    frame1 = {};
    QVERIFY(waitUntil([&] { return observer.frameCount() == 3U; }));

    // Deterministic barrier: block callback for slot 0 return, call release() from another thread,
    // verify release() waits for the running callback and never delivers callbacks afterwards.
    blockNextCallback.store(true, std::memory_order_release);
    GraphicsFrame keptAfterRelease = observer.retainedFrame(1U);
    observer.dropRetainedFrames();
    QCOMPARE(callbackEntered.get_future().wait_for(graphics_test::hangLimit), std::future_status::ready);

    std::atomic<bool> releaseFinished{false};
    std::thread releaser([&] {
        set->release();
        releaseFinished.store(true, std::memory_order_release);
    });
    allowCallbackExit.set_value();
    releaser.join();
    QVERIFY(releaseFinished.load(std::memory_order_acquire));

    // Frame held by Host stays readable after release(), and dropping it fires NO callback!
    QCOMPARE(imageBytesRef(keptAfterRelease).data()[0], std::uint8_t{0x44U});
    const std::size_t countAfterRelease = [&] {
        std::lock_guard<std::mutex> lock(retMutex);
        return returnedSlots.size();
    }();
    keptAfterRelease = {};
    QVERIFY(waitUntil([&] { return hostSession.bufferSetSnapshots().empty(); }));
    {
        std::lock_guard<std::mutex> lock(retMutex);
        QCOMPARE(returnedSlots.size(), countAfterRelease);
    }

    set.reset();
    peer.close();
    hostSession.close();
}

void GraphicsFramePlaneTests::fixedRangeSourceKeepsLastReader()
{
    constexpr std::size_t kSlotBytes = 4096U;
    constexpr std::array<float, 6> z{1.5F, 2.0F, -999.0F, -3.5F, 5.0F, 6.0F};
    constexpr std::array<std::uint8_t, 6> mask{1, 1, 0, 1, 1, 1};
    GraphicsEngine engine({kSlotBytes * 3U});
    auto producer = engine.registerProducer({"fp-fixed-range", 0U, kSlotBytes * 3U}).value();
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    GraphicsFrame received;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& frame : batch) received = frame;
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, callbacks);
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3110U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    auto& peer = *connected.conn.session;
    auto& hostSession = *connected.acc.session;
    std::atomic<std::size_t> returned{0U};
    std::atomic<std::size_t> lastSlot{1U};
    auto created = peer.createBufferSet(kSlotBytes, 4096U, 1U, [&](const std::size_t slot) {
        lastSlot.store(slot);
        returned.fetch_add(1U);
    });
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    auto* const slotAddress = set->data(0U);
    QVERIFY(slotAddress != nullptr);
    std::memcpy(slotAddress, z.data(), sizeof(z));

    // The producer's source binds the actual GE fixed slot; mask generation follows the public builder API.
    class Source final : public GraphicsFrameContextSource
    {
    public:
        explicit Source(GraphicsFixedBufferSet& slot) : m_slot(slot) {}
    private:
        GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t) noexcept override
        {
            return m_slot.beginSlot(0U);
        }
        std::size_t fixedBufferBytes() const noexcept override { return m_slot.bytes(); }
        GraphicsFixedBufferSet& m_slot;
    } source(*set);

    {
        GraphicsFrameBuilder builder(source);
        const auto range = builder.addRange("height", 3, 2);
        range.addZ(reinterpret_cast<const float*>(slotAddress));
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range->lengthUnit = GraphicsLengthUnit::Micrometer;
        range->xScale = 0.5;
        range->yScale = 1.5;
        range->z.scale = 2.0;
        range->z.offset = 10.0;
        builder.metadata().frameIndex = 101U;
        const auto validity = range.addValidity(range->z);
        QVERIFY(static_cast<bool>(range));
        std::memcpy(validity.data(), mask.data(), sizeof(mask));
        auto frame = builder.publish();
        QVERIFY2(frame.hasValue(), frame.reason().c_str());
        const auto& r = frame.value().firstRange()->payload;
        const auto stored = samplesOf(frame.value(), r.z.samples);
        QCOMPARE(static_cast<const void*>(stored.data()), static_cast<const void*>(slotAddress));
        QCOMPARE(samplesOf(frame.value(), r.z.validity).allocation().get(), stored.allocation().get());
        QCOMPARE(peer.publish(frame.value()), GraphicsPublishResult::Sent);
    }

    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return received.isValid();
    }));
    GraphicsFrame first;
    {
        std::lock_guard<std::mutex> lock(mutex);
        first = std::exchange(received, GraphicsFrame{});
    }
    QVERIFY(first.firstRange() != nullptr);
    QVERIFY(first.metadata().frameIndex == 101U);
    const auto& r = first.firstRange()->payload;
    auto stored = samplesOf(first, r.z.samples);
    auto storedMask = samplesOf(first, r.z.validity);
    const auto* backing = dynamic_cast<const GraphicsSharedAllocation*>(stored.allocation().get());
    QVERIFY(backing != nullptr && backing->isFixedBufferSet());
    QCOMPARE(storedMask.allocation().get(), stored.allocation().get());
    QCOMPARE(stored.size(), sizeof(z));
    QVERIFY(std::memcmp(stored.data(), z.data(), sizeof(z)) == 0);
    QVERIFY(std::equal(mask.begin(), mask.end(), storedMask.begin(), storedMask.end()));
    {
        const GraphicsRangeReader reader(GraphicsRangeHandle(first, *first.firstRange()));
        QVERIFY(!reader.position(2, 0));
        QCOMPARE(reader.value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Micrometer), std::optional<double>(13.0));
        const auto place = reader.physicalXY(2, 1, GraphicsLengthUnit::Micrometer);
        QCOMPARE(place.x, 1.0);
        QCOMPARE(place.y, 1.5);
    }

    // Fan-out of the same source retains the actual reader backing until the final reference goes.
    GraphicsFrame second = first;
    first = {};
    stored = {};
    storedMask = {};
    const auto held = hostSession.bufferSetSnapshots();
    QCOMPARE(held.size(), std::size_t{1U});
    QCOMPARE(held.front().withReaders, std::size_t{1U});
    QCOMPARE(returned.load(), std::size_t{0U});
    QCOMPARE(second.read(second.firstRange()->payload.z.samples).value(0, 1), -3.5);
    second = {};
    QVERIFY(waitUntil([&] { return returned.load() == 1U; }));
    QCOMPARE(lastSlot.load(), std::size_t{0U});
    QCOMPARE(set->data(0U), slotAddress);
    const auto returnedSnapshot = hostSession.bufferSetSnapshots();
    QCOMPARE(returnedSnapshot.size(), std::size_t{1U});
    QCOMPARE(returnedSnapshot.front().withReaders, std::size_t{0U});

    set->release();
    peer.close();
    hostSession.close();
    QCOMPARE(returned.load(), std::size_t{1U});
}

void GraphicsFramePlaneTests::fixedBufferSetOverBudgetRefusedAllOrNothing()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 3U});
    auto producer = engine.registerProducer({"fp-fixed-budget", 0U, kSlotBytes * 3U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3102U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    // A count whose management list alone exceeds the budget refuses early as
    // BufferListCapacity, before any buffer is allocated; the session stays usable.
    const auto listTooLarge = peer.createBufferSet(64U, 64U, 200000U, [](std::size_t) {});
    QVERIFY(!listTooLarge.hasValue());
    QCOMPARE(listTooLarge.error(), GraphicsFrameError::BufferListCapacity);
    QVERIFY(listTooLarge.reason().find("buffer list") != std::string::npos);
    QVERIFY(hostSession.bufferSetSnapshots().empty());

    // Publish and retain 1 elastic frame (4096 bytes), leaving 2 x 4096 in budget.
    QVERIFY(publishWhenCredited(peer, 0x66U, kSlotBytes));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    QCOMPARE(imageBytesRef(observer.retainedFrame(0)).data()[0], std::uint8_t{0x66U});

    // Requesting 3 x 4096 fixed buffers must be refused all-or-nothing without touching the held elastic frame.
    const auto refused = peer.createBufferSet(kSlotBytes, 4096U, 3U, [](std::size_t) {});
    QVERIFY(!refused.hasValue());
    QCOMPARE(refused.error(), GraphicsFrameError::Capacity);
    QVERIFY(hostSession.bufferSetSnapshots().empty());
    QCOMPARE(imageBytesRef(observer.retainedFrame(0)).data()[0], std::uint8_t{0x66U});

    // Requesting 2 x 4096 fits inside the remaining budget and succeeds.
    auto accepted = peer.createBufferSet(kSlotBytes, 4096U, 2U, [](std::size_t) {});
    QVERIFY2(accepted.hasValue(), accepted.reason().c_str());
    QCOMPARE(accepted.value()->size(), std::size_t{2U});
    QCOMPARE(hostSession.bufferSetSnapshots().size(), std::size_t{1U});

    accepted.value()->release();
    observer.dropRetainedFrames();
    peer.close();
    hostSession.close();
}

void GraphicsFramePlaneTests::fixedBufferSetReleaseOrderingWithPendingPublishAndRegrant()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"fp-fixed-order", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3103U, producer, {{kSlotBytes, 64U, 2U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    // 1. Publish one elastic frame and verify isFixedBufferSet() is false on the host reader view.
    QVERIFY(publishWhenCredited(peer, 0x33U, kSlotBytes));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    {
        const auto* alloc = dynamic_cast<const GraphicsSharedAllocation*>(
            imageBytesRef(observer.retainedFrame(0)).allocation().get());
        QVERIFY(alloc != nullptr);
        QVERIFY(!alloc->isFixedBufferSet());
    }

    // 2. Create fixed buffer set, publish slot 0 AND KEEP the peer's local GraphicsFrame alive across release().
    //    Also publish slot 1 and drop it on the peer & host to trigger a regrant right as release() commits.
    auto created = peer.createBufferSet(kSlotBytes, 4096U, 3U, [](std::size_t) {});
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();

    auto publishSlot = [&](const std::size_t idx, const std::uint8_t byte) -> GraphicsFrame {
        auto ctxRes = set->beginSlot(idx);
        if (!ctxRes) return {};
        auto ctx = std::move(ctxRes).value();
        GraphicsFrameBuilder builder(ctx);
        std::memset(set->data(idx), byte, kSlotBytes);
        builder.addImage("image", {set->data(idx), 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        if (!built) return {};
        if (peer.publish(built.value()) != GraphicsPublishResult::Sent) return {};
        return std::move(built).value();
    };

    // Keep localFrame0 alive on the peer across set->release() so its FinalReleaseAction runs AFTER release()!
    GraphicsFrame localFrame0 = publishSlot(0U, 0x44U);
    QVERIFY(localFrame0.isValid());
    {
        GraphicsFrame localFrame1 = publishSlot(1U, 0x55U);
        QVERIFY(localFrame1.isValid());
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == 3U; }));
    {
        const auto* alloc = dynamic_cast<const GraphicsSharedAllocation*>(
            imageBytesRef(observer.retainedFrame(1)).allocation().get());
        QVERIFY(alloc != nullptr);
        QVERIFY(alloc->isFixedBufferSet());
    }

    // Release set BEFORE dropping localFrame0 on the peer (and while host still holds frames 1 and 2).
    set->release();
    set.reset();
    // Dropping localFrame0 AFTER ReleaseBufferSet must NEVER send a late per-slot Release or fault the session.
    localFrame0 = {};

    // Session must stay healthy: publish another elastic frame and verify clean Goodbye with no UnknownLease!
    QVERIFY(publishWhenCredited(peer, 0x77U, kSlotBytes));
    QVERIFY(waitUntil([&] { return observer.frameCount() == 4U; }));
    QCOMPARE(imageBytesRef(observer.retainedFrame(1)).data()[0], std::uint8_t{0x44U});
    QCOMPARE(imageBytesRef(observer.retainedFrame(3)).data()[0], std::uint8_t{0x77U});

    observer.dropRetainedFrames();
    peer.goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3103U);
    QVERIFY(ended.has_value());
    QVERIFY2(ended->reason == GraphicsSessionEndReason::CleanGoodbye, ended->detail.c_str());
    hostSession.close();
}

void GraphicsFramePlaneTests::fixedBufferSetReleaseFromCallbackDoesNotDeadlock()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 6U});
    auto producer = engine.registerProducer({"fp-fixed-self-release", 0U, kSlotBytes * 6U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true; // Hold both frames until both are published, then drop together.
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3104U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    std::atomic<int> callbacks{0};
    std::unique_ptr<GraphicsFixedBufferSet> set;
    auto created = peer.createBufferSet(kSlotBytes, 4096U, 3U, [&](const std::size_t) {
        const int n = callbacks.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (n == 1 && set) {
            // Releasing from inside the return callback thread must not deadlock and must block later callbacks.
            set->release();
        }
    });
    QVERIFY2(created.hasValue(), created.reason().c_str());
    set = std::move(created).value();

    // Publish two slots while held on the host, then drop both together: the first return triggers
    // set->release() on the callback thread; the second must not fire.
    for (std::size_t idx = 0U; idx < 2U; ++idx) {
        auto ctxRes = set->beginSlot(idx);
        QVERIFY(ctxRes.hasValue());
        auto ctx = std::move(ctxRes).value();
        GraphicsFrameBuilder builder(ctx);
        std::memset(set->data(idx), static_cast<int>(0x80 + idx), kSlotBytes);
        builder.addImage("image", {set->data(idx), 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built.hasValue());
        QCOMPARE(peer.publish(built.value()), GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == 2U; }));
    observer.dropRetainedFrames();

    QVERIFY(waitUntil([&] { return callbacks.load(std::memory_order_acquire) == 1; }));
    QVERIFY(waitUntil([&] { return hostSession.bufferSetSnapshots().empty(); }));
    QCOMPARE(callbacks.load(std::memory_order_acquire), 1);

    set.reset();
    peer.goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3104U);
    QVERIFY(ended.has_value());
    QVERIFY2(ended->reason == GraphicsSessionEndReason::CleanGoodbye, ended->detail.c_str());
    hostSession.close();
}

void GraphicsFramePlaneTests::fixedBufferSetRepeatedStartStopDoesNotGrowMetadata()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"fp-fixed-repeat", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = false;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3105U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    for (int cycle = 0; cycle < 10; ++cycle) {
        auto created = peer.createBufferSet(kSlotBytes, 4096U, 2U, [](std::size_t) {});
        QVERIFY2(created.hasValue(), created.reason().c_str());
        auto set = std::move(created).value();

        auto ctxRes = set->beginSlot(0U);
        QVERIFY(ctxRes.hasValue());
        auto ctx = std::move(ctxRes).value();
        GraphicsFrameBuilder builder(ctx);
        std::memset(set->data(0U), static_cast<int>(0x10 + cycle), kSlotBytes);
        builder.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built.hasValue());
        QCOMPARE(peer.publish(built.value()), GraphicsPublishResult::Sent);
        built = GraphicsFrameError::InvalidInput;
        QVERIFY(waitUntil([&] { return observer.frameCount() == static_cast<std::size_t>(cycle + 1); }));

        set->release();
        set.reset();
        QVERIFY(waitUntil([&] {
            return broker.trackedBufferSetCount() == 0U && peer.releasedBufferSetCount() == 0U;
        }));
    }

    QCOMPARE(broker.trackedBufferSetCount(), std::size_t{0U});
    QCOMPARE(peer.releasedBufferSetCount(), std::size_t{0U});
    const auto arenaStats = hostSession.globalArenaStats();
    QVERIFY(arenaStats.has_value());

    peer.goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3105U);
    QVERIFY(ended.has_value());
    QVERIFY2(ended->reason == GraphicsSessionEndReason::CleanGoodbye, ended->detail.c_str());
    hostSession.close();
}

void GraphicsFramePlaneTests::memoryOfAFrameKeptAfterItsBufferSetIsReportedWhenGivenBack()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 16U});
    auto producer = engine.registerProducer({"fp-memory-changed", 0U, kSlotBytes * 16U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    // The managed bytes each session's last notification saw.
    std::mutex mutex;
    std::map<GraphicsPeerId, std::uint64_t> reported;
    auto callbacks = observer.callbacks();
    callbacks.onMemoryChanged = [&](const GraphicsPeerId peerId, GraphicsConnectionEpoch) {
        const std::uint64_t managed = broker.globalArenaStats()->managedBytes;
        std::lock_guard<std::mutex> lock(mutex);
        reported[peerId] = managed;
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3107U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    // A second producer that has nothing to do with the frame: the memory both report is the same.
    auto otherInvitation = host.createProducerInvitation(3108U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(otherInvitation != nullptr, err.c_str());
    auto other = connectPeer(host, *otherInvitation, GraphicsPeerRole::Producer);
    QVERIFY(other.acc && other.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    QVERIFY(waitUntil([&] {
        return peer.availableCredits() == 1U && other.conn.session->availableCredits() == 1U;
    }));
    const std::uint64_t before = broker.globalArenaStats()->managedBytes;

    auto created = peer.createBufferSet(kSlotBytes, 4096U, 2U, [](std::size_t) {});
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    {
        auto context = set->beginSlot(0U);
        QVERIFY(context.hasValue());
        GraphicsFrameBuilder builder(context.value());
        std::memset(set->data(0U), 0x42, kSlotBytes);
        builder.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built.hasValue());
        QCOMPARE(peer.publish(built.value()), GraphicsPublishResult::Sent);
    }
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));
    set->release();
    set.reset();
    QVERIFY(waitUntil([&] { return connected.acc.session->bufferSetSnapshots().empty(); }));

    // The kept frame still holds its memory, so nobody can have been told that all of it is back.
    QVERIFY(broker.globalArenaStats()->managedBytes > before);
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& [peerId, managed] : reported) QVERIFY2(managed > before, qPrintable(QString::number(peerId)));
    }
    {
        std::lock_guard<std::mutex> lock(observer.mutex);
        QCOMPARE(observer.retained.size(), std::size_t{1U});
        observer.retained.clear();
    }
    QVERIFY(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return reported.count(3107U) != 0U && reported[3107U] == before
            && reported.count(3108U) != 0U && reported[3108U] == before;
    }));

    peer.goodbye();
    other.conn.session->goodbye();
    QVERIFY(observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3107U).has_value());
    QVERIFY(observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3108U).has_value());
    connected.acc.session->close();
    other.acc.session->close();
}

namespace {
/** One producer session for the tests of buffer sets at the end of a session. */
struct BufferSetRig final
{
    static constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine{{kSlotBytes * 16U}};
    std::decay_t<decltype(engine.registerProducer({}).value())> producer =
        engine.registerProducer({"fp-buffer-set-end", 0U, kSlotBytes * 16U}).value();
    GraphicsSharedBroker broker{engine};
    HostObserver observer;
    decltype(GraphicsFramePlaneHost::create(broker, {})) host =
        GraphicsFramePlaneHost::create(broker, observer.callbacks());
    std::unique_ptr<GraphicsPeerInvitation> invitation;
    Connected connected;

    explicit BufferSetRig(const GraphicsPeerId peerId)
    {
        std::string error;
        invitation = host.value()->createProducerInvitation(peerId, producer, {{kSlotBytes, 64U, 1U}}, &error);
        if (invitation) connected = connectPeer(*host.value(), *invitation, GraphicsPeerRole::Producer);
    }
    [[nodiscard]] bool ok() const { return connected.acc && connected.conn; }
    [[nodiscard]] GraphicsFramePlanePeerSession& peer() { return *connected.conn.session; }
};
}

void GraphicsFramePlaneTests::sessionEndDuringBufferSetRequestKeepsItsRecord()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Needs the frame plane test probes.");
#else
    namespace Probe = GraphicsFramePlaneTestProbe;
    BufferSetRig rig(3109U);
    QVERIFY(rig.ok());

    // The I/O thread stands before its next turn, so the request stays queued.
    {
        std::lock_guard<std::mutex> lock(peerGateMutex);
        peerGateEntered = false;
        peerGateClosed = true;
    }
    const auto openPump = [] {
        { std::lock_guard<std::mutex> lock(peerGateMutex); peerGateClosed = false; }
        peerGateCondition.notify_all();
    };
    {
        std::unique_lock<std::mutex> lock(peerGateMutex);
        QVERIFY(peerGateCondition.wait_for(lock, graphics_test::hangLimit, [] { return peerGateEntered; }));
    }
    Probe::bufferSetRequested.close();
    Probe::peerReap.close();
    std::atomic<bool> returned{false};
    GraphicsFrameError error = GraphicsFrameError::InvalidInput;
    std::thread creator([&] {
        auto created = rig.peer().createBufferSet(4096U, 4096U, 2U, [](std::size_t) {});
        error = created.hasValue() ? GraphicsFrameError::InvalidInput : created.error();
        returned.store(true);
    });
    const auto finish = qScopeGuard([&] {
        openPump();
        Probe::bufferSetRequested.open();
        Probe::peerReap.open();
        if (creator.joinable()) creator.join();
    });
    QVERIFY(waitUntil([] { return Probe::bufferSetRequested.entered.load(); }));

    // The other end goes away. The session is closed now, but its records are still queued.
    rig.connected.acc.session->close();
    openPump();
    QVERIFY(waitUntil([] { return Probe::peerReap.entered.load(); }));
    Probe::bufferSetRequested.open();
    // Can only miss an early return, never report one that did not happen.
    QTest::qWait(50);
    QVERIFY(!returned.load());

    Probe::peerReap.open();
    creator.join();
    QCOMPARE(error, GraphicsFrameError::Disconnected);
#endif
}

void GraphicsFramePlaneTests::sessionEndDuringBufferSetReleaseDoesNotDeadlock()
{
#ifndef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
    QSKIP("Needs the frame plane test probes.");
#else
    namespace Probe = GraphicsFramePlaneTestProbe;
    BufferSetRig rig(3110U);
    QVERIFY(rig.ok());
    auto created = rig.peer().createBufferSet(4096U, 4096U, 2U, [](std::size_t) {});
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();

    Probe::bufferSetReleasing.close();
    Probe::peerReap.close();
    std::thread releaser([&] { set->release(); });
    const auto finish = qScopeGuard([&] {
        Probe::peerReap.open();
        Probe::bufferSetReleasing.open();
        if (releaser.joinable()) releaser.join();
    });
    QVERIFY(waitUntil([] { return Probe::bufferSetReleasing.entered.load(); }));
    rig.connected.acc.session->close();
    QVERIFY(waitUntil([] { return Probe::peerReap.entered.load(); }));
    // The I/O thread now takes its locks while the release holds the first one and still needs the second.
    Probe::peerReap.open();
    QTest::qWait(50);
    Probe::bufferSetReleasing.open();
    releaser.join();
    // Ending the session joins its I/O thread.
    rig.connected.conn.session.reset();
#endif
}

void GraphicsFramePlaneTests::bufferSetRequestFromItsOwnCallbackIsRefused()
{
    BufferSetRig rig(3111U);
    QVERIFY(rig.ok());
    std::promise<GraphicsFrameError> answer;
    auto created = rig.peer().createBufferSet(4096U, 4096U, 2U, [&](std::size_t) {
        auto nested = rig.peer().createBufferSet(4096U, 4096U, 1U, [](std::size_t) {});
        answer.set_value(nested.hasValue() ? GraphicsFrameError::Capacity : nested.error());
    });
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    {
        auto context = set->beginSlot(0U);
        QVERIFY(context.hasValue());
        GraphicsFrameBuilder builder(context.value());
        std::memset(set->data(0U), 0x42, 4096U);
        builder.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built.hasValue());
        QCOMPARE(rig.peer().publish(built.value()), GraphicsPublishResult::Sent);
    }
    auto future = answer.get_future();
    QVERIFY(waitUntil([&] { return future.wait_for(graphics_test::hangLimit) == std::future_status::ready; }));
    QCOMPARE(future.get(), GraphicsFrameError::InvalidInput);
    set->release();
}

void GraphicsFramePlaneTests::fixedBufferSetFailedPublishLeavesSlotUnsealed()
{
    constexpr std::size_t kSlotBytes = 4096U;
    GraphicsEngine engine({kSlotBytes * 8U});
    auto producer = engine.registerProducer({"fp-fixed-unsealed", 0U, kSlotBytes * 8U}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = false;
    auto hostHolder = GraphicsFramePlaneHost::create(broker, observer.callbacks());
    QVERIFY(hostHolder.hasValue());
    GraphicsFramePlaneHost& host = *hostHolder.value();

    std::string err;
    auto invitation = host.createProducerInvitation(3106U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    GraphicsFramePlanePeerSession& peer = *connected.conn.session;
    GraphicsFramePlaneHostSession& hostSession = *connected.acc.session;

    auto created = peer.createBufferSet(kSlotBytes, 4096U, 2U, [](std::size_t) {});
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();

    auto ctxRes = set->beginSlot(0U);
    QVERIFY(ctxRes.hasValue());
    auto ctx = std::move(ctxRes).value();
    GraphicsFrameBuilder builder(ctx);
    std::memset(set->data(0U), 0x55, kSlotBytes);
    builder.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
    auto fixedBuilt = builder.publish();
    QVERIFY(fixedBuilt.hasValue());

    // A second frame in LocalHeap makes the batch unencodable as a fixed-buffer batch; slot 0 must stay unsealed!
    GraphicsFrameBuilder localBuilder;
    localBuilder.addImage("local", 4, 4, GraphicsPixelFormat::Mono8);
    auto localBuilt = localBuilder.publish();
    QVERIFY(localBuilt.hasValue());
    const GraphicsFrame* batch[2] = {&fixedBuilt.value(), &localBuilt.value()};
    QVERIFY(peer.publishBatch(batch) != GraphicsPublishResult::Sent);

    // Slot 0 was NOT sealed: dropping fixedBuilt + resetSlot(0U) succeeds and slot 0 publishes cleanly!
    fixedBuilt = GraphicsFrameError::InvalidInput;
    QVERIFY(set->resetSlot(0U));
    auto ctx2Res = set->beginSlot(0U);
    QVERIFY(ctx2Res.hasValue());
    auto ctx2 = std::move(ctx2Res).value();
    GraphicsFrameBuilder builder2(ctx2);
    std::memset(set->data(0U), 0x66, kSlotBytes);
    builder2.addImage("image", {set->data(0U), 64, 64, GraphicsPixelFormat::Mono8});
    auto fixedBuilt2 = builder2.publish();
    QVERIFY(fixedBuilt2.hasValue());
    QCOMPARE(peer.publish(fixedBuilt2.value()), GraphicsPublishResult::Sent);
    fixedBuilt2 = GraphicsFrameError::InvalidInput;
    QVERIFY(waitUntil([&] { return observer.frameCount() == 1U; }));

    set->release();
    set.reset();
    peer.goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3106U);
    QVERIFY(ended.has_value());
    QVERIFY2(ended->reason == GraphicsSessionEndReason::CleanGoodbye, ended->detail.c_str());
    hostSession.close();
}

void GraphicsFramePlaneTests::fixedBufferSetLargeAtomicBatch_data()
{
    QTest::addColumn<int>("slotCount");
    QTest::newRow("single") << 1;
    QTest::newRow("previous-limit") << 16;
    QTest::newRow("above-previous-limit") << 17;
    // One backing per frame, at the documented Publish limit of 256 frames.
    QTest::newRow("wire-frame-limit") << 256;
}

void GraphicsFramePlaneTests::fixedBufferSetLargeAtomicBatch()
{
    QFETCH(int, slotCount);
    constexpr std::size_t kSlotBytes = 4096U;
    const auto kSlots = static_cast<std::size_t>(slotCount);
    constexpr std::size_t kBudget = 16U * 1024U * 1024U;
    const std::vector<std::uint8_t> route{0x12U, 0U, 0xFFU, 0x34U, 0x56U};
    GraphicsEngine engine({kBudget});
    auto producer = engine.registerProducer({"fp-fixed-batch", 0U, kBudget}).value();
    GraphicsSharedBroker broker(engine);
    HostObserver observer;
    observer.retainFrames = true;
    observer.captureRoutes = true;
    auto callbacks = observer.callbacks();
    auto onFrame = std::move(callbacks.onFrame);
    std::atomic<std::size_t> deliveredBatches{0};
    callbacks.onFrame = [&](GraphicsPeerId peerId, GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch) {
        ++deliveredBatches;
        onFrame(peerId, epoch, batch);
    };
    auto hostHolder = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    QVERIFY(hostHolder.hasValue());
    auto& host = *hostHolder.value();
    std::string err;
    auto invitation = host.createProducerInvitation(3107U, producer, {{kSlotBytes, 64U, 1U}}, &err);
    QVERIFY2(invitation != nullptr, err.c_str());
    auto connected = connectPeer(host, *invitation, GraphicsPeerRole::Producer);
    QVERIFY(connected.acc && connected.conn);
    auto& peer = *connected.conn.session;
    auto& session = *connected.acc.session;
    std::vector<std::atomic<unsigned>> returned(kSlots);
    for (auto& count : returned) count.store(0U);
    auto created = peer.createBufferSet(kSlotBytes, 4096U, kSlots,
        [&](std::size_t slot) { ++returned.at(slot); });
    QVERIFY2(created.hasValue(), created.reason().c_str());
    auto set = std::move(created).value();
    std::vector<void*> addresses(kSlots);
    std::vector<GraphicsFrame> frames(kSlots);
    std::vector<const GraphicsFrame*> batch(kSlots);
    for (std::size_t i = 0; i < kSlots; ++i) {
        addresses[i] = set->data(i);
        QVERIFY(addresses[i] != nullptr);
        auto ctx = set->beginSlot(i);
        QVERIFY(ctx.hasValue());
        GraphicsFrameBuilder builder(ctx.value());
        std::memset(addresses[i], static_cast<int>(i + 1U), kSlotBytes);
        builder.addImage("image", {addresses[i], 64, 64, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built.hasValue());
        frames[i] = std::move(built).value();
        batch[i] = &frames[i];
    }
    QCOMPARE(peer.publishBatch({batch.data(), batch.size()}, route), GraphicsPublishResult::Sent);
    frames.clear();
    QVERIFY(waitUntil([&] { return observer.frameCount() == kSlots; }));
    QCOMPARE(deliveredBatches.load(), std::size_t{1U});
    {
        std::lock_guard<std::mutex> lock(observer.mutex);
        QCOMPARE(observer.routes.size(), std::size_t{1U});
        QCOMPARE(observer.routes.front(), route);
    }
    for (std::size_t i = 0; i < kSlots; ++i) {
        const auto pixels = imageBytesRef(observer.retainedFrame(i));
        QCOMPARE(pixels.size(), kSlotBytes);
        const auto expected = static_cast<std::uint8_t>(i + 1U);
        QVERIFY(std::all_of(pixels.data(), pixels.data() + pixels.size(),
            [expected](std::uint8_t pixel) { return pixel == expected; }));
        QCOMPARE(returned[i].load(), 0U);
    }
    observer.dropRetainedFrames();
    QVERIFY(waitUntil([&] {
        for (const auto& count : returned) if (count.load() != 1U) return false;
        return true;
    }));
    for (std::size_t i = 0; i < kSlots; ++i) QCOMPARE(set->data(i), addresses[i]);
    set->release();
    set.reset();
    peer.goodbye();
    const auto ended = observer.waitEvent(GraphicsSessionEvent::Kind::Ended, 3107U);
    QVERIFY(ended.has_value());
    QCOMPARE(ended->reason, GraphicsSessionEndReason::CleanGoodbye);
    session.close();
}

QTEST_GUILESS_MAIN(GraphicsFramePlaneTests)
#include "GraphicsFramePlaneTests.moc"
