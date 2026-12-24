#pragma once

/**
 * @file GraphicsImage.h
 * @brief Lightweight native 2D image contract for GraphicsEngine producers.
 *
 * Consumers include GraphicsEngine/GraphicsFrame.h, which contains this header.
 */

#include "GraphicsSpan.h"

#include <cstddef>
#include <cstdint>
#include <limits>

/**
 * @brief How the pixels of an image are stored.
 *
 * @details The RGB and BGR names without "Packed" count the bits of a whole pixel. RGB24 is
 *          what GenICam calls RGB8, BGR24 is BGR8, RGBA32 is RGBa8 and RGB48 is RGB16.
 */
enum class GraphicsImagePixelFormat
{
    // Frame records store these values: only append.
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
    Jpeg,
    Mono32Signed,
    Mono32Float
};

enum class GraphicsImageBitAlignment
{
    // Frame records store these values: only append.
    Packed,
    LeastSignificant,
    MostSignificant
};

/** @brief Pixel layout family of a GraphicsImagePixelFormat. */
enum class GraphicsImagePixelFamily : std::uint8_t
{
    Unknown,
    Mono,
    Binary,
    Rgb,
    YCbCr422,
    Bayer,
    BiColor,
    Raw,
    Jpeg
};

/** @brief Color-filter phase of a Bayer or BiColor format (the top-left 2x2 cell). */
enum class GraphicsImageCfaPattern : std::uint8_t
{
    None,
    GR,
    RG,
    GB,
    BG,
    RGBG,
    GRGB,
    BGRG,
    GBGR
};

/**
 * @brief Layout of one GraphicsImagePixelFormat.
 *
 * @details The single format table. Validation, decoding, tiling, hover, and
 *          analysis read their per-format layout from here; policies that only
 *          some consumers apply (for example which formats honor
 *          `declaredMonoSourceBits`) stay with those consumers.
 */
struct GraphicsImagePixelFormatInfo
{
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Unknown;
    /** Display name, for example "Mono 12 Packed". */
    const char* name = "Unknown";
    GraphicsImagePixelFamily family = GraphicsImagePixelFamily::Unknown;
    /** Bits per stored component; 0 for Unknown, Raw, and Jpeg. */
    std::uint8_t componentBits = 0;
    /** Stored components per pixel (YCbCr 4:2:2 stores two per pixel). */
    std::uint8_t componentCount = 0;
    /** Blue is stored first. */
    bool bgr = false;
    /** The fourth component is alpha (RGBX formats pad instead). */
    bool alpha = false;
    /** YCbCr 4:2:2 stores Cb before the first luma sample (CbYCrY). */
    bool cbFirst = false;
    GraphicsImageCfaPattern cfa = GraphicsImageCfaPattern::None;

    /** @brief Returns the minimum packed bits per pixel. */
    [[nodiscard]] constexpr int packedBitsPerPixel() const noexcept
    {
        return static_cast<int>(componentBits) * static_cast<int>(componentCount);
    }
};

namespace graphics_image_detail::PixelFormatTable
{
using Format = GraphicsImagePixelFormat;
using Family = GraphicsImagePixelFamily;
using Cfa = GraphicsImageCfaPattern;
using Info = GraphicsImagePixelFormatInfo;

constexpr Info none(const Format format, const char* name, const Family family) noexcept
{
    return {format, name, family};
}
constexpr Info mono(const Format format, const char* name, const std::uint8_t bits) noexcept
{
    return {format, name, Family::Mono, bits, 1U, false, false, false, Cfa::None};
}
constexpr Info rgb(const Format format, const char* name, const std::uint8_t bits,
                   const std::uint8_t count, const bool bgr, const bool alpha) noexcept
{
    return {format, name, Family::Rgb, bits, count, bgr, alpha, false, Cfa::None};
}
constexpr Info cfa(const Format format, const char* name, const Family family,
                   const std::uint8_t bits, const Cfa pattern) noexcept
{
    return {format, name, family, bits, 1U, false, false, false, pattern};
}

/** Indexed by the GraphicsImagePixelFormat value. */
inline constexpr Info kFormats[] = {
    none(Format::Unknown, "Unknown", Family::Unknown),
    mono(Format::Mono8, "Mono 8", 8U),
    mono(Format::Mono10Packed, "Mono 10 Packed", 10U),
    mono(Format::Mono12Packed, "Mono 12 Packed", 12U),
    mono(Format::Mono14Packed, "Mono 14 Packed", 14U),
    mono(Format::Mono16, "Mono 16", 16U),
    mono(Format::Mono32, "Mono 32", 32U),
    {Format::Binary, "Binary", Family::Binary, 1U, 1U},
    rgb(Format::RGB24, "RGB 24", 8U, 3U, false, false),
    rgb(Format::BGR24, "BGR 24", 8U, 3U, true, false),
    {Format::YCbCr422_8, "YCbCr 422 8", Family::YCbCr422, 8U, 2U},
    {Format::YCbCr422_8_CbYCrY, "YCbCr 422 CbYCrY 8", Family::YCbCr422, 8U, 2U, false, false, true},
    rgb(Format::RGBA32, "RGBA 32", 8U, 4U, false, true),
    // RGB30 is stored like RGB10Packed: three packed 10-bit components.
    rgb(Format::RGB30, "RGB 30", 10U, 3U, false, false),
    rgb(Format::RGB48, "RGB 48", 16U, 3U, false, false),
    rgb(Format::BGR48, "BGR 48", 16U, 3U, true, false),
    rgb(Format::RGB10Packed, "RGB 10 Packed", 10U, 3U, false, false),
    rgb(Format::RGB12Packed, "RGB 12 Packed", 12U, 3U, false, false),
    rgb(Format::RGB14Packed, "RGB 14 Packed", 14U, 3U, false, false),
    rgb(Format::BGR10Packed, "BGR 10 Packed", 10U, 3U, true, false),
    rgb(Format::BGR12Packed, "BGR 12 Packed", 12U, 3U, true, false),
    rgb(Format::BGR14Packed, "BGR 14 Packed", 14U, 3U, true, false),
    rgb(Format::RGBA10Packed, "RGBA 10 Packed", 10U, 4U, false, true),
    rgb(Format::RGBA12Packed, "RGBA 12 Packed", 12U, 4U, false, true),
    rgb(Format::RGBA14Packed, "RGBA 14 Packed", 14U, 4U, false, true),
    rgb(Format::RGBA64, "RGBA 64", 16U, 4U, false, true),
    rgb(Format::BGRA32, "BGRA 32", 8U, 4U, true, true),
    rgb(Format::BGRA10Packed, "BGRA 10 Packed", 10U, 4U, true, true),
    rgb(Format::BGRA12Packed, "BGRA 12 Packed", 12U, 4U, true, true),
    rgb(Format::BGRA14Packed, "BGRA 14 Packed", 14U, 4U, true, true),
    rgb(Format::BGRA64, "BGRA 64", 16U, 4U, true, true),
    rgb(Format::RGBX32, "RGBX 32", 8U, 4U, false, false),
    rgb(Format::RGBX10Packed, "RGBX 10 Packed", 10U, 4U, false, false),
    rgb(Format::RGBX12Packed, "RGBX 12 Packed", 12U, 4U, false, false),
    rgb(Format::RGBX14Packed, "RGBX 14 Packed", 14U, 4U, false, false),
    rgb(Format::RGBX64, "RGBX 64", 16U, 4U, false, false),
    cfa(Format::BayerGR8, "Bayer GR 8", Family::Bayer, 8U, Cfa::GR),
    cfa(Format::BayerGR10, "Bayer GR 10", Family::Bayer, 10U, Cfa::GR),
    cfa(Format::BayerGR12, "Bayer GR 12", Family::Bayer, 12U, Cfa::GR),
    cfa(Format::BayerGR14, "Bayer GR 14", Family::Bayer, 14U, Cfa::GR),
    cfa(Format::BayerGR16, "Bayer GR 16", Family::Bayer, 16U, Cfa::GR),
    cfa(Format::BayerRG8, "Bayer RG 8", Family::Bayer, 8U, Cfa::RG),
    cfa(Format::BayerRG10, "Bayer RG 10", Family::Bayer, 10U, Cfa::RG),
    cfa(Format::BayerRG12, "Bayer RG 12", Family::Bayer, 12U, Cfa::RG),
    cfa(Format::BayerRG14, "Bayer RG 14", Family::Bayer, 14U, Cfa::RG),
    cfa(Format::BayerRG16, "Bayer RG 16", Family::Bayer, 16U, Cfa::RG),
    cfa(Format::BayerGB8, "Bayer GB 8", Family::Bayer, 8U, Cfa::GB),
    cfa(Format::BayerGB10, "Bayer GB 10", Family::Bayer, 10U, Cfa::GB),
    cfa(Format::BayerGB12, "Bayer GB 12", Family::Bayer, 12U, Cfa::GB),
    cfa(Format::BayerGB14, "Bayer GB 14", Family::Bayer, 14U, Cfa::GB),
    cfa(Format::BayerGB16, "Bayer GB 16", Family::Bayer, 16U, Cfa::GB),
    cfa(Format::BayerBG8, "Bayer BG 8", Family::Bayer, 8U, Cfa::BG),
    cfa(Format::BayerBG10, "Bayer BG 10", Family::Bayer, 10U, Cfa::BG),
    cfa(Format::BayerBG12, "Bayer BG 12", Family::Bayer, 12U, Cfa::BG),
    cfa(Format::BayerBG14, "Bayer BG 14", Family::Bayer, 14U, Cfa::BG),
    cfa(Format::BayerBG16, "Bayer BG 16", Family::Bayer, 16U, Cfa::BG),
    cfa(Format::BiColorRGBG8, "BiColor RGBG 8", Family::BiColor, 8U, Cfa::RGBG),
    cfa(Format::BiColorRGBG10, "BiColor RGBG 10", Family::BiColor, 10U, Cfa::RGBG),
    cfa(Format::BiColorRGBG12, "BiColor RGBG 12", Family::BiColor, 12U, Cfa::RGBG),
    cfa(Format::BiColorGRGB8, "BiColor GRGB 8", Family::BiColor, 8U, Cfa::GRGB),
    cfa(Format::BiColorGRGB10, "BiColor GRGB 10", Family::BiColor, 10U, Cfa::GRGB),
    cfa(Format::BiColorGRGB12, "BiColor GRGB 12", Family::BiColor, 12U, Cfa::GRGB),
    cfa(Format::BiColorBGRG8, "BiColor BGRG 8", Family::BiColor, 8U, Cfa::BGRG),
    cfa(Format::BiColorBGRG10, "BiColor BGRG 10", Family::BiColor, 10U, Cfa::BGRG),
    cfa(Format::BiColorBGRG12, "BiColor BGRG 12", Family::BiColor, 12U, Cfa::BGRG),
    cfa(Format::BiColorGBGR8, "BiColor GBGR 8", Family::BiColor, 8U, Cfa::GBGR),
    cfa(Format::BiColorGBGR10, "BiColor GBGR 10", Family::BiColor, 10U, Cfa::GBGR),
    cfa(Format::BiColorGBGR12, "BiColor GBGR 12", Family::BiColor, 12U, Cfa::GBGR),
    none(Format::Raw, "Raw", Family::Raw),
    none(Format::Jpeg, "JPEG", Family::Jpeg),
    mono(Format::Mono32Signed, "Mono 32 Signed", 32U),
    mono(Format::Mono32Float, "Mono 32 Float", 32U),
};

inline constexpr std::size_t kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);

constexpr bool isIndexedByFormat() noexcept
{
    for (std::size_t index = 0; index < kFormatCount; ++index)
    {
        if (static_cast<std::size_t>(kFormats[index].format) != index)
        {
            return false;
        }
    }
    return true;
}

// Scene files persist the enum ordinal and validate against this format table.
static_assert(kFormatCount == static_cast<std::size_t>(Format::Mono32Float) + 1U,
              "every GraphicsImagePixelFormat needs one table entry");
static_assert(isIndexedByFormat(), "table entries must follow the enum order");
}

/** @brief Returns the layout of @p format; out-of-range values describe Unknown. */
[[nodiscard]] constexpr const GraphicsImagePixelFormatInfo& graphicsImagePixelFormatInfo(
    const GraphicsImagePixelFormat format) noexcept
{
    const auto index = static_cast<std::size_t>(format);
    return index < graphics_image_detail::PixelFormatTable::kFormatCount
        ? graphics_image_detail::PixelFormatTable::kFormats[index]
        : graphics_image_detail::PixelFormatTable::kFormats[0];
}

/** @brief First failed rule when validating or writing a native image. */
enum class GraphicsImageFailure
{
    None,
    MissingBytes,
    InvalidDimensions,
    UnsupportedFormat,
    InvalidStride,
    StrideBelowMinimum,
    ExtentOverflow,
    TruncatedBytes,
    OddWidth,
    UnsupportedConversion,
    ExcessBytes,
    StorageRefused
};

namespace graphics_image_detail
{
[[nodiscard]] constexpr const char* failureText(const GraphicsImageFailure failure) noexcept
{
    switch (failure)
    {
    case GraphicsImageFailure::None: break;
    case GraphicsImageFailure::MissingBytes: return "there are no image bytes";
    case GraphicsImageFailure::InvalidDimensions: return "width and height must be positive";
    case GraphicsImageFailure::UnsupportedFormat: return "the pixel format is unknown";
    case GraphicsImageFailure::InvalidStride: return "the stride is missing, negative or too large";
    case GraphicsImageFailure::StrideBelowMinimum: return "the stride is smaller than one row";
    case GraphicsImageFailure::ExtentOverflow: return "the image is too large";
    case GraphicsImageFailure::TruncatedBytes: return "there are fewer bytes than stride * height";
    case GraphicsImageFailure::OddWidth: return "the pixel format needs an even width";
    case GraphicsImageFailure::UnsupportedConversion: return "the conversion does not fit the pixel format";
    case GraphicsImageFailure::ExcessBytes: return "there are more bytes than the image needs";
    case GraphicsImageFailure::StorageRefused: return "the memory for the image was refused";
    }
    return "";
}
} // namespace graphics_image_detail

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
    return graphicsImagePixelFormatInfo(format).packedBitsPerPixel();
}

[[nodiscard]] constexpr bool requiresEvenWidth(
    const GraphicsImagePixelFormat format) noexcept
{
    return graphicsImagePixelFormatInfo(format).family == GraphicsImagePixelFamily::YCbCr422;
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

/** @brief Reports the failed layout rule in validation order. */
[[nodiscard]] constexpr GraphicsImageFailure layoutFailure(
    const GraphicsImagePixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t size) noexcept
{
    if (format == GraphicsImagePixelFormat::Unknown)
    {
        return GraphicsImageFailure::UnsupportedFormat;
    }
    if (width <= 0 || height <= 0)
    {
        return GraphicsImageFailure::InvalidDimensions;
    }
    if (stride <= 0)
    {
        return GraphicsImageFailure::InvalidStride;
    }
    if (size == 0U)
    {
        return GraphicsImageFailure::MissingBytes;
    }

    // JPEG stores one compressed byte stream, not `height` addressable rows.
    if (format == GraphicsImagePixelFormat::Jpeg)
    {
        return GraphicsImageFailure::None;
    }

    const auto strideValue = static_cast<std::size_t>(stride);
    const auto heightValue = static_cast<std::size_t>(height);
    if (heightValue > (std::numeric_limits<std::size_t>::max)() / strideValue)
    {
        return GraphicsImageFailure::ExtentOverflow;
    }
    if (size < strideValue * heightValue)
    {
        return GraphicsImageFailure::TruncatedBytes;
    }

    // Raw is intentionally non-displayable, but its advertised rows must still
    // be backed by storage so a future explicit decoder cannot inherit a stale
    // out-of-bounds contract.
    if (format == GraphicsImagePixelFormat::Raw)
    {
        return GraphicsImageFailure::None;
    }

    if (requiresEvenWidth(format) && (width & 1) != 0)
    {
        return GraphicsImageFailure::OddWidth;
    }

    const std::size_t rowBytes = minimumRowBytes(format, width);
    if (rowBytes == 0U)
    {
        return packedBitsPerPixel(format) == 0
            ? GraphicsImageFailure::UnsupportedFormat
            : GraphicsImageFailure::ExtentOverflow;
    }
    return strideValue >= rowBytes
        ? GraphicsImageFailure::None : GraphicsImageFailure::StrideBelowMinimum;
}

[[nodiscard]] constexpr bool hasValidLayout(
    const GraphicsImagePixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t size) noexcept
{
    return layoutFailure(format, width, height, stride, size) == GraphicsImageFailure::None;
}
}

/**
 * @brief Neutral native 2D image: immutable pixel span plus its layout.
 *
 * @details Decoders derive the pixel layout only from `pixelFormat`,
 *          `bitAlignment`, `width`, and `stride`; isValid() checks those
 *          against `pixels.size()` before any byte is read.
 */
struct GraphicsImage
{
    /** Immutable pixel bytes sharing an allocation across views and snapshots. */
    GraphicsSpan<std::uint8_t> pixels;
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
    /**
     * Counter of this image when the images of one frame are counted separately; informational.
     * The number of the frame itself is GraphicsFrameMetadata::frameIndex.
     */
    std::uint64_t frameSequence = 0;

    /** @brief Returns the first pixel byte, or null without storage. */
    [[nodiscard]] const std::uint8_t* data() const noexcept
    {
        return pixels.data();
    }

    /** @brief Reports whether storage, format, dimensions, and stride form a readable image. */
    [[nodiscard]] bool isValid() const noexcept;
};

namespace graphics_frame_detail
{
/** Why a frame cannot hold @p image, or null. */
[[nodiscard]] inline const char* payloadProblem(const GraphicsImage& image) noexcept
{
    const GraphicsImageFailure failure = GraphicsImageValidation::layoutFailure(
        image.pixelFormat, image.width, image.height, image.stride, image.pixels.size());
    if (failure != GraphicsImageFailure::None) return graphics_image_detail::failureText(failure);
    if (static_cast<unsigned>(image.bitAlignment) > static_cast<unsigned>(GraphicsImageBitAlignment::MostSignificant))
        return "the bit alignment is unknown";
    return nullptr;
}
} // namespace graphics_frame_detail

inline bool GraphicsImage::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
