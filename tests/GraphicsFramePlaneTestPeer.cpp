// Minimal peer process for the frame-plane tests: connects with the invitation text it is given and plays the role
// the second argument names. Every report line goes to stdout and is flushed, so the test can synchronize on it.
//
// Producer modes (connect as a producer, publish one frame, then end in the way the mode names):
//   GraphicsFramePlaneTestPeer <token> hold            prints PUBLISHED and waits for stdin to close
//   GraphicsFramePlaneTestPeer <token> abandon         closes the channel without Goodbye and keeps running until killed
//   GraphicsFramePlaneTestPeer <token> goodbye         drops its frame, says Goodbye and exits with code 0
//   GraphicsFramePlaneTestPeer <token> goodbye-bayer127mp   same handshake with one 13376x9528 BayerRG8 grant
//   GraphicsFramePlaneTestPeer <token> crash           exits with code 9 at once, without Goodbye or cleanup
//   GraphicsFramePlaneTestPeer <token> foreign-pid     sends a Hello with another process id and expects the refusal
//
// Streaming producer:
//   GraphicsFramePlaneTestPeer <token> producer-stream <count>
//       publishes <count> frames filled with 1..<count> one after another, waiting (bounded) for a credit whenever the
//       wallet is empty. Prints PUBLISHED <n> after each Sent, DONE after the last and then waits for stdin to close.
//   GraphicsFramePlaneTestPeer <token> producer-step
//       waits for the initial credit and prints READY, then reads "PUBLISH <n>" commands from stdin (one per line),
//       publishing one frame per command and printing "PUBLISHED <n>" until "QUIT" or EOF.
//
// Reader modes (print READY once connected, then one report line per event):
//   GraphicsFramePlaneTestPeer <token> reader-hold     prints FRAME <first> <last> <generation> per frame and holds the latest
//   GraphicsFramePlaneTestPeer <token> reader-report   as reader-hold, and prints ENDED <reason> <protocol error> when its session ends
//   GraphicsFramePlaneTestPeer <token> reader-stall    as reader-report, but stops reading inside the first frame callback until stdin closes
//   GraphicsFramePlaneTestPeer <token> reader-fault    writes to the frame it receives; the read-only mapping must terminate it
//
// Bidirectional peer (connects once as ReadWrite: writer grants and reader leases on one session):
//   GraphicsFramePlaneTestPeer <token> dual-fault
//       publishes one frame, waits for the host to offer that same frame back, prints what both mappings show, writes
//       through its own writable mapping (must work), then writes through the offered read-only mapping, which the OS
//       must refuse by terminating the process. Prints FAULT-MISSED and exits with code 7 if the write went through.
//   GraphicsFramePlaneTestPeer <token> worker-single
//   GraphicsFramePlaneTestPeer <readerToken> worker-paired <producerToken>
//       the same worker scenario over one ReadWrite session or over a Reader session plus a Producer session: every frame
//       offered to it is answered with one output frame (first byte + 1) published on its writer credits, then released.
//       Prints READY, then reads "REPORT <stage>" lines from stdin (printing one RESOURCES line each) until "QUIT".
//
// Offer probe (a ReadWrite peer that holds every frame the host offers it and reports how its views were bound):
//   GraphicsFramePlaneTestPeer <token> offer-probe
//       prints READY, then for each offered frame one line
//         OFFER <n> corr=<size>:<first up to 8 route bytes in hex> images=<k> p=<first byte of each image, hex, comma separated>
//               map=<address of the first image> domain=<1 when the view carries this session's domain> prov=<kind>:<lease>:<generation>
//               auth=<GraphicsBorrowCheck of each image span, comma separated> gap=<check of 8 bytes right after the first image>
//               across=<check of the span from the first image's start to the last image's end>
//       and reads "RELEASE <n>" (drops frame n, prints RELEASED <n>), "STATS" (prints STATS mapped=<n>) and "QUIT" from stdin.
//
// Transaction worker (a ReadWrite peer that publishes publication transactions on command):
//   GraphicsFramePlaneTestPeer <token> txn-worker
//       prints READY, then HELD <n> for every frame the host offers it, and reads from stdin
//         PASS <n> <hex byte>   publishes held frame n as a reference-only transaction with that one route byte
//         MIX <n> <fill>        publishes a new frame: the first image of held frame n as it is plus one new image of <fill>
//         PUBLISH <fill>        publishes one new frame as a plain writer batch and keeps it as published frame k
//         PUBREF <k>            publishes a transaction that references the first image of published frame k again
//         STORM <n> <count>     publishes <count> MIX transactions of held frame n back to back, waiting for credit between them
//         DROP <n>              drops held frame n
//         QUIT
//       Every publication prints TXN <kind> <GraphicsPublishResult as an integer> (0 is Sent); STORM prints STORM-DONE <sent> <failed>.
//
// Raw reader (speaks the protocol itself so it can reach the descriptor a reader peer keeps private):
//   GraphicsFramePlaneTestPeer <token> reader-write-map
//       receives its read-only region descriptor and the Frame that names it, maps the descriptor read-only as a control,
//       then requests a writable mapping of it through the operating system and through SharedRegion. Prints one
//       key=value line per attempt and DONE, then waits for stdin to close.

#include "TestHangLimit.h"
#include "FramePlaneProcessResources.h"
#include "FramePlaneTestSupport.h"
#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include "ipc/NativeIpcChannel.h"
#include "ipc/NativeSharedRegion.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace GraphicsFramePlane;

namespace {

std::uint64_t selfProcessId() noexcept
{
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

/** Prints this process's open handles, mapped views and threads, so a test can compare topologies by their OS cost. */
void printResources(const char* const stage)
{
    const FramePlaneTest::ProcessResources resources = FramePlaneTest::processResources();
    if (resources.viewsKnown) {
        std::printf("RESOURCES stage=%s handles=%zu views=%zu threads=%zu\n", stage, resources.handles, resources.views, resources.threads);
    } else {
        std::printf("RESOURCES stage=%s descriptors=%zu\n", stage, resources.handles);
    }
    std::fflush(stdout);
}

/** The page protection the OS reports for the view that contains @p address (Windows), or 0. */
unsigned long viewProtection(const void* const address)
{
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(address, &info, sizeof(info)) == 0U ? 0UL : static_cast<unsigned long>(info.Protect);
#else
    (void)address;
    return 0UL;
#endif
}

bool waitFor(const std::function<bool()>& predicate, const int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

int runDualFault(const std::string& token)
{
    std::mutex mutex;
    GraphicsFrame offered;
    bool gotOffer = false;
    GraphicsPeerOptions options;
    options.onFrame = [&](GraphicsFrameBatchView batch) {
        std::lock_guard<std::mutex> lock(mutex);
        offered = batch[0];
        gotOffer = true;
    };
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::ReadWrite, std::move(options));
    if (!connected) return 3;
    GraphicsFramePlanePeerSession& session = *connected.session;
    if (!waitFor([&] { return session.availableCredits() > 0U; }, graphics_test::hangLimitMs)) return 4;
    printResources("connected");

    GraphicsFrame own = FramePlaneTest::makeFilledImageFrame(*session.context(), 0x5AU);
    if (!own.isValid() || session.publish(own) != GraphicsPublishResult::Sent) return 5;
    if (!waitFor([&] { return session.stats().frames >= 1U; }, graphics_test::hangLimitMs)) return 6;
    std::puts("PUBLISHED");
    std::fflush(stdout);

    if (!waitFor([&] { std::lock_guard<std::mutex> lock(mutex); return gotOffer; }, graphics_test::hangLimitMs)) return 8;
    GraphicsFrame readFrame;
    {
        std::lock_guard<std::mutex> lock(mutex);
        readFrame = offered;
    }
    const auto& readPixels = readFrame.images()[0].payload.pixels;
    const auto& ownPixels = own.images()[0].payload.pixels;
    std::printf("OFFERED first=%u own=%u distinct=%d generationRead=%u generationOwn=%u protectionRead=%lu protectionOwn=%lu\n",
        unsigned(readPixels[0]), unsigned(ownPixels[0]), readPixels.data() != ownPixels.data() ? 1 : 0,
        unsigned(readPixels.allocation()->generation()), unsigned(ownPixels.allocation()->generation()),
        viewProtection(readPixels.data()), viewProtection(ownPixels.data()));
    std::printf("MAPPED backings=%zu\n", session.stats().mappedBackings);
    printResources("after-offer");

    // Control: the writable mapping accepts the store, and the read-only view of the same bytes sees it.
    volatile auto* writable = const_cast<volatile std::uint8_t*>(ownPixels.data());
    writable[1] = 0x5BU;
    std::printf("OWN-WRITE-OK readerSees=%u\n", unsigned(readPixels[1]));
    std::fflush(stdout);

    // The same store through the offered read-only mapping: the OS must terminate the process.
    volatile auto* readOnly = const_cast<volatile std::uint8_t*>(readPixels.data());
    readOnly[2] = 0x12U;
    std::puts("FAULT-MISSED");
    std::fflush(stdout);
    std::_Exit(7);
}

/** Answers every offered frame with one output frame, over one ReadWrite session or a Reader plus a Producer session. */
int runWorker(const std::string& readToken, const std::string* const produceToken)
{
    const bool paired = produceToken != nullptr;
    std::atomic<std::uint64_t> answered{0};
    std::atomic<std::uint64_t> noCredit{0};
    std::atomic<GraphicsFramePlanePeerSession*> producing{nullptr};
    GraphicsPeerOptions options;
    options.onFrame = [&](GraphicsFrameBatchView batch) {
        GraphicsFramePlanePeerSession* const writer = producing.load(std::memory_order_acquire);
        if (writer == nullptr) return;
        const std::uint8_t next = static_cast<std::uint8_t>(batch[0].images()[0].payload.pixels[0] + 1U);
        GraphicsFrame output = FramePlaneTest::makeFilledImageFrame(*writer->context(), next);
        if (!output.isValid() || writer->publish(output) != GraphicsPublishResult::Sent) {
            noCredit.fetch_add(1U, std::memory_order_relaxed);
            return;
        }
        answered.fetch_add(1U, std::memory_order_relaxed);
    };
    auto first = GraphicsFramePlanePeer::connect(
        readToken, paired ? GraphicsPeerRole::Reader : GraphicsPeerRole::ReadWrite, std::move(options));
    if (!first) return 3;
    GraphicsPeerConnectResult second;
    GraphicsFramePlanePeerSession* writer = first.session.get();
    if (paired) {
        second = GraphicsFramePlanePeer::connect(*produceToken, GraphicsPeerRole::Producer);
        if (!second) return 3;
        writer = second.session.get();
    }
    if (!waitFor([&] { return writer->availableCredits() > 0U; }, graphics_test::hangLimitMs)) return 4;
    producing.store(writer, std::memory_order_release);
    std::puts("READY");
    std::fflush(stdout);

    char line[128];
    while (std::fgets(line, sizeof(line), stdin) != nullptr) {
        std::size_t length = std::strlen(line);
        while (length > 0U && (line[length - 1U] == '\n' || line[length - 1U] == '\r')) line[--length] = '\0';
        if (std::strcmp(line, "QUIT") == 0) break;
        if (std::strncmp(line, "REPORT ", 7) == 0) {
            printResources(line + 7);
            std::printf("COUNTS stage=%s answered=%llu noCredit=%llu mapped=%zu\n", line + 7,
                static_cast<unsigned long long>(answered.load()), static_cast<unsigned long long>(noCredit.load()),
                first.session->stats().mappedBackings + (paired ? second.session->stats().mappedBackings : 0U));
            std::fflush(stdout);
        }
    }
    producing.store(nullptr, std::memory_order_release);
    return 0;
}

/** Connects as a raw reader (no GraphicsFramePlanePeer) and returns the channel after the Welcome, or an exit code. */
int connectRawReader(const std::string& token, std::unique_ptr<Ipc::native::IpcChannel>* channelOut)
{
    std::string endpoint, error;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!decodeInvitationToken(token, &endpoint, &nonce, &error)) return 10;
    auto channel = Ipc::native::IpcChannel::connectChild(endpoint, &error);
    if (!channel) return 11;
    HelloMessage hello;
    hello.role = GraphicsPeerRole::Reader;
    hello.nonce = nonce;
    hello.osProcessId = selfProcessId();
    if (!channel->send(encodeHello(hello), &error)) return 12;
    Ipc::native::IpcChannel::Message reply;
    if (channel->receive(&reply, graphics_test::hangLimitMs, &error) != Ipc::native::IpcChannel::ReceiveStatus::Message) return 13;
    WelcomeMessage welcome;
    if (!decodeWelcome(reply.payload, &welcome) || !welcome.classes.empty()) return 14;
    *channelOut = std::move(channel);
    return 0;
}

int runOfferProbe(const std::string& token)
{
    std::mutex mutex;
    std::vector<GraphicsFrame> held;
    std::atomic<GraphicsFramePlanePeerSession*> sessionPtr{nullptr};
    GraphicsPeerOptions options;
    options.onFrame = [&](GraphicsFrameBatchView batch) {
        waitFor([&] { return sessionPtr.load() != nullptr; }, graphics_test::hangLimitMs);
        GraphicsFramePlanePeerSession* const session = sessionPtr.load();
        if (session == nullptr) return;
        const auto route = batch.routeBytes();
        for (const GraphicsFrame& frame : batch) {
            std::lock_guard<std::mutex> lock(mutex);
            const std::size_t index = held.size();
            held.push_back(frame);
            std::string routeHex;
            for (std::size_t i = 0; i < route.size() && i < 8U; ++i) {
                char hex[4];
                std::snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(route[i]));
                routeHex += hex;
            }
            const auto images = frame.images();
            std::string firstBytes;
            std::string checks;
            for (std::size_t i = 0; i < images.size(); ++i) {
                const auto& pixels = images[i].payload.pixels;
                char buffer[16];
                std::snprintf(buffer, sizeof(buffer), "%s%02x", i == 0U ? "" : ",", static_cast<unsigned>(pixels[0]));
                firstBytes += buffer;
                std::snprintf(buffer, sizeof(buffer), "%s%d", i == 0U ? "" : ",",
                    static_cast<int>(session->checkBorrowedSpan(pixels.allocation(), pixels.data(), pixels.size())));
                checks += buffer;
            }
            const auto& first = images[0].payload.pixels;
            const auto& last = images[images.size() - 1U].payload.pixels;
            const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(first.allocation().get());
            const GraphicsSharedProvenance provenance = shared != nullptr ? shared->provenance() : GraphicsSharedProvenance{};
            const int gap = static_cast<int>(session->checkBorrowedSpan(first.allocation(), first.data() + first.size(), 8U));
            const std::size_t spanBytes = static_cast<std::size_t>((last.data() + last.size()) - first.data());
            const int across = static_cast<int>(session->checkBorrowedSpan(first.allocation(), first.data(), spanBytes));
            std::printf("OFFER %zu corr=%zu:%s images=%zu p=%s map=%p domain=%d prov=%d:%llu:%u auth=%s gap=%d across=%d\n",
                index, route.size(), routeHex.c_str(), images.size(), firstBytes.c_str(),
                static_cast<const void*>(first.data()), first.allocation()->domainId() == session->domainId() ? 1 : 0,
                static_cast<int>(provenance.kind), static_cast<unsigned long long>(provenance.leaseId),
                static_cast<unsigned>(provenance.generation), checks.c_str(), gap, across);
            std::fflush(stdout);
        }
    };
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::ReadWrite, std::move(options));
    if (!connected) return 3;
    sessionPtr.store(connected.session.get());
    std::puts("READY");
    std::fflush(stdout);
    char line[256];
    while (std::fgets(line, sizeof(line), stdin) != nullptr) {
        unsigned index = 0;
        if (std::strncmp(line, "QUIT", 4) == 0) break;
        if (std::sscanf(line, "RELEASE %u", &index) == 1) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (index < held.size()) held[index] = {};
            }
            std::printf("RELEASED %u\n", index);
            std::fflush(stdout);
        } else if (std::strncmp(line, "STATS", 5) == 0) {
            std::printf("STATS mapped=%zu\n", connected.session->stats().mappedBackings);
            std::fflush(stdout);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        held.clear();
    }
    return 0;
}

int runTxnWorker(const std::string& token)
{
    std::mutex mutex;
    std::vector<GraphicsFrame> held;
    std::vector<GraphicsFrame> published;
    GraphicsPeerOptions options;
    options.onFrame = [&](GraphicsFrameBatchView batch) {
        for (const GraphicsFrame& frame : batch) {
            std::lock_guard<std::mutex> lock(mutex);
            held.push_back(frame);
            std::printf("HELD %zu\n", held.size() - 1U);
            std::fflush(stdout);
        }
    };
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::ReadWrite, std::move(options));
    if (!connected) return 3;
    GraphicsFramePlanePeerSession& session = *connected.session;
    std::puts("READY");
    std::fflush(stdout);

    const auto publishOne = [&](const char* const kind, const GraphicsFrame& frame, const std::uint8_t route) {
        const GraphicsFrame* const frames[] = {&frame};
        const std::uint8_t routeBytes[] = {route};
        const GraphicsPublishResult result = session.publishTransaction(
            Span<const GraphicsFrame* const>(frames, 1U), Span<const std::uint8_t>(routeBytes, 1U));
        std::printf("TXN %s %d\n", kind, static_cast<int>(result));
        std::fflush(stdout);
        return result;
    };
    const auto mixFrame = [&](const unsigned index, const int fill) {
        GraphicsSpan<std::uint8_t> input;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (index >= held.size()) return GraphicsFrame{};
            input = held[index].images()[0].payload.pixels;
        }
        return FramePlaneTest::makeReferencingFrame(*session.context(), {input}, fill);
    };

    char line[256];
    while (std::fgets(line, sizeof(line), stdin) != nullptr) {
        unsigned index = 0;
        unsigned value = 0;
        unsigned count = 0;
        if (std::strncmp(line, "QUIT", 4) == 0) break;
        if (std::sscanf(line, "PASS %u %x", &index, &value) == 2) {
            GraphicsFrame frame;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (index < held.size()) frame = held[index];
            }
            (void)publishOne("PASS", frame, static_cast<std::uint8_t>(value));
        } else if (std::sscanf(line, "MIX %u %u", &index, &value) == 2) {
            GraphicsFrame frame;
            const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
            while (!(frame = mixFrame(index, static_cast<int>(value))).isValid() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            (void)publishOne("MIX", frame, static_cast<std::uint8_t>(value));
        } else if (std::sscanf(line, "PUBLISH %u", &value) == 1) {
            GraphicsFrame frame;
            const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
            while (!(frame = FramePlaneTest::makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(value))).isValid()
                   && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const GraphicsPublishResult result = session.publish(frame);
            std::printf("TXN PUBLISH %d\n", static_cast<int>(result));
            std::fflush(stdout);
            published.push_back(std::move(frame));
        } else if (std::sscanf(line, "PUBREF %u", &index) == 1) {
            if (index < published.size()) {
                const GraphicsFrame frame = FramePlaneTest::makeReferencingFrame(
                    *session.context(), {published[index].images()[0].payload.pixels}, -1);
                (void)publishOne("PUBREF", frame, 0x77U);
            }
        } else if (std::sscanf(line, "STORM %u %u", &index, &count) == 2) {
            unsigned sent = 0;
            unsigned failed = 0;
            for (unsigned i = 0; i < count; ++i) {
                GraphicsFrame frame;
                const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
                while (!(frame = mixFrame(index, static_cast<int>(i & 0xFFU))).isValid()
                       && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (!frame.isValid()) {
                    ++failed;
                    continue;
                }
                const GraphicsFrame* const frames[] = {&frame};
                const std::uint8_t routeBytes[] = {static_cast<std::uint8_t>(i & 0xFFU)};
                const GraphicsPublishResult result = session.publishTransaction(
                    Span<const GraphicsFrame* const>(frames, 1U), Span<const std::uint8_t>(routeBytes, 1U));
                if (result == GraphicsPublishResult::Sent) ++sent;
                else ++failed;
            }
            std::printf("STORM-DONE %u %u\n", sent, failed);
            std::fflush(stdout);
        } else if (std::sscanf(line, "DROP %u", &index) == 1) {
            std::lock_guard<std::mutex> lock(mutex);
            if (index < held.size()) held[index] = {};
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        held.clear();
        published.clear();
    }
    return 0;
}

int runRawReaderWriteMap(const std::string& token)
{
    std::unique_ptr<Ipc::native::IpcChannel> channel;
    if (const int code = connectRawReader(token, &channel)) return code;
    std::puts("READY");
    std::fflush(stdout);

    std::optional<InstallMessage> install;
    std::optional<FrameMessage> frame;
    Ipc::RegionDescriptor descriptor;
    const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
    while ((!install || !frame) && std::chrono::steady_clock::now() < deadline) {
        Ipc::native::IpcChannel::Message message;
        std::string error;
        const auto status = channel->receive(&message, 1000, &error);
        if (status == Ipc::native::IpcChannel::ReceiveStatus::Timeout) continue;
        if (status != Ipc::native::IpcChannel::ReceiveStatus::Message) return 15;
        MessageType type{};
        if (peekMessageHeader(message.payload, &type) != MessageHeaderStatus::Ok) return 16;
        if (type == MessageType::Install) {
            InstallMessage decoded;
            if (!decodeInstall(message.payload, &decoded) || !message.descriptor.has_value()) return 17;
            install = decoded;
            descriptor = std::move(*message.descriptor);
        } else if (type == MessageType::Frame) {
            FrameMessage decoded;
            if (!decodeFrame(message.payload, &decoded) || decoded.readerLeases.empty()) return 18;
            frame = std::move(decoded);
        }
    }
    if (!install || !frame || !descriptor.valid()) return 19;

    const std::uint64_t mappedBytes = install->mappedBytes;
    const std::uint32_t leaseGeneration = frame->readerLeases.front().generation;
    std::printf("DESCRIPTOR bytes=%llu payloadOffset=%llu leaseGeneration=%u\n",
        static_cast<unsigned long long>(mappedBytes), static_cast<unsigned long long>(install->payloadOffset), unsigned(leaseGeneration));

#ifdef _WIN32
    // The host duplicated the section handle with FILE_MAP_READ only; FILE_MAP_WRITE on it must be refused.
    void* const view = MapViewOfFile(descriptor.native(), FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(mappedBytes));
    if (view == nullptr) {
        std::printf("READMAP failed code=%lu\n", static_cast<unsigned long>(GetLastError()));
    } else {
        const auto* bytes = static_cast<const std::uint8_t*>(view);
        const auto* generationWord = static_cast<const volatile std::uint32_t*>(view);
        std::printf("READMAP ok payload=%u generation=%u\n", unsigned(bytes[install->payloadOffset]), unsigned(*generationWord));
        UnmapViewOfFile(view);
    }
    void* const writable = MapViewOfFile(descriptor.native(), FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(mappedBytes));
    if (writable == nullptr) {
        std::printf("WRITEMAP os=refused code=%lu\n", static_cast<unsigned long>(GetLastError()));
    } else {
        std::puts("WRITEMAP os=granted");
        UnmapViewOfFile(writable);
    }
#else
    // The host passed an O_RDONLY descriptor; PROT_WRITE on a shared mapping of it must be refused.
    const int fd = descriptor.native();
    const int statusFlags = ::fcntl(fd, F_GETFL);
    std::printf("ACCESS rdonly=%d\n", statusFlags >= 0 && (statusFlags & O_ACCMODE) == O_RDONLY ? 1 : 0);
    void* const view = ::mmap(nullptr, static_cast<std::size_t>(mappedBytes), PROT_READ, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        std::printf("READMAP failed code=%d\n", errno);
    } else {
        const auto* bytes = static_cast<const std::uint8_t*>(view);
        const auto* generationWord = static_cast<const volatile std::uint32_t*>(view);
        std::printf("READMAP ok payload=%u generation=%u\n", unsigned(bytes[install->payloadOffset]), unsigned(*generationWord));
        ::munmap(view, static_cast<std::size_t>(mappedBytes));
    }
    void* const writable = ::mmap(nullptr, static_cast<std::size_t>(mappedBytes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (writable == MAP_FAILED) {
        std::printf("WRITEMAP os=refused code=%d\n", errno);
    } else {
        std::puts("WRITEMAP os=granted");
        ::munmap(writable, static_cast<std::size_t>(mappedBytes));
    }
#endif
    // The same request through the library, on a borrowed copy so the descriptor stays ours.
    Ipc::native::Error apiError;
    auto apiRegion = Ipc::NativeSharedRegion::open(
        Ipc::RegionDescriptor::borrow(descriptor.native(), descriptor.sizeBytes()), static_cast<std::ptrdiff_t>(mappedBytes), true, &apiError);
    std::printf("WRITEMAP api=%s\n", apiRegion ? "granted" : "refused");
    std::puts("DONE");
    std::fflush(stdout);
    (void)std::getchar();
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    const std::string token = argv[1];
    const char* mode = argv[2];

    if (std::strcmp(mode, "foreign-pid") == 0) {
        std::string endpoint, error;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        if (!decodeInvitationToken(token, &endpoint, &nonce, &error)) return 10;
        auto channel = Ipc::native::IpcChannel::connectChild(endpoint, &error);
        if (!channel) return 11;
        HelloMessage hello;
        hello.role = GraphicsPeerRole::Producer;
        hello.nonce = nonce;
        hello.osProcessId = selfProcessId() + 1U;
        if (!channel->send(encodeHello(hello), &error)) return 12;
        Ipc::native::IpcChannel::Message reply;
        if (channel->receive(&reply, graphics_test::hangLimitMs, &error) != Ipc::native::IpcChannel::ReceiveStatus::Message) return 13;
        RejectMessage rejected;
        if (!decodeReject(reply.payload, &rejected) || rejected.reason != GraphicsPeerRejectReason::ProcessIdMismatch) return 14;
        return 0;
    }
    if (std::strcmp(mode, "reader-write-map") == 0) return runRawReaderWriteMap(token);
    if (std::strcmp(mode, "dual-fault") == 0) return runDualFault(token);
    if (std::strcmp(mode, "offer-probe") == 0) return runOfferProbe(token);
    if (std::strcmp(mode, "txn-worker") == 0) return runTxnWorker(token);
    if (std::strcmp(mode, "worker-single") == 0) return runWorker(token, nullptr);
    if (std::strcmp(mode, "worker-paired") == 0) {
        if (argc < 4) return 2;
        const std::string produceToken = argv[3];
        return runWorker(token, &produceToken);
    }
    const bool readerStall = std::strcmp(mode, "reader-stall") == 0;
    const bool readerReport = readerStall || std::strcmp(mode, "reader-report") == 0;
    const bool readerFault = std::strcmp(mode, "reader-fault") == 0;
    if (readerReport || readerFault || std::strcmp(mode, "reader-hold") == 0) {
        GraphicsFrame held;
        // reader-stall blocks its I/O thread inside the first frame callback until main opens the gate.
        std::promise<void> gate;
        const std::shared_future<void> gateOpen = gate.get_future().share();
        GraphicsPeerOptions options;
        options.onFrame = [&](GraphicsFrameBatchView batch) {
            held = batch[0];
            const auto& pixels = held.images()[0].payload.pixels;
            if (readerFault) {
                volatile auto* writable = const_cast<volatile std::uint8_t*>(pixels.data());
                *writable = 0x12;
                std::_Exit(7);
            }
            std::printf("FRAME %u %u %u\n", unsigned(pixels[0]), unsigned(pixels[pixels.size()-1]), unsigned(pixels.allocation()->generation()));
            std::fflush(stdout);
            if (readerStall) gateOpen.wait();
        };
        if (readerReport) {
            options.onSessionEvent = [](const GraphicsSessionEvent& event) {
                std::printf("ENDED %s %s\n", endReasonName(event.reason), protocolErrorName(event.protocolError));
                std::fflush(stdout);
            };
        }
        auto reader = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Reader, std::move(options));
        if (!reader) return 3;
        std::puts("READY");
        std::fflush(stdout);
        (void)std::getchar();
        gate.set_value();
        return 0;
    }
    std::mutex eventMutex;
    std::condition_variable eventCv;
    bool ended = false;
    GraphicsPeerOptions producerOptions;
    producerOptions.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind == GraphicsSessionEvent::Kind::Ended) {
            {
                std::lock_guard<std::mutex> lock(eventMutex);
                ended = true;
            }
            eventCv.notify_all();
        }
    };
    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, std::move(producerOptions));
    if (!connected) return 3;
    GraphicsFramePlanePeerSession& session = *connected.session;

    if (std::strcmp(mode, "producer-stream") == 0) {
        const int count = argc >= 4 ? std::atoi(argv[3]) : 20;
        if (count < 1 || count > 255) return 2;
        for (int i = 1; i <= count; ++i) {
            // A frame is dropped at the end of its iteration, which returns the writer's credit to the host.
            GraphicsFrame frame;
            const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
            for (;;) {
                frame = FramePlaneTest::makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(i));
                if (frame.isValid()) break;
                if (std::chrono::steady_clock::now() > deadline) {
                    std::printf("NO-CREDIT %d\n", i);
                    std::fflush(stdout);
                    return 6;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (session.publish(frame) != GraphicsPublishResult::Sent) {
                std::printf("PUBLISH-FAILED %d\n", i);
                std::fflush(stdout);
                return 5;
            }
            // publish() only queues the message; PUBLISHED is reported once the session has put it on the wire.
            while (session.stats().frames < static_cast<std::uint64_t>(i)) {
                if (std::chrono::steady_clock::now() > deadline) {
                    std::printf("NOT-SENT %d\n", i);
                    std::fflush(stdout);
                    return 7;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::printf("PUBLISHED %d\n", i);
            std::fflush(stdout);
        }
        std::puts("DONE");
        std::fflush(stdout);
        (void)std::getchar();
        return 0;
    }

    if (std::strcmp(mode, "producer-step") == 0) {
        const auto initDeadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
        while (session.availableCredits() == 0U) {
            if (std::chrono::steady_clock::now() > initDeadline) return 4;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::puts("READY");
        std::fflush(stdout);

        char line[128];
        while (std::fgets(line, sizeof(line), stdin) != nullptr) {
            const std::size_t len = std::strlen(line);
            std::size_t trimmed = len;
            while (trimmed > 0U && (line[trimmed - 1U] == '\n' || line[trimmed - 1U] == '\r')) --trimmed;
            line[trimmed] = '\0';
            if (std::strcmp(line, "QUIT") == 0) break;
            if (std::strncmp(line, "PUBLISH ", 8) == 0) {
                const int fill = std::atoi(line + 8);
                if (fill < 0 || fill > 255) return 2;
                GraphicsFrame frame;
                const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
                for (;;) {
                    frame = FramePlaneTest::makeFilledImageFrame(*session.context(), static_cast<std::uint8_t>(fill));
                    if (frame.isValid()) break;
                    if (std::chrono::steady_clock::now() > deadline) {
                        std::printf("NO-CREDIT %d\n", fill);
                        std::fflush(stdout);
                        return 6;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (session.publish(frame) != GraphicsPublishResult::Sent) {
                    std::printf("PUBLISH-FAILED %d\n", fill);
                    std::fflush(stdout);
                    return 5;
                }
                std::printf("PUBLISHED %d\n", fill);
                std::fflush(stdout);
            }
        }
        session.goodbye();
        return 0;
    }

    const auto deadline = std::chrono::steady_clock::now() + graphics_test::hangLimit;
    while (session.availableCredits() == 0U) {
        if (std::chrono::steady_clock::now() > deadline) return 4;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const bool largeBayer = std::strcmp(mode, "goodbye-bayer127mp") == 0;
    GraphicsFrame frame = largeBayer ? FramePlaneTest::makeSparseLargeBayerFrame(*session.context())
                                     : FramePlaneTest::makeFilledImageFrame(*session.context(), 0x5AU);
    if (!frame.isValid() || session.publish(frame) != GraphicsPublishResult::Sent) return 5;
    while (session.stats().frames == 0U) {
        if (std::chrono::steady_clock::now() > deadline) return 6;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (std::strcmp(mode, "hold") == 0) {
        std::puts("PUBLISHED");
        std::fflush(stdout);
        (void)std::getchar();
        return 0;
    }
    if (std::strcmp(mode, "crash") == 0) {
        std::_Exit(9);
    }
    if (largeBayer || std::strcmp(mode, "goodbye") == 0) {
        frame = {};
        session.goodbye();
        std::unique_lock<std::mutex> lock(eventMutex);
        if (!eventCv.wait_for(lock, graphics_test::hangLimit, [&] { return ended; })) {
            return 7;
        }
        return 0;
    }
    // abandon: the host sees EOF with a published frame and unused credits outstanding, but the process lives on.
    session.close();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}
