#include "engine/backends/ImageChannelConversion.h"

#include "data/GraphicsImageReader.h"
#include "data/GraphicsWorkerPool.h"
#include "data/detail/ColorDecodeRows.h"
#include "data/detail/GraphicsImageColor.h"
#include "data/detail/GraphicsImageOutput.h"
#include "engine/backends/ImageConversionPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace
{
using Role = GraphicsChannelRole;
using Format = GraphicsPixelFormat;
using Type = GraphicsSampleType;
/** A row of values for each channel. */
using Samples = std::array<const double*, 4>;

/**
 * Writes an image from whole rows of some channels. `convertRow(samples, output)` gets the values of each channel; a
 * missing one is NaN.
 */
template <typename ConvertRow>
[[nodiscard]] GraphicsImageHandle convertRows(const GraphicsImageReader& source, const Format format,
                                              const std::uint8_t significantBits,
                                              const std::initializer_list<std::size_t> channels,
                                              const ConvertRow& convertRow)
{
    const int width = source.width;
    const int height = source.height;
    const std::size_t count = channels.size();
    const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const int threadLimit = pixels >= kStandardParallelPixelThreshold ? 0 : 1;
    auto image = GraphicsCpu::detail::writeImage(GraphicsFrameContext::local(), "image", width, height, format,
        significantBits, [&](std::uint8_t* const first, const std::size_t stride) {
        GraphicsCpu::parallelParts(height, threadLimit, [&](const std::ptrdiff_t begin, const std::ptrdiff_t end) {
            std::vector<double> rows(count * static_cast<std::size_t>(width));
            for (int y = static_cast<int>(begin); y < static_cast<int>(end); ++y)
            {
                double* row = rows.data();
                Samples samples{};
                std::size_t next = 0;
                for (const std::size_t channel : channels)
                {
                    // The display is content with the nearest double of a 64-bit integer.
                    (void)source.samples(channel).readRow(y, 0, row, width, GraphicsSampleConversion::AllowLoss);
                    samples[next++] = row;
                    row += width;
                }
                convertRow(samples, first + static_cast<std::size_t>(y) * stride);
            }
        });
    });
    return image ? std::move(image).value() : GraphicsImageHandle{};
}

template <typename Code>
void writeCodes(const double* const samples, std::uint8_t* const output, const int width) noexcept
{
    for (int x = 0; x < width; ++x)
    {
        // A missing sample has no code. The readout tells that it is missing.
        const Code code = std::isnan(samples[x]) ? Code{0} : static_cast<Code>(samples[x]);
        std::memcpy(output + static_cast<std::size_t>(x) * sizeof(Code), &code, sizeof(Code));
    }
}

[[nodiscard]] GraphicsImageHandle convertScalar(const GraphicsImageReader& source, const std::size_t channel)
{
    const auto& samples = source.channel(channel);
    const int width = source.width;
    const auto convert = [&](const Format format, const std::uint8_t significantBits, auto code) {
        return convertRows(source, format, significantBits, {channel}, [width](const Samples& rows, std::uint8_t* const output) {
            writeCodes<decltype(code)>(rows[0], output, width);
        });
    };
    if (samples.bits > 32U)
        return convertRows(source, Format::Data64f, 0U, {channel}, [width](const Samples& rows, std::uint8_t* const output) {
            std::memcpy(output, rows[0], static_cast<std::size_t>(width) * sizeof(double));
        });
    if (samples.type == Type::Float)
        return convertRows(source, Format::Mono32f, 0U, {channel}, [width](const Samples& rows, std::uint8_t* const output) {
            for (int x = 0; x < width; ++x)
            {
                const auto value = static_cast<float>(rows[0][x]);
                std::memcpy(output + static_cast<std::size_t>(x) * sizeof(value), &value, sizeof(value));
            }
        });
    if (samples.type == Type::Signed) return convert(Format::Data32s, 0U, std::int32_t{});
    if (samples.bits > 16U) return convert(Format::Mono32, source.significantBits, std::uint32_t{});
    if (samples.bits == 8U) return convert(Format::Mono8, 0U, std::uint8_t{});
    if (samples.bits == 1U)
        return convertRows(source, Format::Mono1p, 0U, {channel}, [width](const Samples& rows, std::uint8_t* const output) {
            std::fill_n(output, (width + 7) / 8, std::uint8_t{0});
            for (int x = 0; x < width; ++x)
                if (rows[0][x] == 1.0) output[x / 8] = static_cast<std::uint8_t>(output[x / 8] | 1U << (x % 8));
        });
    const auto reported = source.significantBits;
    return convert(Format::Mono16, reported != 0U && reported < samples.bits ? reported
                                                                            : static_cast<std::uint8_t>(samples.bits),
                   std::uint16_t{});
}

/** The nearest 8-bit code for a color or luma sample; deeper codes lose their low bits, as everywhere in the display. */
struct ByteScale
{
    explicit ByteScale(const GraphicsImageChannel& channel) noexcept
    {
        if (channel.type == Type::Float) factor = 255.0;
        else
        {
            const int bits = static_cast<int>(channel.bits) - (channel.type == Type::Signed ? 1 : 0);
            shifts = bits >= 8;
            factor = shifts ? std::ldexp(1.0, 8 - bits) : 255.0 / (std::ldexp(1.0, bits) - 1.0);
        }
    }
    [[nodiscard]] int operator()(const double value, const int missing = 0) const noexcept
    {
        if (std::isnan(value)) return missing;
        const double scaled = std::clamp(value * factor, 0.0, 255.0);
        return static_cast<int>(shifts ? scaled : scaled + 0.5);
    }

    double factor = 1.0;
    bool shifts = false;
};

[[nodiscard]] GraphicsImageHandle convertMosaic(const GraphicsImageReader& source)
{
    using Cfa = GraphicsImageCfaPattern;
    static constexpr Format formats[4][5] = {
        {Format::BayerGR8, Format::BayerGR10, Format::BayerGR12, Format::BayerGR14, Format::BayerGR16},
        {Format::BayerRG8, Format::BayerRG10, Format::BayerRG12, Format::BayerRG14, Format::BayerRG16},
        {Format::BayerGB8, Format::BayerGB10, Format::BayerGB12, Format::BayerGB14, Format::BayerGB16},
        {Format::BayerBG8, Format::BayerBG10, Format::BayerBG12, Format::BayerBG14, Format::BayerBG16}};
    const Cfa cfa = source.info.cfa;
    const auto& row = formats[cfa == Cfa::GR ? 0 : cfa == Cfa::RG ? 1 : cfa == Cfa::GB ? 2 : 3];
    const auto& channel = source.channel(0);
    const int width = source.width;
    if (channel.bits < 8U)
        return convertRows(source, row[0], 0U, {0U}, [width, scale = ByteScale(channel)](const Samples& rows, std::uint8_t* const output) {
            for (int x = 0; x < width; ++x) output[x] = static_cast<std::uint8_t>(scale(rows[0][x]));
        });
    if (channel.bits == 8U)
        return convertRows(source, row[0], 0U, {0U}, [width](const Samples& rows, std::uint8_t* const output) {
            writeCodes<std::uint8_t>(rows[0], output, width);
        });
    const bool exact = channel.bits <= 16U && channel.bits % 2U == 0U;
    // The demosaic loops need one of these depths. Others move to the high bits of 16.
    const double factor = exact ? 1.0 : std::ldexp(1.0, 16 - static_cast<int>(channel.bits));
    return convertRows(source, exact ? row[channel.bits / 2U - 4U] : row[4], 0U, {0U},
                       [width, factor](const Samples& rows, std::uint8_t* const output) {
        for (int x = 0; x < width; ++x)
        {
            const double value = rows[0][x] * factor;
            const auto code = std::isnan(value) ? std::uint16_t{0} : static_cast<std::uint16_t>(value);
            std::memcpy(output + static_cast<std::size_t>(x) * 2U, &code, sizeof(code));
        }
    });
}

[[nodiscard]] GraphicsImageHandle convertRgb(const GraphicsImageReader& source, const std::array<std::size_t, 3>& rgb,
                                             const std::optional<std::size_t> alpha)
{
    const int width = source.width;
    const std::array<ByteScale, 4> scales{ByteScale(source.channel(rgb[0])), ByteScale(source.channel(rgb[1])),
                                          ByteScale(source.channel(rgb[2])), ByteScale(source.channel(alpha.value_or(rgb[0])))};
    const auto convert = [width, scales](const Samples& rows, std::uint8_t* output, const std::size_t components) {
        for (int x = 0; x < width; ++x, output += components)
            for (std::size_t i = 0; i < components; ++i) output[i] = static_cast<std::uint8_t>(scales[i](rows[i][x]));
    };
    if (alpha)
        return convertRows(source, Format::RGBa8, 0U, {rgb[0], rgb[1], rgb[2], *alpha},
                           [&convert](const Samples& rows, std::uint8_t* const output) { convert(rows, output, 4U); });
    return convertRows(source, Format::RGB8, 0U, {rgb[0], rgb[1], rgb[2]},
                       [&convert](const Samples& rows, std::uint8_t* const output) { convert(rows, output, 3U); });
}

/** Interpolate the other color from received neighbors, as the direct
 * BiColor decoder does. Generic rows expose duplicated group codes; select
 * only the color measured at each pixel's own phase. */
[[nodiscard]] GraphicsImageHandle convertBiColor(const GraphicsImageReader& source,
                                                const std::size_t red, const std::size_t green,
                                                const std::size_t blue)
{
    const int width = source.width;
    const auto phase = GraphicsCpu::detail::biColorComponentLayout(source.info.cfa);
    const ByteScale scale(source.channel(red));
    return convertRows(source, Format::RGB8, 0U, {red, green, blue}, [width, phase, scale](const Samples& rows, std::uint8_t* out) {
        for (int x = 0; x < width; ++x, out += 3)
        {
            const bool isRed = phase.isRed(static_cast<std::size_t>(x));
            const auto own = rows[isRed ? 0U : 2U][x];
            const auto g = rows[1][x];
            const auto* otherCodes = rows[isRed ? 2U : 0U];
            int sum = 0, received = 0;
            for (const int neighbor : {x - 1, x + 1})
                if (neighbor >= 0 && neighbor < width && std::isfinite(otherCodes[neighbor]))
                {
                    sum += scale(otherCodes[neighbor]);
                    ++received;
                }
            const int other = width == 1 ? scale(g) : received != 0 ? sum / received : 0;
            out[0] = static_cast<std::uint8_t>(isRed ? scale(own) : other);
            out[1] = static_cast<std::uint8_t>(scale(g));
            out[2] = static_cast<std::uint8_t>(isRed ? other : scale(own));
        }
    });
}

[[nodiscard]] GraphicsImageHandle convertYcbcr(const GraphicsImageReader& source, const std::size_t luma,
                                               const std::size_t cb, const std::size_t cr)
{
    using namespace graphics::detail;
    const int width = source.width;
    const std::array<ByteScale, 3> scales{ByteScale(source.channel(luma)), ByteScale(source.channel(cb)),
                                          ByteScale(source.channel(cr))};
    const auto write = [&](const auto& toRgb) {
        return convertRows(source, Format::RGB8, 0U, {luma, cb, cr}, [width, scales, &toRgb](const Samples& rows, std::uint8_t* output) {
            for (int x = 0; x < width; ++x, output += 3)
            {
                const auto rgb = toRgb(scales[0](rows[0][x]), scales[1](rows[1][x], 128), scales[2](rows[2][x], 128));
                std::copy(rgb.begin(), rgb.end(), output);
            }
        });
    };
    const auto color = shownColor(source.color());
    // The usual colors look the same as in 4:2:2 images, which the display converts itself.
    if (isFullRangeBt601(color))
        return write([](const int y, const int blue, const int red) { return ycbcrToRgb(y, blue, red); });
    return write(YcbcrMatrix(color));
}
} // namespace

GraphicsImageHandle NativeImageConversion::displayableImage(const GraphicsImageHandle& image)
{
    const GraphicsImageReader source(image);
    if (!source.isValid() || source.info.family != GraphicsImagePixelFamily::Channels) return image;
    if (source.info.cfa != GraphicsImageCfaPattern::None && !source.info.biColor()) return convertMosaic(source);

    const auto red = source.find(Role::Red);
    const auto green = source.find(Role::Green);
    const auto blue = source.find(Role::Blue);
    if (red && green && blue)
    {
        if (source.info.biColor()) return convertBiColor(source, *red, *green, *blue);
        return convertRgb(source, {*red, *green, *blue}, source.find(Role::Alpha));
    }
    const auto luma = source.find(Role::Luma);
    const auto cb = source.find(Role::ChromaBlue);
    const auto cr = source.find(Role::ChromaRed);
    if (luma && cb && cr) return convertYcbcr(source, *luma, *cb, *cr);
    return convertScalar(source, 0U);
}
