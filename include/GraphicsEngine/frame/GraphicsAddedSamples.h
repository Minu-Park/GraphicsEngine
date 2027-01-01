#pragma once

/**
 * @file GraphicsAddedSamples.h
 * @brief Internal: describes samples that a producer adds to a resource, instead of referring to a device's component.
 *
 * All samples added to one resource are parts of one source component, whose id is the id of the resource and
 * ".samples". The triangles of a surface have another size, so they are a component of their own, ".triangles". Every
 * part has its own declared channels, so a reader treats it like any other component. A copy that the producer edits is a
 * component of its own, ".edited", because its original stays in the frame.
 */

#include "GraphicsChannelReader.h"
#include "GraphicsField.h"
#include "GraphicsFrameTypes.h"
#include "GraphicsImageSource.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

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
inline constexpr std::string_view kEditedSamples = ".edited";

/**
 * Appends a component for samples of the resource @p id, still without parts, and returns its index. @p suffix is one
 * of the names above. It gets a number if any existing resource already has the generated name. The assigned
 * name becomes part of channel references immediately and is not renamed by later declarations.
 */
[[nodiscard]] inline std::size_t appendAddedSamples(GraphicsFrameContent& content, const std::string_view id,
                                                    const std::string_view groupId,
                                                    const std::string_view suffix = kAddedSamples)
{
    const std::size_t index = content.sourceComponents.size();
    content.addSourceLayout(id, nullptr, {}, groupId);
    std::string& name = content.sourceComponents[index].descriptor.id;
    name.append(suffix);
    const std::size_t length = name.size();
    const auto isTaken = [&]() {
        const auto hasId = [&name](const auto& resources) {
            for (const auto& resource : resources)
                if (resource.descriptor.id == name) return true;
            return false;
        };
        // The frame uses one namespace for all resources, not just sources.
        if (hasId(content.images) || hasId(content.ranges) || hasId(content.pointClouds) || hasId(content.surfaces))
            return true;
        for (std::size_t other = 0U; other < index; ++other)
            if (content.sourceComponents[other].descriptor.id == name) return true;
        return false;
    };
    for (std::size_t number = 2U; isTaken(); ++number)
    {
        name.resize(length);
        name.append("-").append(std::to_string(number));
    }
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
    image.channelsUnknown = hasUnknownChannels(component.payload.layout);
    return nullptr;
}

/** Arrangement of an image in a standard format with one plane. */
struct StandardImagePlan
{
    /** Null for a code that this version has no name for. */
    const GraphicsRegisteredFormat* format = nullptr;
    /** Whether this version knows where the samples lie. Otherwise it keeps the rows as they are, with their padding. */
    bool described = false;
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
    if (format == GraphicsPixelFormat::Unknown) return "the pixel format is missing";
    plan.format = registeredFormat(format);
    const Format* const described = plan.format != nullptr ? find(*plan.format) : nullptr;
    plan.described = described != nullptr;
    std::uint64_t rowBits = 0U;
    if (described != nullptr)
    {
        if (planeCount(*described) != 1U) return "a format with planes needs a source component";
        if (width % described->columns != 0) return "the width does not fit the groups of the pixel format";
        std::uint64_t groupBits = described->padding;
        for (const char sample : described->samples)
            groupBits += described->step != 0U ? described->step : sampleBits(*described, sample);
        rowBits = static_cast<std::uint64_t>(width / described->columns) * groupBits;
    }
    else
    {
        // The code itself states the bits that a pixel takes in memory, in every format of PFNC and GigE Vision.
        const std::uint64_t pixelBits = (static_cast<std::uint32_t>(format) >> 16U) & 0xFFU;
        if (pixelBits == 0U && stride == 0) return "an unknown pixel format without a pixel size needs a stride";
        rowBits = pixelBits != 0U ? static_cast<std::uint64_t>(width) * pixelBits : static_cast<std::uint64_t>(stride) * 8U;
    }
    const std::uint64_t rowBytes = (rowBits + 7U) / 8U;
    if (stride < 0 || rowBytes > static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) return "the rows are too long";
    if (stride != 0 && static_cast<std::uint64_t>(stride) < rowBytes) return "the stride is smaller than one row";
    plan.rowBytes = static_cast<std::size_t>(rowBytes);
    if (described != nullptr && described->packing == Packing::Words) plan.alignment = described->step / 8U;
    return nullptr;
}

/** Appends the only part of a component whose samples have a standard format, and lets the image name all channels. */
inline void declareStandardImage(GraphicsSampleComponentResource& target, const StandardImagePlan& plan,
                                 const GraphicsPixelFormat pixelFormat, const std::size_t stride,
                                 const GraphicsSampleByteOrder byteOrder, GraphicsImage& image)
{
    auto& layout = target.payload.layout;
    auto& format = layout.format.emplace();
    // Both standards share their numbers, and new ones come from PFNC.
    format.authority = plan.format != nullptr ? plan.format->authority : GraphicsFormatAuthority::Pfnc;
    format.code = static_cast<std::uint32_t>(pixelFormat);
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(image.width), static_cast<std::uint64_t>(image.height)};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, std::uint64_t{stride} * 8U};
    // Whether an unknown format has words is not known either, so the order is kept for a version that knows it.
    part.byteOrder = plan.described && plan.alignment == 1U ? GraphicsSampleByteOrder::NotApplicable
        : byteOrder != GraphicsSampleByteOrder::Unspecified ? byteOrder
        : graphics_channel_detail::littleEndianHost() ? GraphicsSampleByteOrder::LittleEndian
                                                      : GraphicsSampleByteOrder::BigEndian;
    target.payload.partBytes.emplace_back();
    referToAllChannels(target, image);
}

/** Appends a part of `width * height` pixels without row padding, each with @p channels samples of type T side by side. */
template <typename T>
std::size_t declareNumbers(GraphicsSampleComponentResource& target, const int width, const int height,
                           const std::size_t channels)
{
    static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>
                      && sizeof(T) <= 8U,
                  "samples are integers of up to 64 bits, float or double");
    auto& layout = target.payload.layout;
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), static_cast<std::uint64_t>(height)};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                                       std::uint64_t{sizeof(T)} * 8U * channels * static_cast<std::uint64_t>(width)};
    part.byteOrder = graphics_channel_detail::littleEndianHost() ? GraphicsSampleByteOrder::LittleEndian
                                                                 : GraphicsSampleByteOrder::BigEndian;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    target.payload.partBytes.emplace_back();
    return target.payload.partBytes.size() - 1U;
}

/** Declares one of the samples that each pixel of such a part has. */
template <typename T>
void declareNumber(GraphicsSampleComponentResource& target, const std::size_t part, const std::size_t index,
                   const std::size_t channels, const GraphicsChannelRole role, GraphicsChannelRef& reference)
{
    constexpr std::uint8_t kBits = sizeof(T) * 8U;
    auto& layout = target.payload.layout;
    auto& channel = layout.channels.emplace_back();
    channel.role = role;
    channel.type = std::is_floating_point_v<T> ? GraphicsSampleType::Float
        : std::is_signed_v<T>                  ? GraphicsSampleType::Signed
                                               : GraphicsSampleType::Unsigned;
    channel.bits = kBits;
    auto& position = channel.position.emplace();
    position.part = static_cast<std::uint32_t>(part);
    position.firstBit = std::uint64_t{kBits} * index;
    position.groupStepBits = std::uint64_t{kBits} * channels;
    position.rowStepBits = static_cast<std::int64_t>(*layout.parts[part].raster->rowStrideBits);
    position.wordBits = kBits;
    position.byteOrder = layout.parts[part].byteOrder;
    reference.componentId = target.descriptor.id;
    reference.channel = static_cast<std::uint32_t>(layout.channels.size() - 1U);
}

/** Appends a part with new samples and lets the references name them. The caller sets the bytes of the part. */
template <typename T>
std::size_t declareAddedPart(GraphicsSampleComponentResource& target, const int width, const int height,
                             const std::initializer_list<AddedChannel> channels)
{
    const std::size_t part = declareNumbers<T>(target, width, height, channels.size());
    std::size_t index = 0U;
    for (const AddedChannel& added : channels)
        declareNumber<T>(target, part, index++, channels.size(), added.role, *added.reference);
    return part;
}

/**
 * The same for a copy of existing channels. It keeps their meaning: unsigned samples keep their number of bits, on
 * which their brightness depends, and use the low bits of a larger T.
 */
template <typename T>
std::size_t declareCopiedPart(GraphicsSampleComponentResource& target, const int width, const int height,
                              const GraphicsChannel* const originals, GraphicsChannelRef* const references,
                              const std::size_t count)
{
    const std::size_t part = declareNumbers<T>(target, width, height, count);
    for (std::size_t i = 0U; i < count; ++i)
    {
        declareNumber<T>(target, part, i, count, originals[i].role, references[i]);
        if (std::is_unsigned_v<T> && originals[i].type == GraphicsSampleType::Unsigned)
            target.payload.layout.channels.back().bits = originals[i].bits;
    }
    return part;
}

/** Channels of one size whose values are copied side by side, so that the producer can change them. */
struct EditedChannels
{
    struct Source
    {
        std::size_t component = 0U;
        std::uint32_t channel = 0U;
    };
    std::array<Source, 4U> sources;
    std::size_t count = 0U;
    /** copyChannels() for the type of the copy. */
    const char* (*copy)(const GraphicsFrameContent& content, const EditedChannels& channels, void* output) = nullptr;
};

/** Copies the values as they are stored. Returns why it cannot, or null. */
template <typename T>
[[nodiscard]] const char* copyChannels(const GraphicsFrameContent& content, const EditedChannels& channels,
                                       void* const output)
{
    constexpr const char* kUnreadable = "the samples cannot be read";
    T* const target = static_cast<T*>(output);
    const std::size_t count = channels.count;
    std::array<GraphicsChannelReader, 4U> readers;
    for (std::size_t i = 0U; i < count; ++i)
    {
        const auto& source = channels.sources[i];
        readers[i] = readChannel(content.sourceComponents[source.component].payload, source.channel);
        if (!readers[i]) return readers[i].problem();
    }
    const int width = readers.front().width();
    const int height = readers.front().height();
    const std::size_t rowSamples = static_cast<std::size_t>(width) * count;

    // Ordinary images already have their channels side by side.
    const auto first = readers.front().template view<T>();
    bool sideBySide = first && first->columnStep == static_cast<std::ptrdiff_t>(count);
    for (std::size_t i = 1U; sideBySide && i < count; ++i)
    {
        const auto view = readers[i].template view<T>();
        sideBySide = view && view->data == first->data + i && view->columnStep == first->columnStep
            && view->rowStep == first->rowStep;
    }
    if (sideBySide)
    {
        for (int row = 0; row < height; ++row)
            std::memcpy(target + static_cast<std::size_t>(row) * rowSamples, first->data + row * first->rowStep,
                        rowSamples * sizeof(T));
        return nullptr;
    }
    if (count == 1U)
    {
        for (int row = 0; row < height; ++row)
            if (!readers.front().readRow(row, 0, target + static_cast<std::size_t>(row) * rowSamples, width))
                return kUnreadable;
        return nullptr;
    }
    std::vector<T> line(static_cast<std::size_t>(width));
    for (int row = 0; row < height; ++row)
        for (std::size_t i = 0U; i < count; ++i)
        {
            if (!readers[i].readRow(row, 0, line.data(), width)) return kUnreadable;
            T* sample = target + static_cast<std::size_t>(row) * rowSamples + i;
            for (const T value : line)
            {
                *sample = value;
                sample += count;
            }
        }
    return nullptr;
}
} // namespace graphics_frame_detail
