#pragma once

#include "data/GraphicsImageReader.h"

#include "data/GraphicsCpuProcessing.h"
#include "data/detail/GraphicsAnalysisLuma.h"
#include "data/detail/GraphicsImageCodeReaders.h"
#include "engine/GraphicsImageScalar.h"

#include <array>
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
    AnalysisPixelReader(const GraphicsImageReader& image, AnalysisPixelChannel channel) noexcept
    {
        using Channel = AnalysisPixelChannel;
        using Family = GraphicsImagePixelFamily;
        if (!image.isValid())
            return;
        // A standalone measured Luma channel is scalar, not an
        // implicit set of Y/Cb/Cr channels.
        if (channel == Channel::Luma && image.channelCount() == 1 && image.channel(0).role == GraphicsChannelRole::Luma)
            channel = Channel::Raw;

        if (image.info.family == Family::Channels) {
            openChannels(image, channel);
            return;
        }
        data_ = image.data();
        stride_ = static_cast<std::size_t>(image.stride);
        if (image.info.mono(64)) {
            if (channel == Channel::Raw) sample_ = nativeWord<double>;
            return;
        }
        if (image.info.mono(32)) {
            if (channel == Channel::Raw) {
                switch (image.info.type) {
                case GraphicsSampleType::Unsigned: sample_ = nativeWord<std::uint32_t>; break;
                case GraphicsSampleType::Signed: sample_ = nativeWord<std::int32_t>; break;
                case GraphicsSampleType::Float: sample_ = nativeWord<float>; break;
                default: break;
                }
            }
            return;
        }

        const auto info = image.info;
        if (info.family == Family::YCbCr422) {
            cbFirst_ = info.cbFirst;
            switch (channel) {
            case Channel::Luma: sample_ = ycbcrCode<&Ycbcr422Codes::y>; break;
            case Channel::ChromaBlue: sample_ = ycbcrCode<&Ycbcr422Codes::cb>; break;
            case Channel::ChromaRed: sample_ = ycbcrCode<&Ycbcr422Codes::cr>; break;
            default: break;
            }
            return;
        }

        if (info.family == Family::BiColor) {
            if (channel != Channel::Green && channel != Channel::RedOrBlue) return;
            component_ = biColorComponentLayout(info.cfa).component(channel == Channel::Green);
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
        return sample_ ? sample_(*this, x, y) : std::numeric_limits<double>::quiet_NaN();
    }

private:
    /** Chooses channels that have readers of their own. */
    void openChannels(const GraphicsImageReader& image, const AnalysisPixelChannel channel) noexcept
    {
        using Channel = AnalysisPixelChannel;
        using Role = GraphicsChannelRole;
        const auto open = [&](const Role role) {
            const auto index = image.find(role);
            return index ? &image.samples(*index) : nullptr;
        };
        if (image.info.biColor())
        {
            // Generic channels keep separate subsampled R/B readers, but
            // only the color at a pixel's own phase is a measurement.
            if (channel == Channel::Green)
            {
                channels_[0] = open(Role::Green);
                if (channels_[0]) sample_ = channelValue;
            }
            else if (channel == Channel::RedOrBlue)
            {
                channels_[0] = open(Role::Red);
                channels_[1] = open(Role::Blue);
                redFirst_ = biColorComponentLayout(image.info.cfa).redFirst;
                if (channels_[0] && channels_[1]) sample_ = channelAlternating;
            }
            return;
        }
        const bool single = image.channelCount() == 1;
        switch (channel) {
        case Channel::Raw: channels_[0] = single ? &image.samples(0) : nullptr; break;
        case Channel::Red: channels_[0] = single ? nullptr : open(Role::Red); break;
        case Channel::Green: channels_[0] = single ? nullptr : open(Role::Green); break;
        case Channel::Blue: channels_[0] = single ? nullptr : open(Role::Blue); break;
        case Channel::Alpha: channels_[0] = single ? nullptr : open(Role::Alpha); break;
        case Channel::ChromaBlue: channels_[0] = single ? nullptr : open(Role::ChromaBlue); break;
        case Channel::ChromaRed: channels_[0] = single ? nullptr : open(Role::ChromaRed); break;
        case Channel::Luma:
            if (single) break;
            channels_ = {open(Role::Red), open(Role::Green), open(Role::Blue)};
            if (channels_[0] && channels_[1] && channels_[2]) {
                sample_ = channelLuma;
                return;
            }
            channels_[0] = open(Role::Luma);
            break;
        default: break;
        }
        if (channels_[0]) sample_ = channelValue;
    }

    [[nodiscard]] static double valueOf(const GraphicsChannelReader& samples, int x, int y) noexcept
    {
        return samples.value(x, y).value_or(std::numeric_limits<double>::quiet_NaN());
    }

    [[nodiscard]] static double channelValue(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        return valueOf(*reader.channels_[0], x, y);
    }

    [[nodiscard]] static double channelAlternating(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        const bool red = ((x & 1) == 0) == reader.redFirst_;
        return valueOf(*reader.channels_[red ? 0U : 1U], x, y);
    }

    [[nodiscard]] static double channelLuma(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        return bt601Luma(valueOf(*reader.channels_[0], x, y), valueOf(*reader.channels_[1], x, y),
                         valueOf(*reader.channels_[2], x, y));
    }

    [[nodiscard]] const std::uint8_t* row(int y) const noexcept { return data_ + static_cast<std::size_t>(y) * stride_; }

    template<typename T>
    [[nodiscard]] static double nativeWord(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        T value;
        std::memcpy(&value, reader.row(y) + static_cast<std::size_t>(x) * sizeof(T), sizeof(T));
        return static_cast<double>(value);
    }

    template<int Ycbcr422Codes::*Component>
    [[nodiscard]] static double ycbcrCode(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        // The same original per-pair reader used by native conversion and hover;
        // choose the measured channel once, outside each analysis pixel loop.
        return readYcbcr422Codes(reader.row(y), static_cast<std::size_t>(x), reader.cbFirst_).*Component;
    }

    template<int Bits>
    [[nodiscard]] static double componentCode(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        return readComponent(reader.row(y), static_cast<std::size_t>(x) * reader.components_ + reader.component_, Bits ? Bits : reader.bits_,
                             reader.packing_);
    }

    template<int Bits>
    [[nodiscard]] static double rgbLuma(const AnalysisPixelReader& reader, int x, int y) noexcept
    {
        const auto rgb = readRgbCodes(reader.row(y), static_cast<std::size_t>(x), Bits ? Bits : reader.bits_, reader.components_,
                                      reader.component_ != 0, false, reader.packing_);
        return bt601Luma(rgb.red, rgb.green, rgb.blue);
    }

    using Sample = double (*)(const AnalysisPixelReader&, int, int) noexcept;
    std::array<const GraphicsChannelReader*, 3> channels_{};
    const std::uint8_t* data_ = nullptr;
    Sample sample_ = nullptr;
    std::size_t stride_ = 0;
    std::size_t component_ = 0;
    int bits_ = 0;
    int components_ = 0;
    ImageSampleOrder packing_ = ImageSampleOrder::Packed;
    bool cbFirst_ = false;
    bool redFirst_ = false;
};

} // namespace
} // namespace GraphicsCpu::detail
