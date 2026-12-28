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
 * @brief What the samples of an image mean: their components, order and bit depth.
 *
 * @details How samples of 10, 12 and 14 bits lie in memory is stated apart, by
 *          GraphicsImagePacking. RGB24, BGR24, RGBA32, RGBX32, BGRX32, RGB48 and RGBA64 count the bits
 *          of a whole pixel: RGB24 is what GenICam calls RGB8, BGR24 is BGR8, RGBA32 is RGBa8 and
 *          RGB48 is RGB16. RGB10, RGB12 and RGB14 count the bits of one component, as GenICam does.
 *          A BiColor pixel has two components, and its colors take turns along each row: BiColorRGBG
 *          stores red and green in even columns, blue and green in odd ones.
 */
enum class GraphicsImagePixelFormat
{
    // Frame records store these values: from release 1.0.0 on, only append.
    Unknown,
    Mono8,
    Mono10,
    Mono12,
    Mono14,
    Mono16,
    Mono32,
    Binary,
    RGB24,
    BGR24,
    YCbCr422_8,
    YCbCr422_8_CbYCrY,
    RGBA32,
    RGB48,
    BGR48,
    RGB10,
    RGB12,
    RGB14,
    BGR10,
    BGR12,
    BGR14,
    RGBA10,
    RGBA12,
    RGBA14,
    RGBA64,
    BGRA32,
    BGRA10,
    BGRA12,
    BGRA14,
    BGRA64,
    RGBX32,
    RGBX10,
    RGBX12,
    RGBX14,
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
    Mono32Float,
    /** Three 8-bit B, G, R color codes and one non-sample X byte. */
    BGRX32
};

/**
 * @brief How samples of 10, 12 and 14 bits lie in memory.
 *
 * @details Every other depth fills its bytes and uses Packed. Each row starts at a byte. A
 *          device that starts a row inside a byte needs its rows written once to such a layout.
 *          16-bit words are little-endian.
 */
enum class GraphicsImagePacking
{
    // Frame records store these values: from release 1.0.0 on, only append.
    /** Samples follow each other without gaps, lowest bit first. GenICam names end in "p": Mono12p. */
    Packed,
    /** One sample in the low bits of each 16-bit word. GenICam names have no suffix: Mono12. */
    LowBits,
    /** One sample in the high bits of each 16-bit word. */
    HighBits,
    /**
     * Two samples of 10 or 12 bits in three bytes: the high eight bits of the first, the low bits
     * of both, the high eight bits of the second. GigE Vision names end in "Packed": Mono12Packed.
     * Only for formats with one component.
     */
    PackedPairs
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

/** @brief Color-filter phase: the top-left 2x2 cell of Bayer, the first two pixels of a BiColor row. */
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
    /** Display name, for example "Mono 12". */
    const char* name = "Unknown";
    GraphicsImagePixelFamily family = GraphicsImagePixelFamily::Unknown;
    /** Bits per stored component; 0 for Unknown, Raw, and Jpeg. */
    std::uint8_t componentBits = 0;
    /** Stored components per pixel (YCbCr 4:2:2 and BiColor store two per pixel). */
    std::uint8_t componentCount = 0;
    /** Blue is stored first. */
    bool bgr = false;
    /** The fourth component is alpha (RGBX formats pad instead). */
    bool alpha = false;
    /** YCbCr 4:2:2 stores Cb before the first luma sample (CbYCrY). */
    bool cbFirst = false;
    GraphicsImageCfaPattern cfa = GraphicsImageCfaPattern::None;

    /** @brief Returns the bits of one pixel without the gaps that a packing leaves. */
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
constexpr Info bayer(const Format format, const char* name, const std::uint8_t bits, const Cfa pattern) noexcept
{
    return {format, name, Family::Bayer, bits, 1U, false, false, false, pattern};
}
constexpr Info biColor(const Format format, const char* name, const std::uint8_t bits, const Cfa pattern) noexcept
{
    return {format, name, Family::BiColor, bits, 2U, false, false, false, pattern};
}

/** Indexed by the GraphicsImagePixelFormat value. */
inline constexpr Info kFormats[] = {
    none(Format::Unknown, "Unknown", Family::Unknown),
    mono(Format::Mono8, "Mono 8", 8U),
    mono(Format::Mono10, "Mono 10", 10U),
    mono(Format::Mono12, "Mono 12", 12U),
    mono(Format::Mono14, "Mono 14", 14U),
    mono(Format::Mono16, "Mono 16", 16U),
    mono(Format::Mono32, "Mono 32", 32U),
    {Format::Binary, "Binary", Family::Binary, 1U, 1U},
    rgb(Format::RGB24, "RGB 24", 8U, 3U, false, false),
    rgb(Format::BGR24, "BGR 24", 8U, 3U, true, false),
    {Format::YCbCr422_8, "YCbCr 422 8", Family::YCbCr422, 8U, 2U},
    {Format::YCbCr422_8_CbYCrY, "YCbCr 422 CbYCrY 8", Family::YCbCr422, 8U, 2U, false, false, true},
    rgb(Format::RGBA32, "RGBA 32", 8U, 4U, false, true),
    rgb(Format::RGB48, "RGB 48", 16U, 3U, false, false),
    rgb(Format::BGR48, "BGR 48", 16U, 3U, true, false),
    rgb(Format::RGB10, "RGB 10", 10U, 3U, false, false),
    rgb(Format::RGB12, "RGB 12", 12U, 3U, false, false),
    rgb(Format::RGB14, "RGB 14", 14U, 3U, false, false),
    rgb(Format::BGR10, "BGR 10", 10U, 3U, true, false),
    rgb(Format::BGR12, "BGR 12", 12U, 3U, true, false),
    rgb(Format::BGR14, "BGR 14", 14U, 3U, true, false),
    rgb(Format::RGBA10, "RGBA 10", 10U, 4U, false, true),
    rgb(Format::RGBA12, "RGBA 12", 12U, 4U, false, true),
    rgb(Format::RGBA14, "RGBA 14", 14U, 4U, false, true),
    rgb(Format::RGBA64, "RGBA 64", 16U, 4U, false, true),
    rgb(Format::BGRA32, "BGRA 32", 8U, 4U, true, true),
    rgb(Format::BGRA10, "BGRA 10", 10U, 4U, true, true),
    rgb(Format::BGRA12, "BGRA 12", 12U, 4U, true, true),
    rgb(Format::BGRA14, "BGRA 14", 14U, 4U, true, true),
    rgb(Format::BGRA64, "BGRA 64", 16U, 4U, true, true),
    rgb(Format::RGBX32, "RGBX 32", 8U, 4U, false, false),
    rgb(Format::RGBX10, "RGBX 10", 10U, 4U, false, false),
    rgb(Format::RGBX12, "RGBX 12", 12U, 4U, false, false),
    rgb(Format::RGBX14, "RGBX 14", 14U, 4U, false, false),
    rgb(Format::RGBX64, "RGBX 64", 16U, 4U, false, false),
    bayer(Format::BayerGR8, "Bayer GR 8", 8U, Cfa::GR),
    bayer(Format::BayerGR10, "Bayer GR 10", 10U, Cfa::GR),
    bayer(Format::BayerGR12, "Bayer GR 12", 12U, Cfa::GR),
    bayer(Format::BayerGR14, "Bayer GR 14", 14U, Cfa::GR),
    bayer(Format::BayerGR16, "Bayer GR 16", 16U, Cfa::GR),
    bayer(Format::BayerRG8, "Bayer RG 8", 8U, Cfa::RG),
    bayer(Format::BayerRG10, "Bayer RG 10", 10U, Cfa::RG),
    bayer(Format::BayerRG12, "Bayer RG 12", 12U, Cfa::RG),
    bayer(Format::BayerRG14, "Bayer RG 14", 14U, Cfa::RG),
    bayer(Format::BayerRG16, "Bayer RG 16", 16U, Cfa::RG),
    bayer(Format::BayerGB8, "Bayer GB 8", 8U, Cfa::GB),
    bayer(Format::BayerGB10, "Bayer GB 10", 10U, Cfa::GB),
    bayer(Format::BayerGB12, "Bayer GB 12", 12U, Cfa::GB),
    bayer(Format::BayerGB14, "Bayer GB 14", 14U, Cfa::GB),
    bayer(Format::BayerGB16, "Bayer GB 16", 16U, Cfa::GB),
    bayer(Format::BayerBG8, "Bayer BG 8", 8U, Cfa::BG),
    bayer(Format::BayerBG10, "Bayer BG 10", 10U, Cfa::BG),
    bayer(Format::BayerBG12, "Bayer BG 12", 12U, Cfa::BG),
    bayer(Format::BayerBG14, "Bayer BG 14", 14U, Cfa::BG),
    bayer(Format::BayerBG16, "Bayer BG 16", 16U, Cfa::BG),
    biColor(Format::BiColorRGBG8, "BiColor RGBG 8", 8U, Cfa::RGBG),
    biColor(Format::BiColorRGBG10, "BiColor RGBG 10", 10U, Cfa::RGBG),
    biColor(Format::BiColorRGBG12, "BiColor RGBG 12", 12U, Cfa::RGBG),
    biColor(Format::BiColorGRGB8, "BiColor GRGB 8", 8U, Cfa::GRGB),
    biColor(Format::BiColorGRGB10, "BiColor GRGB 10", 10U, Cfa::GRGB),
    biColor(Format::BiColorGRGB12, "BiColor GRGB 12", 12U, Cfa::GRGB),
    biColor(Format::BiColorBGRG8, "BiColor BGRG 8", 8U, Cfa::BGRG),
    biColor(Format::BiColorBGRG10, "BiColor BGRG 10", 10U, Cfa::BGRG),
    biColor(Format::BiColorBGRG12, "BiColor BGRG 12", 12U, Cfa::BGRG),
    biColor(Format::BiColorGBGR8, "BiColor GBGR 8", 8U, Cfa::GBGR),
    biColor(Format::BiColorGBGR10, "BiColor GBGR 10", 10U, Cfa::GBGR),
    biColor(Format::BiColorGBGR12, "BiColor GBGR 12", 12U, Cfa::GBGR),
    none(Format::Raw, "Raw", Family::Raw),
    none(Format::Jpeg, "JPEG", Family::Jpeg),
    mono(Format::Mono32Signed, "Mono 32 Signed", 32U),
    mono(Format::Mono32Float, "Mono 32 Float", 32U),
    rgb(Format::BGRX32, "BGRX 32", 8U, 4U, true, false),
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
static_assert(kFormatCount == static_cast<std::size_t>(Format::BGRX32) + 1U,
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
    StorageRefused,
    UnsupportedPacking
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
    case GraphicsImageFailure::UnsupportedPacking: return "the pixel format cannot have this packing";
    }
    return "";
}
} // namespace graphics_image_detail

namespace GraphicsImageValidation
{
/** Bits of one pixel without the gaps that a packing leaves; zero for a layout without pixels. */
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

/** Reports whether samples of @p format can lie in memory as @p packing says. */
[[nodiscard]] constexpr bool supportsPacking(
    const GraphicsImagePixelFormat format,
    const GraphicsImagePacking packing) noexcept
{
    const auto& info = graphicsImagePixelFormatInfo(format);
    const bool hasGaps = info.componentBits > 8U && info.componentBits < 16U;
    switch (packing)
    {
    case GraphicsImagePacking::Packed: return true;
    case GraphicsImagePacking::LowBits:
    case GraphicsImagePacking::HighBits: return hasGaps;
    case GraphicsImagePacking::PackedPairs:
        return hasGaps && info.componentBits <= 12U && info.componentCount == 1U;
    }
    return false;
}

/** Bits from one pixel to the next in memory; zero when @p format cannot have this packing. */
[[nodiscard]] constexpr int storedBitsPerPixel(
    const GraphicsImagePixelFormat format,
    const GraphicsImagePacking packing) noexcept
{
    if (!supportsPacking(format, packing)) return 0;
    const auto& info = graphicsImagePixelFormatInfo(format);
    const int sampleBits = packing == GraphicsImagePacking::Packed ? info.componentBits
        : packing == GraphicsImagePacking::PackedPairs ? 12 : 16;
    return sampleBits * info.componentCount;
}

/** Bytes that the pixels of one row take, without the padding that a stride may add. */
[[nodiscard]] constexpr std::size_t minimumRowBytes(
    const GraphicsImagePixelFormat format,
    const GraphicsImagePacking packing,
    const int width) noexcept
{
    if (width <= 0)
    {
        return 0U;
    }

    const auto bitsPerPixel = static_cast<std::size_t>(storedBitsPerPixel(format, packing));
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
    const GraphicsImagePacking packing,
    const int width,
    const int height,
    const int stride,
    const std::size_t size) noexcept
{
    if (format == GraphicsImagePixelFormat::Unknown)
    {
        return GraphicsImageFailure::UnsupportedFormat;
    }
    if (!supportsPacking(format, packing))
    {
        return GraphicsImageFailure::UnsupportedPacking;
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

    const std::size_t rowBytes = minimumRowBytes(format, packing, width);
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
    const GraphicsImagePacking packing,
    const int width,
    const int height,
    const int stride,
    const std::size_t size) noexcept
{
    return layoutFailure(format, packing, width, height, stride, size) == GraphicsImageFailure::None;
}
}

/**
 * @brief Neutral native 2D image: immutable pixel span plus its layout.
 *
 * @details Decoders derive the pixel layout only from `pixelFormat`,
 *          `packing`, `width`, and `stride`; isValid() checks those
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
     * comes from `pixelFormat` and `packing` (see GraphicsImageValidation::storedBitsPerPixel()).
     * Zero means unspecified.
     */
    int bitsPerPixel = 0;
    // The storage container can be wider than the sensor's mono code.  For
    // example, a Mono12 camera frame may be expanded into 16-bit samples.
    std::uint8_t declaredMonoSourceBits = 0;
    /** Producer-defined source format code, kept as opaque metadata. */
    int sourceFormat = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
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
        image.pixelFormat, image.packing, image.width, image.height, image.stride, image.pixels.size());
    return failure == GraphicsImageFailure::None ? nullptr : graphics_image_detail::failureText(failure);
}
} // namespace graphics_frame_detail

inline bool GraphicsImage::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
