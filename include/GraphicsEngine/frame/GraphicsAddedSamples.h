#pragma once

/**
 * @file GraphicsAddedSamples.h
 * @brief Internal: describes samples that a producer adds to a resource, instead of referring to a device's component.
 *
 * All samples added to one resource are parts of one source component, whose id is the id of the resource and
 * ".samples". The triangles of a surface have another size, so they are a component of their own, ".triangles". Every
 * part has its own declared channels, so a reader treats it like any other component.
 */

#include "GraphicsChannelReader.h"
#include "GraphicsField.h"
#include "GraphicsFrameTypes.h"
#include "GraphicsImageSource.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <type_traits>

namespace graphics_frame_detail
{
/** A channel to declare, and what will refer to it. */
struct AddedChannel
{
    GraphicsChannelRole role;
    GraphicsChannelRef* reference;
};

inline constexpr std::string_view kAddedSamples = ".samples";
inline constexpr std::string_view kAddedTriangles = ".triangles";

/**
 * Appends a component for samples of the resource @p id, still without parts, and returns its index. @p suffix is one
 * of the names above.
 */
[[nodiscard]] inline std::size_t appendAddedSamples(GraphicsFrameContent& content, const std::string_view id,
                                                    const std::string_view groupId,
                                                    const std::string_view suffix = kAddedSamples)
{
    const std::size_t index = content.sourceComponents.size();
    content.addSourceLayout(id, nullptr, {}, groupId);
    content.sourceComponents[index].descriptor.id.append(suffix);
    return index;
}

/** Lets an image name all channels of a component. Returns why it cannot, or null. */
inline const char* referToAllChannels(const GraphicsSampleComponentResource& component, GraphicsImage& image)
{
    const std::size_t channels = channelCount(component.payload.layout);
    if (channels == 0U) return "the format of the samples is not described";
    if (channels > image.channels.size()) return "there are too many channels";
    for (std::size_t i = 0U; i < channels; ++i)
    {
        image.channels[i].componentId = component.descriptor.id;
        image.channels[i].channel = static_cast<std::uint32_t>(i);
    }
    return nullptr;
}

/** Arrangement of an image in a standard format with one plane. */
struct StandardImagePlan
{
    const GraphicsRegisteredFormat* format = nullptr;
    /** Bytes that the samples of a row take, without padding. */
    std::size_t rowBytes = 0U;
    std::size_t alignment = 1U;
};

/** Returns why there is no such image, or null. */
[[nodiscard]] inline const char* planStandardImage(const GraphicsPixelFormat format, const int width, const int height,
                                                   const int stride, StandardImagePlan& plan) noexcept
{
    using namespace graphics_channel_table;
    if (width <= 0 || height <= 0) return "width and height must be positive";
    plan.format = registeredFormat(format);
    const Format* const described = plan.format != nullptr ? find(*plan.format) : nullptr;
    if (described == nullptr) return "the pixel format is unknown";
    if (planeCount(*described) != 1U) return "a format with planes needs a source component";
    if (width % described->columns != 0) return "the width does not fit the groups of the pixel format";
    std::uint64_t groupBits = described->padding;
    for (const char sample : described->samples)
        groupBits += described->step != 0U ? described->step : sampleBits(*described, sample);
    const std::uint64_t rowBytes = (static_cast<std::uint64_t>(width / described->columns) * groupBits + 7U) / 8U;
    if (stride < 0 || rowBytes > static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) return "the rows are too long";
    if (stride != 0 && static_cast<std::uint64_t>(stride) < rowBytes) return "the stride is smaller than one row";
    plan.rowBytes = static_cast<std::size_t>(rowBytes);
    if (described->packing == Packing::Words) plan.alignment = described->step / 8U;
    return nullptr;
}

/** Appends the only part of a component whose samples have a standard format, and lets the image name all channels. */
inline void declareStandardImage(GraphicsSampleComponentResource& target, const StandardImagePlan& plan,
                                 const std::size_t stride, const GraphicsSampleByteOrder byteOrder, GraphicsImage& image)
{
    auto& layout = target.payload.layout;
    auto& format = layout.format.emplace();
    format.authority = plan.format->authority;
    format.code = plan.format->code;
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(image.width), static_cast<std::uint64_t>(image.height)};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t{stride} * 8U};
    part.byteOrder = plan.alignment == 1U ? GraphicsSampleByteOrder::NotApplicable
        : byteOrder != GraphicsSampleByteOrder::Unspecified ? byteOrder
        : graphics_channel_detail::littleEndianHost() ? GraphicsSampleByteOrder::LittleEndian
                                                      : GraphicsSampleByteOrder::BigEndian;
    target.payload.partBytes.emplace_back();
    referToAllChannels(target, image);
}

/**
 * Appends a part of `width * height` pixels without row padding, with one sample of type T for each of @p channels
 * side by side, and lets the references name them. Returns the index of the part, whose bytes the caller sets.
 */
template <typename T>
std::size_t declareAddedPart(GraphicsSampleComponentResource& target, const int width, const int height,
                             const std::initializer_list<AddedChannel> channels)
{
    static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>
                      && (std::is_floating_point_v<T> ? sizeof(T) <= 8U : sizeof(T) <= 4U),
                  "samples are integers of up to 32 bits, float or double");
    constexpr std::uint8_t kBits = sizeof(T) * 8U;
    const auto byteOrder = graphics_channel_detail::littleEndianHost() ? GraphicsSampleByteOrder::LittleEndian
                                                                       : GraphicsSampleByteOrder::BigEndian;
    const std::size_t part = target.payload.partBytes.size();
    const std::uint64_t pixelBits = std::uint64_t{kBits} * channels.size();
    const std::uint64_t rowBits = static_cast<std::uint64_t>(width) * pixelBits;
    auto& layout = target.payload.layout;
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), static_cast<std::uint64_t>(height)};

    auto& partLayout = layout.parts.emplace_back();
    partLayout.kind = GraphicsSampleStorageKind::Raster;
    partLayout.extent = layout.extent;
    partLayout.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rowBits};
    partLayout.byteOrder = byteOrder;
    partLayout.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;

    std::uint64_t firstBit = 0U;
    for (const AddedChannel& added : channels)
    {
        auto& channel = layout.channels.emplace_back();
        channel.role = added.role;
        channel.type = std::is_floating_point_v<T> ? GraphicsSampleType::Float
            : std::is_signed_v<T>                  ? GraphicsSampleType::Signed
                                                   : GraphicsSampleType::Unsigned;
        channel.bits = kBits;
        auto& position = channel.position.emplace();
        position.part = static_cast<std::uint32_t>(part);
        position.firstBit = firstBit;
        position.groupStepBits = pixelBits;
        position.rowStepBits = static_cast<std::int64_t>(rowBits);
        position.wordBits = kBits;
        position.byteOrder = byteOrder;
        firstBit += kBits;
        added.reference->componentId = target.descriptor.id;
        added.reference->channel = static_cast<std::uint32_t>(layout.channels.size() - 1U);
    }
    target.payload.partBytes.emplace_back();
    return part;
}
} // namespace graphics_frame_detail
