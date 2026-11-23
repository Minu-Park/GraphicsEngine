#pragma once

/**
 * @file GraphicsRangeFrameWriter.h
 * @brief One-copy conversion of device samples into a RangeFrame.
 *
 * Device adapters hand the writer the channel layout their conversion
 * produces. The writer acquires one destination block, exposes aligned typed
 * spans for each present channel and returns a RangeFrame whose sample buffers
 * borrow that block. Every sample is stored exactly once: the adapter's
 * conversion loop writes into the returned span, or the writer's raw import
 * copies device samples while normalising byte order. Without storage the
 * writer allocates ordinary aligned memory; a refused storage function makes
 * the writer invalid so the caller drops the frame.
 *
 * The block layout mirrors GraphicsSceneFileIO::writeRangeFrame()'s array
 * order and per-array alignment padding relative to the first range sample
 * (`alignof(T)`). A worker slot that receives the block therefore publishes
 * the frame in place: every array span is already where the encoded stream
 * writes it, so no array is copied a second time.
 */

#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <utility>

/** @brief Returns writable destination storage of at least @p bytes, or empty to drop the frame. */
using GraphicsRangeFrameStorage = std::function<std::shared_ptr<std::uint8_t>(std::size_t bytes)>;

/** @brief Byte order of samples handed to a raw-channel import. */
enum class GraphicsSampleByteOrder : std::uint8_t
{
    LittleEndian,
    BigEndian
};

/** @brief Channels a RangeFrame conversion produces besides the mandatory Z samples. */
struct GraphicsRangeFrameChannels
{
    bool x = false;
    bool y = false;
    bool validMask = false;
    bool intensityValidMask = false;
    bool confidenceValidMask = false;
    bool intensity = false;
    bool confidence = false;
    bool rangeRaw = false;
    bool intensityRaw = false;
    bool confidenceRaw = false;
    /** Three bytes per sample. */
    bool rgb = false;
};

/** @brief Frame shape and the channels the conversion writes. */
struct GraphicsRangeFrameLayout
{
    int width = 0;
    int height = 0;
    GraphicsRangeFrameChannels channels;
};

struct GraphicsRangeFrameWriterDetail
{
    struct Span
    {
        std::size_t offset = 0;
        std::size_t count = 0;
    };

    [[nodiscard]] static constexpr std::size_t alignUp(
        const std::size_t value,
        const std::size_t alignment) noexcept
    {
        return alignment == 0U ? value : (value + alignment - 1U) / alignment * alignment;
    }

    [[nodiscard]] static constexpr bool hostIsLittleEndian() noexcept
    {
#if defined(_WIN32)
        return true;
#elif defined(__BYTE_ORDER__)
        return __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;
#else
        const std::uint16_t probe = 1U;
        return *reinterpret_cast<const std::uint8_t*>(&probe) == 1U;
#endif
    }

    /** True when @p count samples of @p bytes fit after @p offset. */
    [[nodiscard]] static constexpr bool fits(
        const std::size_t offset,
        const std::size_t count,
        const std::size_t bytes) noexcept
    {
        return bytes == 0U
            || count <= ((std::numeric_limits<std::size_t>::max)() - offset) / bytes;
    }

    /**
     * @brief Appends one encoded array to the simulated stream.
     *
     * `writeRangeFrame()` writes an eight-byte sample count and one-byte
     * padding length before every array, then pads the data to `alignof(T)`
     * relative to the first sample. @p end is the stream position before that
     * header, relative to the first Z sample.
     */
    [[nodiscard]] static constexpr bool append(
        std::size_t& end,
        const std::size_t alignment,
        const std::size_t bytes,
        const std::size_t count,
        Span& span) noexcept
    {
        span.offset = alignUp(end + 9U, alignment);
        span.count = count;
        if (!fits(span.offset, count, bytes))
        {
            return false;
        }
        end = span.offset + count * bytes;
        return true;
    }

    [[nodiscard]] inline static bool copyRawSamples(
        std::uint16_t* destination,
        const std::uint8_t* source,
        const std::size_t count,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        if (destination == nullptr || source == nullptr || count == 0U)
        {
            return false;
        }
        const bool sourceLittle = sourceOrder == GraphicsSampleByteOrder::LittleEndian;
        const bool swap = sourceLittle != hostIsLittleEndian();
        for (std::size_t index = 0U; index < count; ++index)
        {
            std::uint16_t value = 0U;
            std::memcpy(&value, source + index * sizeof(value), sizeof(value));
            if (swap)
            {
                value = static_cast<std::uint16_t>((value >> 8U) | (value << 8U));
            }
            std::memcpy(destination + index, &value, sizeof(value));
        }
        return true;
    }
};

/** @brief First failed range writer rule. */
enum class GraphicsRangeFrameWriterFailure : std::uint8_t
{
    None,
    InvalidDimensions,
    SizeLimitExceeded,
    StorageRefused,
    MisalignedStorage
};

/**
 * @brief Writes one RangeFrame's samples into provided or ordinary storage.
 *
 * Construct with the shape and channel selection, fill the spans, then call
 * takeFrame(). The writer holds the destination block alive through the
 * returned frame's borrowed sample buffers. An invalid writer returns an
 * invalid frame, and failure() identifies the rejected rule.
 */
class GraphicsRangeFrameWriter final
{
public:
    explicit GraphicsRangeFrameWriter(
        const GraphicsRangeFrameLayout& layout,
        const GraphicsRangeFrameStorage& storage = {})
    {
        _layout = layout;
        if (layout.width <= 0 || layout.height <= 0)
        {
            return;
        }

        const std::size_t width = static_cast<std::size_t>(layout.width);
        const std::size_t height = static_cast<std::size_t>(layout.height);
        using Detail = GraphicsRangeFrameWriterDetail;
        if (height > (std::numeric_limits<std::size_t>::max)() / width)
        {
            _failure = GraphicsRangeFrameWriterFailure::SizeLimitExceeded;
            return;
        }
        _count = width * height;
        if (_count > static_cast<std::size_t>((std::numeric_limits<int>::max)())
            || !Detail::fits(0U, _count, 3U))
        {
            _failure = GraphicsRangeFrameWriterFailure::SizeLimitExceeded;
            return;
        }
        const std::size_t rgbCount = _count * 3U;

        // The array order, element sizes and alignments mirror writeRangeFrame().
        _z.offset = 0U;
        _z.count = _count;
        std::size_t end = Detail::fits(0U, _count, sizeof(float))
            ? _count * sizeof(float)
            : (std::numeric_limits<std::size_t>::max)();
        bool sizesFit = end != (std::numeric_limits<std::size_t>::max)();
        sizesFit = sizesFit && Detail::append(end, alignof(float), sizeof(float),
            layout.channels.x ? _count : 0U, _x);
        sizesFit = sizesFit && Detail::append(end, alignof(float), sizeof(float),
            layout.channels.y ? _count : 0U, _y);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint8_t), sizeof(std::uint8_t),
            layout.channels.validMask ? _count : 0U, _validMask);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint8_t), sizeof(std::uint8_t),
            layout.channels.intensityValidMask ? _count : 0U, _intensityValidMask);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint8_t), sizeof(std::uint8_t),
            layout.channels.confidenceValidMask ? _count : 0U, _confidenceValidMask);
        sizesFit = sizesFit && Detail::append(end, alignof(float), sizeof(float),
            layout.channels.intensity ? _count : 0U, _intensity);
        sizesFit = sizesFit && Detail::append(end, alignof(float), sizeof(float),
            layout.channels.confidence ? _count : 0U, _confidence);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint16_t), sizeof(std::uint16_t),
            layout.channels.rangeRaw ? _count : 0U, _rangeRaw);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint16_t), sizeof(std::uint16_t),
            layout.channels.intensityRaw ? _count : 0U, _intensityRaw);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint16_t), sizeof(std::uint16_t),
            layout.channels.confidenceRaw ? _count : 0U, _confidenceRaw);
        sizesFit = sizesFit && Detail::append(end, alignof(std::uint8_t), sizeof(std::uint8_t),
            layout.channels.rgb ? rgbCount : 0U, _rgb);
        if (!sizesFit || end == 0U)
        {
            _failure = GraphicsRangeFrameWriterFailure::SizeLimitExceeded;
            return;
        }
        _bytes = end;

        std::shared_ptr<std::uint8_t> block = storage
            ? storage(_bytes)
            : std::shared_ptr<std::uint8_t>(
                new std::uint8_t[_bytes],
                std::default_delete<std::uint8_t[]>());
        if (!block)
        {
            _failure = GraphicsRangeFrameWriterFailure::StorageRefused;
            return;
        }
        if (reinterpret_cast<std::uintptr_t>(block.get()) % alignof(float) != 0U)
        {
            _failure = GraphicsRangeFrameWriterFailure::MisalignedStorage;
            return;
        }
        _owner = std::shared_ptr<const void>(std::move(block));
        _block = static_cast<std::uint8_t*>(const_cast<void*>(_owner.get()));
        _failure = GraphicsRangeFrameWriterFailure::None;
    }

    [[nodiscard]] bool isValid() const noexcept { return _failure == GraphicsRangeFrameWriterFailure::None; }
    /** @brief Reports the layout or destination rule that prevented construction. */
    [[nodiscard]] GraphicsRangeFrameWriterFailure failure() const noexcept { return _failure; }
    /** Samples per present channel. */
    [[nodiscard]] std::size_t sampleCount() const noexcept { return _count; }
    /** Calculated destination bytes, including encoded array headers and padding, even on refusal. */
    [[nodiscard]] std::size_t blockBytes() const noexcept { return _bytes; }

    [[nodiscard]] float* zData() noexcept { return typed<float>(_z, isValid()); }
    [[nodiscard]] float* xData() noexcept { return typed<float>(_x, isValid()); }
    [[nodiscard]] float* yData() noexcept { return typed<float>(_y, isValid()); }
    [[nodiscard]] std::uint8_t* validMaskData() noexcept { return typed<std::uint8_t>(_validMask, isValid()); }
    [[nodiscard]] std::uint8_t* intensityValidMaskData() noexcept
    {
        return typed<std::uint8_t>(_intensityValidMask, isValid());
    }
    [[nodiscard]] std::uint8_t* confidenceValidMaskData() noexcept
    {
        return typed<std::uint8_t>(_confidenceValidMask, isValid());
    }
    [[nodiscard]] float* intensityData() noexcept { return typed<float>(_intensity, isValid()); }
    [[nodiscard]] float* confidenceData() noexcept { return typed<float>(_confidence, isValid()); }
    [[nodiscard]] std::uint16_t* rangeRawData() noexcept { return typed<std::uint16_t>(_rangeRaw, isValid()); }
    [[nodiscard]] std::uint16_t* intensityRawData() noexcept
    {
        return typed<std::uint16_t>(_intensityRaw, isValid());
    }
    [[nodiscard]] std::uint16_t* confidenceRawData() noexcept
    {
        return typed<std::uint16_t>(_confidenceRaw, isValid());
    }
    [[nodiscard]] std::uint8_t* rgbData() noexcept { return typed<std::uint8_t>(_rgb, isValid()); }

    /**
     * @brief Copies raw 16-bit samples into the range channel.
     *
     * @p source holds sampleCount() little- or big-endian samples; the writer
     * stores host-order samples in its aligned block.
     * @return False when the channel is absent or the writer is invalid.
     */
    [[nodiscard]] bool writeRangeRaw(
        const void* source,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        return writeRaw(_rangeRaw, source, sourceOrder);
    }

    /** @copydoc writeRangeRaw() */
    [[nodiscard]] bool writeIntensityRaw(
        const void* source,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        return writeRaw(_intensityRaw, source, sourceOrder);
    }

    /** @copydoc writeRangeRaw() */
    [[nodiscard]] bool writeConfidenceRaw(
        const void* source,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        return writeRaw(_confidenceRaw, source, sourceOrder);
    }

    /**
     * @brief Returns the frame whose sample buffers borrow the written block.
     *
     * Metadata stays at the RangeFrame defaults apart from width and height;
     * the caller fills scales, units, descriptors and identifiers.
     */
    [[nodiscard]] RangeFrame takeFrame() const
    {
        RangeFrame frame;
        frame.width = _layout.width;
        frame.height = _layout.height;
        if (!isValid())
        {
            return frame;
        }
        frame.zValues = borrowed<float>(_z);
        frame.xValues = borrowed<float>(_x);
        frame.yValues = borrowed<float>(_y);
        frame.validMask = borrowed<std::uint8_t>(_validMask);
        frame.intensityValidMask = borrowed<std::uint8_t>(_intensityValidMask);
        frame.confidenceValidMask = borrowed<std::uint8_t>(_confidenceValidMask);
        frame.intensity = borrowed<float>(_intensity);
        frame.confidence = borrowed<float>(_confidence);
        frame.rangeRaw = borrowed<std::uint16_t>(_rangeRaw);
        frame.intensityRaw = borrowed<std::uint16_t>(_intensityRaw);
        frame.confidenceRaw = borrowed<std::uint16_t>(_confidenceRaw);
        frame.rgb = borrowed<std::uint8_t>(_rgb);
        return frame;
    }

private:
    template <typename T>
    [[nodiscard]] T* typed(
        const GraphicsRangeFrameWriterDetail::Span& span,
        const bool valid) noexcept
    {
        if (!valid || span.count == 0U)
        {
            return nullptr;
        }
        return reinterpret_cast<T*>(_block + span.offset);
    }

    template <typename T>
    [[nodiscard]] GraphicsSampleBuffer<T> borrowed(
        const GraphicsRangeFrameWriterDetail::Span& span) const
    {
        if (span.count == 0U)
        {
            return {};
        }
        return GraphicsSampleBuffer<T>::borrowed(
            _owner,
            reinterpret_cast<const T*>(_block + span.offset),
            span.count);
    }

    [[nodiscard]] bool writeRaw(
        const GraphicsRangeFrameWriterDetail::Span& span,
        const void* source,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        if (!isValid() || span.count == 0U || source == nullptr)
        {
            return false;
        }
        return GraphicsRangeFrameWriterDetail::copyRawSamples(
            reinterpret_cast<std::uint16_t*>(_block + span.offset),
            static_cast<const std::uint8_t*>(source),
            span.count,
            sourceOrder);
    }

    GraphicsRangeFrameLayout _layout;
    GraphicsRangeFrameWriterDetail::Span _z;
    GraphicsRangeFrameWriterDetail::Span _x;
    GraphicsRangeFrameWriterDetail::Span _y;
    GraphicsRangeFrameWriterDetail::Span _validMask;
    GraphicsRangeFrameWriterDetail::Span _intensityValidMask;
    GraphicsRangeFrameWriterDetail::Span _confidenceValidMask;
    GraphicsRangeFrameWriterDetail::Span _intensity;
    GraphicsRangeFrameWriterDetail::Span _confidence;
    GraphicsRangeFrameWriterDetail::Span _rangeRaw;
    GraphicsRangeFrameWriterDetail::Span _intensityRaw;
    GraphicsRangeFrameWriterDetail::Span _confidenceRaw;
    GraphicsRangeFrameWriterDetail::Span _rgb;
    std::shared_ptr<const void> _owner;
    std::uint8_t* _block = nullptr;
    std::size_t _count = 0U;
    std::size_t _bytes = 0U;
    GraphicsRangeFrameWriterFailure _failure = GraphicsRangeFrameWriterFailure::InvalidDimensions;
};
