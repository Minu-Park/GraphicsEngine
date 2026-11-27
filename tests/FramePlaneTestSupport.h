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

} // namespace FramePlaneTest
