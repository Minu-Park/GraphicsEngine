#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>

// PFNC 2.5 §5: s specifies two's-complement signed integer samples.
namespace GraphicsStandardSignedMonoSourceFixture
{
inline constexpr std::uint32_t code = 0x01080002U; // Mono8s
inline constexpr int width = 5, height = 2, stride = 7;
inline constexpr std::array<std::uint8_t, stride * height> bytes{
    0x80, 0xFF, 0x00, 0x01, 0x7F, 0xAA, 0xBB,
    0xE7, 0x08, 0xFE, 0x7E, 0x2F, 0xCC, 0xDD};
inline constexpr std::array<std::int32_t, width * height> samples{
    -128, -1, 0, 1, 127, -25, 8, -2, 126, 47};

inline GraphicsSampleComponentLayout layout()
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, {}, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride * 8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
    return result;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(graphics_frame_detail::GraphicsFrameContext& context)
{
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 51U;
    auto source = builder.addSourceComponent("signed-source", layout(),
        {{bytes.data(), bytes.size()}}, "Original signed mono", "capture");
    source.capture().attributes.setReal("ExposureTime", 12.5, "us");
    return builder.publish();
}
}
