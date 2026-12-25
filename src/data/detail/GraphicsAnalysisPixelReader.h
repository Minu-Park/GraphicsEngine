#pragma once

#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsAnalysisLuma.h"
#include "data/detail/GraphicsImageCodeReaders.h"
#include "engine/GraphicsImageScalar.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace GraphicsCpu::detail {
namespace {

// Borrows a fixed immutable image and selects one reader per channel. The
// image must outlive this reader, and the caller supplies in-bounds coordinates.
class AnalysisPixelReader
{
public:
    AnalysisPixelReader() = default;
    AnalysisPixelReader(const GraphicsImage& image, AnalysisPixelChannel channel) noexcept
    {
        using Channel = AnalysisPixelChannel;
        using Family = GraphicsImagePixelFamily;
        if (!image.isValid())
            return;

        data_ = image.data();
        stride_ = static_cast<std::size_t>(image.stride);
        if (graphicsImageHasWideScalar(image.pixelFormat)) {
            if (channel == Channel::Raw) {
                switch (image.pixelFormat) {
                case GraphicsImagePixelFormat::Mono32: sample_ = nativeWord<std::uint32_t>; break;
                case GraphicsImagePixelFormat::Mono32Signed: sample_ = nativeWord<std::int32_t>; break;
                case GraphicsImagePixelFormat::Mono32Float: sample_ = nativeWord<float>; break;
                default: break;
                }
            }
            return;
        }

        const auto info = graphicsImagePixelFormatInfo(image.pixelFormat);
        if (info.family == Family::YCbCr422) {
            switch (channel) {
            case Channel::Luma:
                component_ = info.cbFirst ? 1U : 0U;
                sample_ = ycbcrLuma;
                break;
            case Channel::ChromaBlue:
                component_ = info.cbFirst ? 0U : 1U;
                sample_ = ycbcrChroma;
                break;
            case Channel::ChromaRed:
                component_ = info.cbFirst ? 2U : 3U;
                sample_ = ycbcrChroma;
                break;
            default: break;
            }
            return;
        }

        if (info.family == Family::BiColor) {
            if (channel != Channel::Green && channel != Channel::RedOrBlue) return;
            const bool greenFirst = info.cfa == GraphicsImageCfaPattern::GRGB
                || info.cfa == GraphicsImageCfaPattern::GBGR;
            component_ = (channel == Channel::Green) == greenFirst ? 0U : 1U;
            bits_ = info.componentBits;
            components_ = info.componentCount;
            packing_ = image.packing;
            sample_ = bits_ == 8 ? componentCode<8> : componentCode<0>;
            return;
        }

        const bool raw = info.family == Family::Mono || info.family == Family::Binary
            || info.family == Family::Bayer;
        if ((!raw && info.family != Family::Rgb) || (raw != (channel == Channel::Raw)))
            return;
        bits_ = info.componentBits;
        components_ = info.componentCount;
        packing_ = image.packing;
        switch (channel) {
        case Channel::Raw: break;
        case Channel::Red: component_ = info.bgr ? 2U : 0U; break;
        case Channel::Green: component_ = 1U; break;
        case Channel::Blue: component_ = info.bgr ? 0U : 2U; break;
        case Channel::Alpha:
            if (!info.alpha) return;
            component_ = 3U;
            break;
        case Channel::Luma:
            component_ = info.bgr ? 2U : 0U;
            sample_ = bits_ == 8 ? rgbLuma<8> : bits_ == 16 ? rgbLuma<16> : rgbLuma<0>;
            return;
        default: return;
        }
        sample_ = bits_ == 8 ? componentCode<8> : bits_ == 16 ? componentCode<16> : componentCode<0>;
    }

    [[nodiscard]] explicit operator bool() const noexcept { return sample_ != nullptr; }

    [[nodiscard]] double sampleInBounds(int x, int y) const noexcept
    {
        return sample_ ? sample_(*this, data_ + static_cast<std::size_t>(y) * stride_, static_cast<std::size_t>(x))
                       : std::numeric_limits<double>::quiet_NaN();
    }

private:
    template<typename T>
    [[nodiscard]] static double nativeWord(const AnalysisPixelReader&, const std::uint8_t* row, std::size_t x) noexcept
    {
        T value;
        std::memcpy(&value, row + x * sizeof(T), sizeof(T));
        return static_cast<double>(value);
    }

    [[nodiscard]] static double ycbcrLuma(const AnalysisPixelReader& reader, const std::uint8_t* row,
                                          std::size_t x) noexcept
    {
        return row[2U * x + reader.component_];
    }

    [[nodiscard]] static double ycbcrChroma(const AnalysisPixelReader& reader, const std::uint8_t* row,
                                            std::size_t x) noexcept
    {
        return row[2U * (x & ~std::size_t{1}) + reader.component_];
    }

    template<int Bits>
    [[nodiscard]] static double componentCode(const AnalysisPixelReader& reader, const std::uint8_t* row,
                                               std::size_t x) noexcept
    {
        return readComponent(row, x * reader.components_ + reader.component_, Bits ? Bits : reader.bits_,
                             reader.packing_);
    }

    template<int Bits>
    [[nodiscard]] static double rgbLuma(const AnalysisPixelReader& reader, const std::uint8_t* row,
                                       std::size_t x) noexcept
    {
        const auto rgb = readRgbCodes(row, x, Bits ? Bits : reader.bits_, reader.components_,
                                      reader.component_ != 0, false, reader.packing_);
        return bt601Luma(rgb.red, rgb.green, rgb.blue);
    }

    using Sample = double (*)(const AnalysisPixelReader&, const std::uint8_t*, std::size_t) noexcept;
    const std::uint8_t* data_ = nullptr;
    Sample sample_ = nullptr;
    std::size_t stride_ = 0;
    std::size_t component_ = 0;
    int bits_ = 0;
    int components_ = 0;
    GraphicsImagePacking packing_ = GraphicsImagePacking::Packed;
};

} // namespace
} // namespace GraphicsCpu::detail
