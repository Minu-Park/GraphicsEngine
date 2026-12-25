#include "TestHangLimit.h"
#include "FramePlaneTestSupport.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "framebridge/FrameBridgeComposition_p.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace GraphicsFramePlane;
using namespace std::chrono_literals;

namespace
{
void require(bool value, const std::string& message)
{
    if (!value) throw std::runtime_error(message);
}

template <typename Predicate>
bool await(Predicate predicate, std::chrono::milliseconds timeout = graphics_test::hangLimit)
{
    const auto end = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) return true;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < end);
    return predicate();
}

#ifdef _WIN32
// Preserve Win32 wide paths in the fixture; the invitation itself is ASCII.
std::wstring quotedArgument(const std::wstring& value)
{
    std::wstring quoted = L"\"";
    std::size_t slashes = 0;
    for (const auto ch : value) {
        if (ch == L'\\') {
            ++slashes;
        } else {
            quoted.append(slashes * (ch == L'"' ? 2 : 1), L'\\');
            slashes = 0;
            if (ch == L'"') quoted.push_back(L'\\');
            quoted.push_back(ch);
        }
    }
    quoted.append(slashes * 2, L'\\');
    return quoted + L"\"";
}
#endif

class Child final
{
public:
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    ~Child()
    {
        stop();
#ifndef _WIN32
        if (_stdin >= 0) ::close(_stdin);
#endif
    }

    void start(const std::filesystem::path& executable, GraphicsPeerInvitation& invitation,
               const std::string& mode = "hold")
    {
        GraphicsFrameBridge::Launch launch{invitation.childToken(), {}};
#ifndef _WIN32
        std::string error;
        require(invitation.channel()->childProcessSetup(&launch.childSetup, &error), error);
#endif
        start(executable, launch, mode);
    }

    void start(const std::filesystem::path& executable, const GraphicsFrameBridge::Launch& launch,
               const std::string& mode)
    {
        const auto& token = launch.childToken;
#ifdef _WIN32
        auto command = quotedArgument(executable.native()) + L" "
            + quotedArgument(std::wstring(token.begin(), token.end())) + L" "
            + quotedArgument(std::wstring(mode.begin(), mode.end()));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
                FALSE, 0, nullptr, nullptr, &startup, &info))
            throw std::runtime_error("CreateProcessW failed: " + std::to_string(GetLastError()));
        _process = info.hProcess;
        _pid = info.dwProcessId;
        CloseHandle(info.hThread);
#else
        int input[2];
        require(::pipe(input) == 0, "pipe for test peer stdin failed");
        _pid = ::fork();
        if (_pid == 0) {
            if (launch.childSetup) launch.childSetup();
            ::close(input[1]);
            // The fixture may also exercise a separately built legacy Qt peer.
            if (input[0] != STDIN_FILENO && ::dup2(input[0], STDIN_FILENO) < 0) _exit(126);
            if (input[0] != STDIN_FILENO) ::close(input[0]);
            ::execl(executable.c_str(), executable.c_str(), token.c_str(), mode.c_str(), nullptr);
            _exit(127);
        }
        ::close(input[0]);
        _stdin = input[1];
        require(_pid > 0, "fork for real FramePlane peer failed");
#endif
    }

    [[nodiscard]] std::uint64_t pid() const noexcept { return static_cast<std::uint64_t>(_pid); }

    bool stop() noexcept
    {
#ifdef _WIN32
        if (!_process) return true;
        const bool terminated = TerminateProcess(_process, 7) != FALSE;
        const bool exited = WaitForSingleObject(_process, graphics_test::hangLimitMs) == WAIT_OBJECT_0;
        CloseHandle(_process);
        _process = nullptr;
        return terminated && exited;
#else
        if (_pid <= 0) return true;
        const bool terminated = ::kill(_pid, SIGKILL) == 0;
        int status = 0;
        pid_t result;
        do { result = ::waitpid(_pid, &status, 0); } while (result < 0 && errno == EINTR);
        const bool exited = result == _pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
        _pid = -1;
        return terminated && exited;
#endif
    }

    bool waitForSuccess() noexcept
    {
#ifdef _WIN32
        if (WaitForSingleObject(_process, graphics_test::hangLimitMs) != WAIT_OBJECT_0) return false;
        DWORD code = 0;
        const bool succeeded = GetExitCodeProcess(_process, &code) && code == 0;
        CloseHandle(_process);
        _process = nullptr;
        return succeeded;
#else
        int status = 0;
        pid_t result = 0;
        if (!await([&] {
                do { result = ::waitpid(_pid, &status, WNOHANG); } while (result < 0 && errno == EINTR);
                return result != 0;
            })) return false;
        const bool succeeded = result == _pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        _pid = -1;
        return succeeded;
#endif
    }

private:
#ifdef _WIN32
    HANDLE _process = nullptr;
    DWORD _pid = 0;
#else
    pid_t _pid = -1;
    int _stdin = -1;
#endif
};

int peer(std::string token)
{
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer);
    require(bool(connected), "peer connection failed: " + connected.errorMessage);
    auto& session = *connected.session;
    require(await([&] { return session.availableCredits() != 0U; }), "peer did not receive a writer credit");
    auto frame = FramePlaneTest::makeFilledImageFrame(*session.context(), 0x5aU);
    require(frame.isValid() && session.publish(frame) == GraphicsPublishResult::Sent, "peer publish failed");
    // The host deliberately kills a running process after observing the real data.
    while (true) std::this_thread::sleep_for(1s);
}

void host(const std::filesystem::path& executable)
{
    const std::array<std::uint8_t, kNonceBytes> nonce{
        0x00, 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x05, 0x10, 0x21, 0x22, 0x33, 0x44, 0x55
    };
    constexpr char goldenInvitation[] = "gefp1:000123456789abcdef05102122334455:local:argument";
    require(encodeInvitationToken("local:argument", nonce) == goldenInvitation,
            "invitation's prefix, exact nonce spelling and opaque endpoint must remain compatible");
    std::string endpoint;
    std::array<std::uint8_t, kNonceBytes> decoded{};
    require(decodeInvitationToken(goldenInvitation, &endpoint, &decoded, nullptr)
                && endpoint == "local:argument" && decoded == nonce,
            "the same stable invitation must decode without modifying its endpoint");

    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"native-process", 0U, 4096U});
    require(producer.hasValue(), "host producer registration failed");
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    std::condition_variable published;
    GraphicsFrame retained;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (batch.size() != 0U) retained = batch[0];
        }
        published.notify_one();
    };
    auto supervisor = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    require(supervisor.hasValue(), "host supervisor creation failed");
    std::string error;
    auto invitation = supervisor.value()->createProducerInvitation(
        1U, producer.value(), {{256U, 64U, 2U}}, &error);
    require(bool(invitation), "host invitation failed: " + error);
    Child child;
    child.start(executable, *invitation);
    auto pinned = GraphicsPeerProcess::pin(child.pid(), &error);
    require(pinned.hasValue(), "cannot pin the actual peer: " + error);
    auto accepted = supervisor.value()->accept(*invitation, std::move(pinned).value(), 5000);
    require(bool(accepted), "host accept failed: " + accepted.errorMessage);
    {
        std::unique_lock<std::mutex> lock(mutex);
        require(published.wait_for(lock, graphics_test::hangLimit, [&] { return retained.isValid(); }),
                "host did not receive the real peer publication");
    }
    require(child.stop(), "the test peer did not die as requested");
    require(await([&] { return accepted.session->isEpochDead() && broker.totalGrantedCredits() == 0U; }),
            "peer death was not recognized or left granted credits behind");

    GraphicsAllocationLifeRef life;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto& pixels = retained.images()[0].payload.pixels;
        require(pixels.size() == 256U && pixels[0] == 0x5aU && pixels[255] == 0x5aU,
                "retained payload changed when its producer exited");
        life = pixels.allocation()->life();
        require(life.alive() && engine.stats().publishedBytes != 0U,
                "the host's retained backing must outlive the peer and its credits");
        retained = {};
    }
    require(await([&] { return !life.alive() && engine.stats().publishedBytes == 0U; }),
            "host frame release failed to return its publication backing");
}

constexpr GraphicsFrameBridge::WriterClass kBridgeClass{256U, 64U, 1U};
constexpr GraphicsPeerId kBridgePeerId = 7U;
constexpr std::uint8_t kBridgeFirstPixel = 0x3cU;
constexpr std::uint8_t kBridgeNextPixel = 0xa5U;

int frameBridgePeer(const std::string& token, std::uint8_t pixel)
{
    std::string error;
    auto producer = GraphicsFrameBridge::Peer::connect(token, GraphicsFrameBridge::Role::Producer, {}, &error);
    require(bool(producer), "FrameBridge producer connection failed: " + error);
    const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
    while (!producer->waitForCredit(kBridgeClass, std::min(deadline, std::chrono::steady_clock::now() + 250ms))) {
        // A retired backing from a dead epoch is freed, not made idle. The
        // existing broker need not wake the successor on that transition,
        // so the fixture explicitly re-requests until its bounded deadline.
        require(std::chrono::steady_clock::now() < deadline && producer->requestCredit(kBridgeClass),
                "FrameBridge producer did not obtain its credit");
    }
    auto context = producer->tryBeginFrame(kBridgeClass.bytes);
    require(context.hasValue(), "FrameBridge refused the granted frame context");
    auto frame = FramePlaneTest::makeFilledImageFrame(context.value(), pixel, kBridgeClass.bytes);
    require(frame.isValid() && producer->publish(frame), "FrameBridge producer did not enqueue its publication");
    // The test owner closes the pinned child after verifying host delivery.
    while (true) std::this_thread::sleep_for(1s);
}

void hostFrameBridge(const std::filesystem::path& executable)
{
    struct Owner
    {
        GraphicsEngine engine{GraphicsEngine::Config{kBridgeClass.bytes}};
        GraphicsSharedBroker broker{engine};
        std::shared_ptr<GraphicsProducer> producer;
        std::unique_ptr<GraphicsFramePlaneHost> native;
    };
    struct Observation
    {
        std::mutex mutex;
        std::array<GraphicsFrame, 2> frames;
        std::array<GraphicsConnectionEpoch, 2> epochs{};
        std::size_t count = 0U;
        GraphicsConnectionEpoch deadEpoch = 0U;
        std::optional<GraphicsFrameResourceObservation> capacity;
        std::optional<GraphicsFrameResourceObservation> grant;
        bool malformed = false;
    };
    Observation seen; // Must outlive the existing host, not merely the bridge.
    auto owner = std::make_shared<Owner>();
    auto registered = owner->engine.registerProducer({"framebridge-producer", 0U, kBridgeClass.bytes});
    require(registered.hasValue(), "FrameBridge producer registration failed");
    owner->producer = std::make_shared<GraphicsProducer>(std::move(registered).value());
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId peer, GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> guard(seen.mutex);
        if (peer != kBridgePeerId || batch.size() != 1U || seen.count >= seen.frames.size()) {
            seen.malformed = true;
            return;
        }
        seen.epochs[seen.count] = epoch;
        seen.frames[seen.count++] = batch[0];
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind != GraphicsSessionEvent::Kind::EpochDead || event.peerId != kBridgePeerId) return;
        std::lock_guard<std::mutex> guard(seen.mutex);
        seen.deadEpoch = event.epoch;
    };
    callbacks.onResourceObservation = [&](const GraphicsFrameResourceObservation& resource) {
        if (resource.peerId != kBridgePeerId || resource.transition != GraphicsResourceTransition::DemandResult
            || resource.bytes != kBridgeClass.bytes || resource.alignment != kBridgeClass.alignment
            || resource.demandSequence.value_or(0U) == 0U) return;
        std::lock_guard<std::mutex> guard(seen.mutex);
        if (resource.demandOutcome == ClassDemandOutcome::Capacity
            && resource.evidence.cause == GraphicsResourceCause::RetainedBackingShortage) seen.capacity = resource;
        if (resource.demandOutcome == ClassDemandOutcome::GrantScheduled) seen.grant = resource;
    };

    auto existing = GraphicsFramePlaneHost::create(owner->broker, std::move(callbacks));
    require(existing.hasValue(), "could not create the owner's existing native FramePlane host");
    owner->native = std::move(existing).value();
    auto bridge = GraphicsFrameBridge::detail::Composition::useExistingHost(
        std::shared_ptr<GraphicsFramePlaneHost>(owner, owner->native.get()));
    require(bool(bridge), "could not attach the existing FramePlane host to FrameBridge");
    auto bridgeProducer = GraphicsFrameBridge::detail::Composition::bindProducer(*bridge, owner->producer);
    require(bool(bridgeProducer), "could not bind an existing producer to FrameBridge");


    const auto start = [&](Child& child, const char* mode) {
        std::string error;
        auto invitation = bridge->inviteProducer(kBridgePeerId, *bridgeProducer, kBridgeClass, &error);
        require(bool(invitation), "FrameBridge invitation: " + error);
        auto launch = invitation->prepareChild(&error);
        require(bool(launch), "FrameBridge child preparation: " + error);
        child.start(executable, *launch, mode);
        auto accepted = bridge->accept(std::move(*invitation), child.pid(), 5000, &error);
        require(bool(accepted), "FrameBridge child acceptance: " + error);
        require(accepted->peerId() == kBridgePeerId && accepted->epoch() != 0U, "unexpected FrameBridge producer identity");
        return accepted->epoch();
    };
    const auto takeFrame = [&](std::size_t index, GraphicsConnectionEpoch epoch) {
        require(await([&] {
            std::lock_guard<std::mutex> guard(seen.mutex);
            return seen.malformed || seen.count > index;
        }), "the host did not receive the FrameBridge publication");
        std::lock_guard<std::mutex> guard(seen.mutex);
        require(!seen.malformed && seen.epochs[index] == epoch, "wrong FrameBridge publication identity");
        return std::exchange(seen.frames[index], {});
    };
    const auto validate = [&](const GraphicsFrame& frame, std::uint8_t expected) {
        require(frame.isValid() && frame.images().size() == 1U, "FrameBridge did not deliver one image");
        const auto& pixels = frame.images()[0].payload.pixels;
        require(pixels.size() == kBridgeClass.bytes && std::all_of(pixels.begin(), pixels.end(),
                    [expected](std::uint8_t value) { return value == expected; }),
                "FrameBridge retained pixels differ from the child publication");
        const auto* allocation = pixels.allocation().get();
        require(allocation && allocation->state() == GraphicsAllocationState::Published,
                "FrameBridge did not deliver a published allocation");
        const auto identity = owner->broker.identifyLocalView(*allocation);
        // Process death can retire the generation for new offers. It does not
        // invalidate the view or turn it into a copy owned by another broker.
        require(identity.hasValue() || identity.error() != GraphicsLeaseError::InvalidInput,
                "FrameBridge did not deliver an existing broker read-only view");
    };
    const auto killAndConfirm = [&](Child& child, GraphicsConnectionEpoch epoch) {
        require(child.stop(), "FrameBridge fixture child did not exit");
        require(await([&] {
            std::lock_guard<std::mutex> guard(seen.mutex);
            return seen.deadEpoch == epoch;
        }), "the host did not prove exit of the pinned FrameBridge peer");
    };

    Child firstChild;
    const auto firstEpoch = start(firstChild, "frame-bridge-first");
    auto first = takeFrame(0U, firstEpoch);
    validate(first, kBridgeFirstPixel);
    require(owner->broker.identifyLocalView(*first.images()[0].payload.pixels.allocation().get()).hasValue(),
            "the first publication was not current before the child exited");
    auto last = first;
    const auto oldLife = last.images()[0].payload.pixels.allocation()->life();
    killAndConfirm(firstChild, firstEpoch);
    validate(first, kBridgeFirstPixel);
    require(oldLife.alive() && owner->engine.stats().publishedBytes == kBridgeClass.bytes
                && owner->broker.totalGrantedCredits() == 0U,
            "the dead producer must leave exactly one live published backing");

    first = {};
    validate(last, kBridgeFirstPixel);
    require(oldLife.alive() && owner->engine.stats().publishedBytes == kBridgeClass.bytes,
            "dropping one holder must not release the backing held by the last holder");

    Child successor;
    const auto nextEpoch = start(successor, "frame-bridge-next");
    require(nextEpoch != firstEpoch, "FrameBridge reconnect reused the previous epoch");
    require(await([&] {
        std::lock_guard<std::mutex> guard(seen.mutex);
        return seen.malformed || seen.count != 1U || (seen.capacity && seen.capacity->epoch == nextEpoch);
    }), "the successor's demand did not establish a retained-backing capacity refusal");
    std::uint64_t deniedSequence;
    {
        std::lock_guard<std::mutex> guard(seen.mutex);
        require(!seen.malformed && seen.count == 1U && seen.capacity && seen.capacity->epoch == nextEpoch,
                "the successor published before the final holder released the backing");
        deniedSequence = seen.capacity->demandSequence.value();
    }
    validate(last, kBridgeFirstPixel);
    last = {};
    require(await([&] { return !oldLife.alive(); }), "the old view survived its last holder");
    auto next = takeFrame(1U, nextEpoch);
    validate(next, kBridgeNextPixel);
    {
        std::lock_guard<std::mutex> guard(seen.mutex);
        require(seen.grant && seen.grant->epoch == nextEpoch
                    && seen.grant->demandSequence.value() > deniedSequence,
                "the successor publication did not follow a fresh admission");
    }

    killAndConfirm(successor, nextEpoch);
    next = {};
    require(await([&] {
        return owner->engine.stats().publishedBytes == 0U && owner->broker.totalGrantedCredits() == 0U
            && owner->broker.quarantinedBackingCount() == 0U;
    }), "FrameBridge left published, writable, or quarantined backing after both peers ended");
    owner->native->shutdown();
}

// One ReadWrite peer has a single writer slot and one connection. A separate
// OfferedReader only receives explicitly routed offers and never gets credit.
constexpr GraphicsPeerId kWorkerPeerId = 1U;
constexpr GraphicsPeerId kReaderPeerId = 2U;
constexpr std::uint8_t kFirstPixel = 0x63U;
constexpr std::uint8_t kSecondPixel = 0xa7U;
constexpr std::uint8_t kReconnectFirstPixel = 0x48U;
constexpr std::uint8_t kReconnectSecondPixel = 0xb9U;
constexpr std::uint8_t kOfferRoute = 0x31U;
constexpr std::uint8_t kReaderRoute = 0x40U;

void checkPixels(const GraphicsFrame& frame, std::uint8_t expected)
{
    require(frame.images().size() == 1U, "expected one FrameBridge image");
    const auto& pixels = frame.images()[0].payload.pixels;
    require(pixels.size() == kBridgeClass.bytes
                && std::all_of(pixels.begin(), pixels.end(), [expected](auto pixel) { return pixel == expected; }),
            "the FrameBridge transfer changed the fixture pixels");
}

void checkReadView(const GraphicsFrameBridge::Peer& peer, const GraphicsFrame& frame, std::uint8_t expected)
{
    checkPixels(frame, expected);
    const auto& pixels = frame.images()[0].payload.pixels;
    const auto* allocation = dynamic_cast<const GraphicsSharedAllocation*>(pixels.allocation().get());
    require(allocation && allocation->isReadOnlyView() && peer.mayBorrow(pixels.allocation(), pixels.data(), pixels.size()),
            "an offer must deliver an authorized read-only view, not a copy or writer mapping");
}

int offeredReaderPeer(const std::string& token)
{
    std::mutex mutex;
    std::array<GraphicsFrame, 3> frames;
    std::array<bool, 3> received{};
    std::size_t count = 0;
    bool malformed = false;
    std::atomic<bool> ended{false};
    GraphicsFrameBridge::PeerCallbacks callbacks;
    callbacks.onOffer = [&](GraphicsFrameBridge::FrameView offer) {
        std::lock_guard<std::mutex> lock(mutex);
        if (offer.count != 1U || offer.correlation.size != 1U || count == frames.size()
            || offer.correlation.data[0] != kReaderRoute + count) {
            malformed = true;
            return;
        }
        received[count] = true;
        frames[count++] = offer.frames[0];
    };
    callbacks.onEnded = [&] { ended.store(true, std::memory_order_release); };
    std::string error;
    auto peer = GraphicsFrameBridge::Peer::connect(
        token, GraphicsFrameBridge::Role::OfferedReader, std::move(callbacks), &error);
    require(bool(peer), "OfferedReader connection failed: " + error);
    require(peer->availableCredits() == 0U && !peer->tryBeginFrame(kBridgeClass.bytes).hasValue(),
            "an OfferedReader acquired writer capability");

    const auto take = [&](std::size_t index) {
        require(await([&] {
            std::lock_guard<std::mutex> lock(mutex);
            return malformed || received[index];
        }), "the OfferedReader did not receive its frame");
        std::lock_guard<std::mutex> lock(mutex);
        require(!malformed, "the OfferedReader received the wrong frames or route");
        return std::exchange(frames[index], {});
    };

    auto first = take(0);
    auto last = first;
    first = {};
    // Acknowledge the marker by releasing its independent offer; the first
    // offer must remain alive at the host until the final marker is sent.
    auto marker = take(1);
    checkReadView(*peer, marker, kFirstPixel);
    marker = {};
    auto finalMarker = take(2);
    checkReadView(*peer, finalMarker, kFirstPixel);
    checkReadView(*peer, last, kFirstPixel);
    finalMarker = {};
    last = {};
    peer->goodbye();
    require(await([&] { return ended.load(std::memory_order_acquire); }), "OfferedReader did not finish Goodbye");
    return 0;
}

int readWritePeer(const std::string& token, bool reconnect)
{
    std::mutex mutex;
    GraphicsFrame offered;
    bool invalidOffer = false;
    std::atomic<bool> ended{false};
    GraphicsFrameBridge::PeerCallbacks callbacks;
    callbacks.onOffer = [&](GraphicsFrameBridge::FrameView offer) {
        std::lock_guard<std::mutex> lock(mutex);
        if (offer.count != 1U || offer.correlation.size != 1U || offer.correlation.data[0] != kOfferRoute
            || offered.isValid()) invalidOffer = true;
        else offered = offer.frames[0];
    };
    callbacks.onEnded = [&] { ended.store(true, std::memory_order_release); };
    std::string error;
    auto peer = GraphicsFrameBridge::Peer::connect(
        token, GraphicsFrameBridge::Role::ReadWrite, std::move(callbacks), &error);
    require(bool(peer), "ReadWrite connection failed: " + error);
    require(await([&] { return peer->availableCredits() == 1U; }), "ReadWrite peer did not get its one credit");
    const auto makeFrame = [&](std::uint8_t pixel) {
        auto context = peer->tryBeginFrame(kBridgeClass.bytes);
        return context.hasValue() ? FramePlaneTest::makeFilledImageFrame(context.value(), pixel) : GraphicsFrame{};
    };
    const auto firstPixel = reconnect ? kReconnectFirstPixel : kFirstPixel;
    auto written = makeFrame(firstPixel);
    require(written.isValid() && peer->publish(written), "first ReadWrite publish failed");
    require(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return offered.isValid() || invalidOffer;
    }), "ReadWrite peer did not receive its targeted offer");
    {
        std::lock_guard<std::mutex> lock(mutex);
        require(!invalidOffer, "malformed ReadWrite offer or wrong route");
        checkReadView(*peer, offered, firstPixel);
        require(offered.images()[0].payload.pixels.data() != written.images()[0].payload.pixels.data(),
                "the offer must be distinct from the writer's mapping");
        require(peer->availableCredits() == 0U, "another writer credit was available while the first backing was held");
        offered = {};
    }
    written = {};
    // tryBeginFrame is nonblocking and does not request a refill. Use the
    // existing cold wait once after both sides of the first frame are released.
    require(peer->waitForCredit(kBridgeClass, std::chrono::steady_clock::now() + graphics_test::hangLimit),
            "ReadWrite peer did not recover its credit after both leases ended");
    auto next = makeFrame(reconnect ? kReconnectSecondPixel : kSecondPixel);
    require(next.isValid() && peer->publish(next), "recovered writer credit could not publish again");
    next = {};
    peer->goodbye();
    require(await([&] { return ended.load(std::memory_order_acquire); }), "ReadWrite peer did not finish Goodbye");
    return 0;
}

void hostReadWrite(const std::filesystem::path& executable)
{
    struct Owner
    {
        GraphicsEngine engine{GraphicsEngine::Config{kBridgeClass.bytes}};
        GraphicsSharedBroker broker{engine};
        std::shared_ptr<GraphicsProducer> producer;
        std::unique_ptr<GraphicsFramePlaneHost> native;
    };
    using Receipt = std::pair<GraphicsConnectionEpoch, GraphicsOfferId>;
    using Ending = std::pair<GraphicsConnectionEpoch, GraphicsSessionEndReason>;
    struct Observations
    {
        std::mutex mutex;
        std::array<GraphicsFrame, 2> frames;
        std::array<GraphicsConnectionEpoch, 2> epochs{};
        std::size_t count = 0;
        bool malformed = false;
        std::vector<Receipt> writesReleased;
        std::vector<Receipt> readsReleased;
        std::optional<Ending> writeEnd;
        std::optional<Ending> readEnd;
    } seen;
    auto owner = std::make_shared<Owner>();
    auto producer = owner->engine.registerProducer({"native-read-write", 0U, kBridgeClass.bytes});
    require(producer.hasValue(), "ReadWrite host producer registration failed");
    owner->producer = std::make_shared<GraphicsProducer>(std::move(producer).value());

    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId peer, GraphicsConnectionEpoch epoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(seen.mutex);
        if (peer != kWorkerPeerId || batch.size() != 1U || seen.count == seen.frames.size()) {
            seen.malformed = true;
            return;
        }
        seen.epochs[seen.count] = epoch;
        seen.frames[seen.count++] = batch[0];
    };
    callbacks.onOfferReleased = [&](GraphicsPeerId peer, GraphicsConnectionEpoch epoch, GraphicsOfferId offer) {
        std::lock_guard<std::mutex> lock(seen.mutex);
        if (peer == kWorkerPeerId) seen.writesReleased.emplace_back(epoch, offer);
        else if (peer == kReaderPeerId) seen.readsReleased.emplace_back(epoch, offer);
        else seen.malformed = true;
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind != GraphicsSessionEvent::Kind::Ended) return;
        std::lock_guard<std::mutex> lock(seen.mutex);
        if (event.peerId == kWorkerPeerId) seen.writeEnd = Ending{event.epoch, event.reason};
        else if (event.peerId == kReaderPeerId) seen.readEnd = Ending{event.epoch, event.reason};
        else seen.malformed = true;
    };
    auto native = GraphicsFramePlaneHost::create(owner->broker, std::move(callbacks));
    require(native.hasValue(), "ReadWrite native host creation failed");
    owner->native = std::move(native).value();
    auto bridge = GraphicsFrameBridge::detail::Composition::useExistingHost(
        std::shared_ptr<GraphicsFramePlaneHost>(owner, owner->native.get()));
    require(bool(bridge), "ReadWrite FrameBridge attachment failed");
    auto bridgeProducer = GraphicsFrameBridge::detail::Composition::bindProducer(*bridge, owner->producer);
    require(bool(bridgeProducer), "could not bind an existing producer to FrameBridge");


    const auto start = [&](Child& child, std::optional<GraphicsFrameBridge::Invitation> invitation, const char* mode) {
        std::string error;
        auto launch = invitation->prepareChild(&error);
        require(bool(launch), "FrameBridge child preparation failed: " + error);
        child.start(executable, *launch, mode);
        auto session = bridge->accept(std::move(*invitation), child.pid(), 5000, &error);
        require(bool(session), "FrameBridge child acceptance failed: " + error);
        require(session->epoch() != 0U, "unexpected FrameBridge session epoch");
        return session;
    };
    const auto take = [&](std::size_t index, GraphicsConnectionEpoch epoch) {
        require(await([&] {
            std::lock_guard<std::mutex> lock(seen.mutex);
            return seen.malformed || seen.count > index;
        }), index == 0U ? "ReadWrite host missed initial publication" : "ReadWrite host missed post-release publication");
        std::lock_guard<std::mutex> lock(seen.mutex);
        require(!seen.malformed && seen.epochs[index] == epoch, "ReadWrite publication has wrong identity");
        return std::exchange(seen.frames[index], {});
    };
    const auto offer = [](GraphicsFrameBridge::HostSession& session, const GraphicsFrame& frame, std::uint8_t route) {
        const auto result = session.offer(frame, {&route, 1U});
        require(result.status == GraphicsFrameBridge::OfferStatus::Enqueued && result.id != 0U,
                "could not offer the exact broker-visible backing");
        return result.id;
    };
    const auto checkReader = [&](Child& child, GraphicsFrameBridge::HostSession& reader, const GraphicsFrame& frame) {
        require(reader.peerId() == kReaderPeerId, "OfferedReader session has wrong identity");
        const auto epoch = reader.epoch();
        const auto held = offer(reader, frame, kReaderRoute);
        const auto marker = offer(reader, frame, kReaderRoute + 1U);
        {
            require(await([&] {
                std::lock_guard<std::mutex> lock(seen.mutex);
                return !seen.readsReleased.empty();
            }), "the independent offered marker was not released");
            std::lock_guard<std::mutex> lock(seen.mutex);
            require(seen.readsReleased == std::vector<Receipt>{{epoch, marker}} && reader.liveOffers() == 1U,
                    "the last reader reference did not hold its offer independently");
        }
        const auto finalMarker = offer(reader, frame, kReaderRoute + 2U);
        require(child.waitForSuccess(), "OfferedReader child failed");
        require(await([&] {
            std::lock_guard<std::mutex> lock(seen.mutex);
            return seen.readEnd.has_value();
        }), "OfferedReader did not end");
        std::lock_guard<std::mutex> lock(seen.mutex);
        require(seen.readEnd == Ending{epoch, GraphicsSessionEndReason::CleanGoodbye}
                    && seen.readsReleased.size() == 3U && reader.liveOffers() == 0U,
                "OfferedReader left an offer or did not end cleanly");
        for (auto id : {held, marker, finalMarker}) {
            require(std::count(seen.readsReleased.begin(), seen.readsReleased.end(), Receipt{epoch, id}) == 1,
                    "expected one release for each exact OfferedReader receipt");
        }
    };
    const auto round = [&](bool reconnect) {
        {
            std::lock_guard<std::mutex> lock(seen.mutex);
            seen.count = 0U;
            seen.writesReleased.clear();
            seen.writeEnd.reset();
        }
        std::string error;
        Child readerChild;
        std::unique_ptr<GraphicsFrameBridge::HostSession> reader;
        if (!reconnect) {
            auto readerInvitation = bridge->inviteOfferedReader(kReaderPeerId, &error);
            require(bool(readerInvitation), "OfferedReader invitation failed: " + error);
            // Accept before the worker publishes: a plain broadcast reader
            // would see that uncorrelated publication and fail this fixture.
            reader = start(readerChild, std::move(readerInvitation), "frame-bridge-reader");
        }
        auto invitation = bridge->inviteReadWrite(kWorkerPeerId, *bridgeProducer, kBridgeClass, &error);
        require(bool(invitation), "ReadWrite invitation failed: " + error);
        Child child;
        auto worker = start(child, std::move(invitation), reconnect ? "read-write-reconnect-peer" : "read-write-peer");
        require(worker->peerId() == kWorkerPeerId, "ReadWrite session has wrong identity");
        const auto epoch = worker->epoch();
        auto first = take(0U, epoch);
        checkPixels(first, reconnect ? kReconnectFirstPixel : kFirstPixel);
        const auto firstBacking = owner->broker.identifyLocalView(*first.images()[0].payload.pixels.allocation().get());
        require(firstBacking.hasValue(), "cannot identify the first broker backing");
        if (reader) checkReader(readerChild, *reader, first);
        const auto offerId = offer(*worker, first, kOfferRoute);
        first = {};
        auto next = take(1U, epoch);
        checkPixels(next, reconnect ? kReconnectSecondPixel : kSecondPixel);
        const auto secondBacking = owner->broker.identifyLocalView(*next.images()[0].payload.pixels.allocation().get());
        require(secondBacking.hasValue() && secondBacking.value().allocationId == firstBacking.value().allocationId
                    && secondBacking.value().generation == firstBacking.value().generation + 1U,
                "the sole released backing was not regranted at the next generation");
        next = {};

        require(child.waitForSuccess(), "ReadWrite child did not exit successfully after Goodbye");
        require(await([&] {
            std::lock_guard<std::mutex> lock(seen.mutex);
            return seen.writeEnd.has_value();
        }), "ReadWrite epoch did not end");
        {
            std::lock_guard<std::mutex> lock(seen.mutex);
            require(seen.writeEnd == Ending{epoch, GraphicsSessionEndReason::CleanGoodbye}
                        && seen.writesReleased == std::vector<Receipt>{{epoch, offerId}} && !seen.malformed,
                    "the single ReadWrite offer or epoch did not close exactly once");
        }
        require(await([&] { return worker->liveOffers() == 0U && owner->broker.totalGrantedCredits() == 0U
                                && owner->broker.quarantinedBackingCount() == 0U && owner->engine.stats().publishedBytes == 0U; }),
                "ReadWrite session leaked an offer, a credit or a backing");
        return epoch;
    };
    const auto firstEpoch = round(false);
    require(round(true) != firstEpoch, "ReadWrite reconnect did not get a fresh epoch");
    owner->native->shutdown();
}
}

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[2]) == "hold") return peer(argv[1]);
        if (argc == 3 && std::string_view(argv[2]) == "read-write-peer") return readWritePeer(argv[1], false);
        if (argc == 3 && std::string_view(argv[2]) == "read-write-reconnect-peer") return readWritePeer(argv[1], true);
        if (argc == 3 && std::string_view(argv[2]) == "frame-bridge-reader") return offeredReaderPeer(argv[1]);
        if (argc == 3 && std::string_view(argv[2]) == "frame-bridge-first")
            return frameBridgePeer(argv[1], kBridgeFirstPixel);
        if (argc == 3 && std::string_view(argv[2]) == "frame-bridge-next")
            return frameBridgePeer(argv[1], kBridgeNextPixel);
        const bool readWrite = argc == 2 && std::string_view(argv[1]) == "--read-write";
        const bool frameBridge = argc == 2 && std::string_view(argv[1]) == "--frame-bridge";
        const bool externalPeer = argc == 3 && std::string_view(argv[1]) == "--peer";
        require(argc == 1 || readWrite || frameBridge || externalPeer,
                "usage: GraphicsNativeFramePlaneProcessTests [--read-write | --frame-bridge | --peer <path>]");
#ifdef _WIN32
        std::wstring ownPath(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, ownPath.data(), static_cast<DWORD>(ownPath.size()));
        require(size > 0 && size < ownPath.size(), "cannot resolve native test executable");
        ownPath.resize(size);
        auto executable = std::filesystem::path(ownPath);
#else
        auto executable = std::filesystem::absolute(argv[0]);
#endif
        if (externalPeer) executable = std::filesystem::u8path(argv[2]);
        if (readWrite) {
            hostReadWrite(executable);
            std::cout << "Native FrameBridge retained a targeted read-only offer and restored ReadWrite credit across reconnect\n";
        } else {
            if (!frameBridge) {
                host(executable);
                std::cout << "Native FramePlane retained a real peer publication through process death and released it\n";
            }
            // An external (possibly legacy Qt) peer only implements the original Producer fixture.
            if (!externalPeer) {
                hostFrameBridge(executable);
                std::cout << "FrameBridge held one real publication until the last reference and admitted the successor\n";
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
