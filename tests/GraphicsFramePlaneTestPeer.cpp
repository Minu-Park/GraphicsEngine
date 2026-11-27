// Minimal peer process for the frame-plane tests: connects as a producer with the invitation text it is given,
// publishes one frame, then ends in the way the first argument names.
//
//   GraphicsFramePlaneTestPeer <token> abandon   closes the channel without Goodbye and keeps running until killed
//   GraphicsFramePlaneTestPeer <token> goodbye   drops its frame, says Goodbye and exits with code 0
//   GraphicsFramePlaneTestPeer <token> crash     exits with code 9 at once, without Goodbye or cleanup

#include "FramePlaneTestSupport.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <QString>
#include <QCoreApplication>
#include "ipc/IpcChannel.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <thread>

using namespace GraphicsFramePlane;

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
    if (std::strcmp(mode, "reader-hold") == 0 || std::strcmp(mode, "reader-fault") == 0) {
        GraphicsFrame held;
        GraphicsPeerOptions options;
        options.onFrame = [&](GraphicsFrame frame) {
            held = std::move(frame);
            const auto& pixels = held.images()[0].payload.pixels;
            if (std::strcmp(mode, "reader-fault") == 0) {
                volatile auto* writable = const_cast<volatile std::uint8_t*>(pixels.data());
                *writable = 0x12;
                std::_Exit(7);
            }
            std::printf("FRAME %u %u %u\n", unsigned(pixels[0]), unsigned(pixels[pixels.size()-1]), unsigned(pixels.allocation()->generation()));
            std::fflush(stdout);
        };
        auto reader = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Reader, std::move(options));
        if (!reader) return 3;
        std::puts("READY");
        std::fflush(stdout);
        (void)std::getchar();
        return 0;
    }
    std::mutex eventMutex;
    std::condition_variable eventCv;
    bool ended = false;
    GraphicsPeerOptions options;
    options.onSessionEvent = [&](const GraphicsSessionEvent& event) {
        if (event.kind == GraphicsSessionEvent::Kind::Ended) {
            {
                std::lock_guard<std::mutex> lock(eventMutex);
                ended = true;
            }
            eventCv.notify_all();
        }
    };

    auto connected = GraphicsFramePlanePeer::connect(token, GraphicsPeerRole::Producer, std::move(options));
    if (!connected) return 3;
    GraphicsFramePlanePeerSession& session = *connected.session;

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
