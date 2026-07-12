#include "ImageViewBackend.h"

#include "graphics/image/ImageViewWidget.h"

#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QSize>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace
{
constexpr std::size_t kLightweightOpenMpPixelThreshold = 1024U * 1024U;
constexpr std::size_t kStandardOpenMpPixelThreshold = 512U * 1024U;
constexpr std::size_t kExpensiveOpenMpPixelThreshold = 256U * 1024U;

[[nodiscard]] bool shouldParallelizeRows(
    const QSize& size,
    const std::size_t pixelThreshold) noexcept
{
    if (size.width() <= 0 || size.height() <= 0)
    {
        return false;
    }

    const std::size_t width = static_cast<std::size_t>(size.width());
    const std::size_t requiredRows = (pixelThreshold + width - 1U) / width;
    return static_cast<std::size_t>(size.height()) >= requiredRows;
}

[[nodiscard]] uchar clampToByte(const int value)
{
    return static_cast<uchar>(std::clamp(value, 0, 255));
}

[[nodiscard]] std::uint16_t readLittleEndian16(const std::uint8_t* data)
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0])
        | (static_cast<std::uint16_t>(data[1]) << 8));
}

[[nodiscard]] std::uint32_t readPackedBits(
    const std::uint8_t* data,
    const std::size_t bitOffset,
    const int bitCount)
{
    const std::size_t byteOffset = bitOffset / 8U;
    const int bitShift = static_cast<int>(bitOffset % 8U);
    const int byteCount = (bitShift + bitCount + 7) / 8;
    std::uint32_t packed = 0;
    for (int byte = 0; byte < byteCount; ++byte)
    {
        packed |= static_cast<std::uint32_t>(data[byteOffset + byte]) << (byte * 8);
    }
    return (packed >> bitShift) & ((1U << bitCount) - 1U);
}

[[nodiscard]] uchar scaleToByte(const std::uint32_t value, const int bitCount)
{
    if (bitCount <= 8)
    {
        return static_cast<uchar>(value & 0xFFU);
    }
    return static_cast<uchar>(value >> (bitCount - 8));
}

[[nodiscard]] std::uint32_t readComponent(
    const std::uint8_t* line,
    const int index,
    const int bitCount,
    const GraphicsImageBitAlignment alignment,
    const bool wordAligned)
{
    if (bitCount == 8)
    {
        return line[index];
    }
    if (bitCount == 16)
    {
        return readLittleEndian16(line + static_cast<std::size_t>(index) * 2U);
    }
    if (wordAligned)
    {
        const std::uint32_t value = readLittleEndian16(
            line + static_cast<std::size_t>(index) * 2U);
        if (alignment == GraphicsImageBitAlignment::LeastSignificant)
        {
            return value & ((1U << bitCount) - 1U);
        }
        return value >> (16 - bitCount);
    }
    return readPackedBits(
        line,
        static_cast<std::size_t>(index) * static_cast<std::size_t>(bitCount),
        bitCount);
}

[[nodiscard]] bool usesWordAlignedComponents(
    const GraphicsImage& frame,
    const int componentBits,
    const int componentCount)
{
    if (frame.bitAlignment == GraphicsImageBitAlignment::Packed
        || componentBits <= 8
        || componentBits >= 16
        || componentCount <= 0)
    {
        return false;
    }
    const std::size_t required = static_cast<std::size_t>(frame.width)
                                 * static_cast<std::size_t>(componentCount)
                                 * 2U;
    return static_cast<std::size_t>(frame.stride) >= required;
}

[[nodiscard]] QSize conversionSizeFor(
    const GraphicsImage& frame,
    const QSize& presentationSize)
{
    return presentationSize.isValid()
        ? presentationSize
        : QSize(frame.width, frame.height);
}

[[nodiscard]] int sourceCoordinate(
    const int outputCoordinate,
    const int outputExtent,
    const int sourceExtent)
{
    return std::min(
        sourceExtent - 1,
        static_cast<int>(
            static_cast<qint64>(outputCoordinate) * sourceExtent / outputExtent));
}

enum class BayerPattern
{
    GR,
    RG,
    GB,
    BG
};

enum class BiColorPattern
{
    RGBG,
    GRGB,
    BGRG,
    GBGR
};

enum class BayerChannel
{
    Red,
    Green,
    Blue
};

[[nodiscard]] BayerChannel biColorChannelAt(
    const BiColorPattern pattern,
    const int x,
    const int y)
{
    const bool oddX = (x & 1) != 0;
    const bool oddY = (y & 1) != 0;
    switch (pattern)
    {
    case BiColorPattern::RGBG:
        if (!oddY) return oddX ? BayerChannel::Green : BayerChannel::Red;
        return oddX ? BayerChannel::Green : BayerChannel::Blue;
    case BiColorPattern::GRGB:
        if (!oddY) return oddX ? BayerChannel::Red : BayerChannel::Green;
        return oddX ? BayerChannel::Blue : BayerChannel::Green;
    case BiColorPattern::BGRG:
        if (!oddY) return oddX ? BayerChannel::Green : BayerChannel::Blue;
        return oddX ? BayerChannel::Green : BayerChannel::Red;
    case BiColorPattern::GBGR:
        if (!oddY) return oddX ? BayerChannel::Blue : BayerChannel::Green;
        return oddX ? BayerChannel::Red : BayerChannel::Green;
    }
    return BayerChannel::Green;
}

[[nodiscard]] int clampedCoordinate(const int value, const int limit)
{
    return std::clamp(value, 0, limit - 1);
}

[[nodiscard]] bool hasReadableRows(const GraphicsImage& frame)
{
    if (!frame.isValid())
    {
        return false;
    }
    const auto stride = static_cast<std::size_t>(frame.stride);
    const auto height = static_cast<std::size_t>(frame.height);
    return height <= (std::numeric_limits<std::size_t>::max)() / stride
        && frame.size >= stride * height;
}

[[nodiscard]] bool hasMinimumRowBytes(
    const GraphicsImage& frame,
    const std::size_t bytesPerPixel)
{
    const auto width = static_cast<std::size_t>(frame.width);
    return bytesPerPixel != 0U
        && width <= (std::numeric_limits<std::size_t>::max)() / bytesPerPixel
        && static_cast<std::size_t>(frame.stride) >= width * bytesPerPixel;
}

struct ImageStorageLease
{
    std::shared_ptr<const std::uint8_t> storage;
};

void releaseImageStorage(void* lease)
{
    delete static_cast<ImageStorageLease*>(lease);
}

[[nodiscard]] QImage makeImageView(
    const GraphicsImage& frame,
    const QImage::Format format,
    const std::size_t bytesPerPixel)
{
    if (!hasReadableRows(frame) || !hasMinimumRowBytes(frame, bytesPerPixel))
    {
        return {};
    }

    return QImage(
        frame.data(),
        frame.width,
        frame.height,
        frame.stride,
        format,
        releaseImageStorage,
        new ImageStorageLease{frame.storage});
}

void ensureRgbaBuffer(QImage& buffer, const QSize size)
{
    if (buffer.size() == size && buffer.format() == QImage::Format_RGBA8888)
    {
        return;
    }

    buffer = QImage(size, QImage::Format_RGBA8888);
}

[[nodiscard]] QImage decodeJpegImage(const GraphicsImage& frame)
{
    if (frame.data() == nullptr
        || frame.size == 0U
        || frame.size > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return {};
    }

    return QImage::fromData(
        reinterpret_cast<const uchar*>(frame.data()),
        static_cast<int>(frame.size),
        "JPEG");
}

struct YcbcrLookup final
{
    YcbcrLookup()
    {
        for (int component = 0; component < 256; ++component)
        {
            const int offset = component - 128;
            redFromCr[component] = (359 * offset + 128) >> 8;
            greenFromCb[component] = 88 * offset;
            greenFromCr[component] = 183 * offset;
            blueFromCb[component] = (454 * offset + 128) >> 8;
        }
    }

    std::array<int, 256> redFromCr;
    std::array<int, 256> greenFromCb;
    std::array<int, 256> greenFromCr;
    std::array<int, 256> blueFromCb;
};

[[nodiscard]] const YcbcrLookup& ycbcrLookup()
{
    static const YcbcrLookup lookup;
    return lookup;
}

inline void writeYcbcrPixel(
    uchar* destination,
    const int y,
    const int cb,
    const int cr,
    const YcbcrLookup& lookup)
{
    destination[0] = clampToByte(y + lookup.redFromCr[cr]);
    destination[1] = clampToByte(
        y - ((lookup.greenFromCb[cb] + lookup.greenFromCr[cr] + 128) >> 8));
    destination[2] = clampToByte(y + lookup.blueFromCb[cb]);
    destination[3] = 255;
}

[[nodiscard]] QImage convertPackedMonoImage(
    const GraphicsImage& frame,
    const int componentBits,
    const QSize& presentationSize)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale8);
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            output[x] = scaleToByte(
                readComponent(
                    input,
                    sourceX,
                    componentBits,
                    frame.bitAlignment,
                    wordAligned),
                componentBits);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertMono32Image(
    const GraphicsImage& frame,
    const QSize& presentationSize)
{
    if (frame.stride < frame.width * 4)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale8);
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            const auto* pixel = input + static_cast<std::size_t>(sourceX) * 4U;
            const std::uint32_t value =
                static_cast<std::uint32_t>(pixel[0])
                | (static_cast<std::uint32_t>(pixel[1]) << 8)
                | (static_cast<std::uint32_t>(pixel[2]) << 16)
                | (static_cast<std::uint32_t>(pixel[3]) << 24);
            output[x] = static_cast<uchar>(value >> 24);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertBinaryImage(
    const GraphicsImage& frame,
    const QSize& presentationSize)
{
    if (frame.stride * 8 < frame.width)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale8);
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            output[x] = readPackedBits(input, static_cast<std::size_t>(sourceX), 1) != 0U
                ? 255
                : 0;
        }
    }
    return converted;
}

[[nodiscard]] QImage convertPackedRgbImage(
    const GraphicsImage& frame,
    const int componentBits,
    const bool bgrOrder,
    const int componentCount,
    const QSize& presentationSize)
{
    if (frame.stride * 8 < frame.width * componentBits * componentCount)
    {
        return {};
    }
    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_RGB888);
    const bool wordAligned = usesWordAlignedComponents(
        frame,
        componentBits,
        componentCount);
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            const int componentIndex = sourceX * componentCount;
            const auto first = readComponent(
                input, componentIndex, componentBits, frame.bitAlignment, wordAligned);
            const auto g = readComponent(
                input, componentIndex + 1, componentBits, frame.bitAlignment, wordAligned);
            const auto third = readComponent(
                input, componentIndex + 2, componentBits, frame.bitAlignment, wordAligned);
            const auto r = bgrOrder ? third : first;
            const auto b = bgrOrder ? first : third;
            output[x * 3] = scaleToByte(r, componentBits);
            output[x * 3 + 1] = scaleToByte(g, componentBits);
            output[x * 3 + 2] = scaleToByte(b, componentBits);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertInterleavedRgbImage(
    const GraphicsImage& frame,
    const int componentBits,
    const bool bgrOrder,
    const int componentCount,
    const QSize& presentationSize)
{
    const int bytesPerComponent = componentBits / 8;
    const int bytesPerPixel = bytesPerComponent * componentCount;
    if (bytesPerComponent <= 0 || frame.stride < frame.width * bytesPerPixel)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_RGB888);
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            const auto* pixel =
                input + static_cast<std::size_t>(sourceX) * bytesPerPixel;
            const auto first = readComponent(
                pixel, 0, componentBits, GraphicsImageBitAlignment::Packed, false);
            const auto green = readComponent(
                pixel, 1, componentBits, GraphicsImageBitAlignment::Packed, false);
            const auto third = readComponent(
                pixel, 2, componentBits, GraphicsImageBitAlignment::Packed, false);
            const auto red = bgrOrder ? third : first;
            const auto blue = bgrOrder ? first : third;
            output[x * 3] = scaleToByte(red, componentBits);
            output[x * 3 + 1] = scaleToByte(green, componentBits);
            output[x * 3 + 2] = scaleToByte(blue, componentBits);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertBayerImage(
    const GraphicsImage& frame,
    const BayerPattern pattern,
    const int componentBits,
    const QSize& presentationSize)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    const QSize conversionSize = presentationSize.isValid()
        ? presentationSize
        : QSize(frame.width, frame.height);
    QImage converted(conversionSize, QImage::Format_RGB888);
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
    const auto sample = [&](const int x, const int y) -> uchar
    {
        const int cx = clampedCoordinate(x, frame.width);
        const int cy = clampedCoordinate(y, frame.height);
        const auto* line =
            frame.data() + static_cast<std::size_t>(cy) * frame.stride;
        return scaleToByte(
            readComponent(
                line,
                cx,
                componentBits,
                frame.bitAlignment,
                wordAligned),
            componentBits);
    };
#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        auto* output = converted.scanLine(y);
        const int sourceY = std::min(
            frame.height - 1,
            static_cast<int>(static_cast<qint64>(y) * frame.height / conversionSize.height()));
        const int cellY = sourceY & ~1;
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = std::min(
                frame.width - 1,
                static_cast<int>(static_cast<qint64>(x) * frame.width / conversionSize.width()));
            const int cellX = sourceX & ~1;
            const uchar topLeft = sample(cellX, cellY);
            const uchar topRight = sample(cellX + 1, cellY);
            const uchar bottomLeft = sample(cellX, cellY + 1);
            const uchar bottomRight = sample(cellX + 1, cellY + 1);

            uchar red = 0;
            uchar green = 0;
            uchar blue = 0;
            switch (pattern)
            {
            case BayerPattern::GR:
                red = topRight;
                green = static_cast<uchar>((static_cast<int>(topLeft) + bottomRight) / 2);
                blue = bottomLeft;
                break;
            case BayerPattern::RG:
                red = topLeft;
                green = static_cast<uchar>((static_cast<int>(topRight) + bottomLeft) / 2);
                blue = bottomRight;
                break;
            case BayerPattern::GB:
                red = bottomLeft;
                green = static_cast<uchar>((static_cast<int>(topLeft) + bottomRight) / 2);
                blue = topRight;
                break;
            case BayerPattern::BG:
                red = bottomRight;
                green = static_cast<uchar>((static_cast<int>(topRight) + bottomLeft) / 2);
                blue = topLeft;
                break;
            }

            output[x * 3] = red;
            output[x * 3 + 1] = green;
            output[x * 3 + 2] = blue;
        }
    }
    return converted;
}

[[nodiscard]] QImage convertBiColorImage(
    const GraphicsImage& frame,
    const BiColorPattern pattern,
    const int componentBits,
    const QSize& presentationSize)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    const QSize conversionSize = presentationSize.isValid()
        ? presentationSize
        : QSize(frame.width, frame.height);
    QImage converted(conversionSize, QImage::Format_RGB888);
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
    const auto sample = [&](const int x, const int y) -> uchar
    {
        const int cx = clampedCoordinate(x, frame.width);
        const int cy = clampedCoordinate(y, frame.height);
        const auto* line =
            frame.data() + static_cast<std::size_t>(cy) * frame.stride;
        return scaleToByte(
            readComponent(
                line,
                cx,
                componentBits,
                frame.bitAlignment,
                wordAligned),
            componentBits);
    };
    const auto averageChannel =
        [&](const int x, const int y, const BayerChannel channel) -> uchar
    {
        int total = 0;
        int count = 0;
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int nx = clampedCoordinate(x + dx, frame.width);
                const int ny = clampedCoordinate(y + dy, frame.height);
                if (biColorChannelAt(pattern, nx, ny) == channel)
                {
                    total += sample(nx, ny);
                    ++count;
                }
            }
        }
        return count > 0 ? static_cast<uchar>(total / count) : sample(x, y);
    };

#pragma omp parallel for if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        auto* output = converted.scanLine(y);
        const int sourceY = std::min(
            frame.height - 1,
            static_cast<int>(static_cast<qint64>(y) * frame.height / conversionSize.height()));
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = std::min(
                frame.width - 1,
                static_cast<int>(static_cast<qint64>(x) * frame.width / conversionSize.width()));
            const BayerChannel channel = biColorChannelAt(pattern, sourceX, sourceY);
            output[x * 3] = channel == BayerChannel::Red
                ? sample(sourceX, sourceY)
                : averageChannel(sourceX, sourceY, BayerChannel::Red);
            output[x * 3 + 1] = channel == BayerChannel::Green
                ? sample(sourceX, sourceY)
                : averageChannel(sourceX, sourceY, BayerChannel::Green);
            output[x * 3 + 2] = channel == BayerChannel::Blue
                ? sample(sourceX, sourceY)
                : averageChannel(sourceX, sourceY, BayerChannel::Blue);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer,
    const QSize& presentationSize)
{
    if (frame.pixelFormat == GraphicsImagePixelFormat::Jpeg)
    {
        return decodeJpegImage(frame);
    }

    if (!hasReadableRows(frame))
    {
        return {};
    }

    switch (frame.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        return makeImageView(frame, QImage::Format_Grayscale8, 1U);
    case GraphicsImagePixelFormat::Mono10Packed:
        return convertPackedMonoImage(frame, 10, presentationSize);
    case GraphicsImagePixelFormat::Mono12Packed:
        return convertPackedMonoImage(frame, 12, presentationSize);
    case GraphicsImagePixelFormat::Mono14Packed:
        return convertPackedMonoImage(frame, 14, presentationSize);
    case GraphicsImagePixelFormat::Mono16:
        return makeImageView(frame, QImage::Format_Grayscale16, 2U);
    case GraphicsImagePixelFormat::Mono32:
        return convertMono32Image(frame, presentationSize);
    case GraphicsImagePixelFormat::Binary:
        return convertBinaryImage(frame, presentationSize);
    case GraphicsImagePixelFormat::RGB24:
        return makeImageView(frame, QImage::Format_RGB888, 3U);
    case GraphicsImagePixelFormat::BGR24:
        return makeImageView(frame, QImage::Format_BGR888, 3U);
    case GraphicsImagePixelFormat::RGBA32:
        return convertInterleavedRgbImage(frame, 8, false, 4, presentationSize);
    case GraphicsImagePixelFormat::BGRA32:
        return convertInterleavedRgbImage(frame, 8, true, 4, presentationSize);
    case GraphicsImagePixelFormat::RGBX32:
        return convertInterleavedRgbImage(frame, 8, false, 4, presentationSize);
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
        return convertPackedRgbImage(frame, 10, false, 3, presentationSize);
    case GraphicsImagePixelFormat::RGB12Packed:
        return convertPackedRgbImage(frame, 12, false, 3, presentationSize);
    case GraphicsImagePixelFormat::RGB14Packed:
        return convertPackedRgbImage(frame, 14, false, 3, presentationSize);
    case GraphicsImagePixelFormat::BGR10Packed:
        return convertPackedRgbImage(frame, 10, true, 3, presentationSize);
    case GraphicsImagePixelFormat::BGR12Packed:
        return convertPackedRgbImage(frame, 12, true, 3, presentationSize);
    case GraphicsImagePixelFormat::BGR14Packed:
        return convertPackedRgbImage(frame, 14, true, 3, presentationSize);
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return convertPackedRgbImage(frame, 10, false, 4, presentationSize);
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return convertPackedRgbImage(frame, 12, false, 4, presentationSize);
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return convertPackedRgbImage(frame, 14, false, 4, presentationSize);
    case GraphicsImagePixelFormat::BGRA10Packed:
        return convertPackedRgbImage(frame, 10, true, 4, presentationSize);
    case GraphicsImagePixelFormat::BGRA12Packed:
        return convertPackedRgbImage(frame, 12, true, 4, presentationSize);
    case GraphicsImagePixelFormat::BGRA14Packed:
        return convertPackedRgbImage(frame, 14, true, 4, presentationSize);
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
    {
        if ((frame.width & 1) != 0 || frame.stride < frame.width * 2)
        {
            return {};
        }
        const bool cbFirst =
            frame.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
        const QSize conversionSize = conversionSizeFor(frame, presentationSize);
        ensureRgbaBuffer(conversionBuffer, conversionSize);
        if (conversionBuffer.isNull())
        {
            return {};
        }

        // QImage may detach when obtaining writable data. Complete that work on
        // the caller thread before workers write independent output rows.
        uchar* const outputBase = conversionBuffer.bits();
        const qsizetype outputStride = conversionBuffer.bytesPerLine();
        if (outputBase == nullptr || outputStride < conversionSize.width() * 4)
        {
            return {};
        }

        const YcbcrLookup& lookup = ycbcrLookup();
#pragma omp parallel for schedule(static) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
        for (int y = 0; y < conversionSize.height(); ++y)
        {
            const int sourceY = std::min(
                frame.height - 1,
                static_cast<int>(static_cast<qint64>(y) * frame.height / conversionSize.height()));
            const auto* input =
                frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
            auto* output = outputBase + static_cast<qsizetype>(y) * outputStride;
            for (int x = 0; x < conversionSize.width(); ++x)
            {
                const int sourceX = std::min(
                    frame.width - 1,
                    static_cast<int>(static_cast<qint64>(x) * frame.width / conversionSize.width()));
                const int pairOffset = (sourceX & ~1) * 2;
                const int y0 = cbFirst ? input[pairOffset + 1] : input[pairOffset];
                const int cb = cbFirst ? input[pairOffset] : input[pairOffset + 1];
                const int y1 = cbFirst ? input[pairOffset + 3] : input[pairOffset + 2];
                const int cr = cbFirst ? input[pairOffset + 2] : input[pairOffset + 3];
                writeYcbcrPixel(
                    output + x * 4,
                    (sourceX & 1) != 0 ? y1 : y0,
                    cb,
                    cr,
                    lookup);
            }
        }
        return conversionBuffer;
    }
    case GraphicsImagePixelFormat::RGB48:
    case GraphicsImagePixelFormat::BGR48:
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::BGRA64:
    case GraphicsImagePixelFormat::RGBX64:
    {
        const bool bgr =
            frame.pixelFormat == GraphicsImagePixelFormat::BGR48
            || frame.pixelFormat == GraphicsImagePixelFormat::BGRA64;
        const int components =
            frame.pixelFormat == GraphicsImagePixelFormat::RGB48
            || frame.pixelFormat == GraphicsImagePixelFormat::BGR48 ? 3 : 4;
        return convertInterleavedRgbImage(
            frame, 16, bgr, components, presentationSize);
    }
    case GraphicsImagePixelFormat::BayerGR8:
        return convertBayerImage(frame, BayerPattern::GR, 8, presentationSize);
    case GraphicsImagePixelFormat::BayerGR10:
        return convertBayerImage(frame, BayerPattern::GR, 10, presentationSize);
    case GraphicsImagePixelFormat::BayerGR12:
        return convertBayerImage(frame, BayerPattern::GR, 12, presentationSize);
    case GraphicsImagePixelFormat::BayerGR14:
        return convertBayerImage(frame, BayerPattern::GR, 14, presentationSize);
    case GraphicsImagePixelFormat::BayerGR16:
        return convertBayerImage(frame, BayerPattern::GR, 16, presentationSize);
    case GraphicsImagePixelFormat::BayerRG8:
        return convertBayerImage(frame, BayerPattern::RG, 8, presentationSize);
    case GraphicsImagePixelFormat::BayerRG10:
        return convertBayerImage(frame, BayerPattern::RG, 10, presentationSize);
    case GraphicsImagePixelFormat::BayerRG12:
        return convertBayerImage(frame, BayerPattern::RG, 12, presentationSize);
    case GraphicsImagePixelFormat::BayerRG14:
        return convertBayerImage(frame, BayerPattern::RG, 14, presentationSize);
    case GraphicsImagePixelFormat::BayerRG16:
        return convertBayerImage(frame, BayerPattern::RG, 16, presentationSize);
    case GraphicsImagePixelFormat::BayerGB8:
        return convertBayerImage(frame, BayerPattern::GB, 8, presentationSize);
    case GraphicsImagePixelFormat::BayerGB10:
        return convertBayerImage(frame, BayerPattern::GB, 10, presentationSize);
    case GraphicsImagePixelFormat::BayerGB12:
        return convertBayerImage(frame, BayerPattern::GB, 12, presentationSize);
    case GraphicsImagePixelFormat::BayerGB14:
        return convertBayerImage(frame, BayerPattern::GB, 14, presentationSize);
    case GraphicsImagePixelFormat::BayerGB16:
        return convertBayerImage(frame, BayerPattern::GB, 16, presentationSize);
    case GraphicsImagePixelFormat::BayerBG8:
        return convertBayerImage(frame, BayerPattern::BG, 8, presentationSize);
    case GraphicsImagePixelFormat::BayerBG10:
        return convertBayerImage(frame, BayerPattern::BG, 10, presentationSize);
    case GraphicsImagePixelFormat::BayerBG12:
        return convertBayerImage(frame, BayerPattern::BG, 12, presentationSize);
    case GraphicsImagePixelFormat::BayerBG14:
        return convertBayerImage(frame, BayerPattern::BG, 14, presentationSize);
    case GraphicsImagePixelFormat::BayerBG16:
        return convertBayerImage(frame, BayerPattern::BG, 16, presentationSize);
    case GraphicsImagePixelFormat::BiColorRGBG8:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 8, presentationSize);
    case GraphicsImagePixelFormat::BiColorRGBG10:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 10, presentationSize);
    case GraphicsImagePixelFormat::BiColorRGBG12:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 12, presentationSize);
    case GraphicsImagePixelFormat::BiColorGRGB8:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 8, presentationSize);
    case GraphicsImagePixelFormat::BiColorGRGB10:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 10, presentationSize);
    case GraphicsImagePixelFormat::BiColorGRGB12:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 12, presentationSize);
    case GraphicsImagePixelFormat::BiColorBGRG8:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 8, presentationSize);
    case GraphicsImagePixelFormat::BiColorBGRG10:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 10, presentationSize);
    case GraphicsImagePixelFormat::BiColorBGRG12:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 12, presentationSize);
    case GraphicsImagePixelFormat::BiColorGBGR8:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 8, presentationSize);
    case GraphicsImagePixelFormat::BiColorGBGR10:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 10, presentationSize);
    case GraphicsImagePixelFormat::BiColorGBGR12:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 12, presentationSize);
    default:
        return {};
    }
}

[[nodiscard]] QString graphicsImageFormatName(const GraphicsImagePixelFormat format)
{
    switch (format)
    {
    case GraphicsImagePixelFormat::Mono8: return QStringLiteral("Mono 8-bit");
    case GraphicsImagePixelFormat::Mono10Packed: return QStringLiteral("Mono 10-bit Packed");
    case GraphicsImagePixelFormat::Mono12Packed: return QStringLiteral("Mono 12-bit Packed");
    case GraphicsImagePixelFormat::Mono14Packed: return QStringLiteral("Mono 14-bit Packed");
    case GraphicsImagePixelFormat::Mono16: return QStringLiteral("Mono 16-bit");
    case GraphicsImagePixelFormat::Mono32: return QStringLiteral("Mono 32-bit");
    case GraphicsImagePixelFormat::Binary: return QStringLiteral("Binary");
    case GraphicsImagePixelFormat::RGB24: return QStringLiteral("RGB 24-bit");
    case GraphicsImagePixelFormat::BGR24: return QStringLiteral("BGR 24-bit");
    case GraphicsImagePixelFormat::YCbCr422_8: return QStringLiteral("YCbCr 4:2:2 8-bit");
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY: return QStringLiteral("YCbCr 4:2:2 8-bit (CbYCrY)");
    case GraphicsImagePixelFormat::RGBA32: return QStringLiteral("RGBA 32-bit");
    case GraphicsImagePixelFormat::RGB30: return QStringLiteral("RGB 30-bit");
    case GraphicsImagePixelFormat::RGB48: return QStringLiteral("RGB 48-bit");
    case GraphicsImagePixelFormat::BGR48: return QStringLiteral("BGR 48-bit");
    case GraphicsImagePixelFormat::RGB10Packed: return QStringLiteral("RGB 10-bit Packed");
    case GraphicsImagePixelFormat::RGB12Packed: return QStringLiteral("RGB 12-bit Packed");
    case GraphicsImagePixelFormat::RGB14Packed: return QStringLiteral("RGB 14-bit Packed");
    case GraphicsImagePixelFormat::BGR10Packed: return QStringLiteral("BGR 10-bit Packed");
    case GraphicsImagePixelFormat::BGR12Packed: return QStringLiteral("BGR 12-bit Packed");
    case GraphicsImagePixelFormat::BGR14Packed: return QStringLiteral("BGR 14-bit Packed");
    case GraphicsImagePixelFormat::RGBA10Packed: return QStringLiteral("RGBA 10-bit Packed");
    case GraphicsImagePixelFormat::RGBA12Packed: return QStringLiteral("RGBA 12-bit Packed");
    case GraphicsImagePixelFormat::RGBA14Packed: return QStringLiteral("RGBA 14-bit Packed");
    case GraphicsImagePixelFormat::RGBA64: return QStringLiteral("RGBA 64-bit");
    case GraphicsImagePixelFormat::BGRA32: return QStringLiteral("BGRA 32-bit");
    case GraphicsImagePixelFormat::BGRA10Packed: return QStringLiteral("BGRA 10-bit Packed");
    case GraphicsImagePixelFormat::BGRA12Packed: return QStringLiteral("BGRA 12-bit Packed");
    case GraphicsImagePixelFormat::BGRA14Packed: return QStringLiteral("BGRA 14-bit Packed");
    case GraphicsImagePixelFormat::BGRA64: return QStringLiteral("BGRA 64-bit");
    case GraphicsImagePixelFormat::RGBX32: return QStringLiteral("RGBX 32-bit");
    case GraphicsImagePixelFormat::RGBX10Packed: return QStringLiteral("RGBX 10-bit Packed");
    case GraphicsImagePixelFormat::RGBX12Packed: return QStringLiteral("RGBX 12-bit Packed");
    case GraphicsImagePixelFormat::RGBX14Packed: return QStringLiteral("RGBX 14-bit Packed");
    case GraphicsImagePixelFormat::RGBX64: return QStringLiteral("RGBX 64-bit");
    case GraphicsImagePixelFormat::BayerGR8: return QStringLiteral("Bayer GR 8-bit");
    case GraphicsImagePixelFormat::BayerGR10: return QStringLiteral("Bayer GR 10-bit");
    case GraphicsImagePixelFormat::BayerGR12: return QStringLiteral("Bayer GR 12-bit");
    case GraphicsImagePixelFormat::BayerGR14: return QStringLiteral("Bayer GR 14-bit");
    case GraphicsImagePixelFormat::BayerGR16: return QStringLiteral("Bayer GR 16-bit");
    case GraphicsImagePixelFormat::BayerRG8: return QStringLiteral("Bayer RG 8-bit");
    case GraphicsImagePixelFormat::BayerRG10: return QStringLiteral("Bayer RG 10-bit");
    case GraphicsImagePixelFormat::BayerRG12: return QStringLiteral("Bayer RG 12-bit");
    case GraphicsImagePixelFormat::BayerRG14: return QStringLiteral("Bayer RG 14-bit");
    case GraphicsImagePixelFormat::BayerRG16: return QStringLiteral("Bayer RG 16-bit");
    case GraphicsImagePixelFormat::BayerGB8: return QStringLiteral("Bayer GB 8-bit");
    case GraphicsImagePixelFormat::BayerGB10: return QStringLiteral("Bayer GB 10-bit");
    case GraphicsImagePixelFormat::BayerGB12: return QStringLiteral("Bayer GB 12-bit");
    case GraphicsImagePixelFormat::BayerGB14: return QStringLiteral("Bayer GB 14-bit");
    case GraphicsImagePixelFormat::BayerGB16: return QStringLiteral("Bayer GB 16-bit");
    case GraphicsImagePixelFormat::BayerBG8: return QStringLiteral("Bayer BG 8-bit");
    case GraphicsImagePixelFormat::BayerBG10: return QStringLiteral("Bayer BG 10-bit");
    case GraphicsImagePixelFormat::BayerBG12: return QStringLiteral("Bayer BG 12-bit");
    case GraphicsImagePixelFormat::BayerBG14: return QStringLiteral("Bayer BG 14-bit");
    case GraphicsImagePixelFormat::BayerBG16: return QStringLiteral("Bayer BG 16-bit");
    case GraphicsImagePixelFormat::BiColorRGBG8: return QStringLiteral("BiColor RGBG 8-bit");
    case GraphicsImagePixelFormat::BiColorRGBG10: return QStringLiteral("BiColor RGBG 10-bit");
    case GraphicsImagePixelFormat::BiColorRGBG12: return QStringLiteral("BiColor RGBG 12-bit");
    case GraphicsImagePixelFormat::BiColorGRGB8: return QStringLiteral("BiColor GRGB 8-bit");
    case GraphicsImagePixelFormat::BiColorGRGB10: return QStringLiteral("BiColor GRGB 10-bit");
    case GraphicsImagePixelFormat::BiColorGRGB12: return QStringLiteral("BiColor GRGB 12-bit");
    case GraphicsImagePixelFormat::BiColorBGRG8: return QStringLiteral("BiColor BGRG 8-bit");
    case GraphicsImagePixelFormat::BiColorBGRG10: return QStringLiteral("BiColor BGRG 10-bit");
    case GraphicsImagePixelFormat::BiColorBGRG12: return QStringLiteral("BiColor BGRG 12-bit");
    case GraphicsImagePixelFormat::BiColorGBGR8: return QStringLiteral("BiColor GBGR 8-bit");
    case GraphicsImagePixelFormat::BiColorGBGR10: return QStringLiteral("BiColor GBGR 10-bit");
    case GraphicsImagePixelFormat::BiColorGBGR12: return QStringLiteral("BiColor GBGR 12-bit");
    case GraphicsImagePixelFormat::Raw: return QStringLiteral("Raw");
    case GraphicsImagePixelFormat::Jpeg: return QStringLiteral("JPEG");
    case GraphicsImagePixelFormat::Unknown: break;
    }

    return QStringLiteral("Unknown");
}
}

ImageViewBackend::ImageViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new ImageViewWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    connect(m_widget, &ImageViewWidget::hoverInfoChanged, this, &ImageViewBackend::hoverInfoChanged);
    connect(m_widget, &ImageViewWidget::zoomChanged, this, &ImageViewBackend::zoomChanged);
    connect(m_widget, &ImageViewWidget::analysisRequestCreated, this, &ImageViewBackend::analysisRequestCreated);
    connect(m_widget, &ImageViewWidget::analysisViewsClearRequested, this, &ImageViewBackend::analysisViewsClearRequested);
}

void ImageViewBackend::setImage(const QImage& image, const QString& sourcePixelText)
{
    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_nativeSourceImage.reset();
    m_viewTransform.setSourceImage(image);
    m_displayLogicalSize = image.size();
    m_widget->setPixelAspectRatio(1.0); // Normal images use 1:1 pixel aspect
    refreshImageView();
}

void ImageViewBackend::setImage(
    const GraphicsImage& image,
    const QString& sourcePixelText)
{
    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_nativeSourceImage = image;
    const QSize declaredSize(image.width, image.height);
    QImage displayImage = convertGraphicsImageToQImage(
        image,
        m_nativeConversionBuffer,
        m_widget->fitPresentationSize(declaredSize));
    m_displayLogicalSize = image.pixelFormat == GraphicsImagePixelFormat::Jpeg
        ? displayImage.size()
        : declaredSize;
    m_viewTransform.setSourceImage(std::move(displayImage));
    m_widget->setPixelAspectRatio(1.0);
    refreshImageView();
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    m_sourcePixelText.clear();
    m_viewTransform.clear();
    m_nativeSourceImage.reset();
    m_displayLogicalSize = frame.isValid() ? QSize(frame.width, frame.height) : QSize();
    if (!frame.isValid())
    {
        m_rangeHoverFrame = nullptr;
        m_widget->setHoverTextProvider({});
        m_widget->setHoverSourceImage(QImage());
        m_widget->setImage(QImage());
        return;
    }

    m_rangeHoverFrame = &frame;
    m_rangeHoverChannel = channel;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return rangeHoverText(pixel);
    });

    // Apply physical aspect ratio (yScale / xScale)
    const qreal aspect = (frame.xScaleMm > 0.0) ? (frame.yScaleMm / frame.xScaleMm) : 1.0;
    m_widget->setPixelAspectRatio(aspect);

    const QImage rangeImage = m_rangeImageConverter.convert(frame, channel, m_rangeDisplayOptions);
    m_widget->setHoverSourceImage(rangeImage);
    m_widget->setImage(rangeImage);
}

void ImageViewBackend::setColorView(const ImageColorView view)
{
    const ImageColorView previousView = m_viewTransform.view();
    m_viewTransform.setView(view);
    const ImageColorView nextView = m_viewTransform.view();
    if (previousView.model == nextView.model
        && previousView.mask == nextView.mask
        && previousView.monoShift == nextView.monoShift
        && previousView.monoWindowBits == nextView.monoWindowBits)
    {
        return;
    }

    refreshImageView();
}

void ImageViewBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    m_rangeDisplayOptions = options;
}

void ImageViewBackend::resetRangeDisplayState()
{
    m_rangeImageConverter.resetPinnedRange();
}

void ImageViewBackend::setLineProfileLine(const QLine& line)
{
    m_widget->setLineProfileLineFromExternal(line);
}

void ImageViewBackend::clearData()
{
    m_sourcePixelText.clear();
    m_rangeHoverFrame = nullptr;
    m_viewTransform.clear();
    m_nativeSourceImage.reset();
    m_nativeFullResolutionBuffer = QImage();
    m_displayLogicalSize = QSize();
    m_widget->setHoverTextProvider({});
    m_widget->setHoverSourceImage(QImage());
    m_widget->setImage(QImage());
    m_widget->setPixelAspectRatio(1.0);
}

void ImageViewBackend::resetView(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate)
    {
        m_widget->setFitMode(true);
    }
    else
    {
        m_widget->resetZoom();
    }
}

void ImageViewBackend::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    if (options.fitOnUpdate && !m_widget->image().isNull())
    {
        m_widget->setFitMode(true);
    }
}

void ImageViewBackend::saveCurrentImage(QWidget* dialogParent) const
{
    const QImage image = fullResolutionSourceImage();
    if (image.isNull())
    {
        return;
    }

    QWidget* parentWidget = dialogParent != nullptr ? dialogParent : m_widget;
    const QString filePath = QFileDialog::getSaveFileName(parentWidget,
                                                          tr("Save current image"),
                                                          QDir::currentPath() + "/untitled.png",
                                                          tr("Image (*.png *.jpg *.bmp *.tif *.tiff)"));
    if (filePath.isEmpty())
    {
        return;
    }

    if (image.save(filePath))
    {
        QMessageBox::information(parentWidget, parentWidget->windowTitle(), tr("The current image was saved."));
    }
    else
    {
        QMessageBox::critical(parentWidget, parentWidget->windowTitle(), tr("Failed to save the current image."));
    }
}

QString ImageViewBackend::statusSummary() const
{
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return tr("No 2D frame");
    }

    const QSize logicalSize = m_displayLogicalSize.isValid() ? m_displayLogicalSize : image.size();
    return tr("%1x%2")
        .arg(logicalSize.width())
        .arg(logicalSize.height());
}

QString ImageViewBackend::renderPathText() const
{
    return QStringLiteral("CPU");
}

ImageColorView ImageViewBackend::colorView() const noexcept
{
    return m_viewTransform.view();
}

QString ImageViewBackend::colorViewText() const
{
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
    if (image.isNull())
    {
        return m_viewTransform.viewText();
    }

    if (m_nativeSourceImage.has_value() && m_nativeSourceImage->isValid())
    {
        return nativeImageFormatText();
    }

    if (!m_viewTransform.hasViewControls())
    {
        return imageFormatSummary(image);
    }

    if (m_viewTransform.view().model == ColorLayerModel::Mono)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    return tr("%1 %2-bit")
        .arg(m_viewTransform.viewText())
        .arg(image.depth());
}

QString ImageViewBackend::nativeImageFormatText() const
{
    return m_nativeSourceImage.has_value()
        ? graphicsImageFormatName(m_nativeSourceImage->pixelFormat)
        : QString();
}

ColorLayerModel ImageViewBackend::colorLayerModel() const
{
    return m_viewTransform.viewModel();
}

bool ImageViewBackend::hasColorLayerView() const
{
    return m_viewTransform.hasViewControls();
}

QString ImageViewBackend::imageFormatSummary(const QImage& image) const
{
    if (!m_sourcePixelText.isEmpty())
    {
        return m_sourcePixelText;
    }

    if (m_rangeHoverFrame != nullptr && m_rangeHoverFrame->isValid())
    {
        return tr("Range2D %1").arg(rangeChannelName());
    }

    QString colorFormat;
    switch (image.pixelFormat().colorModel())
    {
    case QPixelFormat::RGB:
        colorFormat = QStringLiteral("RGB");
        break;
    case QPixelFormat::BGR:
        colorFormat = QStringLiteral("BGR");
        break;
    case QPixelFormat::Indexed:
        colorFormat = QStringLiteral("Indexed");
        break;
    case QPixelFormat::Grayscale:
        colorFormat = QStringLiteral("Grayscale");
        break;
    case QPixelFormat::CMYK:
        colorFormat = QStringLiteral("CMYK");
        break;
    case QPixelFormat::HSL:
        colorFormat = QStringLiteral("HSL");
        break;
    case QPixelFormat::HSV:
        colorFormat = QStringLiteral("HSV");
        break;
    case QPixelFormat::YUV:
        colorFormat = QStringLiteral("YUV");
        break;
    case QPixelFormat::Alpha:
        colorFormat = QStringLiteral("Alpha");
        break;
    default:
        colorFormat = QStringLiteral("Unknown");
        break;
    }

    if (image.pixelFormat().colorModel() == QPixelFormat::Grayscale)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    if (image.format() == QImage::Format_Indexed8)
    {
        return tr("Mono %1-bit").arg(image.depth());
    }

    const int channelCount = image.pixelFormat().channelCount();
    if (channelCount > 0)
    {
        return tr("%1 %2-bit").arg(colorFormat).arg(image.depth());
    }

    return tr("%1").arg(colorFormat);
}

QString ImageViewBackend::rangeHoverText(const QPoint& pixel) const
{
    const QString channelName = rangeChannelName();
    const auto value = rangeChannelValueAt(pixel);
    if (!value.has_value())
    {
        return tr("X%1 Y%2 | %3 --")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName);
    }

    if (m_rangeHoverChannel == RangeFrameChannel::Range)
    {
        return tr("X%1 Y%2 | %3 %4 mm")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName)
            .arg(QString::number(*value, 'f', 3));
    }

    return tr("X%1 Y%2 | %3 %4")
        .arg(pixel.x())
        .arg(pixel.y())
        .arg(channelName)
        .arg(QString::number(*value, 'g', 6));
}

std::optional<float> ImageViewBackend::rangeChannelValueAt(const QPoint& pixel) const
{
    if (m_rangeHoverFrame == nullptr
        || !m_rangeHoverFrame->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= m_rangeHoverFrame->width
        || pixel.y() >= m_rangeHoverFrame->height)
    {
        return std::nullopt;
    }

    const std::size_t index = static_cast<std::size_t>(pixel.y()) * static_cast<std::size_t>(m_rangeHoverFrame->width)
                            + static_cast<std::size_t>(pixel.x());
    if (!m_rangeHoverFrame->validMask.empty() && m_rangeHoverFrame->validMask[index] == 0U)
    {
        return std::nullopt;
    }

    const std::vector<float>* values = nullptr;
    switch (m_rangeHoverChannel)
    {
    case RangeFrameChannel::Range:
        values = &m_rangeHoverFrame->zValues;
        break;
    case RangeFrameChannel::Intensity:
        values = &m_rangeHoverFrame->intensity;
        break;
    case RangeFrameChannel::Confidence:
        values = &m_rangeHoverFrame->confidence;
        break;
    }

    if (values == nullptr || values->empty() || index >= values->size() || !std::isfinite((*values)[index]))
    {
        return std::nullopt;
    }

    return (*values)[index];
}

QString ImageViewBackend::rangeChannelName() const
{
    switch (m_rangeHoverChannel)
    {
    case RangeFrameChannel::Range:
        return tr("Range");
    case RangeFrameChannel::Intensity:
        return tr("Intensity");
    case RangeFrameChannel::Confidence:
        return tr("Confidence");
    }

    return tr("Range");
}

bool ImageViewBackend::hasDisplayableImage() const
{
    return !m_widget->image().isNull();
}

QImage ImageViewBackend::analysisSourceImage() const
{
    return fullResolutionSourceImage();
}

qreal ImageViewBackend::zoomPercent() const noexcept
{
    return m_widget->zoomPercent();
}

ImageViewWidget* ImageViewBackend::widget() const noexcept
{
    return m_widget;
}

QAction* ImageViewBackend::actionZoomIn() const noexcept
{
    return m_widget->actionZoomIn();
}

QAction* ImageViewBackend::actionZoomOut() const noexcept
{
    return m_widget->actionZoomOut();
}

QAction* ImageViewBackend::actionOriginal() const noexcept
{
    return m_widget->actionOriginal();
}

QAction* ImageViewBackend::actionFit() const noexcept
{
    return m_widget->actionFit();
}

QImage ImageViewBackend::fullResolutionSourceImage() const
{
    if (m_nativeSourceImage.has_value() && m_nativeSourceImage->isValid())
    {
        return convertGraphicsImageToQImage(
            *m_nativeSourceImage,
            m_nativeFullResolutionBuffer,
            QSize());
    }

    return !m_viewTransform.sourceImage().isNull()
        ? m_viewTransform.sourceImage()
        : m_widget->image();
}

void ImageViewBackend::refreshImageView()
{
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    m_widget->setImage(m_viewTransform.displayImage(), m_displayLogicalSize);
}
