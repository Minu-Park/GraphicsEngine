#include "ipc/IpcChannel.h"
#include "ipc/IpcTestSupport.h"
#include "ipc/MessageFramer.h"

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
#endif

namespace
{
int report(int code, const QString& message)
{
    std::fprintf(stderr, "IpcChannelTestChild: %s\n", qPrintable(message));
    return code;
}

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
    const auto frame = Ipc::encodeMessageFrame(body);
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

int runVerify(Ipc::IpcChannel& channel)
{
    QString error;
    if (!channel.send(QByteArrayLiteral("ready"), &error))
        return report(3, QStringLiteral("ready send failed: %1").arg(error));
    for (;;) {
        Ipc::IpcChannel::Message message;
        const auto status = channel.receive(&message, 30000, &error);
        if (status != Ipc::IpcChannel::ReceiveStatus::Message)
            return report(3, QStringLiteral("receive failed: %1").arg(error));
        if (message.payload == QByteArrayLiteral("quit")) {
            if (!channel.send(QByteArrayLiteral("bye"), &error))
                return report(3, QStringLiteral("bye send failed: %1").arg(error));
            return 0;
        }
        if (!message.descriptor) {
            if (!channel.send(QByteArrayLiteral("plain:") + message.payload, &error))
                return report(3, QStringLiteral("plain reply failed: %1").arg(error));
            continue;
        }
        const auto& region = *message.descriptor;
        if (region.sizeBytes() < quint64(message.payload.size()))
            return report(4, QStringLiteral("region is smaller than the payload"));
        void* view = IpcTestSupport::mapRegion(region);
        if (!view) return report(4, QStringLiteral("the region could not be mapped"));
        const bool matches = std::memcmp(view, message.payload.constData(),
            size_t(message.payload.size())) == 0;
        IpcTestSupport::unmapRegion(view, region.sizeBytes());
        if (!matches) return report(4, QStringLiteral("the region pattern does not match"));
        const auto reply = QByteArrayLiteral("ok:") + QByteArray::number(region.sizeBytes())
            + ':' + QByteArray::number(IpcTestSupport::openHandleCount());
        if (!channel.send(reply, &error))
            return report(3, QStringLiteral("descriptor reply failed: %1").arg(error));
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
    QString error;
    auto channel = Ipc::IpcChannel::connectChild(endpoint, &error);
    if (!channel) return report(3, QStringLiteral("connectChild failed: %1").arg(error));
    return runVerify(*channel);
}
