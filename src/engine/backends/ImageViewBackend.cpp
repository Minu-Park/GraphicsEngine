#include "ImageViewBackend.h"

#include "graphics/image/ImageViewWidget.h"

#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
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
    std::uint32_t value = 0;
    for (int bit = 0; bit < bitCount; ++bit)
    {
        const std::size_t sourceBit = bitOffset + static_cast<std::size_t>(bit);
        if ((data[sourceBit / 8U] & (1U << (sourceBit % 8U))) != 0U)
        {
            value |= 1U << bit;
        }
    }
    return value;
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
    const int bitCount)
{
    if (bitCount == 8)
    {
        return line[index];
    }
    if (bitCount == 16)
    {
        return readLittleEndian16(line + static_cast<std::size_t>(index) * 2U);
    }
    return readPackedBits(
        line,
        static_cast<std::size_t>(index) * static_cast<std::size_t>(bitCount),
        bitCount);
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

void ensureRgbBuffer(QImage& buffer, const QSize size)
{
    if (buffer.size() == size && buffer.format() == QImage::Format_RGB888)
    {
        return;
    }

    buffer = QImage(size, QImage::Format_RGB888);
}

void writeYcbcrPixel(uchar* destination, const int y, const int cb, const int cr)
{
    const int cbOffset = cb - 128;
    const int crOffset = cr - 128;
    destination[0] = clampToByte(y + ((359 * crOffset + 128) >> 8));
    destination[1] =
        clampToByte(y - ((88 * cbOffset + 183 * crOffset + 128) >> 8));
    destination[2] = clampToByte(y + ((454 * cbOffset + 128) >> 8));
}

[[nodiscard]] QImage convertPackedMonoImage(
    const GraphicsImage& frame,
    const int componentBits)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_Grayscale8);
    for (int y = 0; y < frame.height; ++y)
    {
        const auto* input =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            output[x] = scaleToByte(
                readPackedBits(
                    input,
                    static_cast<std::size_t>(x) * static_cast<std::size_t>(componentBits),
                    componentBits),
                componentBits);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertMono32Image(const GraphicsImage& frame)
{
    if (frame.stride < frame.width * 4)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_Grayscale8);
    for (int y = 0; y < frame.height; ++y)
    {
        const auto* input =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            const auto* pixel = input + static_cast<std::size_t>(x) * 4U;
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

[[nodiscard]] QImage convertBinaryImage(const GraphicsImage& frame)
{
    if (frame.stride * 8 < frame.width)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_Grayscale8);
    for (int y = 0; y < frame.height; ++y)
    {
        const auto* input =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            output[x] = readPackedBits(input, static_cast<std::size_t>(x), 1) != 0U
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
    const int componentCount)
{
    if (frame.stride * 8 < frame.width * componentBits * componentCount)
    {
        return {};
    }
    QImage converted(frame.width, frame.height, QImage::Format_RGB888);
    for (int y = 0; y < frame.height; ++y)
    {
        const auto* input =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t pixelBit =
                static_cast<std::size_t>(x)
                * static_cast<std::size_t>(componentBits)
                * static_cast<std::size_t>(componentCount);
            const auto first = readPackedBits(input, pixelBit, componentBits);
            const auto g = readPackedBits(input, pixelBit + componentBits, componentBits);
            const auto third = readPackedBits(input, pixelBit + componentBits * 2U, componentBits);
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
    const int componentCount)
{
    const int bytesPerComponent = componentBits / 8;
    const int bytesPerPixel = bytesPerComponent * componentCount;
    if (bytesPerComponent <= 0 || frame.stride < frame.width * bytesPerPixel)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_RGB888);
    for (int y = 0; y < frame.height; ++y)
    {
        const auto* input =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            const auto* pixel =
                input + static_cast<std::size_t>(x) * bytesPerPixel;
            const auto first = readComponent(pixel, 0, componentBits);
            const auto green = readComponent(pixel, 1, componentBits);
            const auto third = readComponent(pixel, 2, componentBits);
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
    const int componentBits)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_RGB888);
    const auto sample = [&](const int x, const int y) -> uchar
    {
        const int cx = clampedCoordinate(x, frame.width);
        const int cy = clampedCoordinate(y, frame.height);
        const auto* line =
            frame.data() + static_cast<std::size_t>(cy) * frame.stride;
        return scaleToByte(readComponent(line, cx, componentBits), componentBits);
    };
    const auto writePixel = [&](const int x, const int y, const uchar red, const uchar green, const uchar blue)
    {
        if (x >= frame.width || y >= frame.height)
        {
            return;
        }
        auto* pixel = converted.scanLine(y) + x * 3;
        pixel[0] = red;
        pixel[1] = green;
        pixel[2] = blue;
    };

    for (int y = 0; y < frame.height; y += 2)
    {
        for (int x = 0; x < frame.width; x += 2)
        {
            const uchar topLeft = sample(x, y);
            const uchar topRight = sample(x + 1, y);
            const uchar bottomLeft = sample(x, y + 1);
            const uchar bottomRight = sample(x + 1, y + 1);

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

            writePixel(x, y, red, green, blue);
            writePixel(x + 1, y, red, green, blue);
            writePixel(x, y + 1, red, green, blue);
            writePixel(x + 1, y + 1, red, green, blue);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertBiColorImage(
    const GraphicsImage& frame,
    const BiColorPattern pattern,
    const int componentBits)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    QImage converted(frame.width, frame.height, QImage::Format_RGB888);
    const auto sample = [&](const int x, const int y) -> uchar
    {
        const int cx = clampedCoordinate(x, frame.width);
        const int cy = clampedCoordinate(y, frame.height);
        const auto* line =
            frame.data() + static_cast<std::size_t>(cy) * frame.stride;
        return scaleToByte(readComponent(line, cx, componentBits), componentBits);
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

    for (int y = 0; y < frame.height; ++y)
    {
        auto* output = converted.scanLine(y);
        for (int x = 0; x < frame.width; ++x)
        {
            const BayerChannel channel = biColorChannelAt(pattern, x, y);
            output[x * 3] = channel == BayerChannel::Red
                ? sample(x, y)
                : averageChannel(x, y, BayerChannel::Red);
            output[x * 3 + 1] = channel == BayerChannel::Green
                ? sample(x, y)
                : averageChannel(x, y, BayerChannel::Green);
            output[x * 3 + 2] = channel == BayerChannel::Blue
                ? sample(x, y)
                : averageChannel(x, y, BayerChannel::Blue);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer)
{
    if (!hasReadableRows(frame))
    {
        return {};
    }

    switch (frame.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        return makeImageView(frame, QImage::Format_Grayscale8, 1U);
    case GraphicsImagePixelFormat::Mono10Packed:
        return convertPackedMonoImage(frame, 10);
    case GraphicsImagePixelFormat::Mono12Packed:
        return convertPackedMonoImage(frame, 12);
    case GraphicsImagePixelFormat::Mono14Packed:
        return convertPackedMonoImage(frame, 14);
    case GraphicsImagePixelFormat::Mono16:
        return makeImageView(frame, QImage::Format_Grayscale16, 2U);
    case GraphicsImagePixelFormat::Mono32:
        return convertMono32Image(frame);
    case GraphicsImagePixelFormat::Binary:
        return convertBinaryImage(frame);
    case GraphicsImagePixelFormat::RGB24:
        return makeImageView(frame, QImage::Format_RGB888, 3U);
    case GraphicsImagePixelFormat::BGR24:
        return makeImageView(frame, QImage::Format_BGR888, 3U);
    case GraphicsImagePixelFormat::RGBA32:
        return convertInterleavedRgbImage(frame, 8, false, 4);
    case GraphicsImagePixelFormat::BGRA32:
        return convertInterleavedRgbImage(frame, 8, true, 4);
    case GraphicsImagePixelFormat::RGBX32:
        return convertInterleavedRgbImage(frame, 8, false, 4);
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
        return convertPackedRgbImage(frame, 10, false, 3);
    case GraphicsImagePixelFormat::RGB12Packed:
        return convertPackedRgbImage(frame, 12, false, 3);
    case GraphicsImagePixelFormat::RGB14Packed:
        return convertPackedRgbImage(frame, 14, false, 3);
    case GraphicsImagePixelFormat::BGR10Packed:
        return convertPackedRgbImage(frame, 10, true, 3);
    case GraphicsImagePixelFormat::BGR12Packed:
        return convertPackedRgbImage(frame, 12, true, 3);
    case GraphicsImagePixelFormat::BGR14Packed:
        return convertPackedRgbImage(frame, 14, true, 3);
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return convertPackedRgbImage(frame, 10, false, 4);
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return convertPackedRgbImage(frame, 12, false, 4);
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return convertPackedRgbImage(frame, 14, false, 4);
    case GraphicsImagePixelFormat::BGRA10Packed:
        return convertPackedRgbImage(frame, 10, true, 4);
    case GraphicsImagePixelFormat::BGRA12Packed:
        return convertPackedRgbImage(frame, 12, true, 4);
    case GraphicsImagePixelFormat::BGRA14Packed:
        return convertPackedRgbImage(frame, 14, true, 4);
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
    {
        if ((frame.width & 1) != 0 || frame.stride < frame.width * 2)
        {
            return {};
        }
        const bool cbFirst =
            frame.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
        ensureRgbBuffer(conversionBuffer, QSize(frame.width, frame.height));
        if (conversionBuffer.isNull())
        {
            return {};
        }

        // QImage may detach when obtaining writable data. Complete that work on
        // the caller thread before workers write independent output rows.
        uchar* const outputBase = conversionBuffer.bits();
        const qsizetype outputStride = conversionBuffer.bytesPerLine();
        if (outputBase == nullptr || outputStride < frame.width * 3)
        {
            return {};
        }

#pragma omp parallel for schedule(static)
        for (int y = 0; y < frame.height; ++y)
        {
            const auto* input =
                frame.data() + static_cast<std::size_t>(y) * frame.stride;
            auto* output = outputBase + static_cast<qsizetype>(y) * outputStride;
            for (int x = 0; x < frame.width; x += 2)
            {
                const int y0 = cbFirst ? input[x * 2 + 1] : input[x * 2];
                const int cb = cbFirst ? input[x * 2] : input[x * 2 + 1];
                const int y1 = cbFirst ? input[x * 2 + 3] : input[x * 2 + 2];
                const int cr = cbFirst ? input[x * 2 + 2] : input[x * 2 + 3];
                writeYcbcrPixel(output + x * 3, y0, cb, cr);
                writeYcbcrPixel(output + (x + 1) * 3, y1, cb, cr);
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
        return convertInterleavedRgbImage(frame, 16, bgr, components);
    }
    case GraphicsImagePixelFormat::BayerGR8:
        return convertBayerImage(frame, BayerPattern::GR, 8);
    case GraphicsImagePixelFormat::BayerGR10:
        return convertBayerImage(frame, BayerPattern::GR, 10);
    case GraphicsImagePixelFormat::BayerGR12:
        return convertBayerImage(frame, BayerPattern::GR, 12);
    case GraphicsImagePixelFormat::BayerGR14:
        return convertBayerImage(frame, BayerPattern::GR, 14);
    case GraphicsImagePixelFormat::BayerGR16:
        return convertBayerImage(frame, BayerPattern::GR, 16);
    case GraphicsImagePixelFormat::BayerRG8:
        return convertBayerImage(frame, BayerPattern::RG, 8);
    case GraphicsImagePixelFormat::BayerRG10:
        return convertBayerImage(frame, BayerPattern::RG, 10);
    case GraphicsImagePixelFormat::BayerRG12:
        return convertBayerImage(frame, BayerPattern::RG, 12);
    case GraphicsImagePixelFormat::BayerRG14:
        return convertBayerImage(frame, BayerPattern::RG, 14);
    case GraphicsImagePixelFormat::BayerRG16:
        return convertBayerImage(frame, BayerPattern::RG, 16);
    case GraphicsImagePixelFormat::BayerGB8:
        return convertBayerImage(frame, BayerPattern::GB, 8);
    case GraphicsImagePixelFormat::BayerGB10:
        return convertBayerImage(frame, BayerPattern::GB, 10);
    case GraphicsImagePixelFormat::BayerGB12:
        return convertBayerImage(frame, BayerPattern::GB, 12);
    case GraphicsImagePixelFormat::BayerGB14:
        return convertBayerImage(frame, BayerPattern::GB, 14);
    case GraphicsImagePixelFormat::BayerGB16:
        return convertBayerImage(frame, BayerPattern::GB, 16);
    case GraphicsImagePixelFormat::BayerBG8:
        return convertBayerImage(frame, BayerPattern::BG, 8);
    case GraphicsImagePixelFormat::BayerBG10:
        return convertBayerImage(frame, BayerPattern::BG, 10);
    case GraphicsImagePixelFormat::BayerBG12:
        return convertBayerImage(frame, BayerPattern::BG, 12);
    case GraphicsImagePixelFormat::BayerBG14:
        return convertBayerImage(frame, BayerPattern::BG, 14);
    case GraphicsImagePixelFormat::BayerBG16:
        return convertBayerImage(frame, BayerPattern::BG, 16);
    case GraphicsImagePixelFormat::BiColorRGBG8:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 8);
    case GraphicsImagePixelFormat::BiColorRGBG10:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 10);
    case GraphicsImagePixelFormat::BiColorRGBG12:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 12);
    case GraphicsImagePixelFormat::BiColorGRGB8:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 8);
    case GraphicsImagePixelFormat::BiColorGRGB10:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 10);
    case GraphicsImagePixelFormat::BiColorGRGB12:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 12);
    case GraphicsImagePixelFormat::BiColorBGRG8:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 8);
    case GraphicsImagePixelFormat::BiColorBGRG10:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 10);
    case GraphicsImagePixelFormat::BiColorBGRG12:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 12);
    case GraphicsImagePixelFormat::BiColorGBGR8:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 8);
    case GraphicsImagePixelFormat::BiColorGBGR10:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 10);
    case GraphicsImagePixelFormat::BiColorGBGR12:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 12);
    default:
        return {};
    }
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
    m_viewTransform.setSourceImage(image);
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
    m_viewTransform.setSourceImage(
        convertGraphicsImageToQImage(image, m_nativeConversionBuffer));
    m_widget->setPixelAspectRatio(1.0);
    refreshImageView();
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    m_sourcePixelText.clear();
    m_viewTransform.clear();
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
    const QImage& image = !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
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

    return tr("%1x%2")
        .arg(image.width())
        .arg(image.height());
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
    return !m_viewTransform.sourceImage().isNull() ? m_viewTransform.sourceImage() : m_widget->image();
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

void ImageViewBackend::refreshImageView()
{
    m_rangeHoverFrame = nullptr;
    m_widget->setHoverTextProvider({});
    m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    m_widget->setImage(m_viewTransform.displayImage());
}
