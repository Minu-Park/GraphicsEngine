#include "ipc/MessageFramer.h"

#include <QtEndian>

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
    if (_buffer.size() < qsizetype(headerBytes)) return std::nullopt;
    quint64 header[2]{};
    std::memcpy(header, _buffer.constData(), sizeof(header));
    const quint64 identity = qFromLittleEndian(header[0]);
    const quint64 size = qFromLittleEndian(header[1]);
    if (quint32(identity) != _magic || (identity >> 32) != _version
        || size == 0 || quint64(_maximumPayloadBytes) < size) {
        if (error) *error = QStringLiteral("Invalid IPC message header.");
        _buffer.clear();
        return std::nullopt;
    }
    if (_buffer.size() < qsizetype(headerBytes + qint64(size))) return std::nullopt;
    const auto payload = _buffer.mid(qsizetype(headerBytes), qsizetype(size));
    _buffer.remove(0, qsizetype(headerBytes + qint64(size)));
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
    quint64 header[2]{};
    header[0] = qToLittleEndian(quint64(magic) | (quint64(version) << 32));
    header[1] = qToLittleEndian(quint64(payload.size()));
    QByteArray frame(reinterpret_cast<const char*>(header), sizeof(header));
    frame.append(payload);
    return frame;
}
}
