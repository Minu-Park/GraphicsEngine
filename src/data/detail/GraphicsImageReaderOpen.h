#pragma once

#include "data/GraphicsImageReader.h"
#include "data/detail/GraphicsImageColor.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

/** @file GraphicsImageReaderOpen.h
 * @brief How GraphicsImageReader recognises the arrangement of an image. Include GraphicsImageReader.h instead.
 */
namespace graphics_image_reader_detail
{
using Role = GraphicsChannelRole;
using Family = GraphicsImagePixelFamily;
using Cfa = GraphicsImageCfaPattern;

[[nodiscard]] inline Cfa bayerPattern(const GraphicsMosaicPattern& mosaic) noexcept
{
    if (mosaic.columns != 2U || mosaic.rows != 2U || mosaic.colors.size() != 4U) return Cfa::None;
    const auto cell = [&](const Role a, const Role b, const Role c, const Role d) {
        return mosaic.colors[0] == a && mosaic.colors[1] == b && mosaic.colors[2] == c && mosaic.colors[3] == d;
    };
    if (cell(Role::Green, Role::Red, Role::Blue, Role::Green)) return Cfa::GR;
    if (cell(Role::Red, Role::Green, Role::Green, Role::Blue)) return Cfa::RG;
    if (cell(Role::Green, Role::Blue, Role::Red, Role::Green)) return Cfa::GB;
    if (cell(Role::Blue, Role::Green, Role::Green, Role::Red)) return Cfa::BG;
    return Cfa::None;
}

/** Samples of one channel at a fixed distance, counted from the first bit of the row. */
struct EvenSamples
{
    std::uint64_t firstBit = 0;
    std::uint64_t step = 0;
    bool splitPair = false;
};

[[nodiscard]] inline std::optional<EvenSamples> evenSamples(const GraphicsSamplePosition& position, const unsigned bits)
{
    const auto& ranges = position.bitRanges;
    const std::uint64_t columns = position.groupColumns;
    if (columns == 0U || position.groupStepBits % columns != 0U) return std::nullopt;
    const std::uint64_t step = position.groupStepBits / columns;
    if (ranges.empty()) return EvenSamples{position.firstBit, step};
    if (ranges.size() == columns)
    {
        for (std::size_t i = 0; i < ranges.size(); ++i)
            if (ranges[i].firstBit != ranges[0].firstBit + i * step) return std::nullopt;
        return EvenSamples{position.firstBit + ranges[0].firstBit, step};
    }
    // Two samples of 10 or 12 bits in three bytes, whose low bits are in the middle one.
    const unsigned low = bits - 8U;
    if ((bits != 10U && bits != 12U) || columns != 2U || step != 12U || ranges.size() != 4U) return std::nullopt;
    const GraphicsBitRange expected[] = {{8U, static_cast<std::uint8_t>(low)}, {0U, 8U},
                                         {12U, static_cast<std::uint8_t>(low)}, {16U, 8U}};
    for (std::size_t i = 0; i < ranges.size(); ++i)
        if (ranges[i].firstBit != expected[i].firstBit || ranges[i].bits != expected[i].bits) return std::nullopt;
    return EvenSamples{position.firstBit, step, true};
}

[[nodiscard]] inline bool isRowWord(const GraphicsSamplePosition& position) noexcept
{
    return position.bitOrder == GraphicsSampleBitOrder::LeastSignificantFirst
        && (position.wordBits == 8U || position.byteOrder == GraphicsSampleByteOrder::LittleEndian);
}
} // namespace graphics_image_reader_detail

inline GraphicsImageReader::GraphicsImageReader(const GraphicsImageHandle& source)
    : handle(source)
{
    using namespace graphics_image_reader_detail;
    if (!source || !source->isValid()) return;
    const auto& image = *source;
    // Channel 0 alone would show one color of an unknown picture.
    if (image.channelsUnknown) return;
    width = image.width;
    height = image.height;
    significantBits = image.significantBits;

    std::array<const GraphicsSampleComponent*, 4> components{};
    std::size_t references = 0;
    for (; references < image.channels.size() && image.channels[references]; ++references)
    {
        for (const auto& resource : source.frame().sourceComponents())
            if (resource.descriptor.id == image.channels[references].componentId) components[references] = &resource.payload;
        if (components[references] == nullptr) return;
    }
    component = components[0];
    if (graphics_frame_detail::isJpeg(component->layout))
    {
        info.family = Family::Jpeg;
        bytes = component->partBytes.front();
        valid = references == 1U && !bytes.empty();
        return;
    }

    std::array<GraphicsChannelLayout, 4> layouts;
    std::array<std::size_t, 4> layoutOf{};
    for (std::size_t i = 0; i < references; ++i)
    {
        layoutOf[i] = static_cast<std::size_t>(std::find(components.begin(), components.begin() + i, components[i])
                                               - components.begin());
        if (layoutOf[i] == i) layouts[i] = graphicsChannelLayout(components[i]->layout);
        const auto& layout = layouts[layoutOf[i]];
        const auto channel = image.channels[i].channel;
        if (channel >= layout.channels.size()) return;
        const auto& described = layout.channels[channel];
        channels[i] = {described.role, described.type, described.bits, 0U, 0U, described.columnsPerSample, false};
    }
    count = references;
    info.type = channels[0].type;
    // Several channels are a picture only if their colors are known. Each of them can still be read as a channel.
    const bool rgb = find(Role::Red) && find(Role::Green) && find(Role::Blue);
    const bool ycbcr = find(Role::Luma) && find(Role::ChromaBlue) && find(Role::ChromaRed);
    if (count > 1U && !rgb && !(ycbcr && graphics::detail::isKnownColor(image.color))) return;
    if (count == 1 && channels[0].role == Role::Mosaic && info.type == GraphicsSampleType::Unsigned
        && layouts[0].mosaic)
        info.cfa = bayerPattern(*layouts[0].mosaic);

    const bool oneComponent = std::all_of(layoutOf.begin(), layoutOf.begin() + count,
                                          [](const std::size_t layout) { return layout == 0U; });
    if (oneComponent && openRows(*component, layouts[0]))
    {
        valid = true;
        return;
    }

    readers.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        readers.emplace_back(*components[i], layouts[layoutOf[i]], image.channels[i].channel);
        const auto& reader = readers.back();
        if (!reader || reader.width() != width || reader.height() != height) return;
    }
    info.family = Family::Channels;
    for (std::size_t i = 0; i < count; ++i) info.componentBits = (std::max)(info.componentBits, static_cast<int>(channels[i].bits));
    info.componentCount = static_cast<int>(count);
    info.alpha = find(Role::Alpha).has_value();
    info.scalar = count == 1 && info.cfa == Cfa::None;
    valid = true;
}

/** Finds the arrangements whose rows the loops read directly. A verified
 * BiColor phase also describes generic channel reads when rows are incomplete. */
inline bool GraphicsImageReader::openRows(const GraphicsSampleComponent& source, const GraphicsChannelLayout& layout)
{
    using namespace graphics_image_reader_detail;
    using Type = GraphicsSampleType;
    const auto& references = handle->channels;
    if (!graphics_channel_detail::littleEndianHost() || layout.width != static_cast<std::uint64_t>(width)
        || layout.height != static_cast<std::uint64_t>(height))
        return false;

    // Every channel must have the same kind of numbers in the same rows.
    std::array<EvenSamples, 4> samples{};
    const auto& firstChannel = layout.channels[references[0].channel];
    if (!firstChannel.position) return false;
    const auto& rows = *firstChannel.position;
    const unsigned bits = firstChannel.bits;
    const Type type = firstChannel.type;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& channel = layout.channels[references[i].channel];
        if (!channel.position || graphics_frame_detail::channelProblem(channel, *channel.position) != nullptr) return false;
        const auto& position = *channel.position;
        const auto even = evenSamples(position, channel.bits);
        if (!even || position.continuousRows || position.part != rows.part || position.rowStepBits != rows.rowStepBits
            || position.wordBits != rows.wordBits || channel.rowsPerSample != 1U || channel.bits != bits
            || channel.type != type || !isRowWord(position))
            return false;
        samples[i] = *even;
    }
    if (rows.part >= source.partBytes.size() || rows.rowStepBits <= 0 || rows.rowStepBits % 8 != 0
        || rows.rowStepBits / 8 > (std::numeric_limits<int>::max)())
        return false;

    const auto indexOf = [&](const Role role) -> std::size_t { return find(role).value_or(count); };
    const std::size_t red = indexOf(Role::Red);
    const std::size_t green = indexOf(Role::Green);
    const std::size_t blue = indexOf(Role::Blue);
    const std::size_t alpha = indexOf(Role::Alpha);
    const std::size_t luma = indexOf(Role::Luma);
    const std::size_t cb = indexOf(Role::ChromaBlue);
    const std::size_t cr = indexOf(Role::ChromaRed);
    const bool single = count == 1;
    const bool color = red < count && green < count && blue < count && (count == 3 || (count == 4 && alpha < count));
    const bool chroma = count == 3 && luma < count && cb < count && cr < count;
    if (!single && !color && !chroma) return false;

    // A pixel is a sequence of slots of the same size, one for each stored sample.
    const std::uint64_t pixelStep = single ? samples[0].step : samples[chroma ? luma : green].step;
    const std::uint64_t slot = single ? pixelStep : rows.wordBits > 8U ? rows.wordBits : bits;
    std::uint64_t base = samples[0].firstBit;
    for (std::size_t i = 1; i < count; ++i) base = (std::min)(base, samples[i].firstBit);
    const auto part = source.partBytes[rows.part];
    const std::uint64_t shift = samples[0].splitPair || slot == 0U ? 0U : base % 8U == 0U ? 0U : base % slot;
    base -= shift;
    if (slot == 0U || slot < bits || base % 8U != 0U || pixelStep % slot != 0U || pixelStep > 256U) return false;

    const bool wide = single && (bits == 32U || (bits == 64U && type == Type::Float));
    const bool deep = bits == 10U || bits == 12U || bits == 14U;
    if (type != Type::Unsigned && !wide) return false;
    ImageSampleOrder order = ImageSampleOrder::Packed;
    if (samples[0].splitPair)
    {
        if (!single) return false;
        order = ImageSampleOrder::PackedPairs;
    }
    else if (slot == bits)
    {
        if (shift != 0U || !(bits == 8U || bits == 16U || deep || wide || (bits == 1U && single))) return false;
    }
    else if (slot == 16U && deep && (shift == 0U || shift == slot - bits))
        order = shift == 0U ? ImageSampleOrder::LowBits : ImageSampleOrder::HighBits;
    else return false;

    std::array<std::uint64_t, 4> places{};
    for (std::size_t i = 0; i < count; ++i)
    {
        const std::uint64_t first = samples[i].firstBit - base - shift;
        if (first % slot != 0U || first >= 2U * pixelStep) return false;
        places[i] = first / slot;
    }

    GraphicsImageLayout found = info;
    found.componentBits = static_cast<int>(bits);
    found.componentCount = static_cast<int>(pixelStep / slot);
    auto listed = channels;
    std::size_t listedCount = count;
    const auto columnsOf = [&](const std::size_t i) { return layout.channels[references[i].channel].columnsPerSample; };
    const auto placed = [&](const std::size_t i, const std::uint64_t period) {
        return columnsOf(i) == period && samples[i].step == pixelStep * period;
    };
    const auto place = [&](const std::size_t to, const Role role, const std::uint64_t index, const unsigned period = 1U) {
        listed[to] = {role, type, bits, static_cast<unsigned>(index * slot + shift),
                      static_cast<unsigned>(pixelStep * period), period, order == ImageSampleOrder::PackedPairs};
    };
    if (single)
    {
        if (columnsOf(0) != 1U) return false;
        found.family = found.cfa != Cfa::None ? Family::Bayer : bits == 1U ? Family::Binary : Family::Mono;
        // A filter needs at least eight bits; fewer are shown through a copy.
        if (found.family == Family::Bayer && bits < 8U) return false;
        found.scalar = found.mono(8) || found.mono(16) || found.mono(32) || found.mono(64);
        place(0, channels[0].role, 0U);
    }
    else if (chroma)
    {
        if (bits != 8U || pixelStep != 16U || width % 2 != 0 || !placed(luma, 1U) || !placed(cb, 2U) || !placed(cr, 2U)
            || !graphics::detail::isFullRangeBt601(graphics::detail::shownColor(this->color())))
            return false;
        const std::uint64_t first = places[luma] == 0U ? 1U : 0U;
        if (places[luma] > 1U || places[cb] != first || places[cr] != first + 2U) return false;
        found.family = Family::YCbCr422;
        found.cbFirst = first == 0U;
        place(0, Role::Luma, places[luma]);
        place(1, Role::ChromaBlue, places[cb], 2U);
        place(2, Role::ChromaRed, places[cr], 2U);
    }
    else if (columnsOf(red) == 2U)
    {
        // Green in every pixel, and red and blue in turn.
        if (count != 3 || pixelStep != 2U * slot || !placed(red, 2U) || !placed(blue, 2U) || !placed(green, 1U)) return false;
        const bool greenFirst = places[green] == 0U;
        const bool redFirst = places[red] < places[blue];
        const std::uint64_t own = greenFirst ? 1U : 0U;
        if (places[green] > 1U || (redFirst ? places[red] : places[blue]) != own
            || (redFirst ? places[blue] : places[red]) != own + 2U)
            return false;
        found.family = Family::BiColor;
        found.cfa = redFirst ? (greenFirst ? Cfa::GRGB : Cfa::RGBG) : (greenFirst ? Cfa::GBGR : Cfa::BGRG);
        place(greenFirst ? 0U : 1U, Role::Green, places[green]);
        place(greenFirst ? 1U : 0U, Role::Mosaic, own);
        listedCount = 2;
    }
    else
    {
        const std::uint64_t stored = pixelStep / slot;
        if (!placed(red, 1U) || !placed(green, 1U) || !placed(blue, 1U) || (alpha < count && !placed(alpha, 1U))
            || stored < count || stored > 4U || places[green] != 1U || places[red] + places[blue] != 2U
            || (places[red] != 0U && places[red] != 2U) || (alpha < count && places[alpha] != 3U))
            return false;
        found.family = Family::Rgb;
        found.bgr = places[blue] == 0U;
        found.alpha = alpha < count;
        place(0, found.bgr ? Role::Blue : Role::Red, 0U);
        place(1, Role::Green, 1U);
        place(2, found.bgr ? Role::Red : Role::Blue, 2U);
        if (found.alpha) place(3, Role::Alpha, 3U);
    }

    // The arrangement's measured alternation is independent of how many
    // samples arrived. Keep that phase for canonical per-channel fallback
    // too, without ever declaring incomplete storage a direct row view.
    if (found.family == Family::BiColor)
        info.cfa = found.cfa;

    // All samples must be present.
    const auto rowStride = static_cast<std::uint64_t>(rows.rowStepBits) / 8U;
    const std::uint64_t rowBytes = (static_cast<std::uint64_t>(width) * pixelStep + 7U) / 8U;
    const std::uint64_t firstByte = base / 8U;
    const std::uint64_t needed = static_cast<std::uint64_t>(height - 1) * rowStride + rowBytes;
    if (rowStride < rowBytes || firstByte > part.size() || needed > part.size() - firstByte) return false;

    info = found;
    channels = listed;
    count = listedCount;
    packing = order;
    storedBits = static_cast<int>(pixelStep);
    stride = static_cast<int>(rowStride);
    bytes = part.subspan(static_cast<std::size_t>(firstByte), part.size() - static_cast<std::size_t>(firstByte));
    return true;
}

inline const GraphicsRegisteredFormat* GraphicsImageReader::standardFormat() const noexcept
{
    return component != nullptr ? graphics_frame_detail::registeredSourceFormat(component->layout) : nullptr;
}

inline bool GraphicsImageReader::isStandardFormat() const noexcept { return standardFormat() != nullptr; }

inline GraphicsColorDescription GraphicsImageReader::color() const noexcept
{
    if (!handle) return {};
    const auto* const standard = standardFormat();
    return standard != nullptr ? graphics_frame_detail::namedColor(standard->name, handle->color) : handle->color;
}

inline bool GraphicsImageReader::assumesColor() const noexcept
{
    if (count != 3U || !find(GraphicsChannelRole::Luma)) return false;
    const auto stated = this->color();
    return stated.matrix == GraphicsColorMatrix::Unspecified || stated.range == GraphicsColorRange::Unspecified;
}

inline std::string_view GraphicsImageReader::name() const noexcept
{
    using namespace graphics_image_reader_detail;
    if (info.family == Family::Jpeg) return "JPEG";
    if (const auto* const standard = standardFormat()) return standard->name;
    if (count == 0) return "Unknown";
    switch (channels[0].role)
    {
    case Role::Red:
    case Role::Green:
    case Role::Blue: return count >= 3 || info.family == Family::BiColor ? "RGB" : "Mono";
    case Role::Luma: return count == 3 ? "YCbCr" : "Mono";
    case Role::Mosaic: return "Mosaic";
    default: return "Mono";
    }
}
