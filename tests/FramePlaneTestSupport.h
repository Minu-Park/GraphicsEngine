#pragma once

#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsFrameContext.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

namespace FramePlaneTest {

/** Builds one-row Mono8 image frames of @p bytes samples each, all @p fill, in @p context. Invalid when reserve() fails. */
inline GraphicsFrame makeFilledImageFrame(
    GraphicsFrameContext& context,
    const std::uint8_t fill,
    const std::size_t bytes = 256U,
    const std::size_t images = 1U)
{
    if (images == 0U) return {};
    GraphicsFrameBuilder builder(context);
    for (std::size_t index = 0; index < images; ++index) {
        auto region = builder.reserve<std::uint8_t>(bytes, 64U);
        if (!region) return {};
        std::fill(region.value().begin(), region.value().end(), fill);
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region).value());
        image.width = static_cast<int>(bytes);
        image.height = 1;
        image.stride = static_cast<int>(bytes);
        image.bitsPerPixel = 8;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage(images == 1U ? "img" : "img" + std::to_string(index), image);
    }
    auto frame = std::move(builder).publish();
    if (!frame) return {};
    return std::move(frame).value();
}

/**
 * Two Mono8 images that are different byte ranges of ONE backing of @p context: "low" is [0, 256) filled 0x11 and "high"
 * is [512, 768) filled 0x22, so the aliased frame references the extents [0, 256) and [512, 768) of a 1024-byte block.
 */
inline GraphicsFrame makeAliasedImageFrame(GraphicsFrameContext& context)
{
    GraphicsFrameBuilder builder(context);
    auto region = builder.reserve<std::uint8_t>(1024U, 64U);
    if (!region) return {};
    std::fill(region.value().begin(), region.value().end(), std::uint8_t{0xEEU});
    std::fill(region.value().begin(), region.value().begin() + 256, std::uint8_t{0x11U});
    std::fill(region.value().begin() + 512, region.value().begin() + 768, std::uint8_t{0x22U});
    const GraphicsSpan<std::uint8_t> whole = builder.seal(std::move(region).value());
    const struct { const char* name; std::size_t offset; } parts[] = {{"low", 0U}, {"high", 512U}};
    for (const auto& part : parts) {
        auto sliced = GraphicsFrameBuilder::slice<std::uint8_t>(whole, part.offset, 256U);
        if (!sliced) return {};
        GraphicsImage image;
        image.pixels = std::move(sliced).value();
        image.width = 256;
        image.height = 1;
        image.stride = 256;
        image.bitsPerPixel = 8;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage(part.name, image);
    }
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

} // namespace FramePlaneTest
