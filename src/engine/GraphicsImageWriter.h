#pragma once

/**
 * @file GraphicsImageWriter.h
 * @brief One-copy conversion of a device image buffer into a GraphicsImage.
 *
 * Device adapters hand the writer a GraphicsFrameAssembler and the SDK buffer
 * with its layout. The writer reserves one destination region on the builder,
 * copies the bytes once while applying the named fix-up, and seals the region
 * into an immutable GraphicsImage span. Every output byte is written once.
 */

#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

using GraphicsImageWriterOperation = GraphicsImageConversion;

/** @brief Source bytes and output metadata for writeGraphicsImage(). */
struct GraphicsImageWriterSource
{
    /** Source bytes; must stay valid for the call. */
    const std::uint8_t* data = nullptr;
    /** Readable bytes behind @c data. */
    std::size_t size = 0;
    int width = 0;
    int height = 0;
    /** Bytes from one source row to the next; zero means the format-minimum row bytes. */
    int stride = 0;
    /** Source pixel layout; NarrowMono16To8 produces Mono8. */
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    /** Output metadata: producer-reported bits per pixel. */
    int bitsPerPixel = 0;
    /** Output metadata: producer-defined source format code. */
    int sourceFormat = 0;
    /** How samples of 10, 12 and 14 bits lie in memory. The image keeps it. */
    GraphicsImagePacking packing = GraphicsImagePacking::Packed;
    /** Output metadata; also selects the ShiftMono16 amount. */
    std::uint8_t declaredMonoSourceBits = 0;
    /** Output metadata: producer frame counter. */
    std::uint64_t frameSequence = 0;
    GraphicsImageWriterOperation operation = GraphicsImageWriterOperation::Copy;
};

namespace GraphicsImageWriterDetail
{
[[nodiscard]] inline bool multiplyFits(
    const std::size_t left,
    const std::size_t right,
    std::size_t& result) noexcept
{
    if (left != 0U && right > (std::numeric_limits<std::size_t>::max)() / left)
    {
        return false;
    }
    result = left * right;
    return true;
}
}

/**
 * @brief Reserves destination pixels on @p builder, copies @p source into them,
 *        and seals the span into a GraphicsImage.
 *
 * The destination holds @c source.size bytes for Copy, SwapByteOrder, and
 * ShiftMono16, and `width * height` Mono8 bytes for NarrowMono16To8. An
 * allocation refusal from @p builder drops the frame with StorageRefused. Inputs
 * that the operation cannot represent, including a stride below the format's
 * minimum row, return an invalid image without requesting storage.
 * When supplied, @p failure receives None on success.
 */
struct GraphicsImageWriteLayout
{
    GraphicsImagePixelFormat format = GraphicsImagePixelFormat::Unknown;
    int width = 0, height = 0, strideBytes = 0;
    std::size_t bytes = 0, alignment = 1, sourceStride = 0;
};

[[nodiscard]] inline GraphicsResult<GraphicsImageWriteLayout> planGraphicsImageWrite(
    const GraphicsImageWriterSource& source, GraphicsImageFailure* failure = nullptr) noexcept
{
    const auto reject = [failure](GraphicsImageFailure reason) -> GraphicsResult<GraphicsImageWriteLayout> {
        if (failure) *failure = reason;
        return reason == GraphicsImageFailure::ExtentOverflow ? GraphicsFrameError::Capacity : GraphicsFrameError::InvalidInput;
    };
    if (source.data == nullptr || source.size == 0U)
    {
        return reject(GraphicsImageFailure::MissingBytes);
    }
    if (source.width <= 0 || source.height <= 0)
    {
        return reject(GraphicsImageFailure::InvalidDimensions);
    }

    const GraphicsImagePixelFormat outputFormat =
        source.operation == GraphicsImageWriterOperation::NarrowMono16To8
        ? GraphicsImagePixelFormat::Mono8
        : source.pixelFormat;
    const GraphicsImagePixelFormatInfo& formatInfo =
        graphicsImagePixelFormatInfo(source.pixelFormat);
    if (formatInfo.packedBitsPerPixel() == 0)
    {
        return reject(GraphicsImageFailure::UnsupportedFormat);
    }
    if (!GraphicsImageValidation::supportsPacking(source.pixelFormat, source.packing))
    {
        return reject(GraphicsImageFailure::UnsupportedPacking);
    }

    const std::size_t minimumRowBytes =
        GraphicsImageValidation::minimumRowBytes(outputFormat, source.packing, source.width);
    if (minimumRowBytes == 0U)
    {
        return reject(GraphicsImageFailure::ExtentOverflow);
    }

    const std::size_t width = static_cast<std::size_t>(source.width);
    const std::size_t height = static_cast<std::size_t>(source.height);
    std::size_t sourceStride = 0U;
    std::size_t destinationStride = 0U;
    std::size_t destinationSize = 0U;

    if (source.operation == GraphicsImageWriterOperation::NarrowMono16To8)
    {
        if (source.pixelFormat != GraphicsImagePixelFormat::Mono16)
        {
            return reject(GraphicsImageFailure::UnsupportedConversion);
        }
        destinationStride = minimumRowBytes;
        sourceStride = source.stride > 0
            ? static_cast<std::size_t>(source.stride)
            : width * 2U;
        if (sourceStride < width * 2U)
        {
            return reject(GraphicsImageFailure::StrideBelowMinimum);
        }
        std::size_t sourceRows = 0U;
        if (!GraphicsImageWriterDetail::multiplyFits(sourceStride, height, sourceRows)
            || !GraphicsImageWriterDetail::multiplyFits(destinationStride, height, destinationSize))
        {
            return reject(GraphicsImageFailure::ExtentOverflow);
        }
        if (source.size > sourceRows)
        {
            return reject(GraphicsImageFailure::ExcessBytes);
        }
    }
    else
    {
        if (source.operation == GraphicsImageWriterOperation::SwapByteOrder
            && graphics_image_detail::componentAlignment(source.pixelFormat, source.packing) == 1U)
        {
            return reject(GraphicsImageFailure::UnsupportedConversion);
        }
        if (source.operation == GraphicsImageWriterOperation::ShiftMono16
            && (source.pixelFormat != GraphicsImagePixelFormat::Mono16
                || source.declaredMonoSourceBits == 0U
                || source.declaredMonoSourceBits >= 16U))
        {
            return reject(GraphicsImageFailure::UnsupportedConversion);
        }
        destinationStride = source.stride > 0
            ? static_cast<std::size_t>(source.stride)
            : minimumRowBytes;
        if (destinationStride < minimumRowBytes)
        {
            return reject(GraphicsImageFailure::StrideBelowMinimum);
        }
        if (destinationStride > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        {
            return reject(GraphicsImageFailure::InvalidStride);
        }
        std::size_t destinationRows = 0U;
        if (!GraphicsImageWriterDetail::multiplyFits(destinationStride, height, destinationRows))
        {
            return reject(GraphicsImageFailure::ExtentOverflow);
        }
        if (source.size < destinationRows)
        {
            return reject(GraphicsImageFailure::TruncatedBytes);
        }
        destinationSize = source.size;
    }

    if (destinationStride > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return reject(GraphicsImageFailure::InvalidStride);
    }
    const auto layoutFailure = GraphicsImageValidation::layoutFailure(outputFormat, source.packing, source.width,
        source.height, static_cast<int>(destinationStride), destinationSize);
    if (layoutFailure != GraphicsImageFailure::None)
    {
        return reject(layoutFailure);
    }

    if (failure) *failure = GraphicsImageFailure::None;
    const std::size_t alignment = graphics_image_detail::componentAlignment(outputFormat, source.packing);
    return GraphicsImageWriteLayout{outputFormat, source.width, source.height,
        static_cast<int>(destinationStride), destinationSize, alignment, sourceStride};
}

[[nodiscard]] inline GraphicsImage writeGraphicsImageWithFailure(
    GraphicsFrameAssembler& builder, const GraphicsImageWriterSource& source, GraphicsImageFailure* failure)
{
    const auto reject = [failure](GraphicsImageFailure reason) {
        if (failure) *failure = reason;
        return GraphicsImage{};
    };
    const auto plan = planGraphicsImageWrite(source, failure);
    if (!plan) return {};
    const auto& layout = plan.value();
    const auto outputFormat = layout.format;
    const auto destinationStride = static_cast<std::size_t>(layout.strideBytes);
    const auto destinationSize = layout.bytes;
    const auto sourceStride = layout.sourceStride;
    const auto width = static_cast<std::size_t>(source.width);
    const auto height = static_cast<std::size_t>(source.height);
    auto reserved = builder.reserve<std::uint8_t>(destinationSize, layout.alignment);
    if (!reserved)
    {
        return reject(GraphicsImageFailure::StorageRefused);
    }
    GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
    std::uint8_t* const destination = region.data();

    const bool narrows = source.operation == GraphicsImageWriterOperation::NarrowMono16To8;
    const bool swaps = source.operation == GraphicsImageWriterOperation::SwapByteOrder;
    if (!narrows && !swaps)
    {
        graphics_image_detail::convertSamples(destination, source.data, source.size, source.operation, 2U,
                                              source.declaredMonoSourceBits);
    }
    else
    {
        // Rows are converted apart, because a stride need not be a multiple of the sample size.
        const std::size_t sampleBytes = graphics_image_detail::componentAlignment(source.pixelFormat, source.packing);
        const std::size_t rowStride = narrows ? sourceStride : destinationStride;
        const std::size_t rowBytes = narrows ? width * 2U : destinationStride;
        for (std::size_t row = 0U; row < height; ++row)
        {
            const std::size_t start = row * rowStride;
            const std::size_t present = start < source.size ? std::min(rowBytes, source.size - start) : 0U;
            std::uint8_t* const target = destination + row * destinationStride;
            // A row past the end of a short source has no address to read from.
            if (present != 0U)
                graphics_image_detail::convertSamples(target, source.data + start, present, source.operation,
                                                      sampleBytes, source.declaredMonoSourceBits);
            if (narrows && present / 2U < width) std::memset(target + present / 2U, 0, width - present / 2U);
        }
        // Bytes after the last row are not samples and keep their order.
        const std::size_t rows = destinationStride * height;
        if (swaps && rows < source.size) std::memcpy(destination + rows, source.data + rows, source.size - rows);
    }

    GraphicsImage image;
    image.pixels = builder.seal(std::move(region));
    image.width = source.width;
    image.height = source.height;
    image.stride = static_cast<int>(destinationStride);
    image.bitsPerPixel = source.bitsPerPixel;
    image.declaredMonoSourceBits = source.declaredMonoSourceBits;
    image.sourceFormat = source.sourceFormat;
    image.pixelFormat = outputFormat;
    image.packing = source.packing;
    image.frameSequence = source.frameSequence;
    if (failure)
    {
        *failure = GraphicsImageFailure::None;
    }
    return image;
}

/** @brief Copies @p source into @p builder, returning an invalid image if a writer rule fails. */
[[nodiscard]] inline GraphicsImage writeGraphicsImage(
    GraphicsFrameAssembler& builder,
    const GraphicsImageWriterSource& source)
{
    return writeGraphicsImageWithFailure(builder, source, nullptr);
}
