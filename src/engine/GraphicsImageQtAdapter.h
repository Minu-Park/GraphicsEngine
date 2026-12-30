#pragma once

/** Qt-owned adapter for converting a QImage into the neutral image contract. */

#include "data/GraphicsResourceAssembly.h"

#include <QImage>
#include <QRgba64>
#include <QRgbaFloat>
#include <QSysInfo>
#include <cmath>

#include <cstring>
#include <limits>
#include <utility>

/** @brief Copies a QImage into the memory of @p builder. addGraphicsImage() adds the result. */
[[nodiscard]] inline GraphicsResult<GraphicsStoredImage> graphicsImageFromQImage(
    GraphicsFrameAssembler& builder,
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
        GraphicsStoredImage result;
        result.samples = builder.seal(std::move(region));
        result.width = source.width();
        result.height = source.height();
        result.stride = width * sizeof(float);
        result.format = GraphicsPixelFormat::Mono32f;
        return result;
    }

    if (source.format() == QImage::Format_RGBX64)
    {
        // Qt supplies an opaque fourth storage word for RGB16 PNG. It is not
        // an alpha sample of the input. Copy only the three native codes.
        constexpr std::size_t bytesPerPixel = 3U * sizeof(std::uint16_t);
        const std::size_t width = static_cast<std::size_t>(source.width());
        const std::size_t height = static_cast<std::size_t>(source.height());
        if (width > static_cast<std::size_t>((std::numeric_limits<int>::max)()) / bytesPerPixel)
            return GraphicsFrameError::InvalidInput;
        const std::size_t rowBytes = width * bytesPerPixel;
        if (height > (std::numeric_limits<std::size_t>::max)() / rowBytes)
            return GraphicsFrameError::InvalidInput;
        auto reserved = builder.reserve<std::uint16_t>(width * height * 3U);
        if (!reserved) return reserved.error();
        auto region = std::move(reserved).value();
        for (int y = 0; y < source.height(); ++y)
        {
            const auto* row = reinterpret_cast<const QRgba64*>(source.constScanLine(y));
            auto* target = region.data() + static_cast<std::size_t>(y) * width * 3U;
            for (std::size_t x = 0U; x < width; ++x)
            {
                target[x * 3U] = row[x].red();
                target[x * 3U + 1U] = row[x].green();
                target[x * 3U + 2U] = row[x].blue();
            }
        }
        return GraphicsStoredImage{GraphicsFrameAssembler::asBytes(builder.seal(std::move(region))),
            source.width(), source.height(), rowBytes, GraphicsPixelFormat::RGB16};
    }
    if (source.format() == QImage::Format_RGBA64_Premultiplied)
    {
        // The neutral RGBa16 contract uses straight alpha. Let Qt remove
        // premultiplication at the original precision instead of reducing to 8 bits.
        return graphicsImageFromQImage(builder, source.convertToFormat(QImage::Format_RGBA64));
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
        GraphicsStoredImage result;
        result.samples = builder.seal(std::move(region));
        result.width = source.width();
        result.height = source.height();
        result.stride = rowBytes;
        result.format = GraphicsPixelFormat::RGBa8;
        return result;
    }

    GraphicsPixelFormat format = GraphicsPixelFormat::RGBa8;
    std::size_t alignment = 1U;
    bool needsConvert = false;
    switch (source.format())
    {
    case QImage::Format_Grayscale8: format = GraphicsPixelFormat::Mono8; break;
    case QImage::Format_Grayscale16: format = GraphicsPixelFormat::Mono16; alignment = alignof(std::uint16_t); break;
    case QImage::Format_RGB888: format = GraphicsPixelFormat::RGB8; break;
    case QImage::Format_BGR888: format = GraphicsPixelFormat::BGR8; break;
    case QImage::Format_RGBA8888: break;
    case QImage::Format_RGBA64: format = GraphicsPixelFormat::RGBa16; alignment = alignof(std::uint16_t); break;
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

    GraphicsStoredImage result;
    result.samples = builder.seal(std::move(region));
    result.width = image.width();
    result.height = image.height();
    result.stride = expectedRowBytes;
    result.format = format;
    return result;
}
