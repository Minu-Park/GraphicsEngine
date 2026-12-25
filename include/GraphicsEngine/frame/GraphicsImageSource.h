#pragma once

/**
 * @file GraphicsImageSource.h
 * @brief Description of existing image samples that a frame copies.
 */

#include "GraphicsImage.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

/** @brief Change applied to image samples while they are copied into a frame. */
enum class GraphicsImageConversion
{
    /** Copy every source byte unchanged. */
    Copy,
    /** Reverse the byte order of 16-bit or 32-bit samples. */
    SwapByteOrder,
    /** Shift 16-bit samples right until the significant bits are the lowest ones. */
    ShiftMono16,
    /** Clamp 16-bit samples to 255 and store one byte per sample. */
    NarrowMono16To8
};

/**
 * @brief Existing image samples and their layout.
 *
 * Only the first four members are needed for an image whose rows follow each other
 * without padding.
 */
struct GraphicsImageSource
{
    /** First sample. */
    const void* data = nullptr;
    int width = 0;
    int height = 0;
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Unknown;
    /** Bytes from one source row to the next; zero means no padding between rows. */
    int stride = 0;
    /**
     * Readable bytes behind `data`; zero means that every row is present. Samples past the
     * end become zero. A JPEG needs it, because its size does not follow from its shape.
     */
    std::size_t bytes = 0;
    GraphicsImageConversion conversion = GraphicsImageConversion::Copy;
    /** Significant bits of a wider sample, for example 12 for Mono12 in 16 bits; zero means unknown. ShiftMono16 needs it. */
    std::uint8_t significantBits = 0;
    /** How samples of 10, 12 and 14 bits lie in memory. The image keeps it. */
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;

    /** @brief Reports why these samples cannot become an image, or None. */
    [[nodiscard]] GraphicsImageFailure failure() const noexcept;
};

namespace graphics_image_detail
{
/** Layout of the image that a source becomes, and of the source rows it reads. */
struct ImagePlan
{
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Unknown;
    std::size_t stride = 0;
    std::size_t bytes = 0;
    std::size_t alignment = 1;
    std::size_t sourceStride = 0;
    std::size_t sourceRowBytes = 0;
};

/** Bytes of the word that holds one sample; one for samples that share bytes. */
[[nodiscard]] constexpr std::size_t componentAlignment(const GraphicsImagePixelFormat format,
                                                       const GraphicsImagePacking packing) noexcept
{
    const auto bits = graphicsImagePixelFormatInfo(format).componentBits;
    const bool words = packing == GraphicsImagePacking::LowBits || packing == GraphicsImagePacking::HighBits;
    return bits >= 32U ? 4U : bits >= 16U || words ? 2U : 1U;
}

/** Does not look at the samples, so it also plans an image that the producer fills. */
[[nodiscard]] inline GraphicsImageFailure planImage(const GraphicsImageSource& source, ImagePlan& plan) noexcept
{
    constexpr auto maximumStride = static_cast<std::size_t>((std::numeric_limits<int>::max)());
    if (source.width <= 0 || source.height <= 0) return GraphicsImageFailure::InvalidDimensions;
    if (source.stride < 0) return GraphicsImageFailure::InvalidStride;
    const auto height = static_cast<std::size_t>(source.height);
    const bool copies = source.conversion == GraphicsImageConversion::Copy;

    plan = {};
    plan.format = source.format;
    plan.alignment = componentAlignment(source.format, source.packing);
    if (!GraphicsImageValidation::supportsPacking(source.format, source.packing))
        return GraphicsImageFailure::UnsupportedPacking;
    if (source.format == GraphicsImagePixelFormat::Jpeg)
    {
        if (!copies) return GraphicsImageFailure::UnsupportedConversion;
        if (source.bytes == 0U) return GraphicsImageFailure::MissingBytes;
        plan.stride = static_cast<std::size_t>(source.stride > 0 ? source.stride : source.width);
        plan.bytes = source.bytes;
        return GraphicsImageFailure::None;
    }
    if (source.format == GraphicsImagePixelFormat::Raw)
    {
        // The rows of an opaque layout are known only from the stride.
        if (!copies) return GraphicsImageFailure::UnsupportedConversion;
        if (source.stride == 0) return GraphicsImageFailure::InvalidStride;
        plan.sourceRowBytes = static_cast<std::size_t>(source.stride);
    }
    else
    {
        if (GraphicsImageValidation::packedBitsPerPixel(source.format) == 0)
            return GraphicsImageFailure::UnsupportedFormat;
        plan.sourceRowBytes = GraphicsImageValidation::minimumRowBytes(source.format, source.packing, source.width);
        if (plan.sourceRowBytes == 0U) return GraphicsImageFailure::ExtentOverflow;
    }
    plan.sourceStride = source.stride > 0 ? static_cast<std::size_t>(source.stride) : plan.sourceRowBytes;
    if (plan.sourceStride < plan.sourceRowBytes) return GraphicsImageFailure::StrideBelowMinimum;
    if (height > (std::numeric_limits<std::size_t>::max)() / plan.sourceStride)
        return GraphicsImageFailure::ExtentOverflow;

    const bool isMono16 = source.format == GraphicsImagePixelFormat::Mono16;
    plan.stride = plan.sourceRowBytes;
    switch (source.conversion)
    {
    case GraphicsImageConversion::Copy:
        break;
    case GraphicsImageConversion::SwapByteOrder:
        if (plan.alignment == 1U) return GraphicsImageFailure::UnsupportedConversion;
        break;
    case GraphicsImageConversion::ShiftMono16:
        if (!isMono16 || source.significantBits == 0U || source.significantBits >= 16U)
            return GraphicsImageFailure::UnsupportedConversion;
        break;
    case GraphicsImageConversion::NarrowMono16To8:
        if (!isMono16) return GraphicsImageFailure::UnsupportedConversion;
        plan.format = GraphicsImagePixelFormat::Mono8;
        plan.alignment = 1U;
        plan.stride = static_cast<std::size_t>(source.width);
        break;
    default:
        return GraphicsImageFailure::UnsupportedConversion;
    }
    if (plan.stride > maximumStride) return GraphicsImageFailure::InvalidStride;
    plan.bytes = plan.stride * height;
    return GraphicsImageValidation::layoutFailure(
        plan.format, source.packing, source.width, source.height, static_cast<int>(plan.stride), plan.bytes);
}

/**
 * Converts one run of samples. A trailing part of a sample is copied unchanged, or left
 * out by NarrowMono16To8, which writes half as many bytes as it reads.
 */
inline void convertSamples(std::uint8_t* const target, const std::uint8_t* const samples, const std::size_t bytes,
                           const GraphicsImageConversion conversion, const std::size_t sampleBytes,
                           const std::uint8_t significantBits) noexcept
{
    std::size_t offset = 0U;
    switch (conversion)
    {
    case GraphicsImageConversion::Copy:
        break;
    case GraphicsImageConversion::SwapByteOrder:
        if (sampleBytes == 4U)
        {
            for (; offset + 4U <= bytes; offset += 4U)
            {
                std::uint32_t value = 0U;
                std::memcpy(&value, samples + offset, sizeof(value));
                value = (value >> 24U) | ((value >> 8U) & 0xFF00U) | ((value << 8U) & 0xFF0000U) | (value << 24U);
                std::memcpy(target + offset, &value, sizeof(value));
            }
        }
        else
        {
            for (; offset + 2U <= bytes; offset += 2U)
            {
                std::uint16_t value = 0U;
                std::memcpy(&value, samples + offset, sizeof(value));
                value = static_cast<std::uint16_t>((value >> 8U) | (value << 8U));
                std::memcpy(target + offset, &value, sizeof(value));
            }
        }
        break;
    case GraphicsImageConversion::ShiftMono16:
        for (; offset + 2U <= bytes; offset += 2U)
        {
            std::uint16_t value = 0U;
            std::memcpy(&value, samples + offset, sizeof(value));
            value = static_cast<std::uint16_t>(value >> (16U - significantBits));
            std::memcpy(target + offset, &value, sizeof(value));
        }
        break;
    case GraphicsImageConversion::NarrowMono16To8:
        for (; offset + 2U <= bytes; offset += 2U)
        {
            std::uint16_t value = 0U;
            std::memcpy(&value, samples + offset, sizeof(value));
            target[offset / 2U] = static_cast<std::uint8_t>((std::min)(value, std::uint16_t{255U}));
        }
        return;
    }
    if (offset < bytes) std::memcpy(target + offset, samples + offset, bytes - offset);
}

/** Writes every byte of the planned image exactly once. */
inline void writeImage(const GraphicsImageSource& source, const ImagePlan& plan, std::uint8_t* const target) noexcept
{
    const auto* const samples = static_cast<const std::uint8_t*>(source.data);
    if (source.format == GraphicsImagePixelFormat::Jpeg)
    {
        std::memcpy(target, samples, plan.bytes);
        return;
    }
    const auto height = static_cast<std::size_t>(source.height);
    const std::size_t needed = plan.sourceStride * (height - 1U) + plan.sourceRowBytes;
    const std::size_t available = source.bytes == 0U ? needed : (std::min)(needed, source.bytes);
    const std::size_t sampleBytes = componentAlignment(source.format, source.packing);
    const bool copies = source.conversion == GraphicsImageConversion::Copy;
    if (copies && plan.sourceStride == plan.stride && available == plan.bytes)
    {
        std::memcpy(target, samples, plan.bytes);
        return;
    }
    for (std::size_t row = 0U; row < height; ++row)
    {
        const std::size_t start = row * plan.sourceStride;
        std::size_t present = start < available ? (std::min)(plan.sourceRowBytes, available - start) : 0U;
        // Half a sample cannot be converted; it counts as missing.
        if (!copies) present -= present % sampleBytes;
        std::uint8_t* const targetRow = target + row * plan.stride;
        if (present != 0U)
            convertSamples(targetRow, samples + start, present, source.conversion, sampleBytes,
                           source.significantBits);
        const std::size_t written =
            source.conversion == GraphicsImageConversion::NarrowMono16To8 ? present / 2U : present;
        if (written < plan.stride) std::memset(targetRow + written, 0, plan.stride - written);
    }
}
} // namespace graphics_image_detail

inline GraphicsImageFailure GraphicsImageSource::failure() const noexcept
{
    if (data == nullptr) return GraphicsImageFailure::MissingBytes;
    graphics_image_detail::ImagePlan plan;
    return graphics_image_detail::planImage(*this, plan);
}
