#pragma once

/**
 * @file GraphicsImage.h
 * @brief A 2D image that refers to stored samples.
 *
 * Consumers include GraphicsEngine/GraphicsFrame.h, which contains this header.
 */

#include "GraphicsField.h"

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
    /** Bits that the sensor delivers, if the format has more: 12 for a 12-bit sensor whose samples come as Mono16. Zero if unknown. */
    std::uint8_t significantBits = 0U;

    /** Whether size and channels are complete. The frame also checks that the channels exist. */
    [[nodiscard]] bool isValid() const noexcept;
};

namespace graphics_frame_detail
{
/** Why a frame cannot hold @p image, or null. The frame also checks the channels that it names. */
[[nodiscard]] inline const char* payloadProblem(const GraphicsImage& image) noexcept
{
    if (image.width <= 0 || image.height <= 0) return "width and height must be positive";
    if (!image.channels.front()) return "there are no samples";
    for (std::size_t i = 1U; i < image.channels.size(); ++i)
        if (image.channels[i] && !image.channels[i - 1U]) return "there is a gap between the channels";
    if (image.color.matrix > GraphicsColorMatrix::Bt2020 || image.color.range > GraphicsColorRange::Limited
        || image.color.chromaPosition > GraphicsChromaPosition::Centered)
        return "the description of the colors is unknown";
    return image.significantBits <= 64U ? nullptr : "a sample cannot have so many bits";
}

/** @p reported, completed with the matrix and the range that the name of a PFNC format says. */
[[nodiscard]] inline GraphicsColorDescription namedColor(const std::string_view formatName,
                                                         const GraphicsColorDescription& reported) noexcept
{
    const auto starts = [&](const std::string_view text) { return formatName.substr(0U, text.size()) == text; };
    const GraphicsColorMatrix matrix = starts("YCbCr601") ? GraphicsColorMatrix::Bt601
        : starts("YCbCr709") ? GraphicsColorMatrix::Bt709
        : starts("YCbCr2020") ? GraphicsColorMatrix::Bt2020 : GraphicsColorMatrix::Unspecified;
    GraphicsColorDescription color = reported;
    if (matrix == GraphicsColorMatrix::Unspecified) return color;
    if (color.matrix == GraphicsColorMatrix::Unspecified) color.matrix = matrix;
    if (color.range == GraphicsColorRange::Unspecified) color.range = GraphicsColorRange::Limited;
    return color;
}
} // namespace graphics_frame_detail

inline bool GraphicsImage::isValid() const noexcept { return graphics_frame_detail::payloadProblem(*this) == nullptr; }
