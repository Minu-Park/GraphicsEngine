#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cstdint>
#include <vector>

namespace GraphicsStandardLowBitMonoSourceFixture
{
// PFNC 2.5 §§6.3.1, 6.7, independent golden LSB-first rows with an odd
// logical width; the final partial byte is zero padded and the extra row
// bytes are transferred but are not samples.
inline constexpr int width = 5, height = 2, stride = 4;
struct Format
{
    std::uint32_t code;
    int bits;
    std::array<std::uint8_t, stride * height> bytes;
    std::array<std::uint16_t, width * height> samples;
};
inline constexpr Format formats[]{
    {0x01020038U, 2, {0xE4, 0x02, 0xAA, 0xBB, 0x1B, 0x01, 0xCC, 0xDD},
        {0, 1, 2, 3, 2, 3, 2, 1, 0, 1}},
    {0x01040039U, 4, {0x10, 0xFE, 0x05, 0xAA, 0x8F, 0x07, 0x0B, 0xDD},
        {0, 1, 14, 15, 5, 15, 8, 7, 0, 11}},
};

inline GraphicsSampleComponentLayout layout(const Format& spec)
{
    GraphicsSampleComponentLayout result;
    result.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, spec.code, {}, {}};
    result.extent = GraphicsSampleExtent{width, height};
    result.parts.resize(1U);
    auto& part = result.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = result.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride * 8U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    part.source.partId = 3U;
    return result;
}

// The same measured 5x2 sample sequences using PFNC 2.5 §6.7
// image-continuous packing: row 1 begins inside a byte. These are independent
// literal LSB-first golden bytes, not a production repacker's output.
inline std::vector<std::uint8_t> continuousBytes(const Format& spec)
{
    return spec.bits == 2 ? std::vector<std::uint8_t>{0xE4, 0x6E, 0x04}
                          : std::vector<std::uint8_t>{0x10, 0xFE, 0xF5, 0x78, 0xB0};
}

inline GraphicsSampleComponentLayout continuousLayout(const Format& spec)
{
    auto result = layout(spec);
    result.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    return result;
}

inline GraphicsResult<GraphicsFrame> sourceFrame(
    graphics_frame_detail::GraphicsFrameContext& context, const Format& spec, bool continuous = false)
{
    const auto raw = continuous ? continuousBytes(spec) : std::vector<std::uint8_t>{};
    GraphicsFrameBuilder builder(context);
    builder.metadata().frameIndex = 31U;
    auto source = builder.addSourceComponent("mono-source", continuous ? continuousLayout(spec) : layout(spec),
        {{continuous ? raw.data() : spec.bytes.data(), continuous ? raw.size() : spec.bytes.size()}},
        "Original mono", "capture");
    source.capture().attributes.setReal("ExposureTime", 32.5, "us");
    return builder.publish();
}
}
