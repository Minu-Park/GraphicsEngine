#include "ipc/IpcChannel.h"

#include "ipc/NativeIpcChannel.h"

#include <utility>

namespace Ipc
{
namespace
{
std::string_view bytes(const QByteArray& payload) noexcept
{
    return {payload.constData(), static_cast<std::size_t>(payload.size())};
}

void describe(QString* error, const std::string& detail)
{
    if (error && !detail.empty())
        *error = QString::fromLocal8Bit(detail.data(), static_cast<qsizetype>(detail.size()));
}

bool complete(bool result, QString* error, const std::string& detail)
{
    if (error && result) error->clear();
    else describe(error, detail);
    return result;
}
}

struct IpcChannel::Impl
{
    explicit Impl(std::unique_ptr<native::IpcChannel> implementation)
        : implementation(std::move(implementation))
    {
    }

    std::unique_ptr<native::IpcChannel> implementation;
    std::optional<QString> originalChildEndpoint;
};

IpcChannel::IpcChannel(std::unique_ptr<Impl> impl) : _impl(std::move(impl)) {}
IpcChannel::~IpcChannel() = default;

std::unique_ptr<IpcChannel> IpcChannel::createHost(QString* error)
{
    std::string detail;
    auto implementation = native::IpcChannel::createHost(error ? &detail : nullptr);
    describe(error, detail);
    if (!implementation) return {};
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::make_unique<Impl>(std::move(implementation))));
}

std::unique_ptr<IpcChannel> IpcChannel::connectChild(const QString& endpoint, QString* error)
{
    std::string detail;
#ifdef _WIN32
    auto implementation = native::IpcChannel::connectChildWide(endpoint.toStdWString(), error ? &detail : nullptr);
#else
    // QString accepted surrounding whitespace in a numeric fd token.
    const auto input = endpoint.trimmed().toUtf8();
    auto implementation = native::IpcChannel::connectChild(bytes(input), error ? &detail : nullptr);
#endif
    describe(error, detail);
    if (!implementation) return {};
    auto impl = std::make_unique<Impl>(std::move(implementation));
    impl->originalChildEndpoint = endpoint;
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::move(impl)));
}

QString IpcChannel::childEndpoint() const
{
    if (_impl->originalChildEndpoint) return *_impl->originalChildEndpoint;
    const auto endpoint = _impl->implementation->childEndpoint();
    return QString::fromUtf8(endpoint.data(), static_cast<qsizetype>(endpoint.size()));
}

bool IpcChannel::childProcessSetup(std::function<void()>* setup, QString* error)
{
    std::string detail;
    const auto result = _impl->implementation->childProcessSetup(setup, error ? &detail : nullptr);
    return complete(result, error, detail);
}

bool IpcChannel::waitForPeer(qint64 processId, int timeoutMs, QString* error)
{
    std::string detail;
    const auto result = _impl->implementation->waitForPeer(processId, timeoutMs, error ? &detail : nullptr);
    return complete(result, error, detail);
}

bool IpcChannel::beginDuplex(QString* error)
{
    std::string detail;
    const auto result = _impl->implementation->beginDuplex(error ? &detail : nullptr);
    return complete(result, error, detail);
}

void IpcChannel::wakeDuplex() noexcept { _impl->implementation->wakeDuplex(); }

IpcChannel::DuplexEvents IpcChannel::pumpDuplex(
    TxCursor* tx, RxFrameView* rx, DuplexDeadline deadline, IpcFailure* failure) noexcept
{
    const auto result = _impl->implementation->pumpDuplex(tx, rx, deadline, failure);
    return DuplexEvents::fromInt(static_cast<DuplexEvents::Int>(result.bits()));
}

bool IpcChannel::send(const QByteArray& payload, QString* error)
{
    return sendInternal(payload, nullptr, false, error);
}

bool IpcChannel::sendWithDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor,
                                    QString* error)
{
    return sendInternal(payload, &descriptor, false, error);
}

bool IpcChannel::sendReadOnlyDescriptor(const QByteArray& payload, const RegionDescriptor& descriptor,
                                        QString* error)
{
    return sendInternal(payload, &descriptor, true, error);
}

bool IpcChannel::sendInternal(const QByteArray& payload, const RegionDescriptor* descriptor,
                              bool readOnlyDescriptor, QString* error)
{
    std::string detail;
    auto* nativeError = error ? &detail : nullptr;
    auto& ipc = *_impl->implementation;
    const bool result = !descriptor ? ipc.send(bytes(payload), nativeError)
        : readOnlyDescriptor ? ipc.sendReadOnlyDescriptor(bytes(payload), *descriptor, nativeError)
        : ipc.sendWithDescriptor(bytes(payload), *descriptor, nativeError);
    return complete(result, error, detail);
}

IpcChannel::ReceiveStatus IpcChannel::receive(Message* message, int timeoutMs, QString* error)
{
    native::IpcChannel::Message received;
    if (message) {
        message->payload.clear();
        message->descriptor.reset();
    }
    std::string detail;
    const auto status = _impl->implementation->receive(message ? &received : nullptr, timeoutMs,
        error ? &detail : nullptr);
    describe(error, detail);
    using NativeStatus = native::IpcChannel::ReceiveStatus;
    switch (status) {
    case NativeStatus::Timeout: return ReceiveStatus::Timeout;
    case NativeStatus::Error: return ReceiveStatus::Error;
    case NativeStatus::Closed: return ReceiveStatus::Closed;
    case NativeStatus::Message:
        message->payload = QByteArray(received.payload.data(), static_cast<qsizetype>(received.payload.size()));
        message->descriptor = std::move(received.descriptor);
        if (error) error->clear();
        return ReceiveStatus::Message;
    }
    return ReceiveStatus::Error;
}

bool IpcChannel::isClosed() const { return _impl->implementation->isClosed(); }
void IpcChannel::close() { _impl->implementation->close(); }

#ifdef _WIN32
void IpcChannel::setReadTimeoutHookForTest(std::function<void(void*)> hook)
{
    _impl->implementation->setReadTimeoutHookForTest(std::move(hook));
}

void IpcChannel::setDuplexCloseCancelHookForTest(std::function<void()> hook)
{
    _impl->implementation->setDuplexCloseCancelHookForTest(std::move(hook));
}

std::unique_ptr<IpcChannel> IpcChannel::createHostWithPipeQuotaForTest(
    quint32 outBytes, quint32 inBytes, QString* error)
{
    return createHostWithPipeQuota(outBytes, inBytes, error);
}

std::unique_ptr<IpcChannel> IpcChannel::createHostWithPipeQuota(
    quint32 outBytes, quint32 inBytes, QString* error)
{
    std::string detail;
    auto implementation = native::IpcChannel::createHostWithPipeQuota(outBytes, inBytes, error ? &detail : nullptr);
    describe(error, detail);
    if (!implementation) return {};
    return std::unique_ptr<IpcChannel>(new IpcChannel(std::make_unique<Impl>(std::move(implementation))));
}
#else
bool IpcChannel::setSocketBufferSizesForTest(int sendBytes, int receiveBytes,
                                             int* actualSendBytes, int* actualReceiveBytes, QString* error)
{
    std::string detail;
    const auto result = _impl->implementation->setSocketBufferSizesForTest(
        sendBytes, receiveBytes, actualSendBytes, actualReceiveBytes, error ? &detail : nullptr);
    return complete(result, error, detail);
}

bool IpcChannel::getSocketBufferSizesForTest(int* actualSendBytes, int* actualReceiveBytes, QString* error) const
{
    std::string detail;
    const auto result = _impl->implementation->getSocketBufferSizesForTest(
        actualSendBytes, actualReceiveBytes, error ? &detail : nullptr);
    return complete(result, error, detail);
}
#endif

qsizetype IpcChannel::bufferedReceiveBytesForTest() const noexcept
{
    return _impl->implementation->bufferedReceiveBytesForTest();
}
void IpcChannel::setDuplexReadSuppressedForTest(bool suppressed) noexcept
{
    _impl->implementation->setDuplexReadSuppressedForTest(suppressed);
}
bool IpcChannel::hasPendingDuplexWriteForTest() const noexcept
{
    return _impl->implementation->hasPendingDuplexWriteForTest();
}
bool IpcChannel::isWaitingInDuplexPumpForTest() const noexcept
{
    return _impl->implementation->isWaitingInDuplexPumpForTest();
}
void IpcChannel::setWriteNoProgressTimeoutForTest(int timeoutMs) noexcept
{
    _impl->implementation->setWriteNoProgressTimeoutForTest(timeoutMs);
}
}
