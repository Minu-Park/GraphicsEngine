#pragma once

/**
 * @file GraphicsImage.h
 * @brief Lightweight native 2D image contract for GraphicsEngine producers.
 *
 * Device modules may include this header when they want to describe an owned
 * image payload without depending on the full scene/rendering type set.
 */

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

enum class GraphicsImagePixelFormat
{
    Unknown,
    Mono8,
    Mono10Packed,
    Mono12Packed,
    Mono14Packed,
    Mono16,
    Mono32,
    Binary,
    RGB24,
    BGR24,
    YCbCr422_8,
    YCbCr422_8_CbYCrY,
    RGBA32,
    RGB30,
    RGB48,
    BGR48,
    RGB10Packed,
    RGB12Packed,
    RGB14Packed,
    BGR10Packed,
    BGR12Packed,
    BGR14Packed,
    RGBA10Packed,
    RGBA12Packed,
    RGBA14Packed,
    RGBA64,
    BGRA32,
    BGRA10Packed,
    BGRA12Packed,
    BGRA14Packed,
    BGRA64,
    RGBX32,
    RGBX10Packed,
    RGBX12Packed,
    RGBX14Packed,
    RGBX64,
    BayerGR8,
    BayerGR10,
    BayerGR12,
    BayerGR14,
    BayerGR16,
    BayerRG8,
    BayerRG10,
    BayerRG12,
    BayerRG14,
    BayerRG16,
    BayerGB8,
    BayerGB10,
    BayerGB12,
    BayerGB14,
    BayerGB16,
    BayerBG8,
    BayerBG10,
    BayerBG12,
    BayerBG14,
    BayerBG16,
    BiColorRGBG8,
    BiColorRGBG10,
    BiColorRGBG12,
    BiColorGRGB8,
    BiColorGRGB10,
    BiColorGRGB12,
    BiColorBGRG8,
    BiColorBGRG10,
    BiColorBGRG12,
    BiColorGBGR8,
    BiColorGBGR10,
    BiColorGBGR12,
    Raw,
    Jpeg
};

enum class GraphicsImageBitAlignment
{
    Packed,
    LeastSignificant,
    MostSignificant
};

namespace GraphicsImageValidation
{
/**
 * Return the minimum number of source bits required for one logical row.
 *
 * A packed layout may use additional padding bytes in `stride`; this function
 * only describes the bytes that the declared pixel format can address.
 */
[[nodiscard]] constexpr int packedBitsPerPixel(
    const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::Mono8:
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerBG8:
    case GraphicsImagePixelFormat::BiColorRGBG8:
    case GraphicsImagePixelFormat::BiColorGRGB8:
    case GraphicsImagePixelFormat::BiColorBGRG8:
    case GraphicsImagePixelFormat::BiColorGBGR8:
        return 8;
    case GraphicsImagePixelFormat::Mono10Packed:
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerBG10:
    case GraphicsImagePixelFormat::BiColorRGBG10:
    case GraphicsImagePixelFormat::BiColorGRGB10:
    case GraphicsImagePixelFormat::BiColorBGRG10:
    case GraphicsImagePixelFormat::BiColorGBGR10:
        return 10;
    case GraphicsImagePixelFormat::Mono12Packed:
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerBG12:
    case GraphicsImagePixelFormat::BiColorRGBG12:
    case GraphicsImagePixelFormat::BiColorGRGB12:
    case GraphicsImagePixelFormat::BiColorBGRG12:
    case GraphicsImagePixelFormat::BiColorGBGR12:
        return 12;
    case GraphicsImagePixelFormat::Mono14Packed:
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerBG14:
        return 14;
    case GraphicsImagePixelFormat::Mono16:
    case GraphicsImagePixelFormat::BayerGR16:
    case GraphicsImagePixelFormat::BayerRG16:
    case GraphicsImagePixelFormat::BayerGB16:
    case GraphicsImagePixelFormat::BayerBG16:
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
        return 16;
    case GraphicsImagePixelFormat::Mono32:
    case GraphicsImagePixelFormat::RGBA32:
    case GraphicsImagePixelFormat::BGRA32:
    case GraphicsImagePixelFormat::RGBX32:
        return 32;
    case GraphicsImagePixelFormat::RGB24:
    case GraphicsImagePixelFormat::BGR24:
        return 24;
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
    case GraphicsImagePixelFormat::BGR10Packed:
        return 30;
    case GraphicsImagePixelFormat::RGB48:
    case GraphicsImagePixelFormat::BGR48:
        return 48;
    case GraphicsImagePixelFormat::RGB12Packed:
    case GraphicsImagePixelFormat::BGR12Packed:
        return 36;
    case GraphicsImagePixelFormat::RGB14Packed:
    case GraphicsImagePixelFormat::BGR14Packed:
        return 42;
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::BGRA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return 40;
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::BGRA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return 48;
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::BGRA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return 56;
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::BGRA64:
    case GraphicsImagePixelFormat::RGBX64:
        return 64;
    case GraphicsImagePixelFormat::Binary:
        return 1;
    case GraphicsImagePixelFormat::Unknown:
    case GraphicsImagePixelFormat::Raw:
    case GraphicsImagePixelFormat::Jpeg:
        return 0;
    }
    return 0;
}

[[nodiscard]] constexpr bool requiresEvenWidth(
    const GraphicsImagePixelFormat format) noexcept
{
    return format == GraphicsImagePixelFormat::YCbCr422_8
        || format == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
}

[[nodiscard]] constexpr std::size_t minimumRowBytes(
    const GraphicsImagePixelFormat format,
    const int width) noexcept
{
    if (width <= 0)
    {
        return 0U;
    }

    const auto bitsPerPixel = static_cast<std::size_t>(packedBitsPerPixel(format));
    const auto widthValue = static_cast<std::size_t>(width);
    if (bitsPerPixel == 0U
        || widthValue > (std::numeric_limits<std::size_t>::max)() / bitsPerPixel)
    {
        return 0U;
    }

    const std::size_t rowBits = widthValue * bitsPerPixel;
    if (rowBits > (std::numeric_limits<std::size_t>::max)() - 7U)
    {
        return 0U;
    }
    return (rowBits + 7U) / 8U;
}

[[nodiscard]] constexpr bool hasValidLayout(
    const GraphicsImagePixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t size) noexcept
{
    if (format == GraphicsImagePixelFormat::Unknown
        || width <= 0
        || height <= 0
        || stride <= 0
        || size == 0U)
    {
        return false;
    }

    // JPEG stores one compressed byte stream, not `height` addressable rows.
    if (format == GraphicsImagePixelFormat::Jpeg)
    {
        return true;
    }

    const auto strideValue = static_cast<std::size_t>(stride);
    const auto heightValue = static_cast<std::size_t>(height);
    if (heightValue > (std::numeric_limits<std::size_t>::max)() / strideValue
        || size < strideValue * heightValue)
    {
        return false;
    }

    // Raw is intentionally non-displayable, but its advertised rows must still
    // be backed by storage so a future explicit decoder cannot inherit a stale
    // out-of-bounds contract.
    if (format == GraphicsImagePixelFormat::Raw)
    {
        return true;
    }

    if (requiresEvenWidth(format) && (width & 1) != 0)
    {
        return false;
    }

    const std::size_t rowBytes = minimumRowBytes(format, width);
    return rowBytes != 0U && strideValue >= rowBytes;
}
}

/**
 * @brief Neutral native 2D image: shared pixel storage plus its layout.
 *
 * @details Decoders derive the pixel layout only from `pixelFormat`,
 *          `bitAlignment`, `width`, and `stride`; isValid() checks those
 *          against `size` before any byte is read.
 */
struct GraphicsImage
{
    /** Pixel bytes; shared so views and snapshots can retain a frame without copying. */
    std::shared_ptr<const std::uint8_t> storage;
    /** Readable bytes behind `storage`. */
    std::size_t size = 0;
    int width = 0;
    int height = 0;
    /** Bytes from one row start to the next; at least the format's minimum row bytes. */
    int stride = 0;
    /**
     * Producer-reported bits per pixel, kept as metadata and round-tripped by
     * scene files. It is not validated and never used for decoding; the layout
     * comes from `pixelFormat` (see GraphicsImageValidation::packedBitsPerPixel()).
     * Zero means unspecified.
     */
    int bitsPerPixel = 0;
    // The storage container can be wider than the sensor's mono code.  For
    // example, a Mono12 camera frame may be expanded into 16-bit samples.
    std::uint8_t declaredMonoSourceBits = 0;
    /** Producer-defined source format code, kept as opaque metadata. */
    int sourceFormat = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImageBitAlignment bitAlignment = GraphicsImageBitAlignment::Packed;
    /** Producer frame counter; informational. */
    std::uint64_t frameSequence = 0;

    /** @brief Returns the first pixel byte, or null without storage. */
    [[nodiscard]] const std::uint8_t* data() const noexcept
    {
        return storage.get();
    }

    /** @brief Reports whether storage, format, dimensions, and stride form a readable image. */
    [[nodiscard]] bool isValid() const noexcept
    {
        return data() != nullptr
            && GraphicsImageValidation::hasValidLayout(
                pixelFormat,
                width,
                height,
                stride,
                size);
    }
};
