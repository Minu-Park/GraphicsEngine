#pragma once

/**
 * @file GraphicsImageWriter.h
 * @brief One-copy conversion of a device image buffer into a GraphicsImage.
 *
 * Device adapters hand the writer the SDK buffer and its layout. The writer
 * copies the bytes once, applying the layout fix-up the operation names, into
 * ordinary memory or into caller-provided storage. It never keeps a second
 * destination buffer, so every output byte is written exactly once.
 */

#include "engine/GraphicsImage.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

/** @brief Returns writable destination storage of at least @p bytes, or empty to drop the frame. */
using GraphicsImageStorage = std::function<std::shared_ptr<std::uint8_t>(std::size_t bytes)>;

/** @brief Conversion applied while the source bytes are copied into the image. */
enum class GraphicsImageWriterOperation
{
    /** Copy every source byte unchanged. */
    Copy,
    /** Reverse the byte order of 16-bit or 32-bit words, row by row. */
    SwapByteOrder,
    /** Shift 16-bit samples right by `16 - declaredMonoSourceBits`. */
    ShiftMono16,
    /** Clamp 16-bit samples to 255 and store one byte per sample. */
    NarrowMono16To8
};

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
    /** Output metadata: source bit alignment. */
    GraphicsImageBitAlignment bitAlignment = GraphicsImageBitAlignment::Packed;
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
 * @brief Copies @p source into a GraphicsImage and optionally reports the first failed rule.
 *
 * The destination holds @c source.size bytes for Copy, SwapByteOrder, and
 * ShiftMono16, and `width * height` Mono8 bytes for NarrowMono16To8. An empty
 * result from @p storage drops the frame; without @p storage the writer
 * allocates ordinary memory. Inputs that the operation cannot represent,
 * including a stride below the format's minimum row, return an invalid image.
 * When supplied, @p failure receives None on success. Exceptions from
 * allocation or the storage callback propagate to the caller.
 */
[[nodiscard]] inline GraphicsImage writeGraphicsImageWithFailure(
    const GraphicsImageWriterSource& source,
    const GraphicsImageStorage& storage,
    GraphicsImageFailure* failure)
{
    const auto reject = [failure](const GraphicsImageFailure reason) {
        if (failure)
        {
            *failure = reason;
        }
        return GraphicsImage{};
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

    const std::size_t minimumRowBytes =
        GraphicsImageValidation::minimumRowBytes(outputFormat, source.width);
    if (minimumRowBytes == 0U)
    {
        return reject(GraphicsImageFailure::ExtentOverflow);
    }

    const std::size_t width = static_cast<std::size_t>(source.width);
    const std::size_t height = static_cast<std::size_t>(source.height);
    std::size_t sourceStride = 0U;
    std::size_t destinationStride = 0U;
    std::size_t destinationSize = 0U;
    bool narrowing = false;

    if (source.operation == GraphicsImageWriterOperation::NarrowMono16To8)
    {
        if (source.pixelFormat != GraphicsImagePixelFormat::Mono16)
        {
            return reject(GraphicsImageFailure::UnsupportedConversion);
        }
        narrowing = true;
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
            && formatInfo.componentBits != 16U
            && formatInfo.componentBits != 32U)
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

    std::shared_ptr<std::uint8_t> destination = storage
        ? storage(destinationSize)
        : std::shared_ptr<std::uint8_t>(
            new std::uint8_t[destinationSize],
            std::default_delete<std::uint8_t[]>());
    if (!destination)
    {
        return reject(GraphicsImageFailure::StorageRefused);
    }

    switch (source.operation)
    {
    case GraphicsImageWriterOperation::Copy:
        std::memcpy(destination.get(), source.data, destinationSize);
        break;

    case GraphicsImageWriterOperation::SwapByteOrder:
    {
        const std::size_t word = formatInfo.componentBits == 32U ? 4U : 2U;
        std::size_t rowStart = 0U;
        for (std::size_t row = 0U; row < height; ++row)
        {
            const std::size_t rowBytes =
                std::min(destinationStride, source.size - rowStart);
            std::size_t offset = 0U;
            for (; offset + word <= rowBytes; offset += word)
            {
                for (std::size_t byte = 0U; byte < word; ++byte)
                {
                    destination.get()[rowStart + offset + byte] =
                        source.data[rowStart + offset + word - 1U - byte];
                }
            }
            for (; offset < rowBytes; ++offset)
            {
                destination.get()[rowStart + offset] = source.data[rowStart + offset];
            }
            rowStart += destinationStride;
        }
        if (rowStart < source.size)
        {
            std::memcpy(destination.get() + rowStart, source.data + rowStart,
                source.size - rowStart);
        }
        break;
    }

    case GraphicsImageWriterOperation::ShiftMono16:
    {
        const int shift = 16 - static_cast<int>(source.declaredMonoSourceBits);
        std::size_t offset = 0U;
        for (; offset + 2U <= source.size; offset += 2U)
        {
            std::uint16_t value = 0U;
            std::memcpy(&value, source.data + offset, sizeof(value));
            value = static_cast<std::uint16_t>(value >> shift);
            std::memcpy(destination.get() + offset, &value, sizeof(value));
        }
        if (offset < source.size)
        {
            destination.get()[offset] = source.data[offset];
        }
        break;
    }

    case GraphicsImageWriterOperation::NarrowMono16To8:
    {
        for (std::size_t row = 0U; row < height; ++row)
        {
            std::uint8_t* outputRow = destination.get() + row * destinationStride;
            const std::size_t rowStart = row * sourceStride;
            const std::size_t available = rowStart < source.size
                ? source.size - rowStart
                : 0U;
            const std::size_t samples = std::min(width, available / 2U);
            for (std::size_t index = 0U; index < samples; ++index)
            {
                std::uint16_t value = 0U;
                std::memcpy(&value, source.data + rowStart + index * 2U, sizeof(value));
                outputRow[index] = static_cast<std::uint8_t>(
                    std::min<std::uint16_t>(value, 255U));
            }
            if (samples < width)
            {
                std::memset(outputRow + samples, 0, width - samples);
            }
        }
        break;
    }
    }

    GraphicsImage image;
    image.storage = std::move(destination);
    image.size = narrowing ? destinationSize : source.size;
    image.width = source.width;
    image.height = source.height;
    image.stride = static_cast<int>(destinationStride);
    image.bitsPerPixel = source.bitsPerPixel;
    image.declaredMonoSourceBits = source.declaredMonoSourceBits;
    image.sourceFormat = source.sourceFormat;
    image.pixelFormat = outputFormat;
    image.bitAlignment = source.bitAlignment;
    image.frameSequence = source.frameSequence;
    const auto layoutFailure = GraphicsImageValidation::layoutFailure(
        image.pixelFormat, image.width, image.height, image.stride, image.size);
    if (layoutFailure != GraphicsImageFailure::None)
    {
        return reject(layoutFailure);
    }
    if (failure)
    {
        *failure = GraphicsImageFailure::None;
    }
    return image;
}

/** @brief Copies @p source, returning an invalid image if a writer rule fails. */
[[nodiscard]] inline GraphicsImage writeGraphicsImage(
    const GraphicsImageWriterSource& source,
    const GraphicsImageStorage& storage = {})
{
    return writeGraphicsImageWithFailure(source, storage, nullptr);
}
