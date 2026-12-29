#pragma once

#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsFrameInternals.h"

#include <GraphicsEngine/frame/GraphicsFrameBuilder.h>

#include <cstdint>
#include <new>
#include <string_view>

namespace GraphicsCpu::detail {

/** Publishes a frame with one new image. `writeRows(first, stride)` writes all of its samples. */
template<class WriteRows>
[[nodiscard]] GraphicsResult<GraphicsImageHandle> writeImage(GraphicsFrameContext& context, const std::string_view id,
    const int width, const int height, const GraphicsPixelFormat format, const std::uint8_t significantBits,
    const WriteRows& writeRows)
{
    // The callers check size and format, so only the length of a row can be a problem.
    graphics_frame_detail::StandardImagePlan plan;
    if (graphics_frame_detail::planStandardImage(format, width, height, 0, plan) != nullptr) return GraphicsFrameError::Capacity;
    try
    {
        GraphicsFrameBuilder builder(context);
        const auto image = builder.addImage(id, width, height, format);
        image->significantBits = significantBits;
        if (std::uint8_t* const samples = image.data()) writeRows(samples, image.stride());
        auto frame = builder.publish();
        if (!frame) return frame.error();
        return GraphicsImageHandle(frame.value(), frame.value().images().front());
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}
} // namespace GraphicsCpu::detail
