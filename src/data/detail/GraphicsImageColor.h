#pragma once

#include <GraphicsEngine/frame/GraphicsImage.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

/** @file GraphicsImageColor.h
 * @brief How luma and chroma of an image become red, green and blue.
 */
namespace graphics::detail {

/**
 * What the producer reports, completed with what the name of a PFNC format says. Without either, the codes use the full
 * range and the BT.601 matrix, as PFNC 2.5 defines for its generic YCbCr formats (sections 3.1.2 and 8.2.1).
 */
[[nodiscard]] inline GraphicsColorDescription imageColor(const std::string_view formatName,
                                                         const GraphicsColorDescription& reported) noexcept
{
    using Matrix = GraphicsColorMatrix;
    using Range = GraphicsColorRange;
    const auto starts = [&](const std::string_view text) { return formatName.substr(0U, text.size()) == text; };
    const Matrix named = starts("YCbCr601") ? Matrix::Bt601 : starts("YCbCr709") ? Matrix::Bt709
        : starts("YCbCr2020") ? Matrix::Bt2020 : Matrix::Unspecified;
    GraphicsColorDescription color = reported;
    if (color.range == Range::Unspecified) color.range = named != Matrix::Unspecified ? Range::Limited : Range::Full;
    if (color.matrix == Matrix::Unspecified) color.matrix = named != Matrix::Unspecified ? named : Matrix::Bt601;
    return color;
}

[[nodiscard]] inline bool isFullRangeBt601(const GraphicsColorDescription& color) noexcept
{
    return color.matrix == GraphicsColorMatrix::Bt601 && color.range == GraphicsColorRange::Full;
}

/** 8-bit luma and chroma to RGB with coefficients of five decimals, rounded to the nearest code. */
class YcbcrMatrix
{
public:
    explicit YcbcrMatrix(const GraphicsColorDescription& color) noexcept
    {
        // PFNC 2.5, equations 5 and 9, and Rec. ITU-R BT.2020-2.
        const bool limited = color.range == GraphicsColorRange::Limited;
        switch (color.matrix)
        {
        case GraphicsColorMatrix::Bt709: *this = limited ? YcbcrMatrix(16, 116438, 179274, 21325, 53291, 211240)
                                                        : YcbcrMatrix(0, 100000, 157480, 18732, 46812, 185560); break;
        case GraphicsColorMatrix::Bt2020: *this = limited ? YcbcrMatrix(16, 116438, 167867, 18733, 65042, 214177)
                                                         : YcbcrMatrix(0, 100000, 147460, 16455, 57135, 188140); break;
        default: *this = limited ? YcbcrMatrix(16, 116438, 159603, 39176, 81297, 201723)
                                 : YcbcrMatrix(0, 100000, 140200, 34414, 71414, 177200); break;
        }
    }

    [[nodiscard]] std::array<std::uint8_t, 3> operator()(const int y, const int cb, const int cr) const noexcept
    {
        const auto code = [](const int value) {
            constexpr int kOne = 100000;
            return static_cast<std::uint8_t>((std::clamp(value, 0, 255 * kOne) + kOne / 2) / kOne);
        };
        const int luma = m_luma * (y - m_black);
        const int blue = cb - 128;
        const int red = cr - 128;
        return {code(luma + m_redFromCr * red), code(luma - m_greenFromCb * blue - m_greenFromCr * red),
                code(luma + m_blueFromCb * blue)};
    }

private:
    constexpr YcbcrMatrix(const int black, const int luma, const int redFromCr, const int greenFromCb,
                          const int greenFromCr, const int blueFromCb) noexcept
        : m_black(black), m_luma(luma), m_redFromCr(redFromCr), m_greenFromCb(greenFromCb),
          m_greenFromCr(greenFromCr), m_blueFromCb(blueFromCb)
    {
    }

    int m_black = 0;
    int m_luma = 0;
    int m_redFromCr = 0;
    int m_greenFromCb = 0;
    int m_greenFromCr = 0;
    int m_blueFromCb = 0;
};
} // namespace graphics::detail
