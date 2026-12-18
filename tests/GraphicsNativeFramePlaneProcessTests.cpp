#include "FramePlaneTestSupport.h"
#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedAllocation.h"
#include "frameplane/GraphicsFramePlaneHost.h"
#include "frameplane/GraphicsFramePlanePeer.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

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
bool await(Predicate predicate)
{
    const auto end = std::chrono::steady_clock::now() + 5s;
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

    void start(const std::filesystem::path& executable, GraphicsPeerInvitation& invitation)
    {
        const auto token = invitation.childToken();
#ifdef _WIN32
        auto command = quotedArgument(executable.native()) + L" "
            + quotedArgument(std::wstring(token.begin(), token.end())) + L" hold";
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
        std::function<void()> setup;
        std::string error;
        require(invitation.channel()->childProcessSetup(&setup, &error), error);
        int input[2];
        require(::pipe(input) == 0, "pipe for test peer stdin failed");
        _pid = ::fork();
        if (_pid == 0) {
            setup();
            ::close(input[1]);
            // The fixture may also exercise a separately built legacy Qt peer.
            if (input[0] != STDIN_FILENO && ::dup2(input[0], STDIN_FILENO) < 0) _exit(126);
            if (input[0] != STDIN_FILENO) ::close(input[0]);
            ::execl(executable.c_str(), executable.c_str(), token.c_str(), "hold", nullptr);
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
}

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[2]) == "hold") return peer(argv[1]);
        require(argc == 1 || (argc == 3 && std::string_view(argv[1]) == "--peer"),
                "usage: GraphicsNativeFramePlaneProcessTests [--peer <path>]");
#ifdef _WIN32
        std::wstring ownPath(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, ownPath.data(), static_cast<DWORD>(ownPath.size()));
        require(size > 0 && size < ownPath.size(), "cannot resolve native test executable");
        ownPath.resize(size);
        auto executable = std::filesystem::path(ownPath);
#else
        auto executable = std::filesystem::absolute(argv[0]);
#endif
        if (argc == 3) executable = std::filesystem::u8path(argv[2]);
        host(executable);
        std::cout << "Native FramePlane retained a real peer publication through process death and released it\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
