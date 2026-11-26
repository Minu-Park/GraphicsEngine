#pragma once

/**
 * @file GraphicsRangeFrameWriter.h
 * @brief One-copy layout planner for RangeFrame samples over GraphicsFrameBuilder.
 *
 * Device adapters hand the writer a GraphicsFrameBuilder and the channel layout
 * their conversion produces. The writer reserves one destination write region on
 * the builder, exposes aligned typed pointers for each present channel, and on
 * takeFrame() seals the region into immutable GraphicsSpan channels sharing that
 * allocation. Every sample is stored once; an allocator refusal makes the
 * writer invalid so the caller drops the frame.
 *
 * The block layout mirrors GraphicsSceneFileIO::writeRangeFrame() array order
 * and alignment relative to the first range sample. The current worker transport
 * can publish these spans in place without copying the frame. This coupling is
 * removed at the P4 cutover (#677).
 */

#include "engine/GraphicsFrameBuilder.h"
#include "engine/detail/GraphicsWriteLayout.h"
#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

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

struct GraphicsRangeWriteLayout
{
    struct Channel { bool present = false; std::size_t offset = 0, bytes = 0, alignment = 1; };
    GraphicsRangeFrameLayout source;
    std::size_t count = 0, totalBytes = 0, alignment = alignof(float);
    Channel z;
    Channel x;
    Channel y;
    Channel validMask;
    Channel intensityValidMask;
    Channel confidenceValidMask;
    Channel intensity;
    Channel confidence;
    Channel rangeRaw;
    Channel intensityRaw;
    Channel confidenceRaw;
    Channel rgb;
};

[[nodiscard]] inline GraphicsResult<GraphicsRangeWriteLayout> planGraphicsRangeWrite(const GraphicsRangeFrameLayout& layout) noexcept
{
    if (layout.width <= 0 || layout.height <= 0) return GraphicsFrameError::InvalidInput;
    const auto width = static_cast<std::size_t>(layout.width);
    const auto height = static_cast<std::size_t>(layout.height);
    if (height > (std::numeric_limits<std::size_t>::max)() / width) return GraphicsFrameError::Capacity;
    GraphicsRangeWriteLayout plan;
    plan.source = layout;
    plan.count = width * height;
    if (plan.count > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return GraphicsFrameError::Capacity;
    auto add = [&](GraphicsRangeWriteLayout::Channel& channel, bool present, std::size_t size, std::size_t alignment, bool first = false) {
        channel.present = present; channel.alignment = alignment;
        if (!first && !appendAligned(plan.totalBytes, 9U, 1U)) return false;
        if (present && plan.count > (std::numeric_limits<std::size_t>::max)() / size) return false;
        channel.bytes = present ? plan.count * size : 0U;
        if (!appendAligned(plan.totalBytes, channel.bytes, alignment)) return false;
        channel.offset = plan.totalBytes - channel.bytes;
        return true;
    };
    if (!add(plan.z, true, sizeof(float), alignof(float), true)) return GraphicsFrameError::Capacity;
    if (!add(plan.x, layout.channels.x, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.y, layout.channels.y, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.validMask, layout.channels.validMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensityValidMask, layout.channels.intensityValidMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidenceValidMask, layout.channels.confidenceValidMask, sizeof(std::uint8_t), alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensity, layout.channels.intensity, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidence, layout.channels.confidence, sizeof(float), alignof(float))) return GraphicsFrameError::Capacity;
    if (!add(plan.rangeRaw, layout.channels.rangeRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.intensityRaw, layout.channels.intensityRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.confidenceRaw, layout.channels.confidenceRaw, sizeof(std::uint16_t), alignof(std::uint16_t))) return GraphicsFrameError::Capacity;
    if (!add(plan.rgb, layout.channels.rgb, 3U, alignof(std::uint8_t))) return GraphicsFrameError::Capacity;
    return plan;
}

/**
 * @brief Plans and writes one RangeFrame's samples into a GraphicsFrameBuilder transaction.
 *
 * Construct with a builder and the shape/channel selection, fill the pointers,
 * then call takeFrame() to seal the write region into immutable GraphicsSpans.
 * Destroying the writer without calling takeFrame() abandons its write region.
 * An invalid writer returns an invalid frame, and failure() identifies the
 * rejected rule.
 */
class GraphicsRangeFrameWriter final
{
public:
    GraphicsRangeFrameWriter(GraphicsFrameBuilder& builder, const GraphicsRangeFrameLayout& layout)
        : _builder(&builder), _layout(layout)
    {
        const auto plan = planGraphicsRangeWrite(layout);
        if (!plan) { _failure = plan.error() == GraphicsFrameError::Capacity ? GraphicsRangeFrameWriterFailure::SizeLimitExceeded : GraphicsRangeFrameWriterFailure::InvalidDimensions; return; }
        initialize(plan.value());
    }

    GraphicsRangeFrameWriter(GraphicsFrameBuilder& builder, const GraphicsRangeWriteLayout& plan)
        : _builder(&builder), _layout(plan.source)
    {
        initialize(plan);
    }

private:
    void initialize(const GraphicsRangeWriteLayout& plan)
    {
        _count = plan.count;
        _bytes = plan.totalBytes;
        _z = {plan.z.offset, plan.z.bytes / sizeof(float)};
        _x = {plan.x.offset, plan.x.bytes / sizeof(float)};
        _y = {plan.y.offset, plan.y.bytes / sizeof(float)};
        _validMask = {plan.validMask.offset, plan.validMask.bytes / sizeof(std::uint8_t)};
        _intensityValidMask = {plan.intensityValidMask.offset, plan.intensityValidMask.bytes / sizeof(std::uint8_t)};
        _confidenceValidMask = {plan.confidenceValidMask.offset, plan.confidenceValidMask.bytes / sizeof(std::uint8_t)};
        _intensity = {plan.intensity.offset, plan.intensity.bytes / sizeof(float)};
        _confidence = {plan.confidence.offset, plan.confidence.bytes / sizeof(float)};
        _rangeRaw = {plan.rangeRaw.offset, plan.rangeRaw.bytes / sizeof(std::uint16_t)};
        _intensityRaw = {plan.intensityRaw.offset, plan.intensityRaw.bytes / sizeof(std::uint16_t)};
        _confidenceRaw = {plan.confidenceRaw.offset, plan.confidenceRaw.bytes / sizeof(std::uint16_t)};
        _rgb = {plan.rgb.offset, plan.rgb.bytes / sizeof(std::uint8_t)};
        auto reserved = _builder->reserve<std::uint8_t>(_bytes, plan.alignment);
        if (!reserved)
        {
            _failure = GraphicsRangeFrameWriterFailure::StorageRefused;
            return;
        }
        if (reinterpret_cast<std::uintptr_t>(reserved.value().data()) % plan.alignment != 0U)
        {
            _failure = GraphicsRangeFrameWriterFailure::MisalignedStorage;
            return;
        }
        _region = std::move(reserved).value();
        _failure = GraphicsRangeFrameWriterFailure::None;
    }

public:
    GraphicsRangeFrameWriter(const GraphicsRangeFrameWriter&) = delete;
    GraphicsRangeFrameWriter& operator=(const GraphicsRangeFrameWriter&) = delete;

    [[nodiscard]] bool isValid() const noexcept { return _failure == GraphicsRangeFrameWriterFailure::None; }
    /** @brief Reports the layout or destination rule that prevented construction. */
    [[nodiscard]] GraphicsRangeFrameWriterFailure failure() const noexcept { return _failure; }
    /** Samples per present channel. */
    [[nodiscard]] std::size_t sampleCount() const noexcept { return _count; }
    /** Calculated destination bytes, including encoded headers and alignment padding. */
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
     * @brief Seals the write region and returns the frame whose spans share it.
     *
     * Metadata stays at the RangeFrame defaults apart from width and height;
     * the caller fills scales, units, descriptors and identifiers.
     */
    [[nodiscard]] RangeFrame takeFrame()
    {
        RangeFrame frame;
        frame.width = _layout.width;
        frame.height = _layout.height;
        if (!isValid())
        {
            return frame;
        }
        if (_region.isOpen())
        {
            _sealed = _builder->seal(std::move(_region));
        }
        frame.zValues = sliced<float>(_z);
        frame.xValues = sliced<float>(_x);
        frame.yValues = sliced<float>(_y);
        frame.validMask = sliced<std::uint8_t>(_validMask);
        frame.intensityValidMask = sliced<std::uint8_t>(_intensityValidMask);
        frame.confidenceValidMask = sliced<std::uint8_t>(_confidenceValidMask);
        frame.intensity = sliced<float>(_intensity);
        frame.confidence = sliced<float>(_confidence);
        frame.rangeRaw = sliced<std::uint16_t>(_rangeRaw);
        frame.intensityRaw = sliced<std::uint16_t>(_intensityRaw);
        frame.confidenceRaw = sliced<std::uint16_t>(_confidenceRaw);
        frame.rgb = sliced<std::uint8_t>(_rgb);
        return frame;
    }

private:
    template <typename T>
    [[nodiscard]] T* typed(
        const GraphicsRangeFrameWriterDetail::Span& span,
        const bool valid) noexcept
    {
        if (!valid || !_region.isOpen() || span.count == 0U)
        {
            return nullptr;
        }
        return reinterpret_cast<T*>(_region.data() + span.offset);
    }

    template <typename T>
    [[nodiscard]] GraphicsSpan<T> sliced(
        const GraphicsRangeFrameWriterDetail::Span& span) const noexcept
    {
        if (span.count == 0U)
        {
            return {};
        }
        auto result = GraphicsFrameBuilder::slice<T>(_sealed, span.offset, span.count);
        return result ? std::move(result).value() : GraphicsSpan<T>{};
    }

    [[nodiscard]] bool writeRaw(
        const GraphicsRangeFrameWriterDetail::Span& span,
        const void* source,
        const GraphicsSampleByteOrder sourceOrder) noexcept
    {
        if (!isValid() || !_region.isOpen() || span.count == 0U || source == nullptr)
        {
            return false;
        }
        return GraphicsRangeFrameWriterDetail::copyRawSamples(
            reinterpret_cast<std::uint16_t*>(_region.data() + span.offset),
            static_cast<const std::uint8_t*>(source),
            span.count,
            sourceOrder);
    }

    GraphicsFrameBuilder* _builder = nullptr;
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
    GraphicsWriteRegion<std::uint8_t> _region;
    GraphicsSpan<std::uint8_t> _sealed;
    std::size_t _count = 0U;
    std::size_t _bytes = 0U;
    GraphicsRangeFrameWriterFailure _failure = GraphicsRangeFrameWriterFailure::InvalidDimensions;
};
