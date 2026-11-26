#pragma once

/** Qt-owned adapter for converting a QImage into the neutral image contract. */

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImage.h"

#include <QImage>
#include <QRgbaFloat>
#include <cmath>

#include <cstring>
#include <limits>
#include <utility>

[[nodiscard]] inline GraphicsImage graphicsImageFromQImage(const QImage& source)
{
    if (source.isNull())
    {
        return {};
    }

    if (source.format() == QImage::Format_RGBX32FPx4 || source.format() == QImage::Format_RGBA32FPx4)
    {
        if (source.width() > (std::numeric_limits<int>::max)() / 4) return {};
        const std::size_t pixelCount = static_cast<std::size_t>(source.width()) * source.height();
        GraphicsFrameBuilder builder;
        auto reserved = builder.reserve<std::uint8_t>(pixelCount * sizeof(float), alignof(float));
        if (!reserved) return {};
        GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
        for (int y = 0; y < source.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgbaFloat32*>(source.constScanLine(y));
            for (int x = 0; x < source.width(); ++x) {
                const auto equal = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
                if (!equal(line[x].red(), line[x].green()) || !equal(line[x].red(), line[x].blue()) || line[x].alpha() != 1.0F) return {};
                const float value = line[x].red();
                std::memcpy(region.data() + (static_cast<std::size_t>(y) * source.width() + x) * sizeof(float),
                            &value, sizeof(float));
            }
        }
        GraphicsImage result;
        result.pixels = builder.seal(std::move(region));
        result.width = source.width(); result.height = source.height();
        result.stride = source.width() * 4; result.bitsPerPixel = 32; result.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
        return result;
    }
    // Unsupported floating color layouts must never silently quantize to RGBA8.
    if (source.format() >= QImage::Format_RGBX16FPx4 && source.format() <= QImage::Format_RGBA32FPx4_Premultiplied) return {};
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
    GraphicsFrameBuilder builder;
    auto reserved = builder.reserve<std::uint8_t>(size);
    if (!reserved)
    {
        return {};
    }
    GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
    for (int y = 0; y < image.height(); ++y)
    {
        std::memcpy(region.data() + static_cast<std::size_t>(y) * rowBytes,
                    image.constScanLine(y), rowBytes);
    }

    GraphicsImage result;
    result.pixels = builder.seal(std::move(region));
    result.width = image.width();
    result.height = image.height();
    result.stride = static_cast<int>(rowBytes);
    result.bitsPerPixel = bitsPerPixel;
    result.pixelFormat = format;
    return result;
}
