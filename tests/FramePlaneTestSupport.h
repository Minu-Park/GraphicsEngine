#pragma once

#include "GraphicsImageFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace FramePlaneTest {

inline constexpr int kLargeBayerWidth = 13376;
inline constexpr int kLargeBayerHeight = 9528;
inline constexpr std::size_t kLargeBayerBytes = std::size_t{kLargeBayerWidth} * kLargeBayerHeight;
inline constexpr std::size_t kLargeBayerCredit = 128U * 1024U * 1024U;
static_assert(kLargeBayerBytes == 127'446'528U);

/** Write only three markers, so this real-size lease test does not depend on memcpy or memory-pressure timing. */
inline GraphicsFrame makeSparseLargeBayerFrame(GraphicsFrameContext& context)
{
    GraphicsFrameAssembler builder(context);
    auto region = builder.reserve<std::uint8_t>(kLargeBayerBytes, 64U);
    if (!region) return {};
    auto* const original = region.value().data();
    original[0] = 0x3dU;
    original[kLargeBayerBytes / 2U] = 0x67U;
    original[kLargeBayerBytes - 1U] = 0x98U;
    ImageSamples{kLargeBayerWidth, kLargeBayerHeight, GraphicsPixelFormat::BayerRG8}
        .addTo(builder, builder.seal(std::move(region).value()), "img");
    auto frame = std::move(builder).publish();
    // Publication must carry the exact writable grant, not a copy into another allocation.
    if (!frame || imageBytes(frame.value()).data() != original) return {};
    return std::move(frame).value();
}

/** Adds a one-row Mono8 image over an existing span, sharing its allocation. */
inline void addMonoImage(GraphicsFrameAssembler& builder, const std::string& id, const GraphicsSpan<std::uint8_t>& pixels)
{
    ImageSamples{static_cast<int>(pixels.size()), 1, GraphicsPixelFormat::Mono8}.addTo(builder, pixels, id);
}

/** Builds one-row Mono8 image frames of @p bytes samples each, all @p fill, in @p context. Invalid when reserve() fails. */
inline GraphicsFrame makeFilledImageFrame(
    GraphicsFrameContext& context,
    const std::uint8_t fill,
    const std::size_t bytes = 256U,
    const std::size_t images = 1U)
{
    if (images == 0U) return {};
    GraphicsFrameAssembler builder(context);
    for (std::size_t index = 0; index < images; ++index) {
        auto region = builder.reserve<std::uint8_t>(bytes, 64U);
        if (!region) return {};
        std::fill(region.value().begin(), region.value().end(), fill);
        addMonoImage(builder, images == 1U ? "img" : "img" + std::to_string(index), builder.seal(std::move(region).value()));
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
    GraphicsFrameAssembler builder(context);
    auto region = builder.reserve<std::uint8_t>(1024U, 64U);
    if (!region) return {};
    std::fill(region.value().begin(), region.value().end(), std::uint8_t{0xEEU});
    std::fill(region.value().begin(), region.value().begin() + 256, std::uint8_t{0x11U});
    std::fill(region.value().begin() + 512, region.value().begin() + 768, std::uint8_t{0x22U});
    const GraphicsSpan<std::uint8_t> whole = builder.seal(std::move(region).value());
    const struct { const char* name; std::size_t offset; } parts[] = {{"low", 0U}, {"high", 512U}};
    for (const auto& part : parts) {
        auto sliced = GraphicsFrameAssembler::slice<std::uint8_t>(whole, part.offset, 256U);
        if (!sliced) return {};
        addMonoImage(builder, part.name, sliced.value());
    }
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

/**
 * A frame whose images reference existing spans as they are and, with @p newFill >= 0, one new 256-byte image written in
 * @p context. Built on a wallet context it admits an authorized backing without a copy.
 */
inline GraphicsFrame makeReferencingFrame(
    GraphicsFrameContext& context, const std::vector<GraphicsSpan<std::uint8_t>>& referenced, const int newFill)
{
    GraphicsFrameAssembler builder(context);
    std::size_t index = 0;
    for (const GraphicsSpan<std::uint8_t>& span : referenced) {
        addMonoImage(builder, "ref" + std::to_string(index++), span);
    }
    if (newFill >= 0) {
        auto region = builder.reserve<std::uint8_t>(256U, 64U);
        if (!region) return {};
        std::fill(region.value().begin(), region.value().end(), static_cast<std::uint8_t>(newFill));
        addMonoImage(builder, "new", builder.seal(std::move(region).value()));
    }
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

} // namespace FramePlaneTest
