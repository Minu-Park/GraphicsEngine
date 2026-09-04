#pragma once

/** Qt-owned adapter for converting a QImage into the neutral image contract. */

#include "engine/GraphicsImage.h"

#include <QImage>

#include <cstring>
#include <limits>
#include <memory>
#include <vector>

[[nodiscard]] inline GraphicsImage graphicsImageFromQImage(const QImage& source)
{
    if (source.isNull())
    {
        return {};
    }

    QImage image = source;
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::RGBA32;
    int bitsPerPixel = 32;
    switch (source.format())
    {
    case QImage::Format_Grayscale8: format = GraphicsImagePixelFormat::Mono8; bitsPerPixel = 8; break;
    case QImage::Format_Grayscale16: format = GraphicsImagePixelFormat::Mono16; bitsPerPixel = 16; break;
    case QImage::Format_RGB888: format = GraphicsImagePixelFormat::RGB24; bitsPerPixel = 24; break;
    case QImage::Format_BGR888: format = GraphicsImagePixelFormat::BGR24; bitsPerPixel = 24; break;
    case QImage::Format_RGBA8888: break;
    default: image = source.convertToFormat(QImage::Format_RGBA8888); break;
    }

    const std::size_t rowBytes = static_cast<std::size_t>(image.bytesPerLine());
    const std::size_t height = static_cast<std::size_t>(image.height());
    if (rowBytes == 0U || height > (std::numeric_limits<std::size_t>::max)() / rowBytes
        || rowBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return {};
    }

    const std::size_t size = rowBytes * height;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(size);
    for (int y = 0; y < image.height(); ++y)
    {
        std::memcpy(bytes->data() + static_cast<std::size_t>(y) * rowBytes,
                    image.constScanLine(y), rowBytes);
    }

    GraphicsImage result;
    result.storage = std::shared_ptr<const std::uint8_t>(bytes, bytes->data());
    result.size = size;
    result.width = image.width();
    result.height = image.height();
    result.stride = static_cast<int>(rowBytes);
    result.bitsPerPixel = bitsPerPixel;
    result.pixelFormat = format;
    return result;
}
