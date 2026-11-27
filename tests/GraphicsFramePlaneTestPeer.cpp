// Minimal peer process for the frame-plane tests: connects with the invitation text it is given and plays the role
// the second argument names. Every report line goes to stdout and is flushed, so the test can synchronize on it.
//
// Producer modes (connect as a producer, publish one frame, then end in the way the mode names):
//   GraphicsFramePlaneTestPeer <token> hold            prints PUBLISHED and waits for stdin to close
//   GraphicsFramePlaneTestPeer <token> abandon         closes the channel without Goodbye and keeps running until killed
//   GraphicsFramePlaneTestPeer <token> goodbye         drops its frame, says Goodbye and exits with code 0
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
// Raw reader (speaks the protocol itself so it can reach the descriptor a reader peer keeps private):
//   GraphicsFramePlaneTestPeer <token> reader-write-map
//       receives its read-only region descriptor and the Frame that names it, maps the descriptor read-only as a control,
//       then requests a writable mapping of it through the operating system and through SharedRegion. Prints one
//       key=value line per attempt and DONE, then waits for stdin to close.

#include "FramePlaneTestSupport.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <QString>
#include <QCoreApplication>
#include "ipc/IpcChannel.h"
#include "ipc/SharedRegion.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <future>
#include <mutex>
#include <optional>
#include <thread>

#ifdef Q_OS_WIN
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
    return static_cast<std::uint64_t>(QCoreApplication::applicationPid());
}

/** Connects as a raw reader (no GraphicsFramePlanePeer) and returns the channel after the Welcome, or an exit code. */
int connectRawReader(const QString& token, std::unique_ptr<Ipc::IpcChannel>* channelOut)
{
    QString endpoint, error;
    std::array<std::uint8_t, kNonceBytes> nonce{};
    if (!decodeInvitationToken(token, &endpoint, &nonce, &error)) return 10;
    auto channel = Ipc::IpcChannel::connectChild(endpoint, &error);
    if (!channel) return 11;
    HelloMessage hello;
    hello.role = GraphicsPeerRole::Reader;
    hello.nonce = nonce;
    hello.osProcessId = selfProcessId();
    if (!channel->send(encodeHello(hello), &error)) return 12;
    Ipc::IpcChannel::Message reply;
    if (channel->receive(&reply, 10000, &error) != Ipc::IpcChannel::ReceiveStatus::Message) return 13;
    WelcomeMessage welcome;
    if (!decodeWelcome(reply.payload, &welcome) || !welcome.classes.empty()) return 14;
    *channelOut = std::move(channel);
    return 0;
}

int runRawReaderWriteMap(const QString& token)
{
    std::unique_ptr<Ipc::IpcChannel> channel;
    if (const int code = connectRawReader(token, &channel)) return code;
    std::puts("READY");
    std::fflush(stdout);

    std::optional<InstallMessage> install;
    std::optional<FrameMessage> frame;
    Ipc::RegionDescriptor descriptor;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while ((!install || !frame) && std::chrono::steady_clock::now() < deadline) {
        Ipc::IpcChannel::Message message;
        QString error;
        const auto status = channel->receive(&message, 1000, &error);
        if (status == Ipc::IpcChannel::ReceiveStatus::Timeout) continue;
        if (status != Ipc::IpcChannel::ReceiveStatus::Message) return 15;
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

#ifdef Q_OS_WIN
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
    QString apiError;
    auto apiRegion = Ipc::SharedRegion::open(
        Ipc::RegionDescriptor::borrow(descriptor.native(), descriptor.sizeBytes()), static_cast<qsizetype>(mappedBytes), true, &apiError);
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
    const QString token = QString::fromLocal8Bit(argv[1]);
    const char* mode = argv[2];

    if (std::strcmp(mode, "foreign-pid") == 0) {
        QString endpoint, error;
        std::array<std::uint8_t, kNonceBytes> nonce{};
        if (!decodeInvitationToken(token, &endpoint, &nonce, &error)) return 10;
        auto channel = Ipc::IpcChannel::connectChild(endpoint, &error);
        if (!channel) return 11;
        HelloMessage hello;
        hello.role = GraphicsPeerRole::Producer;
        hello.nonce = nonce;
        hello.osProcessId = static_cast<std::uint64_t>(QCoreApplication::applicationPid()) + 1U;
        if (!channel->send(encodeHello(hello), &error)) return 12;
        Ipc::IpcChannel::Message reply;
        if (channel->receive(&reply, 10000, &error) != Ipc::IpcChannel::ReceiveStatus::Message) return 13;
        RejectMessage rejected;
        if (!decodeReject(reply.payload, &rejected) || rejected.reason != GraphicsPeerRejectReason::ProcessIdMismatch) return 14;
        return 0;
    }
    if (std::strcmp(mode, "reader-write-map") == 0) return runRawReaderWriteMap(token);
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
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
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
        const auto initDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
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
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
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

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (session.availableCredits() == 0U) {
        if (std::chrono::steady_clock::now() > deadline) return 4;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    GraphicsFrame frame = FramePlaneTest::makeFilledImageFrame(*session.context(), 0x5AU);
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
    if (std::strcmp(mode, "goodbye") == 0) {
        frame = {};
        session.goodbye();
        std::unique_lock<std::mutex> lock(eventMutex);
        if (!eventCv.wait_for(lock, std::chrono::seconds(10), [&] { return ended; })) {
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
