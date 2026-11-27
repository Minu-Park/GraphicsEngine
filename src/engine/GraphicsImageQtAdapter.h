#pragma once

/** Qt-owned adapter for converting a QImage into the neutral image contract. */

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImage.h"

#include <QImage>
#include <QRgbaFloat>
#include <QSysInfo>
#include <cmath>

#include <cstring>
#include <limits>
#include <utility>

/** @brief Converts a QImage into a GraphicsImage backed by @p builder without implicit context fallback. */
[[nodiscard]] inline GraphicsResult<GraphicsImage> graphicsImageFromQImage(
    GraphicsFrameBuilder& builder,
    const QImage& source)
{
    if (source.isNull() || source.width() <= 0 || source.height() <= 0)
    {
        return GraphicsFrameError::InvalidInput;
    }

    if (source.format() == QImage::Format_RGBX32FPx4 || source.format() == QImage::Format_RGBA32FPx4)
    {
        if (source.width() > (std::numeric_limits<int>::max)() / 4)
        {
            return GraphicsFrameError::InvalidInput;
        }
        const std::size_t width = static_cast<std::size_t>(source.width());
        const std::size_t height = static_cast<std::size_t>(source.height());
        if (height > (std::numeric_limits<std::size_t>::max)() / (width * sizeof(float)))
        {
            return GraphicsFrameError::Capacity;
        }
        const std::size_t pixelCount = width * height;
        auto reserved = builder.reserve<std::uint8_t>(pixelCount * sizeof(float), alignof(float));
        if (!reserved)
        {
            return reserved.error();
        }
        GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
        for (int y = 0; y < source.height(); ++y)
        {
            const auto* line = reinterpret_cast<const QRgbaFloat32*>(source.constScanLine(y));
            for (int x = 0; x < source.width(); ++x)
            {
                const auto equal = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
                if (!equal(line[x].red(), line[x].green())
                    || !equal(line[x].red(), line[x].blue())
                    || line[x].alpha() != 1.0F)
                {
                    return GraphicsFrameError::InvalidInput;
                }
                const float value = line[x].red();
                std::memcpy(region.data() + (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * sizeof(float),
                            &value, sizeof(float));
            }
        }
        GraphicsImage result;
        result.pixels = builder.seal(std::move(region));
        result.width = source.width();
        result.height = source.height();
        result.stride = source.width() * 4;
        result.bitsPerPixel = 32;
        result.pixelFormat = GraphicsImagePixelFormat::Mono32Float;
        return result;
    }

    // Unsupported floating color layouts must never silently quantize to RGBA8.
    if (source.format() >= QImage::Format_RGBX16FPx4 && source.format() <= QImage::Format_RGBA32FPx4_Premultiplied)
    {
        return GraphicsFrameError::InvalidInput;
    }

    const bool directBgra32 = QSysInfo::ByteOrder == QSysInfo::LittleEndian
        && (source.format() == QImage::Format_RGB32 || source.format() == QImage::Format_ARGB32);
    if (directBgra32)
    {
        if (source.width() > (std::numeric_limits<int>::max)() / 4)
        {
            return GraphicsFrameError::InvalidInput;
        }
        const std::size_t width = static_cast<std::size_t>(source.width());
        const std::size_t height = static_cast<std::size_t>(source.height());
        const std::size_t rowBytes = width * 4U;
        if (height > (std::numeric_limits<std::size_t>::max)() / rowBytes
            || static_cast<std::size_t>(source.bytesPerLine()) < rowBytes)
        {
            return GraphicsFrameError::InvalidInput;
        }
        auto reserved = builder.reserve<std::uint8_t>(rowBytes * height, 1U);
        if (!reserved)
        {
            return reserved.error();
        }
        GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
        const bool opaque = source.format() == QImage::Format_RGB32;
        for (int y = 0; y < source.height(); ++y)
        {
            const std::uint8_t* src = source.constScanLine(y);
            std::uint8_t* dst = region.data() + static_cast<std::size_t>(y) * rowBytes;
            for (std::size_t x = 0; x < width; ++x)
            {
                dst[x * 4U] = src[x * 4U + 2U];
                dst[x * 4U + 1U] = src[x * 4U + 1U];
                dst[x * 4U + 2U] = src[x * 4U];
                dst[x * 4U + 3U] = opaque ? std::uint8_t{255U} : src[x * 4U + 3U];
            }
        }
        GraphicsImage result;
        result.pixels = builder.seal(std::move(region));
        result.width = source.width();
        result.height = source.height();
        result.stride = static_cast<int>(rowBytes);
        result.bitsPerPixel = 32;
        result.pixelFormat = GraphicsImagePixelFormat::RGBA32;
        return result;
    }

    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::RGBA32;
    int bitsPerPixel = 32;
    std::size_t alignment = 1U;
    bool needsConvert = false;
    switch (source.format())
    {
    case QImage::Format_Grayscale8: format = GraphicsImagePixelFormat::Mono8; bitsPerPixel = 8; break;
    case QImage::Format_Grayscale16: format = GraphicsImagePixelFormat::Mono16; bitsPerPixel = 16; alignment = alignof(std::uint16_t); break;
    case QImage::Format_RGB888: format = GraphicsImagePixelFormat::RGB24; bitsPerPixel = 24; break;
    case QImage::Format_BGR888: format = GraphicsImagePixelFormat::BGR24; bitsPerPixel = 24; break;
    case QImage::Format_RGBA8888: break;
    default: needsConvert = true; break;
    }

    std::size_t expectedRowBytes = 0U;
    if (needsConvert)
    {
        if (source.width() > (std::numeric_limits<int>::max)() / 4)
        {
            return GraphicsFrameError::InvalidInput;
        }
        expectedRowBytes = static_cast<std::size_t>(source.width()) * 4U;
    }
    else
    {
        expectedRowBytes = static_cast<std::size_t>(source.bytesPerLine());
    }
    const std::size_t height = static_cast<std::size_t>(source.height());
    if (expectedRowBytes == 0U || height > (std::numeric_limits<std::size_t>::max)() / expectedRowBytes
        || expectedRowBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::size_t size = expectedRowBytes * height;
    auto reserved = builder.reserve<std::uint8_t>(size, alignment);
    if (!reserved)
    {
        return reserved.error();
    }
    GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();

    const QImage image = needsConvert ? source.convertToFormat(QImage::Format_RGBA8888) : source;
    if (image.isNull() || static_cast<std::size_t>(image.bytesPerLine()) != expectedRowBytes)
    {
        return GraphicsFrameError::Allocation;
    }
    for (int y = 0; y < image.height(); ++y)
    {
        std::memcpy(region.data() + static_cast<std::size_t>(y) * expectedRowBytes,
                    image.constScanLine(y), expectedRowBytes);
    }

    GraphicsImage result;
    result.pixels = builder.seal(std::move(region));
    result.width = image.width();
    result.height = image.height();
    result.stride = static_cast<int>(expectedRowBytes);
    result.bitsPerPixel = bitsPerPixel;
    result.pixelFormat = format;
    return result;
}
