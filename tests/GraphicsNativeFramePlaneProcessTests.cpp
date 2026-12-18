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
bool await(Predicate predicate, std::chrono::milliseconds timeout = 5s)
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
        const bool exited = WaitForSingleObject(_process, 5000) == WAIT_OBJECT_0;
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
        if (WaitForSingleObject(_process, 5000) != WAIT_OBJECT_0) return false;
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
        require(published.wait_for(lock, 5s, [&] { return retained.isValid(); }),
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
    auto producer = GraphicsFrameBridge::Producer::connect(token, &error);
    require(bool(producer), "FrameBridge producer connection failed: " + error);
    const auto deadline = std::chrono::steady_clock::now() + 10s;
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

    const auto start = [&](Child& child, const char* mode) {
        std::string error;
        auto invitation = bridge->inviteProducer(kBridgePeerId, owner->producer, kBridgeClass, &error);
        require(bool(invitation), "FrameBridge invitation: " + error);
        auto launch = invitation->prepareChild(&error);
        require(bool(launch), "FrameBridge child preparation: " + error);
        child.start(executable, *launch, mode);
        auto accepted = bridge->accept(std::move(*invitation), child.pid(), 5000, &error);
        require(bool(accepted), "FrameBridge child acceptance: " + error);
        require(accepted->peerId == kBridgePeerId && accepted->epoch != 0U, "unexpected FrameBridge producer identity");
        return accepted->epoch;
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

// One ReadWrite peer offers no second transport, and one writer slot makes
// reclaim observable: the second publication cannot use a spare credit.
constexpr std::uint8_t kFirstPixel = 0x63U;
constexpr std::uint8_t kSecondPixel = 0xa7U;
constexpr std::uint8_t kOfferRoute = 0x31U;

int readWritePeer(const std::string& token)
{
    std::mutex mutex;
    GraphicsFrame offered;
    bool invalidOffer = false;
    std::atomic<bool> ended{false};
    GraphicsPeerOptions options;
    options.onFrame = [&](GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto route = batch.routeBytes();
        if (batch.size() != 1U || route.size() != 1U || route[0] != kOfferRoute || offered.isValid())
            invalidOffer = true;
        else
            offered = batch[0];
    };
    options.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind == GraphicsSessionEvent::Kind::Ended) ended.store(true, std::memory_order_release);
    };
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::ReadWrite, std::move(options));
    require(bool(connected), "ReadWrite peer connection failed: " + connected.errorMessage);
    auto& session = *connected.session;
    require(await([&] { return session.availableCredits() == 1U; }), "ReadWrite peer did not get its one writer credit");
    auto written = FramePlaneTest::makeFilledImageFrame(*session.context(), kFirstPixel);
    require(written.isValid() && session.publish(written) == GraphicsPublishResult::Sent, "first ReadWrite publish failed");
    require(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return offered.isValid() || invalidOffer;
    }), "ReadWrite peer did not receive its targeted offer");
    {
        std::lock_guard<std::mutex> lock(mutex);
        require(!invalidOffer && offered.images().size() == 1U, "malformed ReadWrite offer or wrong route");
        const auto& readPixels = offered.images()[0].payload.pixels;
        const auto& writePixels = written.images()[0].payload.pixels;
        const auto* view = dynamic_cast<const GraphicsSharedAllocation*>(readPixels.allocation().get());
        require(readPixels.size() == 256U && readPixels[0] == kFirstPixel && readPixels[255] == kFirstPixel
                    && readPixels.data() != writePixels.data() && view && view->isReadOnlyView(),
                "offered pixels must use a distinct read-only view of the worker's published backing");
        require(session.checkBorrowedSpan(readPixels.allocation(), readPixels.data(), readPixels.size())
                    == GraphicsBorrowCheck::Authorized, "the received reader lease must authorize borrowing its pixels");
        require(session.availableCredits() == 0U, "another writer credit was available while the first backing was held");
        offered = {};
    }
    written = {};
    GraphicsFrame next;
    require(await([&] {
        next = FramePlaneTest::makeFilledImageFrame(*session.context(), kSecondPixel);
        return next.isValid();
    }), "demand did not recover the writer credit after both leases ended");
    require(session.publish(next) == GraphicsPublishResult::Sent, "recovered writer credit could not publish again");
    next = {};
    session.goodbye();
    require(await([&] { return ended.load(std::memory_order_acquire); }), "ReadWrite peer did not finish Goodbye");
    return 0;
}

void hostReadWrite(const std::filesystem::path& executable)
{
    GraphicsEngine engine({4096U});
    auto producer = engine.registerProducer({"native-read-write", 0U, 4096U});
    require(producer.hasValue(), "ReadWrite host producer registration failed");
    GraphicsSharedBroker broker(engine);
    std::mutex mutex;
    std::array<GraphicsFrame, 2> frames;
    std::size_t frameCount = 0;
    GraphicsOfferId releasedOffer = 0;
    std::size_t releaseCount = 0;
    std::optional<GraphicsSessionEndReason> end;
    GraphicsFramePlaneHostCallbacks callbacks;
    callbacks.onFrame = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        if (frameCount < frames.size() && batch.size() == 1U) frames[frameCount++] = batch[0];
    };
    callbacks.onOfferReleased = [&](GraphicsPeerId, GraphicsConnectionEpoch, GraphicsOfferId offer) {
        std::lock_guard<std::mutex> lock(mutex);
        releasedOffer = offer;
        ++releaseCount;
    };
    callbacks.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind != GraphicsSessionEvent::Kind::Ended) return;
        std::lock_guard<std::mutex> lock(mutex);
        end = event.reason;
    };

    auto supervisor = GraphicsFramePlaneHost::create(broker, std::move(callbacks));
    require(supervisor.hasValue(), "ReadWrite host creation failed");
    std::string error;
    auto invitation = supervisor.value()->createReadWriteInvitation(1U, producer.value(), {{256U, 64U, 1U}}, &error);
    require(bool(invitation), "ReadWrite host invitation failed: " + error);
    Child child;
    child.start(executable, *invitation, "read-write-peer");
    auto pinned = GraphicsPeerProcess::pin(child.pid(), &error);
    require(pinned.hasValue(), "cannot pin the ReadWrite peer: " + error);
    auto accepted = supervisor.value()->accept(*invitation, std::move(pinned).value(), 5000);
    require(bool(accepted), "ReadWrite host accept failed: " + accepted.errorMessage);
    require(accepted.session->role() == GraphicsPeerRole::ReadWrite, "expected one session with both capabilities");
    require(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return frames[0].isValid();
    }), "ReadWrite host did not receive the first publication");

    auto first = [&] {
        std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(frames[0], {});
    }();
    require(first.images().size() == 1U, "first ReadWrite publication must contain one image");
    const auto firstBacking = broker.identifyLocalView(*first.images()[0].payload.pixels.allocation().get());
    require(firstBacking.hasValue(), "cannot identify the first broker backing");
    {
        const auto& pixels = first.images()[0].payload.pixels;
        require(pixels.size() == 256U && pixels[0] == kFirstPixel && pixels[255] == kFirstPixel,
                "first ReadWrite publication changed the fixture pixels");
    }
    // Offer the broker-visible backing without a materializer (no copy).
    const auto offer = accepted.session->offerFrame(first, {&kOfferRoute, 1U});
    first = {}; // Let the peer's reader/writer leases determine when the single credit returns.
    require(offer.enqueued() && offer.offerId != 0U, "ReadWrite host could not offer the existing backing");
    require(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return frames[1].isValid() && releaseCount != 0U;
    }, 7s), "ReadWrite host missed the offer release or the second publication");
    {
        std::lock_guard<std::mutex> lock(mutex);
        require(releaseCount == 1U && releasedOffer == offer.offerId, "targeted reader lease was not released exactly once");
        require(frames[1].images().size() == 1U, "second ReadWrite publication must contain one image");
        const auto& pixels = frames[1].images()[0].payload.pixels;
        require(pixels.size() == 256U && pixels[0] == kSecondPixel && pixels[255] == kSecondPixel,
                "second ReadWrite publication changed the fixture pixels");
        const auto secondBacking = broker.identifyLocalView(*pixels.allocation().get());
        require(secondBacking.hasValue() && secondBacking.value().allocationId == firstBacking.value().allocationId
                    && secondBacking.value().generation == firstBacking.value().generation + 1U,
                "the sole released backing was not regranted at the next generation");
        frames[1] = {};
    }
    require(child.waitForSuccess(), "ReadWrite child failed or did not exit after Goodbye");
    require(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return end == GraphicsSessionEndReason::CleanGoodbye;
    }), "ReadWrite epoch did not end cleanly");
    require(await([&] { return accepted.session->liveOffers() == 0U && broker.totalGrantedCredits() == 0U
                            && broker.quarantinedBackingCount() == 0U && engine.stats().publishedBytes == 0U; }),
            "ReadWrite session leaked an offer, a credit or a backing");
}
}

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[2]) == "hold") return peer(argv[1]);
        if (argc == 3 && std::string_view(argv[2]) == "read-write-peer") return readWritePeer(argv[1]);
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
            std::cout << "Native FramePlane ReadWrite peer released its read-only offer and reused its writer credit\n";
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
