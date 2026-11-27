#pragma once

#include "GraphicsEngineLocalIpcExport.h"

#include <QByteArray>
#include <QString>

#include <optional>
#include <cstddef>

namespace Ipc
{
/**
 * @brief Incremental length-prefixed message reader shared by IPC endpoints.
 *
 * The wire format is a 16-byte little-endian header followed by the payload:
 * `magic | version << 32`, then the payload byte count. A frame is never
 * accepted with an empty payload, an unknown magic/version or a payload above
 * the configured bound.
 */
class GRAPHICSENGINELOCALIPC_EXPORT MessageFramer final
{
public:
    static constexpr quint32 defaultMagic = 0x49504331u;
    static constexpr quint16 defaultVersion = 1;
    static constexpr qint64 headerBytes = 16;
    /**
     * @brief Largest single delivery `append` accepts from a byte stream.
     * @details A read can finish one frame and start the next in the same call,
     *  so the buffer bound allows one bounded frame plus one read chunk.
     */
    static constexpr qint64 readChunkBytes = 64 * 1024;

    explicit MessageFramer(qint64 maximumPayloadBytes = 16LL * 1024 * 1024,
                           quint32 magic = defaultMagic,
                           quint16 version = defaultVersion);

    /**
     * @brief Appends received bytes.
     * @details Fails once the buffer can no longer hold one bounded frame plus
     *  one read chunk, so back-to-back frames from a byte stream stay valid.
     */
    bool append(const QByteArray& bytes, QString* error);

    /**
     * @brief Returns one complete payload, or nothing when more bytes are needed.
     * @details An invalid header or payload bound clears the buffer and reports an error.
     */
    [[nodiscard]] std::optional<QByteArray> take(QString* error);

    /** Copies all buffered bytes to caller storage, or leaves them intact if it is too small. */
    std::size_t takeBuffered(char* dst, std::size_t capacity) noexcept;
    [[nodiscard]] std::size_t bufferedBytes() const noexcept { return std::size_t(_buffer.size()); }

    void clear();
    [[nodiscard]] qint64 maximumPayloadBytes() const { return _maximumPayloadBytes; }

private:
    QByteArray _buffer;
    qint64 _maximumPayloadBytes = 0;
    quint32 _magic = defaultMagic;
    quint16 _version = defaultVersion;
};

/** @brief Encodes one complete frame for MessageFramer. */
[[nodiscard]] GRAPHICSENGINELOCALIPC_EXPORT QByteArray encodeMessageFrame(
    const QByteArray& payload,
    quint32 magic = MessageFramer::defaultMagic,
    quint16 version = MessageFramer::defaultVersion);
}
