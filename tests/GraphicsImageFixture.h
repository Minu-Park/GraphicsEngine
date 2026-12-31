#pragma once

#include "data/GraphicsImageReader.h"
#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

/** Numbers as the bytes that they have in memory. */
template <typename T>
[[nodiscard]] std::vector<std::uint8_t> bytesOf(const std::vector<T>& values)
{
    std::vector<std::uint8_t> bytes(values.size() * sizeof(T));
    if (!bytes.empty()) std::memcpy(bytes.data(), values.data(), bytes.size());
    return bytes;
}
template <typename T>
[[nodiscard]] std::vector<std::uint8_t> bytesOf(const std::initializer_list<T> values)
{
    return bytesOf(std::vector<T>(values));
}

/** Rows of an image that has no standard format: a sequence of slots of the same size. */
struct SampleArrangement
{
    /** What each slot of a pixel, or of `columns` pixels, holds. Unknown is padding. */
    std::vector<GraphicsChannelRole> slotRoles;
    unsigned bits = 8U;
    /** Distance between two slots, or zero if the samples follow each other without a gap. */
    unsigned slotBits = 0U;
    /** Whether the samples lie in the high bits of their slots. */
    bool highBits = false;
    GraphicsSampleType type = GraphicsSampleType::Unsigned;
    std::optional<GraphicsMosaicPattern> mosaic;
    /** Pixels that share the slots. A role that occurs less often is shared by neighbors. */
    unsigned columns = 1U;
};

/**
 * An image together with its stored bytes.
 *
 * Bytes that are missing at the end are missing samples. An image that cannot exist makes the frame invalid.
 */
struct ImageSamples
{
    int width = 0;
    int height = 0;
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    std::vector<std::uint8_t> bytes;
    /** Bytes from one row to the next. Zero for rows without padding. */
    int stride = 0;
    std::uint8_t significantBits = 0U;
    GraphicsColorDescription color;
    /** Used instead of `format`. */
    std::optional<SampleArrangement> arrangement;

    /** Adds the image, whose samples are `samples` in the memory of @p builder. */
    void addTo(GraphicsFrameAssembler& builder, const GraphicsSpan<std::uint8_t>& samples, const std::string_view id = "image",
               const std::string_view displayName = {}, const std::string_view groupId = {}) const
    {
        using namespace graphics_frame_detail;
        StandardImagePlan plan;
        const bool standard = !arrangement && planStandardImage(format, width, height, stride, plan) == nullptr;
        GraphicsImage image;
        image.width = width;
        image.height = height;
        image.color = color;
        image.significantBits = significantBits;
        // Add the payload first and refer to its channels in place, so a recycled image keeps its string capacity.
        builder.addImage(id, std::move(image), displayName, groupId);
        if (standard || arrangement)
        {
            const std::size_t index = appendAddedSamples(builder.content(), id, groupId);
            auto& component = builder.content().sourceComponents[index];
            auto& targetImage = builder.content().images.back().payload;
            if (arrangement) declareArrangement(component, targetImage);
            else
                declareStandardImage(component, plan, format, stride != 0 ? static_cast<std::size_t>(stride) : plan.rowBytes,
                                     GraphicsSampleByteOrder::Unspecified, targetImage);
            component.payload.partBytes.front() = samples;
        }
    }

    /** Adds the image and copies its bytes into the memory of @p builder. */
    void addTo(GraphicsFrameAssembler& builder, const std::string_view id = "image",
               const std::string_view displayName = {}, const std::string_view groupId = {}) const
    {
        auto copied = builder.copy(bytes.data(), bytes.size());
        addTo(builder, copied ? copied.value() : GraphicsSpan<std::uint8_t>(), id, displayName, groupId);
    }

private:
    void declareArrangement(GraphicsSampleComponentResource& target, GraphicsImage& image) const
    {
        const auto& rows = *arrangement;
        const std::uint64_t slot = rows.slotBits != 0U ? rows.slotBits : rows.bits;
        const std::uint64_t groupBits = slot * rows.slotRoles.size();
        const std::uint64_t rowBits = stride != 0 ? static_cast<std::uint64_t>(stride) * 8U
                                                  : (static_cast<std::uint64_t>(width) * groupBits / rows.columns + 7U) / 8U * 8U;
        auto& layout = target.payload.layout;
        layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), static_cast<std::uint64_t>(height)};
        layout.mosaic = rows.mosaic;
        auto& part = layout.parts.emplace_back();
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rowBits};
        for (std::size_t i = 0U; i < rows.slotRoles.size(); ++i)
        {
            const auto role = rows.slotRoles[i];
            const auto first = std::find(rows.slotRoles.begin(), rows.slotRoles.end(), role);
            if (role == GraphicsChannelRole::Unknown || first != rows.slotRoles.begin() + static_cast<std::ptrdiff_t>(i)) continue;
            const auto count = static_cast<unsigned>(std::count(first, rows.slotRoles.end(), role));
            auto& channel = layout.channels.emplace_back();
            channel.role = role;
            channel.type = rows.type;
            channel.bits = static_cast<std::uint8_t>(rows.bits);
            channel.columnsPerSample = rows.columns / count;
            auto& position = channel.position.emplace();
            position.firstBit = i * slot + (rows.highBits ? slot - rows.bits : 0U);
            position.groupStepBits = groupBits / count;
            position.rowStepBits = static_cast<std::int64_t>(rowBits);
            position.wordBits = static_cast<std::uint8_t>(slot == 16U || slot == 32U || slot == 64U ? slot : 8U);
            position.byteOrder = GraphicsSampleByteOrder::LittleEndian;
        }
        target.payload.partBytes.emplace_back();
        graphics_frame_detail::referToAllChannels(target, image);
    }
};

/** Rows of `stride` bytes whose padding must not be read as samples. Without a stride there is no padding. */
template <typename T>
[[nodiscard]] ImageSamples paddedImage(const GraphicsPixelFormat format, const int width, const int height, const int stride,
                                       const std::vector<T>& values)
{
    const std::size_t rowBytes = values.size() / static_cast<std::size_t>(height) * sizeof(T);
    const std::size_t step = stride != 0 ? static_cast<std::size_t>(stride) : rowBytes;
    ImageSamples image{width, height, format, std::vector<std::uint8_t>(step * static_cast<std::size_t>(height), 0xFEU), stride};
    for (std::size_t row = 0U; row < static_cast<std::size_t>(height); ++row)
        std::memcpy(image.bytes.data() + row * step, values.data() + row * (rowBytes / sizeof(T)), rowBytes);
    return image;
}

/** The image as the only one of a frame. Empty if a frame cannot hold it. */
[[nodiscard]] inline GraphicsImageHandle publishedImage(const ImageSamples& image)
{
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    image.addTo(builder);
    const auto frame = builder.publish();
    return frame ? GraphicsImageHandle(frame.value(), frame.value().images().front()) : GraphicsImageHandle();
}

/** An image of a frame. */
[[nodiscard]] inline GraphicsImageHandle imageHandle(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return {frame, frame.images()[index]};
}

namespace graphics_test_detail
{
/** The part of an image's first channel without building a channel layout when the part is already known. */
[[nodiscard]] inline std::size_t imagePartOf(
    const GraphicsSampleComponentResource& component, const std::uint32_t channel)
{
    const auto& layout = component.payload.layout;
    if (layout.parts.size() == 1U) return 0U;
    if (channel < layout.channels.size() && layout.channels[channel].position.has_value())
        return layout.channels[channel].position->part;
    const auto channels = graphicsChannelLayout(layout).channels;
    return channel < channels.size() && channels[channel].position.has_value() ? channels[channel].position->part : 0U;
}
} // namespace graphics_test_detail

/** The bytes of the part that the first channel of an image lies in, with padding. The same memory, not a copy. */
[[nodiscard]] inline GraphicsSpan<std::uint8_t> imageBytes(const GraphicsImageHandle& image)
{
    for (const auto& component : image.frame().sourceComponents())
        if (component.descriptor.id == image->channels.front().componentId)
            return component.payload.partBytes[graphics_test_detail::imagePartOf(component, image->channels.front().channel)];
    return {};
}
[[nodiscard]] inline GraphicsSpan<std::uint8_t> imageBytes(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return imageBytes(imageHandle(frame, index));
}

/** The same bytes of an image of @p frame as a reference into the frame, without keeping its allocation alive. */
[[nodiscard]] inline const GraphicsSpan<std::uint8_t>& imageBytesRef(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    const auto& image = frame.images()[index].payload;
    for (const auto& component : frame.sourceComponents())
        if (component.descriptor.id == image.channels.front().componentId)
            return component.payload.partBytes[graphics_test_detail::imagePartOf(component, image.channels.front().channel)];
    static const GraphicsSpan<std::uint8_t> empty{};
    return empty;
}

/** The standard format whose samples an image names, or Unknown. */
[[nodiscard]] inline GraphicsPixelFormat imageFormat(const GraphicsImageHandle& image)
{
    for (const auto& component : image.frame().sourceComponents())
        if (component.descriptor.id == image->channels.front().componentId)
            if (const auto* const format = graphics_frame_detail::registeredSourceFormat(component.payload.layout))
                return static_cast<GraphicsPixelFormat>(format->code);
    return GraphicsPixelFormat::Unknown;
}

/** The numbers of an image, pixel by pixel and row by row, for each of its channels in their order. */
[[nodiscard]] inline std::vector<double> imageCodes(const GraphicsImageHandle& image)
{
    std::vector<GraphicsChannelReader> channels;
    for (const auto& reference : image->channels)
        if (reference) channels.push_back(image.frame().read(reference));
    std::vector<double> codes;
    for (int row = 0; row < image->height; ++row)
        for (int column = 0; column < image->width; ++column)
            for (const auto& channel : channels)
                codes.push_back(channel.value(column, row).value_or(std::numeric_limits<double>::quiet_NaN()));
    return codes;
}
