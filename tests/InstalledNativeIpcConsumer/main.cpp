#include <ipc/NativeIpcChannel.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace
{
using Channel = Ipc::native::IpcChannel;
using Descriptor = Ipc::RegionDescriptor;
using namespace std::chrono_literals;

constexpr std::string_view request("hello\0ge", 8);
constexpr std::string_view acknowledgment("ack\0ge", 6);
constexpr std::string_view samples("pixels", 6);

void expect(bool ok, std::string_view detail)
{
    if (!ok) throw std::runtime_error(std::string(detail));
}

class Child final
{
public:
    Child(const std::filesystem::path& program, const std::string& endpoint,
          const std::function<void()>& setup)
    {
#ifdef _WIN32
        (void)setup;
        // The GE-generated endpoint is an ASCII named-pipe name.
        std::wstring command = L"\"" + program.native() + L"\" --child \""
            + std::wstring(endpoint.begin(), endpoint.end()) + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        expect(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
            nullptr, nullptr, &startup, &info) != FALSE, "could not start the native IPC peer");
        _process = info.hProcess;
        _pid = info.dwProcessId;
        CloseHandle(info.hThread);
#else
        const auto* executable = program.c_str();
        const auto* endpointText = endpoint.c_str();
        _pid = fork();
        expect(_pid >= 0, "could not fork the native IPC peer");
        if (_pid == 0) {
            if (setup) setup();
            execl(executable, executable, "--child", endpointText, static_cast<char*>(nullptr));
            _exit(127);
        }
#endif
    }

    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    ~Child()
    {
#ifdef _WIN32
        if (WaitForSingleObject(_process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(_process, 1);
            WaitForSingleObject(_process, 2000);
        }
        CloseHandle(_process);
#else
        if (_pid <= 0) return;
        int ignored = 0;
        pid_t waited;
        do { waited = waitpid(_pid, &ignored, WNOHANG); } while (waited < 0 && errno == EINTR);
        if (waited != 0) return;
        kill(_pid, SIGKILL);
        while (waitpid(_pid, &ignored, 0) < 0 && errno == EINTR) {}
#endif
    }

    [[nodiscard]] std::int64_t pid() const { return _pid; }

    void expectSuccess()
    {
#ifdef _WIN32
        expect(WaitForSingleObject(_process, 5000) == WAIT_OBJECT_0, "the IPC peer did not exit");
        DWORD result = 1;
        expect(GetExitCodeProcess(_process, &result) && result == 0, "the IPC peer failed");
#else
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        do {
            int status = 0;
            const auto ready = waitpid(_pid, &status, WNOHANG);
            if (ready == _pid) {
                _pid = -1;
                expect(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the IPC peer failed");
                return;
            }
            expect(ready == 0 || errno == EINTR, "could not wait for the IPC peer");
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < deadline);
        expect(false, "the IPC peer did not exit");
#endif
    }

private:
#ifdef _WIN32
    HANDLE _process = nullptr;
    DWORD _pid = 0;
#else
    pid_t _pid = -1;
#endif
};

Descriptor makeSampleRegion()
{
#ifdef _WIN32
    auto region = Descriptor::adopt(
        CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                           static_cast<DWORD>(samples.size()), nullptr), samples.size());
    expect(region.valid(), "could not create a sample region");
    void* bytes = MapViewOfFile(region.native(), FILE_MAP_WRITE, 0, 0, samples.size());
    expect(bytes != nullptr, "could not map writable sample bytes");
    std::memcpy(bytes, samples.data(), samples.size());
    UnmapViewOfFile(bytes);
    return region;
#else
    auto filename = (std::filesystem::temp_directory_path() / "ge-ipc-consumer-XXXXXX").string();
    auto writer = Descriptor::adopt(mkstemp(filename.data()));
    expect(writer.valid(), "could not create sample bytes");
    const auto written = write(writer.native(), samples.data(), samples.size());
    auto reader = Descriptor::adopt(open(filename.c_str(), O_RDONLY | O_CLOEXEC), samples.size());
    const bool removed = unlink(filename.c_str()) == 0;
    expect(removed && written == static_cast<ssize_t>(samples.size()) && reader.valid(),
           "could not prepare read-only sample bytes");
    return reader;
#endif
}

void checkSampleRegion(const Descriptor& region)
{
    expect(region.valid() && region.sizeBytes() == samples.size(), "unexpected sample descriptor");
#ifdef _WIN32
    const void* bytes = MapViewOfFile(region.native(), FILE_MAP_READ, 0, 0, samples.size());
    expect(bytes != nullptr, "could not map the received sample");
    const bool exact = std::memcmp(bytes, samples.data(), samples.size()) == 0;
    UnmapViewOfFile(bytes);
    void* writable = MapViewOfFile(region.native(), FILE_MAP_WRITE, 0, 0, samples.size());
    if (writable) UnmapViewOfFile(writable);
    expect(writable == nullptr, "the received sample must reject a writable mapping");
#else
    expect((fcntl(region.native(), F_GETFL) & O_ACCMODE) == O_RDONLY, "the received sample must be read-only");
    char bytes[samples.size()] = {};
    const bool exact = read(region.native(), bytes, samples.size()) == static_cast<ssize_t>(samples.size())
        && std::memcmp(bytes, samples.data(), samples.size()) == 0;
#endif
    expect(exact, "received sample bytes differ");
}

int peer(const char* endpoint)
{
    std::string error;
    auto channel = Channel::connectChild(endpoint, &error);
    expect(channel != nullptr, error);
    Channel::Message message;
    const auto received = channel->receive(&message, 5000, &error);
    expect(received == Channel::ReceiveStatus::Message, "peer did not receive the message: " + error);
    expect(std::string_view(message.payload) == request && message.descriptor.has_value(),
           "wrong request or no sample descriptor");
    checkSampleRegion(*message.descriptor);
    const bool sent = channel->send(acknowledgment, &error);
    expect(sent, error);
    channel->close();
    return 0;
}

void roundTrip(const std::filesystem::path& program)
{
    std::string error;
    auto host = Channel::createHost(&error);
    expect(host != nullptr, error);
    std::function<void()> setup;
    const bool setupReady = host->childProcessSetup(&setup, &error);
    expect(setupReady, error);
    Child child(program, host->childEndpoint(), setup);
    const bool connected = host->waitForPeer(child.pid(), 5000, &error);
    expect(connected, error);
    auto region = makeSampleRegion();
    const bool sent = host->sendReadOnlyDescriptor(request, region, &error);
    expect(sent, error);
    // The receiver owns its duplicate, not this caller's handle.
    region.reset();
    Channel::Message reply;
    const auto received = host->receive(&reply, 5000, &error);
    expect(received == Channel::ReceiveStatus::Message, "host did not receive the reply: " + error);
    expect(std::string_view(reply.payload) == acknowledgment && !reply.descriptor,
           "wrong acknowledgment");
    child.expectSuccess();
    expect(host->receive(&reply, 5000, &error) == Channel::ReceiveStatus::Closed,
           "host did not observe peer exit");
}
}

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--child") return peer(argv[2]);
        expect(argc == 1, "unexpected IPC probe arguments");
#ifdef _WIN32
        wchar_t name[32768]{};
        const auto length = GetModuleFileNameW(nullptr, name, static_cast<DWORD>(sizeof(name) / sizeof(*name)));
        expect(length != 0 && length < sizeof(name) / sizeof(*name), "could not locate the probe");
        const auto program = std::filesystem::path(name);
#else
        const auto program = std::filesystem::absolute(argv[0]);
#endif
        roundTrip(program);
        roundTrip(program);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Installed native IPC: " << error.what() << '\n';
        return 1;
    }
}
