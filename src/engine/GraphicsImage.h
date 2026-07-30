#pragma once

/**
 * @file GraphicsImage.h
 * @brief Lightweight native 2D image contract for GraphicsEngine producers.
 *
 * Device modules may include this header when they want to describe an owned
 * image payload without depending on the full scene/rendering type set.
 */

#include <cstddef>
#include <cstdint>
#include <memory>

enum class GraphicsImagePixelFormat
{
    Unknown,
    Mono8,
    Mono10Packed,
    Mono12Packed,
    Mono14Packed,
    Mono16,
    Mono32,
    Binary,
    RGB24,
    BGR24,
    YCbCr422_8,
    YCbCr422_8_CbYCrY,
    RGBA32,
    RGB30,
    RGB48,
    BGR48,
    RGB10Packed,
    RGB12Packed,
    RGB14Packed,
    BGR10Packed,
    BGR12Packed,
    BGR14Packed,
    RGBA10Packed,
    RGBA12Packed,
    RGBA14Packed,
    RGBA64,
    BGRA32,
    BGRA10Packed,
    BGRA12Packed,
    BGRA14Packed,
    BGRA64,
    RGBX32,
    RGBX10Packed,
    RGBX12Packed,
    RGBX14Packed,
    RGBX64,
    BayerGR8,
    BayerGR10,
    BayerGR12,
    BayerGR14,
    BayerGR16,
    BayerRG8,
    BayerRG10,
    BayerRG12,
    BayerRG14,
    BayerRG16,
    BayerGB8,
    BayerGB10,
    BayerGB12,
    BayerGB14,
    BayerGB16,
    BayerBG8,
    BayerBG10,
    BayerBG12,
    BayerBG14,
    BayerBG16,
    BiColorRGBG8,
    BiColorRGBG10,
    BiColorRGBG12,
    BiColorGRGB8,
    BiColorGRGB10,
    BiColorGRGB12,
    BiColorBGRG8,
    BiColorBGRG10,
    BiColorBGRG12,
    BiColorGBGR8,
    BiColorGBGR10,
    BiColorGBGR12,
    Raw,
    Jpeg
};

enum class GraphicsImageBitAlignment
{
    Packed,
    LeastSignificant,
    MostSignificant
};

struct GraphicsImage
{
    std::shared_ptr<const std::uint8_t> storage;
    std::size_t size = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    int bitsPerPixel = 0;
    // The storage container can be wider than the sensor's mono code.  For
    // example, a Mono12 camera frame may be expanded into 16-bit samples.
    std::uint8_t declaredMonoSourceBits = 0;
    int sourceFormat = 0;
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImageBitAlignment bitAlignment = GraphicsImageBitAlignment::Packed;
    std::uint64_t frameSequence = 0;

    [[nodiscard]] const std::uint8_t* data() const noexcept
    {
        return storage.get();
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return data() != nullptr
            && width > 0
            && height > 0
            && stride > 0
            && size > 0
            && pixelFormat != GraphicsImagePixelFormat::Unknown;
    }
};
