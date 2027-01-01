#pragma once

/**
 * @file GraphicsImage.h
 * @brief A 2D image that refers to stored samples.
 *
 * Consumers include GraphicsEngine/GraphicsFrame.h, which contains this header.
 */

#include "GraphicsField.h"
#include "GraphicsPlanarGrid.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

/** How luma and chroma are calculated from red, green and blue. */
enum class GraphicsColorMatrix : std::uint8_t
{
    // Frame records store these values: only append.
    Unspecified,
    Bt601,
    Bt709,
    Bt2020
};

/** Which codes of luma and chroma are used. */
enum class GraphicsColorRange : std::uint8_t
{
    // Frame records store these values: only append.
    Unspecified,
    Full,
    /** 8-bit luma from 16 to 235 and chroma from 16 to 240; deeper samples in proportion. */
    Limited
};

/** Where a chroma sample lies among the pixels that share it. */
enum class GraphicsChromaPosition : std::uint8_t
{
    // Frame records store these values: only append.
    Unspecified,
    /** On the first of them. */
    CoSited,
    Centered
};

/**
 * What a producer reports about the colors of luma and chroma. Leave out what the name of a standard format says.
 * GraphicsFrameBuilder::edit() adds it, because an edited copy has no such name.
 */
struct GraphicsColorDescription
{
    GraphicsColorMatrix matrix = GraphicsColorMatrix::Unspecified;
    GraphicsColorRange range = GraphicsColorRange::Unspecified;
    GraphicsChromaPosition chromaPosition = GraphicsChromaPosition::Unspecified;
};

/**
 * @brief An image. Its samples are channels of source components in the same frame.
 *
 * `channels` names one channel, or red, green and blue with an optional alpha, or luma and both chroma channels, in
 * any order; the unused entries at the end are empty. publish() refuses other combinations. The channels say what kind
 * of numbers the samples are, and the filter of a mosaic belongs to its component.
 * An image of compressed samples names channel 0 of their component.
 */
struct GraphicsImage
{
    int width = 0;
    int height = 0;
    std::array<GraphicsChannelRef, 4> channels;
    GraphicsColorDescription color;
    /**
     * Bits that the sensor delivers, if the format has more: 12 for a 12-bit sensor whose samples come as Mono16. Zero if
     * unknown. They cannot be more than the format has.
     */
    std::uint8_t significantBits = 0U;

    /** Independently reported physical coordinates of this image's pixel centers. */
    std::optional<GraphicsPlanarGrid> physicalGrid;
    /** Local (empty) or reported coordinate reference, meaningful only with physicalGrid. */
    std::string physicalGridReferenceId;

    /**
     * Whether channel 0 stands for all channels, because the version that made the image did not know the format of its
     * samples. addImage() sets it. A version that knows the format names the channels when it reads a record or a file.
     * An image that names channel 0 without this flag means that channel only.
     */
    bool channelsUnknown = false;

    /** Remove the calibration, retaining reference string capacity for a later report. */
    void clearPhysicalGrid() noexcept
    {
        physicalGrid.reset();
        physicalGridReferenceId.clear();
    }

    /** Whether size and channels are complete. The frame also checks that the channels exist. */
    [[nodiscard]] bool isValid() const noexcept;
};

namespace graphics_frame_detail
{
inline constexpr const char* kTooManySignificantBits = "the sensor cannot deliver more bits than the samples have";

/** Why a frame cannot hold @p image, or null. The frame also checks the channels that it names. */
[[nodiscard]] inline const char* payloadProblem(const GraphicsImage& image) noexcept
{
    if (image.width <= 0 || image.height <= 0) return "width and height must be positive";
    if (!image.channels.front()) return "there are no samples";
    for (std::size_t i = 1U; i < image.channels.size(); ++i)
        if (image.channels[i] && !image.channels[i - 1U]) return "there is a gap between the channels";
    if (image.channelsUnknown && (image.channels[0U].channel != 0U || image.channels[1U]))
        return "an image whose channels are not known names channel 0 only";
    if (image.physicalGrid && !image.physicalGrid->isValid())
        return "the physical grid needs a known unit, finite origin and non-collinear finite steps";
    return image.significantBits <= 64U ? nullptr : kTooManySignificantBits;
}

/**
 * @p reported, completed with the matrix and the range that the name of a PFNC format says. A name without a number means
 * BT.601 with the full range (PFNC 2.5, sections 3.1.2 and 8.2.1). Other formats do not change it.
 */
[[nodiscard]] inline GraphicsColorDescription namedColor(const std::string_view formatName,
                                                         const GraphicsColorDescription& reported) noexcept
{
    const auto starts = [&](const std::string_view text) { return formatName.substr(0U, text.size()) == text; };
    if (!starts("YCbCr") && !starts("YUV")) return reported;
    const bool bt601 = starts("YCbCr601");
    const bool bt709 = starts("YCbCr709");
    const bool bt2020 = starts("YCbCr2020");
    GraphicsColorDescription color = reported;
    if (color.matrix == GraphicsColorMatrix::Unspecified)
        color.matrix = bt709 ? GraphicsColorMatrix::Bt709 : bt2020 ? GraphicsColorMatrix::Bt2020 : GraphicsColorMatrix::Bt601;
    if (color.range == GraphicsColorRange::Unspecified)
        color.range = bt601 || bt709 || bt2020 ? GraphicsColorRange::Limited : GraphicsColorRange::Full;
    return color;
}
} // namespace graphics_frame_detail

inline bool GraphicsImage::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
