#include "TestHangLimit.h"
#include "framebridge/GraphicsFrameBridge.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace bridge = GraphicsFrameBridge;
using namespace std::chrono_literals;

namespace
{
constexpr bridge::WriterClass kClass{256U, 64U, 1U};
constexpr std::uint64_t kPeer = 9U;
constexpr std::uint8_t kRoute = 0x67U;
constexpr std::uint8_t kFirst = 0x39U;
constexpr std::uint8_t kSecond = 0xa4U;
constexpr bridge::WriterClass kTransactionClass{kClass.bytes, kClass.alignment, 2U};
constexpr std::array<std::uint8_t, 4> kWriterCorrelation{0x21U, 0x00U, 0xfaU, 0x42U};
constexpr std::array<std::uint8_t, 5> kTransactionCorrelation{0x7eU, 0x88U, 0x00U, 0x04U, 0xacU};

template<std::size_t Size>
bridge::ByteView viewOf(const std::array<std::uint8_t, Size>& bytes) noexcept
{
    return {bytes.data(), bytes.size()};
}

template<std::size_t Size>
bool matches(bridge::ByteView view, const std::array<std::uint8_t, Size>& bytes) noexcept
{
    return view.data && view.size == bytes.size() && std::equal(bytes.begin(), bytes.end(), view.data);
}

void check(bool ok, const std::string& error)
{
    if (!ok) throw std::runtime_error(error);
}

template<class Predicate>
bool await(Predicate isReady)
{
    const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
    do {
        if (isReady()) return true;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return isReady();
}

class Child final
{
public:
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child()
    {
#ifdef _WIN32
        if (process) {
            TerminateProcess(process, 7);
            WaitForSingleObject(process, graphics_test::hangLimitMs);
            CloseHandle(process);
        }
#else
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            int status = 0;
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
#endif
    }

    std::uint64_t start(const std::filesystem::path& executable, const bridge::Launch& launch, const char* mode)
    {
#ifdef _WIN32
        // The path is an executable filename, never a directory ending in a backslash.
        // The platform-generated token and our literal mode contain no quotes.
        check(launch.childToken.find('"') == std::string::npos, "invalid fixture launch token");
        std::wstring command = L"\"" + executable.native() + L"\" \""
            + std::wstring(launch.childToken.begin(), launch.childToken.end()) + L"\" "
            + std::wstring(mode, mode + std::char_traits<char>::length(mode));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        check(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                             &startup, &info) != FALSE, "could not launch test child");
        process = info.hProcess;
        CloseHandle(info.hThread);
        return info.dwProcessId;
#else
        pid = ::fork();
        if (pid == 0) {
            if (launch.childSetup) launch.childSetup();
            ::execl(executable.c_str(), executable.c_str(), launch.childToken.c_str(), mode, nullptr);
            _exit(127);
        }
        check(pid > 0, "could not launch test child");
        return static_cast<std::uint64_t>(pid);
#endif
    }

    bool waitForSuccess()
    {
#ifdef _WIN32
        if (WaitForSingleObject(process, graphics_test::hangLimitMs) != WAIT_OBJECT_0) return false;
        DWORD code = 0;
        const bool ok = GetExitCodeProcess(process, &code) && code == 0;
        CloseHandle(process);
        process = nullptr;
        return ok;
#else
        int status = 0;
        pid_t result = 0;
        if (!await([&] {
                do { result = ::waitpid(pid, &status, WNOHANG); } while (result < 0 && errno == EINTR);
                return result != 0;
            })) return false;
        const bool ok = result == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        pid = -1;
        return ok;
#endif
    }

private:
#ifdef _WIN32
    HANDLE process = nullptr;
#else
    pid_t pid = -1;
#endif
};

std::filesystem::path ownExecutable(const char* argv0)
{
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    check(size != 0U && size < path.size(), "cannot identify test executable");
    path.resize(size);
    return path;
#else
    return std::filesystem::absolute(argv0);
#endif
}

void pixelsEqual(const GraphicsFrame& frame, std::uint8_t pixel)
{
    check(frame.isValid() && frame.images().size() == 1U, "expected one FrameBridge image");
    const auto& pixels = frame.images()[0].payload.pixels;
    check(pixels.size() == kClass.bytes
              && std::all_of(pixels.begin(), pixels.end(), [pixel](auto value) { return pixel == value; }),
          "FrameBridge lost or changed pixels");
}

GraphicsFrame makeFrame(bridge::Peer& peer, std::uint8_t pixel)
{
    auto context = peer.tryBeginFrame(kClass.bytes);
    check(context.hasValue(), "FrameBridge peer could not reserve its granted context");
    GraphicsFrameAssembler builder(context.value());
    auto backing = builder.reserve<std::uint8_t>(kClass.bytes, kClass.alignment);
    check(backing.hasValue(), "FrameBridge peer could not reserve its granted memory");
    std::fill(backing.value().begin(), backing.value().end(), pixel);
    GraphicsImage image;
    image.pixels = builder.seal(std::move(backing).value());
    image.width = static_cast<int>(kClass.bytes);
    image.height = 1;
    image.stride = image.width;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addImage("sample", std::move(image));
    auto frame = std::move(builder).publish();
    check(frame.hasValue(), "FrameBridge peer could not publish its image builder");
    return std::move(frame).value();
}

int runChild(const char* token, std::uint8_t pixel)
{
    std::mutex mutex;
    GraphicsFrame offered;
    bool badOffer = false;
    std::atomic<bool> ended{false};
    bridge::PeerCallbacks callbacks;
    callbacks.onOffer = [&](bridge::FrameView view) {
        std::lock_guard<std::mutex> lock(mutex);
        if (view.count != 1U || view.correlation.size != 1U || view.correlation.data[0] != kRoute
            || offered.isValid()) badOffer = true;
        else offered = view.frames[0];
    };
    callbacks.onEnded = [&] { ended.store(true, std::memory_order_release); };
    std::string error;
    auto peer = bridge::Peer::connect(token, bridge::Role::ReadWrite, std::move(callbacks), &error);
    check(bool(peer), "FrameBridge peer connect failed: " + error);
    check(peer->waitForCredit(kClass, std::chrono::steady_clock::now() + graphics_test::hangLimit),
          "FrameBridge peer did not receive one writer credit");
    auto sent = makeFrame(*peer, pixel);
    check(peer->publish(sent), "FrameBridge publication was not enqueued");
    check(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return badOffer || offered.isValid();
    }), "FrameBridge peer did not get its targeted offer");
    {
        std::lock_guard<std::mutex> lock(mutex);
        check(!badOffer, "FrameBridge peer received the wrong offer");
        pixelsEqual(offered, pixel);
        const auto& read = offered.images()[0].payload.pixels;
        const auto& write = sent.images()[0].payload.pixels;
        check(read.data() != write.data() && peer->mayBorrow(read.allocation(), read.data(), read.size()),
              "FrameBridge offer was not a distinct authorized read view");
        offered = {};
    }
    sent = {};
    const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
    // Bounded explicit demand keeps this separate from any automatic wake promise.
    while (!peer->waitForCredit(kClass, std::min(deadline, std::chrono::steady_clock::now() + 250ms))) {
        check(std::chrono::steady_clock::now() < deadline && peer->requestCredit(kClass),
              "FrameBridge writer could not refill after dropping the producer handle and first frame");
    }
    auto next = makeFrame(*peer, static_cast<std::uint8_t>(pixel + 1U));
    check(peer->publish(next), "FrameBridge replacement publication was not enqueued");
    next = {};
    peer->goodbye();
    check(await([&] { return ended.load(std::memory_order_acquire); }), "FrameBridge peer did not complete Goodbye");
    return 0;
}

int runParent(const std::filesystem::path& executable)
{
    struct Events
    {
        std::mutex mutex;
        GraphicsFrame frame;
        std::uint64_t frameEpoch = 0U;
        std::size_t publications = 0U;
        std::size_t releases = 0U;
        std::uint64_t releasedOffer = 0U;
        std::uint64_t offerEpoch = 0U;
        std::optional<bridge::SessionEvent> ended;
        bool malformed = false;
    } events;
    bridge::HostCallbacks callbacks;
    callbacks.onPublication = [&](auto id, auto epoch, bridge::FrameView view) {
        std::lock_guard<std::mutex> lock(events.mutex);
        if (id != kPeer || view.count != 1U || events.publications >= 2U || events.frame.isValid())
            events.malformed = true;
        else {
            events.frame = view.frames[0];
            events.frameEpoch = epoch;
            ++events.publications;
        }
    };
    callbacks.onOfferReleased = [&](auto id, auto epoch, auto offer) {
        std::lock_guard<std::mutex> lock(events.mutex);
        if (id != kPeer) events.malformed = true;
        events.releasedOffer = offer;
        events.offerEpoch = epoch;
        ++events.releases;
    };
    callbacks.onSessionEvent = [&](bridge::SessionEvent event) {
        if (event.kind != bridge::SessionEvent::Kind::Ended) return;
        std::lock_guard<std::mutex> lock(events.mutex);
        events.ended = event;
    };
    std::string error;
    check(!bridge::Host::createStandalone(0U, {}, &error), "FrameBridge accepted an unspecified fixed budget");
    auto host = bridge::Host::createStandalone(kClass.bytes, std::move(callbacks), &error);
    check(bool(host), "FrameBridge could not create an owned host: " + error);
    auto producer = host->registerProducer("framebridge-fixture", kClass.bytes, &error);
    check(bool(producer), "FrameBridge could not register its producer: " + error);
    {
        auto other = bridge::Host::createStandalone(kClass.bytes, {}, &error);
        check(bool(other), "FrameBridge could not create separate test owner");
        check(!other->inviteReadWrite(kPeer, *producer, kClass, &error), "FrameBridge accepted another host's producer");
    }

    const auto round = [&](const char* mode, std::uint8_t pixel, bool dropProducer) {
        {
            std::lock_guard<std::mutex> lock(events.mutex);
            events.publications = 0U;
            events.releases = 0U;
            events.ended.reset();
        }
        auto invitation = host->inviteReadWrite(kPeer, *producer, kClass, &error);
        check(bool(invitation), "FrameBridge invite failed: " + error);
        auto launch = invitation->prepareChild(&error);
        check(bool(launch), "FrameBridge prepare-child failed: " + error);
        Child child;
        const auto pid = child.start(executable, *launch, mode);
        auto session = host->accept(std::move(*invitation), pid, 5000, &error);
        check(bool(session) && session->peerId() == kPeer && session->epoch() != 0U, "FrameBridge accept failed: " + error);
        const auto takePublication = [&](std::size_t expected) {
            check(await([&] {
                std::lock_guard<std::mutex> lock(events.mutex);
                return events.malformed || events.publications == expected;
            }), "FrameBridge host did not receive the expected child frame");
            std::lock_guard<std::mutex> lock(events.mutex);
            check(!events.malformed && events.frameEpoch == session->epoch(), "FrameBridge delivered a frame for the wrong peer");
            return std::exchange(events.frame, {});
        };
        auto first = takePublication(1U);
        pixelsEqual(first, pixel);
        // The initial writer credit is known to work. The accepted session
        // must still admit a real refill after its producer handle is gone.
        if (dropProducer) producer.reset();
        const auto offer = session->offer(first, {&kRoute, 1U});
        first = {};
        check(offer.status == bridge::OfferStatus::Enqueued && offer.id != 0U, "FrameBridge host could not offer the child frame");
        auto frame = takePublication(2U);
        const auto refilledPixel = static_cast<std::uint8_t>(pixel + 1U);
        pixelsEqual(frame, refilledPixel);
        check(child.waitForSuccess(), "FrameBridge child failed or did not exit");
        check(await([&] {
            std::lock_guard<std::mutex> lock(events.mutex);
            return events.ended.has_value();
        }), "FrameBridge host did not record the ended session");
        {
            std::lock_guard<std::mutex> lock(events.mutex);
            check(!events.malformed && events.ended->peerId == kPeer && events.ended->epoch == session->epoch()
                      && events.ended->cleanGoodbye && events.releases == 1U && events.offerEpoch == session->epoch()
                      && events.releasedOffer == offer.id && session->liveOffers() == 0U,
                  "FrameBridge lost or misattributed the exact release or clean shutdown");
        }
        pixelsEqual(frame, refilledPixel);
        return std::make_pair(session->epoch(), std::move(frame));
    };
    auto first = round("first", kFirst, false);
    first.second = {}; // The only backing cannot be charged to another live frame.
    auto second = round("second", kSecond, true);
    check(first.first != second.first, "FrameBridge reused the old peer epoch");
    check(!producer, "the test did not drop the producer handle");
    host.reset();
    pixelsEqual(second.second, static_cast<std::uint8_t>(kSecond + 1U));
    std::cout << "FrameBridge delivered a read-only offer, released its credit, "
                 "and reconnected the same peer with retained pixels\n";
    return 0;
}
int runTransactionChild(const char* token)
{
    std::mutex mutex;
    GraphicsFrame offered;
    bool badOffer = false;
    std::atomic<bool> ended{false};
    bridge::PeerCallbacks callbacks;
    callbacks.onOffer = [&](bridge::FrameView view) {
        std::lock_guard<std::mutex> lock(mutex);
        if (view.count != 1U || !matches(view.correlation, kWriterCorrelation) || offered.isValid())
            badOffer = true;
        else
            offered = view.frames[0];
    };
    callbacks.onEnded = [&] { ended.store(true, std::memory_order_release); };
    std::string error;
    auto peer = bridge::Peer::connect(token, bridge::Role::ReadWrite, std::move(callbacks), &error);
    check(bool(peer), "transaction child connect failed: " + error);
    const auto reserve = [&](std::uint8_t pixel) {
        check(peer->waitForCredit(kTransactionClass, std::chrono::steady_clock::now() + graphics_test::hangLimit),
              "transaction child could not reserve credit");
        return makeFrame(*peer, pixel);
    };
    auto sent = reserve(kFirst);
    check(peer->publishRouted(sent, viewOf(kWriterCorrelation)) == bridge::PublishStatus::Enqueued,
          "routed writer publication was not enqueued");
    auto next = reserve(kSecond);
    check(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return offered.isValid() || badOffer;
    }), "transaction child did not receive a read-only frame");
    GraphicsFrame borrowed;
    {
        std::lock_guard<std::mutex> lock(mutex);
        check(!badOffer, "transaction child received the wrong offer");
        borrowed = std::exchange(offered, {});
    }
    pixelsEqual(borrowed, kFirst);
    const auto& input = borrowed.images()[0].payload.pixels;
    check(peer->mayBorrow(input.allocation(), input.data(), input.size()), "transaction lost its authorized input");

    // Each refusal precedes a valid submission of the very same writer frame.
    const GraphicsFrame* invalid[]{&next, nullptr};
    check(peer->publishTransaction(invalid, 2U, viewOf(kTransactionCorrelation)) == bridge::PublishStatus::InvalidBatch,
          "partial batch was not refused");
    const GraphicsFrame* batch[]{&borrowed, &next};
    check(peer->publishTransaction(batch, 2U, {nullptr, 1U}) == bridge::PublishStatus::InvalidCorrelation,
          "missing correlation storage was not refused");
    std::array<std::uint8_t, 4097> oversized{};
    check(peer->publishTransaction(batch, 2U, viewOf(oversized)) == bridge::PublishStatus::CorrelationTooLarge,
          "oversized correlation was not refused");
    check(peer->publishTransaction(batch, 2U, viewOf(kTransactionCorrelation)) == bridge::PublishStatus::Enqueued,
          "mixed transaction was not enqueued after the refusals");
    borrowed = {};
    sent = {};
    next = {};
    peer->goodbye();
    check(await([&] { return ended.load(std::memory_order_acquire); }), "transaction child did not complete Goodbye");
    return 0;
}

int runTransactionParent(const std::filesystem::path& executable)
{
    std::mutex mutex;
    GraphicsFrame first;
    std::array<GraphicsFrame, 2> batch;
    std::uint64_t observedEpoch = 0U;
    std::size_t publications = 0U;
    std::optional<bridge::SessionEvent> ended;
    bool malformed = false;
    bridge::HostCallbacks callbacks;
    callbacks.onPublication = [&](auto id, auto epoch, bridge::FrameView view) {
        std::lock_guard<std::mutex> lock(mutex);
        ++publications;
        if (id != kPeer || !view.frames || (observedEpoch != 0U && observedEpoch != epoch)) {
            malformed = true;
        } else if (publications == 1U && view.count == 1U && matches(view.correlation, kWriterCorrelation)) {
            first = view.frames[0];
        } else if (publications == 2U && view.count == 2U && matches(view.correlation, kTransactionCorrelation)) {
            batch = {view.frames[0], view.frames[1]};
        } else {
            malformed = true;
        }
        observedEpoch = epoch;
    };
    callbacks.onSessionEvent = [&](bridge::SessionEvent event) {
        if (event.kind != bridge::SessionEvent::Kind::Ended) return;
        std::lock_guard<std::mutex> lock(mutex);
        ended = event;
    };
    const auto budget = kTransactionClass.bytes * kTransactionClass.slots;
    std::string error;
    auto host = bridge::Host::createStandalone(budget, std::move(callbacks), &error);
    check(bool(host), "transaction host start failed: " + error);
    auto producer = host->registerProducer("framebridge-transaction", budget, &error);
    check(bool(producer), "transaction host registration failed: " + error);
    auto invite = host->inviteReadWrite(kPeer, *producer, kTransactionClass, &error);
    check(bool(invite), "transaction invite failed: " + error);
    auto launch = invite->prepareChild(&error);
    check(bool(launch), "transaction prepare-child failed: " + error);
    Child child;
    auto session = host->accept(std::move(*invite), child.start(executable, *launch, "transaction"), 5000, &error);
    check(bool(session), "transaction accept failed: " + error);
    check(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return malformed || first.isValid();
    }), "host did not receive the routed writer publication");
    GraphicsFrame retainedInput;
    {
        std::lock_guard<std::mutex> lock(mutex);
        check(!malformed && observedEpoch == session->epoch(), "unexpected routed publication or epoch");
        retainedInput = first;
    }
    const auto offer = session->offer(retainedInput, viewOf(kWriterCorrelation));
    check(offer.status == bridge::OfferStatus::Enqueued && offer.id != 0U, "host could not enqueue the targeted offer");
    check(child.waitForSuccess(), "transaction child failed or did not exit");
    check(await([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return ended.has_value();
    }), "host did not observe the transaction child end");
    {
        std::lock_guard<std::mutex> lock(mutex);
        check(!malformed && publications == 2U && observedEpoch == session->epoch(),
              "host did not receive one ordered mixed batch with its exact opaque correlation");
        check(ended->cleanGoodbye && ended->peerId == kPeer && ended->epoch == session->epoch()
                  && session->liveOffers() == 0U, "transaction child did not release its offer and close cleanly");
    }
    session.reset();
    producer.reset();
    host.reset(); // Joins callbacks. Only captured frame roots may now retain either backing.
    pixelsEqual(retainedInput, kFirst);
    pixelsEqual(batch[0], kFirst);
    pixelsEqual(batch[1], kSecond);
    check(batch[0].images()[0].payload.pixels.data() == retainedInput.images()[0].payload.pixels.data(),
          "transaction input was copied instead of retaining the original backing");
    std::cout << "FrameBridge received one routed writer and one atomic mixed batch; "
                 "both backings survived child and host exit\n";
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string(argv[2]) == "first") return runChild(argv[1], kFirst);
        if (argc == 3 && std::string(argv[2]) == "second") return runChild(argv[1], kSecond);
        if (argc == 3 && std::string(argv[2]) == "transaction") return runTransactionChild(argv[1]);
        if (argc == 2 && std::string(argv[1]) == "--transaction")
            return runTransactionParent(ownExecutable(argv[0]));
        check(argc == 1, "usage: GraphicsEngineFrameBridgeTests [--transaction]");
        return runParent(ownExecutable(argv[0]));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
