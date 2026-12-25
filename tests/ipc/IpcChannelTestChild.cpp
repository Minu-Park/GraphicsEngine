#include "../TestHangLimit.h"
#include "ipc/NativeIpcChannel.h"
#include "ipc/IpcTestSupport.h"
#include "ipc/NativeMessageFramer.h"
#include "backend/GraphicsRegionBinding.h"

#include <QCoreApplication>
#include <QStringList>
#include <QThread>
#include <QtEndian>

#include <cstdio>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace
{
int report(int code, const QString& message)
{
    std::fprintf(stderr, "IpcChannelTestChild: %s\n", qPrintable(message));
    return code;
}

#ifndef Q_OS_WIN
void onReadOnlyFaultSignal(int sig)
{
    if (sig == SIGSEGV) _exit(77);
    if (sig == SIGBUS) _exit(78);
    _exit(79);
}
#elif defined(_MSC_VER)
// Kept free of objects with destructors: MSVC rejects __try in a function that needs unwinding.
int storeExpectingAccessViolation(volatile quint8* target)
{
    __try {
        *target = 0xAA;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
            ? EXCEPTION_EXECUTE_HANDLER
            : EXCEPTION_CONTINUE_SEARCH) {
        return 77;
    }
    return 0;
}
#else
LONG CALLBACK onWindowsAccessViolation(EXCEPTION_POINTERS* info)
{
    if (info && info->ExceptionRecord
        && info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        _exit(77);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

#ifdef Q_OS_WIN
int runRawDescriptorFrame(const QString& endpoint)
{
    HANDLE pipe = CreateFileW(reinterpret_cast<LPCWSTR>(endpoint.utf16()),
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return report(3, QStringLiteral("raw CreateFile failed (%1)").arg(GetLastError()));
    }
    QByteArray body;
    body.append(char(0x01));
    const quint64 sizeBytes = qToLittleEndian<quint64>(4096);
    body.append(reinterpret_cast<const char*>(&sizeBytes), sizeof(sizeBytes));
    const quint64 handleValue = qToLittleEndian<quint64>(0x1234);
    body.append(reinterpret_cast<const char*>(&handleValue), sizeof(handleValue));
    body.append(QByteArrayLiteral("hostile-descriptor"));
    const auto frame = IpcTestSupport::encodeForQt(IpcTestSupport::bytes(body));
    DWORD written = 0;
    const BOOL wrote = WriteFile(pipe, frame.constData(), DWORD(frame.size()), &written, nullptr);
    if (!wrote) {
        const DWORD code = GetLastError();
        CloseHandle(pipe);
        return report(3, QStringLiteral("raw WriteFile failed (%1)").arg(code));
    }
    // Wait until the Host rejects the message and closes its end.
    char byte = 0;
    DWORD received = 0;
    ReadFile(pipe, &byte, 1, &received, nullptr);
    CloseHandle(pipe);
    return 0;
}
#endif

int runReadOnlyStoreFault(Ipc::native::IpcChannel& channel)
{
    std::string error;
    if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("ready")), &error))
        return report(3, QStringLiteral("ready send failed: %1").arg(QString::fromStdString(error)));
    Ipc::native::IpcChannel::Message message;
    if (channel.receive(&message, graphics_test::hangLimitMs, &error) != Ipc::native::IpcChannel::ReceiveStatus::Message)
        return report(3, QStringLiteral("receive failed: %1").arg(QString::fromStdString(error)));
    if (!message.descriptor || message.descriptor->sizeBytes() < quint64(message.payload.size()))
        return report(4, QStringLiteral("missing or undersized descriptor"));

    const auto regionSize = qsizetype(message.descriptor->sizeBytes());
    Ipc::native::Error regionError;
    auto region = Ipc::SharedRegion::openReadOnly(std::move(*message.descriptor), regionSize, &regionError);
    if (!region)
        return report(4, QStringLiteral("openReadOnly failed: contract %1, platform %2")
            .arg(static_cast<int>(regionError.reason)).arg(regionError.code));
    if (region->isWritable() || region->data() != nullptr || !region->constData())
        return report(4, QStringLiteral("openReadOnly exposed writable access"));
    if (std::memcmp(region->constData(), message.payload.data(), size_t(message.payload.size())) != 0)
        return report(4, QStringLiteral("read-only pattern mismatch"));

    if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("mapped")), &error))
        return report(3, QStringLiteral("mapped send failed: %1").arg(QString::fromStdString(error)));

    auto* target = static_cast<volatile quint8*>(const_cast<void*>(region->constData()));
#ifdef Q_OS_WIN
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#ifdef _MSC_VER
    if (storeExpectingAccessViolation(target) == 77) return 77;
#else
    PVOID handler = AddVectoredExceptionHandler(1, onWindowsAccessViolation);
    *target = 0xAA;
    if (handler) RemoveVectoredExceptionHandler(handler);
#endif
#else
    struct sigaction sa{};
    sa.sa_handler = onReadOnlyFaultSignal;
    sigemptyset(&sa.sa_mask);
    ::sigaction(SIGSEGV, &sa, nullptr);
    ::sigaction(SIGBUS, &sa, nullptr);
    *target = 0xAA;
#endif
    return 99;
}

int runReadOnlyRemapRefused(Ipc::native::IpcChannel& channel)
{
    std::string error;
    if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("ready")), &error))
        return report(3, QStringLiteral("ready send failed: %1").arg(QString::fromStdString(error)));
    Ipc::native::IpcChannel::Message message;
    if (channel.receive(&message, graphics_test::hangLimitMs, &error) != Ipc::native::IpcChannel::ReceiveStatus::Message)
        return report(3, QStringLiteral("receive failed: %1").arg(QString::fromStdString(error)));
    if (!message.descriptor || message.descriptor->sizeBytes() < quint64(message.payload.size()))
        return report(4, QStringLiteral("missing or undersized descriptor"));

    Ipc::RegionDescriptor received = std::move(*message.descriptor);
    const qsizetype regionSize = qsizetype(received.sizeBytes());

    if (Ipc::SharedRegion::open(Ipc::RegionDescriptor::borrow(received.native(), received.sizeBytes()),
            regionSize, true, nullptr)) {
        return report(5, QStringLiteral("SharedRegion::open(writable=true) unexpectedly succeeded"));
    }

#ifdef Q_OS_WIN
    void* writableView = MapViewOfFile(received.native(), FILE_MAP_WRITE, 0, 0, SIZE_T(regionSize));
    const DWORD mapError = writableView ? 0 : GetLastError();
    if (writableView) {
        UnmapViewOfFile(writableView);
        return report(5, QStringLiteral("MapViewOfFile(FILE_MAP_WRITE) unexpectedly succeeded"));
    }
    if (mapError != ERROR_ACCESS_DENIED)
        return report(5, QStringLiteral("unexpected MapViewOfFile error (%1)").arg(mapError));
#else
    const int statusFlags = ::fcntl(received.native(), F_GETFL);
    if (statusFlags < 0 || (statusFlags & O_ACCMODE) != O_RDONLY)
        return report(5, QStringLiteral("received descriptor is not O_RDONLY"));
    void* writableView = ::mmap(nullptr, size_t(regionSize), PROT_READ | PROT_WRITE,
        MAP_SHARED, received.native(), 0);
    const int mapErrno = errno;
    if (writableView != MAP_FAILED) {
        ::munmap(writableView, size_t(regionSize));
        return report(5, QStringLiteral("mmap(PROT_READ|PROT_WRITE) unexpectedly succeeded"));
    }
    if (mapErrno != EACCES && mapErrno != EPERM)
        return report(5, QStringLiteral("unexpected mmap errno (%1)").arg(mapErrno));
#endif

    Ipc::native::Error regionError;
    auto region = Ipc::SharedRegion::openReadOnly(std::move(received), regionSize, &regionError);
    if (!region)
        return report(4, QStringLiteral("openReadOnly failed: contract %1, platform %2")
            .arg(static_cast<int>(regionError.reason)).arg(regionError.code));
    if (std::memcmp(region->constData(), message.payload.data(), size_t(message.payload.size())) != 0)
        return report(4, QStringLiteral("read-only pattern mismatch"));

#ifdef Q_OS_WIN
    DWORD oldProtect = 0;
    if (VirtualProtect(const_cast<void*>(region->constData()), SIZE_T(region->size()),
            PAGE_READWRITE, &oldProtect)) {
        return report(5, QStringLiteral("VirtualProtect(PAGE_READWRITE) unexpectedly succeeded"));
    }
    const DWORD protectError = GetLastError();
    if (protectError != ERROR_ACCESS_DENIED && protectError != ERROR_INVALID_PARAMETER)
        return report(5, QStringLiteral("unexpected VirtualProtect error (%1)").arg(protectError));
#else
    if (::mprotect(const_cast<void*>(region->constData()), size_t(region->size()),
            PROT_READ | PROT_WRITE) == 0) {
        return report(5, QStringLiteral("mprotect(PROT_READ|PROT_WRITE) unexpectedly succeeded"));
    }
    if (errno != EACCES && errno != EPERM)
        return report(5, QStringLiteral("unexpected mprotect errno (%1)").arg(errno));
#endif

    if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("remap-refused")), &error))
        return report(3, QStringLiteral("remap-refused send failed: %1").arg(QString::fromStdString(error)));
    return 0;
}

int runVerify(Ipc::native::IpcChannel& channel)
{
    std::string error;
    if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("ready")), &error))
        return report(3, QStringLiteral("ready send failed: %1").arg(QString::fromStdString(error)));
    for (;;) {
        Ipc::native::IpcChannel::Message message;
        const auto status = channel.receive(&message, graphics_test::hangLimitMs, &error);
        if (status != Ipc::native::IpcChannel::ReceiveStatus::Message)
            return report(3, QStringLiteral("receive failed: %1").arg(QString::fromStdString(error)));
        if (IpcTestSupport::qtBytes(message.payload) == QByteArrayLiteral("quit")) {
            if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("bye")), &error))
                return report(3, QStringLiteral("bye send failed: %1").arg(QString::fromStdString(error)));
            return 0;
        }
        if (!message.descriptor) {
            if (!channel.send(IpcTestSupport::bytes(QByteArrayLiteral("plain:") + IpcTestSupport::qtBytes(message.payload)), &error))
                return report(3, QStringLiteral("plain reply failed: %1").arg(QString::fromStdString(error)));
            continue;
        }
        const auto& region = *message.descriptor;
        if (region.sizeBytes() < quint64(message.payload.size()))
            return report(4, QStringLiteral("region is smaller than the payload"));
        void* view = IpcTestSupport::mapRegion(region);
        if (!view) return report(4, QStringLiteral("the region could not be mapped"));
        const bool matches = std::memcmp(view, message.payload.data(),
            size_t(message.payload.size())) == 0;
        IpcTestSupport::unmapRegion(view, region.sizeBytes());
        if (!matches) return report(4, QStringLiteral("the region pattern does not match"));
        const auto reply = QByteArrayLiteral("ok:") + QByteArray::number(region.sizeBytes())
            + ':' + QByteArray::number(IpcTestSupport::openHandleCount());
        if (!channel.send(IpcTestSupport::bytes(reply), &error))
            return report(3, QStringLiteral("descriptor reply failed: %1").arg(QString::fromStdString(error)));
    }
}
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    QString endpoint;
    int connectDelayMs = 0;
    const auto arguments = application.arguments();
    for (int index = 1; index + 1 < arguments.size(); index += 2) {
        if (arguments[index] == QLatin1String("--endpoint")) endpoint = arguments[index + 1];
        if (arguments[index] == QLatin1String("--connect-delay-ms"))
            connectDelayMs = arguments[index + 1].toInt();
    }
    if (endpoint.isEmpty()) return 2;
#ifdef Q_OS_WIN
    if (arguments.contains(QStringLiteral("--raw-descriptor-frame")))
        return runRawDescriptorFrame(endpoint);
#endif
    if (connectDelayMs > 0) QThread::msleep(unsigned(connectDelayMs));
    std::string error;
    auto channel = Ipc::native::IpcChannel::connectChild(endpoint.toStdString(), &error);
    if (!channel) return report(3, QStringLiteral("connectChild failed: %1").arg(QString::fromStdString(error)));
    if (arguments.contains(QStringLiteral("--readonly-store-fault")))
        return runReadOnlyStoreFault(*channel);
    if (arguments.contains(QStringLiteral("--readonly-remap-refused")))
        return runReadOnlyRemapRefused(*channel);
    return runVerify(*channel);
}
