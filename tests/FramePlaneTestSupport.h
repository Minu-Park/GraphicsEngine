#pragma once

#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsFrameContext.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace FramePlaneTest {

/** Builds a one-row Mono8 image frame of @p bytes samples, all @p fill, in @p context. Invalid when reserve() fails. */
inline GraphicsFrame makeFilledImageFrame(GraphicsFrameContext& context, const std::uint8_t fill, const std::size_t bytes = 256U)
{
    GraphicsFrameBuilder builder(context);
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
    builder.addImage("img", image);
    auto frame = std::move(builder).publish();
    if (!frame) return {};
    return std::move(frame).value();
}

} // namespace FramePlaneTest
