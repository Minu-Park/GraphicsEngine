#include "ipc/MessageFramer.h"

#include "ipc/IpcEnvelope.h"

#include <array>

#include <cstring>

namespace Ipc
{
MessageFramer::MessageFramer(qint64 maximumPayloadBytes, quint32 magic, quint16 version)
    : _maximumPayloadBytes(maximumPayloadBytes > 0 ? maximumPayloadBytes : 1)
    , _magic(magic)
    , _version(version)
{
}

bool MessageFramer::append(const QByteArray& bytes, QString* error)
{
    _buffer.append(bytes);
    const qint64 bound = _maximumPayloadBytes + headerBytes + readChunkBytes;
    if (_buffer.size() > qsizetype(bound)) {
        if (error) *error = QStringLiteral("IPC message buffer exceeded its bound.");
        _buffer.clear();
        return false;
    }
    return true;
}

std::optional<QByteArray> MessageFramer::take(QString* error)
{
    static_assert(headerBytes == detail::envelopeBytes);
    std::size_t size = 0;
    const auto state = detail::inspectEnvelope(_buffer.constData(),
        static_cast<std::size_t>(_buffer.size()), static_cast<std::uint64_t>(_maximumPayloadBytes),
        _magic, _version, size);
    if (state == detail::EnvelopeState::Invalid) {
        if (error) *error = QStringLiteral("Invalid IPC message header.");
        _buffer.clear();
        return std::nullopt;
    }
    if (state == detail::EnvelopeState::Incomplete) return std::nullopt;
    const auto payload = _buffer.mid(headerBytes, static_cast<qsizetype>(size));
    _buffer.remove(0, headerBytes + static_cast<qsizetype>(size));
    return payload;
}

std::size_t MessageFramer::takeBuffered(char* dst, std::size_t capacity) noexcept
{
    const auto size = std::size_t(_buffer.size());
    if (size > capacity || (size && !dst)) return 0;
    if (size) std::memcpy(dst, _buffer.constData(), size);
    _buffer.clear();
    return size;
}

void MessageFramer::clear()
{
    _buffer.clear();
}

QByteArray encodeMessageFrame(const QByteArray& payload, quint32 magic, quint16 version)
{
    std::array<char, detail::envelopeBytes> header{};
    detail::writeEnvelope(header.data(), static_cast<std::uint64_t>(payload.size()), magic, version);
    QByteArray frame(header.data(), static_cast<qsizetype>(header.size()));
    frame.append(payload);
    return frame;
}
}
