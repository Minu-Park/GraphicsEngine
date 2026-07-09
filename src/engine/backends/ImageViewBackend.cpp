#include "ImageViewBackend.h"

#include "graphics/image/ImageViewWidget.h"

#include <QDir>
#include <QDebug>
#include <QFileDialog>
#include <QByteArray>
#include <QMessageBox>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace
{
Q_LOGGING_CATEGORY(lcImageViewPerf, "graphicsengine.image.perf", QtWarningMsg)

constexpr int kOpenMpRowThreshold = 128;

struct ImageViewPerfAggregate
{
    QElapsedTimer window;
    int count = 0;
    qint64 totalConvertMs = 0;
    qint64 totalViewMs = 0;
    qint64 maxConvertMs = 0;
    qint64 maxViewMs = 0;
};

void recordImageViewPerf(
    const QString& formatText,
    const int width,
    const int height,
    const qint64 convertMs,
    const qint64 viewMs)
{
    static ImageViewPerfAggregate aggregate;
    if (!aggregate.window.isValid())
    {
        aggregate.window.start();
    }

    ++aggregate.count;
    aggregate.totalConvertMs += convertMs;
    aggregate.totalViewMs += viewMs;
    aggregate.maxConvertMs = std::max(aggregate.maxConvertMs, convertMs);
    aggregate.maxViewMs = std::max(aggregate.maxViewMs, viewMs);

    if (aggregate.window.elapsed() < 1000)
    {
        return;
    }

    const double samples = static_cast<double>(aggregate.count);
    qCDebug(lcImageViewPerf).noquote()
        << QStringLiteral(
               "format=%1 size=%2x%3 samples=%4 avgConvertMs=%5 avgViewMs=%6 maxConvertMs=%7 maxViewMs=%8")
               .arg(formatText)
               .arg(width)
               .arg(height)
               .arg(aggregate.count)
               .arg(aggregate.totalConvertMs / samples, 0, 'f', 2)
               .arg(aggregate.totalViewMs / samples, 0, 'f', 2)
               .arg(aggregate.maxConvertMs)
               .arg(aggregate.maxViewMs);

    aggregate = {};
    aggregate.window.start();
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

[[nodiscard]] bool supportsDesktopBgrTextureUpload()
{
    if (const QOpenGLContext* context = QOpenGLContext::globalShareContext())
    {
        return !context->isOpenGLES();
    }
    return QSurfaceFormat::defaultFormat().renderableType() != QSurfaceFormat::OpenGLES;
}

[[nodiscard]] int directBayerBitDepth(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerBG8:
        return 8;
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerBG10:
        return 10;
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerBG12:
        return 12;
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerBG14:
        return 14;
    case GraphicsImagePixelFormat::BayerGR16:
    case GraphicsImagePixelFormat::BayerRG16:
    case GraphicsImagePixelFormat::BayerGB16:
    case GraphicsImagePixelFormat::BayerBG16:
        return 16;
    default:
        return 0;
    }
}

[[nodiscard]] int directPackedMonoBitDepth(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::Mono10Packed:
        return 10;
    case GraphicsImagePixelFormat::Mono12Packed:
        return 12;
    case GraphicsImagePixelFormat::Mono14Packed:
        return 14;
    default:
        return 0;
    }
}

[[nodiscard]] int directPackedRgbBitDepth(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
    case GraphicsImagePixelFormat::BGR10Packed:
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::BGRA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return 10;
    case GraphicsImagePixelFormat::RGB12Packed:
    case GraphicsImagePixelFormat::BGR12Packed:
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::BGRA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return 12;
    case GraphicsImagePixelFormat::RGB14Packed:
    case GraphicsImagePixelFormat::BGR14Packed:
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::BGRA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return 14;
    default:
        return 0;
    }
}

[[nodiscard]] int directPackedRgbComponentCount(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
    case GraphicsImagePixelFormat::RGB12Packed:
    case GraphicsImagePixelFormat::RGB14Packed:
    case GraphicsImagePixelFormat::BGR10Packed:
    case GraphicsImagePixelFormat::BGR12Packed:
    case GraphicsImagePixelFormat::BGR14Packed:
        return 3;
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::BGRA10Packed:
    case GraphicsImagePixelFormat::BGRA12Packed:
    case GraphicsImagePixelFormat::BGRA14Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return 4;
    default:
        return 0;
    }
}

[[nodiscard]] bool isDirectPackedBgr(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::BGR10Packed:
    case GraphicsImagePixelFormat::BGR12Packed:
    case GraphicsImagePixelFormat::BGR14Packed:
    case GraphicsImagePixelFormat::BGRA10Packed:
    case GraphicsImagePixelFormat::BGRA12Packed:
    case GraphicsImagePixelFormat::BGRA14Packed:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] QString graphicsImagePixelFormatName(
    const GraphicsImagePixelFormat pixelFormat)
{
    switch (pixelFormat)
    {
    case GraphicsImagePixelFormat::Unknown: return QStringLiteral("Unknown");
    case GraphicsImagePixelFormat::Mono8: return QStringLiteral("Mono8");
    case GraphicsImagePixelFormat::Mono10Packed: return QStringLiteral("Mono10Packed");
    case GraphicsImagePixelFormat::Mono12Packed: return QStringLiteral("Mono12Packed");
    case GraphicsImagePixelFormat::Mono14Packed: return QStringLiteral("Mono14Packed");
    case GraphicsImagePixelFormat::Mono16: return QStringLiteral("Mono16");
    case GraphicsImagePixelFormat::Mono32: return QStringLiteral("Mono32");
    case GraphicsImagePixelFormat::Binary: return QStringLiteral("Binary");
    case GraphicsImagePixelFormat::RGB24: return QStringLiteral("RGB24");
    case GraphicsImagePixelFormat::BGR24: return QStringLiteral("BGR24");
    case GraphicsImagePixelFormat::YCbCr422_8: return QStringLiteral("YCbCr422_8");
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY: return QStringLiteral("YCbCr422_8_CbYCrY");
    case GraphicsImagePixelFormat::RGBA32: return QStringLiteral("RGBA32");
    case GraphicsImagePixelFormat::RGB30: return QStringLiteral("RGB30");
    case GraphicsImagePixelFormat::RGB48: return QStringLiteral("RGB48");
    case GraphicsImagePixelFormat::BGR48: return QStringLiteral("BGR48");
    case GraphicsImagePixelFormat::RGB10Packed: return QStringLiteral("RGB10Packed");
    case GraphicsImagePixelFormat::RGB12Packed: return QStringLiteral("RGB12Packed");
    case GraphicsImagePixelFormat::RGB14Packed: return QStringLiteral("RGB14Packed");
    case GraphicsImagePixelFormat::BGR10Packed: return QStringLiteral("BGR10Packed");
    case GraphicsImagePixelFormat::BGR12Packed: return QStringLiteral("BGR12Packed");
    case GraphicsImagePixelFormat::BGR14Packed: return QStringLiteral("BGR14Packed");
    case GraphicsImagePixelFormat::RGBA10Packed: return QStringLiteral("RGBA10Packed");
    case GraphicsImagePixelFormat::RGBA12Packed: return QStringLiteral("RGBA12Packed");
    case GraphicsImagePixelFormat::RGBA14Packed: return QStringLiteral("RGBA14Packed");
    case GraphicsImagePixelFormat::RGBA64: return QStringLiteral("RGBA64");
    case GraphicsImagePixelFormat::BGRA32: return QStringLiteral("BGRA32");
    case GraphicsImagePixelFormat::BGRA10Packed: return QStringLiteral("BGRA10Packed");
    case GraphicsImagePixelFormat::BGRA12Packed: return QStringLiteral("BGRA12Packed");
    case GraphicsImagePixelFormat::BGRA14Packed: return QStringLiteral("BGRA14Packed");
    case GraphicsImagePixelFormat::BGRA64: return QStringLiteral("BGRA64");
    case GraphicsImagePixelFormat::RGBX32: return QStringLiteral("RGBX32");
    case GraphicsImagePixelFormat::RGBX10Packed: return QStringLiteral("RGBX10Packed");
    case GraphicsImagePixelFormat::RGBX12Packed: return QStringLiteral("RGBX12Packed");
    case GraphicsImagePixelFormat::RGBX14Packed: return QStringLiteral("RGBX14Packed");
    case GraphicsImagePixelFormat::RGBX64: return QStringLiteral("RGBX64");
    case GraphicsImagePixelFormat::BayerGR8: return QStringLiteral("BayerGR8");
    case GraphicsImagePixelFormat::BayerGR10: return QStringLiteral("BayerGR10");
    case GraphicsImagePixelFormat::BayerGR12: return QStringLiteral("BayerGR12");
    case GraphicsImagePixelFormat::BayerGR14: return QStringLiteral("BayerGR14");
    case GraphicsImagePixelFormat::BayerGR16: return QStringLiteral("BayerGR16");
    case GraphicsImagePixelFormat::BayerRG8: return QStringLiteral("BayerRG8");
    case GraphicsImagePixelFormat::BayerRG10: return QStringLiteral("BayerRG10");
    case GraphicsImagePixelFormat::BayerRG12: return QStringLiteral("BayerRG12");
    case GraphicsImagePixelFormat::BayerRG14: return QStringLiteral("BayerRG14");
    case GraphicsImagePixelFormat::BayerRG16: return QStringLiteral("BayerRG16");
    case GraphicsImagePixelFormat::BayerGB8: return QStringLiteral("BayerGB8");
    case GraphicsImagePixelFormat::BayerGB10: return QStringLiteral("BayerGB10");
    case GraphicsImagePixelFormat::BayerGB12: return QStringLiteral("BayerGB12");
    case GraphicsImagePixelFormat::BayerGB14: return QStringLiteral("BayerGB14");
    case GraphicsImagePixelFormat::BayerGB16: return QStringLiteral("BayerGB16");
    case GraphicsImagePixelFormat::BayerBG8: return QStringLiteral("BayerBG8");
    case GraphicsImagePixelFormat::BayerBG10: return QStringLiteral("BayerBG10");
    case GraphicsImagePixelFormat::BayerBG12: return QStringLiteral("BayerBG12");
    case GraphicsImagePixelFormat::BayerBG14: return QStringLiteral("BayerBG14");
    case GraphicsImagePixelFormat::BayerBG16: return QStringLiteral("BayerBG16");
    case GraphicsImagePixelFormat::BiColorRGBG8: return QStringLiteral("BiColorRGBG8");
    case GraphicsImagePixelFormat::BiColorRGBG10: return QStringLiteral("BiColorRGBG10");
    case GraphicsImagePixelFormat::BiColorRGBG12: return QStringLiteral("BiColorRGBG12");
    case GraphicsImagePixelFormat::BiColorGRGB8: return QStringLiteral("BiColorGRGB8");
    case GraphicsImagePixelFormat::BiColorGRGB10: return QStringLiteral("BiColorGRGB10");
    case GraphicsImagePixelFormat::BiColorGRGB12: return QStringLiteral("BiColorGRGB12");
    case GraphicsImagePixelFormat::BiColorBGRG8: return QStringLiteral("BiColorBGRG8");
    case GraphicsImagePixelFormat::BiColorBGRG10: return QStringLiteral("BiColorBGRG10");
    case GraphicsImagePixelFormat::BiColorBGRG12: return QStringLiteral("BiColorBGRG12");
    case GraphicsImagePixelFormat::BiColorGBGR8: return QStringLiteral("BiColorGBGR8");
    case GraphicsImagePixelFormat::BiColorGBGR10: return QStringLiteral("BiColorGBGR10");
    case GraphicsImagePixelFormat::BiColorGBGR12: return QStringLiteral("BiColorGBGR12");
    case GraphicsImagePixelFormat::Raw: return QStringLiteral("Raw");
    case GraphicsImagePixelFormat::Jpeg: return QStringLiteral("Jpeg");
    }
    return QStringLiteral("Unknown");
}

[[nodiscard]] QString graphicsImageFormatSummary(const GraphicsImage& frame)
{
    QString text = graphicsImagePixelFormatName(frame.pixelFormat);
    if (frame.bitsPerPixel > 0 && !text.contains(QString::number(frame.bitsPerPixel)))
    {
        text += QStringLiteral(" %1bpp").arg(frame.bitsPerPixel);
    }
    return text;
}

void releaseGraphicsImageStorage(void* info)
{
    delete static_cast<std::shared_ptr<const std::uint8_t>*>(info);
}

struct NativeQImageViewSpec
{
    QImage::Format format = QImage::Format_Invalid;
    int bytesPerPixel = 0;
};

[[nodiscard]] std::optional<NativeQImageViewSpec> nativeQImageViewSpec(
    const GraphicsImagePixelFormat pixelFormat)
{
    switch (pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        return NativeQImageViewSpec{QImage::Format_Grayscale8, 1};
    case GraphicsImagePixelFormat::Mono16:
        return NativeQImageViewSpec{QImage::Format_Grayscale16, 2};
    case GraphicsImagePixelFormat::RGB24:
        return NativeQImageViewSpec{QImage::Format_RGB888, 3};
    case GraphicsImagePixelFormat::BGR24:
        return NativeQImageViewSpec{QImage::Format_BGR888, 3};
    case GraphicsImagePixelFormat::RGBA32:
        return NativeQImageViewSpec{QImage::Format_RGBA8888, 4};
    case GraphicsImagePixelFormat::RGBX32:
        return NativeQImageViewSpec{QImage::Format_RGBX8888, 4};
    case GraphicsImagePixelFormat::BGRA32:
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
        return NativeQImageViewSpec{QImage::Format_ARGB32, 4};
#else
        return std::nullopt;
#endif
    default:
        return std::nullopt;
    }
}

[[nodiscard]] QImage makeNativeQImageView(const GraphicsImage& frame)
{
    const std::optional<NativeQImageViewSpec> spec = nativeQImageViewSpec(frame.pixelFormat);
    if (!spec.has_value() || !hasReadableRows(frame) || !frame.storage)
    {
        return {};
    }
    if (spec->bytesPerPixel <= 0 || frame.stride < frame.width * spec->bytesPerPixel)
    {
        return {};
    }

    auto* storageLease = new std::shared_ptr<const std::uint8_t>(frame.storage);
    return QImage(
        frame.data(),
        frame.width,
        frame.height,
        frame.stride,
        spec->format,
        releaseGraphicsImageStorage,
        storageLease);
}

[[nodiscard]] QImage decodeJpegImage(const GraphicsImage& frame)
{
    if (!frame.isValid() || !frame.data() || frame.size == 0)
    {
        return {};
    }
    const auto byteCount = static_cast<int>(
        std::min<std::size_t>(frame.size, static_cast<std::size_t>((std::numeric_limits<int>::max)())));
    const QByteArray encoded =
        QByteArray::fromRawData(reinterpret_cast<const char*>(frame.data()), byteCount);
    return QImage::fromData(encoded, "JPG");
}

[[nodiscard]] QImage convertRawByteImage(const GraphicsImage& frame)
{
    if (!hasReadableRows(frame) || frame.stride < frame.width)
    {
        return {};
    }
    return QImage(
        frame.data(),
        frame.width,
        frame.height,
        frame.stride,
        QImage::Format_Grayscale8).copy();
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

[[nodiscard]] QRgb ycbcrToRgb32(const int y, const int cb, const int cr)
{
    const int cbOffset = cb - 128;
    const int crOffset = cr - 128;
    return qRgb(
        clampToByte(y + ((359 * crOffset + 128) >> 8)),
        clampToByte(y - ((88 * cbOffset + 183 * crOffset + 128) >> 8)),
        clampToByte(y + ((454 * cbOffset + 128) >> 8)));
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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

#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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

#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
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

[[nodiscard]] QImage convertGraphicsImageToQImage(const GraphicsImage& frame)
{
    if (!hasReadableRows(frame))
    {
        return {};
    }

    switch (frame.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        return QImage(
            frame.data(),
            frame.width,
            frame.height,
            frame.stride,
            QImage::Format_Grayscale8).copy();
    case GraphicsImagePixelFormat::Mono10Packed:
        return convertPackedMonoImage(frame, 10);
    case GraphicsImagePixelFormat::Mono12Packed:
        return convertPackedMonoImage(frame, 12);
    case GraphicsImagePixelFormat::Mono14Packed:
        return convertPackedMonoImage(frame, 14);
    case GraphicsImagePixelFormat::Mono16:
        return QImage(
            frame.data(),
            frame.width,
            frame.height,
            frame.stride,
            QImage::Format_Grayscale16).copy();
    case GraphicsImagePixelFormat::Mono32:
        return convertMono32Image(frame);
    case GraphicsImagePixelFormat::Binary:
        return convertBinaryImage(frame);
    case GraphicsImagePixelFormat::RGB24:
        return QImage(
            frame.data(),
            frame.width,
            frame.height,
            frame.stride,
            QImage::Format_RGB888).copy();
    case GraphicsImagePixelFormat::BGR24:
        return QImage(
            frame.data(),
            frame.width,
            frame.height,
            frame.stride,
            QImage::Format_BGR888).copy();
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
        QImage converted(frame.width, frame.height, QImage::Format_RGB32);
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#pragma omp parallel for if(frame.height >= kOpenMpRowThreshold)
#endif
        for (int y = 0; y < frame.height; ++y)
        {
            const auto* input =
                frame.data() + static_cast<std::size_t>(y) * frame.stride;
            auto* output = reinterpret_cast<QRgb*>(converted.scanLine(y));
            for (int x = 0; x < frame.width; x += 2)
            {
                const int y0 = cbFirst ? input[x * 2 + 1] : input[x * 2];
                const int cb = cbFirst ? input[x * 2] : input[x * 2 + 1];
                const int y1 = cbFirst ? input[x * 2 + 3] : input[x * 2 + 2];
                const int cr = cbFirst ? input[x * 2 + 2] : input[x * 2 + 3];
                output[x] = ycbcrToRgb32(y0, cb, cr);
                output[x + 1] = ycbcrToRgb32(y1, cb, cr);
            }
        }
        return converted;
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
    case GraphicsImagePixelFormat::Jpeg:
        return decodeJpegImage(frame);
    case GraphicsImagePixelFormat::Raw:
        return convertRawByteImage(frame);
    default:
        return {};
    }
}

[[nodiscard]] bool canUseNativeOpenGlDisplay(const GraphicsImage& image) noexcept
{
    if (!image.isValid() || image.width <= 0 || image.height <= 0)
    {
        return false;
    }

    switch (image.pixelFormat)
    {
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
        return (image.width & 1) == 0 && image.stride == image.width * 2;
    case GraphicsImagePixelFormat::Mono8:
        return image.stride == image.width;
    case GraphicsImagePixelFormat::Mono16:
        return image.stride == image.width * 2;
    case GraphicsImagePixelFormat::RGB24:
        return image.stride == image.width * 3;
    case GraphicsImagePixelFormat::BGR24:
        return supportsDesktopBgrTextureUpload() && image.stride == image.width * 3;
    case GraphicsImagePixelFormat::RGBA32:
    case GraphicsImagePixelFormat::RGBX32:
        return image.stride == image.width * 4;
    case GraphicsImagePixelFormat::BGRA32:
        return supportsDesktopBgrTextureUpload() && image.stride == image.width * 4;
    case GraphicsImagePixelFormat::RGB48:
        return image.stride == image.width * 6;
    case GraphicsImagePixelFormat::BGR48:
        return supportsDesktopBgrTextureUpload() && image.stride == image.width * 6;
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::RGBX64:
        return image.stride == image.width * 8;
    case GraphicsImagePixelFormat::BGRA64:
        return supportsDesktopBgrTextureUpload() && image.stride == image.width * 8;
    default:
        break;
    }
    const int packedMonoBitDepth = directPackedMonoBitDepth(image.pixelFormat);
    if (packedMonoBitDepth > 0)
    {
        return image.stride * 8 >= image.width * packedMonoBitDepth;
    }
    const int packedRgbBitDepth = directPackedRgbBitDepth(image.pixelFormat);
    const int packedRgbComponents = directPackedRgbComponentCount(image.pixelFormat);
    if (packedRgbBitDepth > 0 && packedRgbComponents > 0)
    {
        return image.stride * 8 >= image.width * packedRgbBitDepth * packedRgbComponents;
    }
    const int bayerBitDepth = directBayerBitDepth(image.pixelFormat);
    if (bayerBitDepth == 8)
    {
        return image.stride == image.width;
    }
    if (bayerBitDepth > 8 && bayerBitDepth < 16)
    {
        return image.stride * 8 >= image.width * bayerBitDepth;
    }
    if (bayerBitDepth == 16)
    {
        return image.stride == image.width * 2;
    }
    return false;
}

[[nodiscard]] QString nativeYuvHoverText(const GraphicsImage& image, const QPoint& pixel)
{
    if (!canUseNativeOpenGlDisplay(image)
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= image.width
        || pixel.y() >= image.height)
    {
        return {};
    }

    const bool cbFirst = image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
    const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const int pairOffset = (pixel.x() & ~1) * 2;
    const int y0 = cbFirst ? line[pairOffset + 1] : line[pairOffset];
    const int cb = cbFirst ? line[pairOffset] : line[pairOffset + 1];
    const int y1 = cbFirst ? line[pairOffset + 3] : line[pairOffset + 2];
    const int cr = cbFirst ? line[pairOffset + 2] : line[pairOffset + 3];
    const int y = (pixel.x() & 1) != 0 ? y1 : y0;
    return QStringLiteral("X%1 Y%2 | YCbCr %3 %4 %5")
        .arg(pixel.x())
        .arg(pixel.y())
        .arg(y)
        .arg(cb)
        .arg(cr);
}

[[nodiscard]] QString nativeDirectHoverText(const GraphicsImage& image, const QPoint& pixel)
{
    if (!canUseNativeOpenGlDisplay(image)
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= image.width
        || pixel.y() >= image.height)
    {
        return {};
    }

    const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const int packedMonoBitDepth = directPackedMonoBitDepth(image.pixelFormat);
    if (packedMonoBitDepth > 0)
    {
        const std::uint32_t value = readPackedBits(
            line,
            static_cast<std::size_t>(pixel.x()) * static_cast<std::size_t>(packedMonoBitDepth),
            packedMonoBitDepth);
        return QStringLiteral("X%1 Y%2 | Mono %3")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value);
    }
    const int packedRgbBitDepth = directPackedRgbBitDepth(image.pixelFormat);
    const int packedRgbComponents = directPackedRgbComponentCount(image.pixelFormat);
    if (packedRgbBitDepth > 0 && packedRgbComponents >= 3)
    {
        const std::size_t pixelBit =
            static_cast<std::size_t>(pixel.x())
            * static_cast<std::size_t>(packedRgbBitDepth)
            * static_cast<std::size_t>(packedRgbComponents);
        const std::uint32_t first = readPackedBits(line, pixelBit, packedRgbBitDepth);
        const std::uint32_t green = readPackedBits(line, pixelBit + packedRgbBitDepth, packedRgbBitDepth);
        const std::uint32_t third = readPackedBits(line, pixelBit + packedRgbBitDepth * 2U, packedRgbBitDepth);
        const std::uint32_t red = isDirectPackedBgr(image.pixelFormat) ? third : first;
        const std::uint32_t blue = isDirectPackedBgr(image.pixelFormat) ? first : third;
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(red)
            .arg(green)
            .arg(blue);
    }
    switch (image.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
        return QStringLiteral("X%1 Y%2 | Mono %3")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(line[pixel.x()]);
    case GraphicsImagePixelFormat::Mono16:
    {
        const auto* value = reinterpret_cast<const std::uint16_t*>(line + static_cast<std::size_t>(pixel.x()) * 2U);
        return QStringLiteral("X%1 Y%2 | Mono %3")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(*value);
    }
    case GraphicsImagePixelFormat::RGB24:
    {
        const auto* value = line + static_cast<std::size_t>(pixel.x()) * 3U;
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[0])
            .arg(value[1])
            .arg(value[2]);
    }
    case GraphicsImagePixelFormat::BGR24:
    {
        const auto* value = line + static_cast<std::size_t>(pixel.x()) * 3U;
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[2])
            .arg(value[1])
            .arg(value[0]);
    }
    case GraphicsImagePixelFormat::RGBA32:
    case GraphicsImagePixelFormat::RGBX32:
    {
        const auto* value = line + static_cast<std::size_t>(pixel.x()) * 4U;
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[0])
            .arg(value[1])
            .arg(value[2]);
    }
    case GraphicsImagePixelFormat::BGRA32:
    {
        const auto* value = line + static_cast<std::size_t>(pixel.x()) * 4U;
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[2])
            .arg(value[1])
            .arg(value[0]);
    }
    case GraphicsImagePixelFormat::RGB48:
    {
        const auto* value = reinterpret_cast<const std::uint16_t*>(line + static_cast<std::size_t>(pixel.x()) * 6U);
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[0])
            .arg(value[1])
            .arg(value[2]);
    }
    case GraphicsImagePixelFormat::BGR48:
    {
        const auto* value = reinterpret_cast<const std::uint16_t*>(line + static_cast<std::size_t>(pixel.x()) * 6U);
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[2])
            .arg(value[1])
            .arg(value[0]);
    }
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::RGBX64:
    {
        const auto* value = reinterpret_cast<const std::uint16_t*>(line + static_cast<std::size_t>(pixel.x()) * 8U);
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[0])
            .arg(value[1])
            .arg(value[2]);
    }
    case GraphicsImagePixelFormat::BGRA64:
    {
        const auto* value = reinterpret_cast<const std::uint16_t*>(line + static_cast<std::size_t>(pixel.x()) * 8U);
        return QStringLiteral("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value[2])
            .arg(value[1])
            .arg(value[0]);
    }
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
        return nativeYuvHoverText(image, pixel);
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerGR16:
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerRG16:
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerGB16:
    case GraphicsImagePixelFormat::BayerBG8:
    case GraphicsImagePixelFormat::BayerBG10:
    case GraphicsImagePixelFormat::BayerBG12:
    case GraphicsImagePixelFormat::BayerBG14:
    case GraphicsImagePixelFormat::BayerBG16:
    {
        const int bayerBitDepth = directBayerBitDepth(image.pixelFormat);
        const std::uint32_t value = bayerBitDepth == 8
            ? line[pixel.x()]
            : bayerBitDepth < 16
                ? readPackedBits(
                    line,
                    static_cast<std::size_t>(pixel.x()) * static_cast<std::size_t>(bayerBitDepth),
                    bayerBitDepth)
                : *reinterpret_cast<const std::uint16_t*>(
                    line + static_cast<std::size_t>(pixel.x()) * 2U);
        return QStringLiteral("X%1 Y%2 | Bayer %3")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(value);
    }
    default:
        break;
    }
    return QStringLiteral("X%1 Y%2").arg(pixel.x()).arg(pixel.y());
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
    m_renderPathText = image.isNull() ? QString() : tr("CPU");
    m_rangeHoverFrame = nullptr;
    m_nativeHoverImage = {};
    m_nativeHoverProviderActive = false;
    m_widget->setHoverTextProvider({});
    m_viewTransform.setSourceImage(image);
    m_widget->setPixelAspectRatio(1.0); // Normal images use 1:1 pixel aspect
    refreshImageView();
}

void ImageViewBackend::setImage(
    const GraphicsImage& image,
    const QString& sourcePixelText)
{
    m_sourcePixelText = sourcePixelText.isEmpty()
        ? graphicsImageFormatSummary(image)
        : sourcePixelText;
    m_rangeHoverFrame = nullptr;
    if (canUseNativeOpenGlDisplay(image))
    {
        m_renderPathText = tr("GPU");
        m_nativeHoverImage = image;
        QElapsedTimer profileTimer;
        if (lcImageViewPerf().isDebugEnabled())
        {
            profileTimer.start();
        }
        QImage zeroCopyFallback;
        if (image.pixelFormat == GraphicsImagePixelFormat::BGR24
            || image.pixelFormat == GraphicsImagePixelFormat::BGRA32)
        {
            zeroCopyFallback = makeNativeQImageView(image);
        }
        m_viewTransform.clear();
        m_widget->setPixelAspectRatio(1.0);
        m_widget->setHoverSourceImage(QImage());
        if (!m_nativeHoverProviderActive)
        {
            m_widget->setHoverTextProvider([this](const QPoint& pixel)
            {
                return nativeHoverText(pixel);
            });
            m_nativeHoverProviderActive = true;
        }
        m_widget->setImage(image, zeroCopyFallback);
        if (lcImageViewPerf().isDebugEnabled())
        {
            recordImageViewPerf(
                m_sourcePixelText,
                image.width,
                image.height,
                0,
                profileTimer.elapsed());
        }
        return;
    }

    QElapsedTimer profileTimer;
    if (lcImageViewPerf().isDebugEnabled())
    {
        profileTimer.start();
    }
    QImage viewImage = makeNativeQImageView(image);
    if (viewImage.isNull())
    {
        viewImage = convertGraphicsImageToQImage(image);
        m_renderPathText = viewImage.isNull() ? QString() : tr("CPU");
    }
    else
    {
        m_renderPathText = tr("CPU");
    }
    const qint64 convertMs = profileTimer.isValid() ? profileTimer.elapsed() : 0;
    if (profileTimer.isValid())
    {
        profileTimer.restart();
    }
    m_viewTransform.setSourceImage(viewImage);
    m_nativeHoverImage = {};
    m_nativeHoverProviderActive = false;
    m_widget->setHoverTextProvider({});
    m_widget->setPixelAspectRatio(1.0);
    refreshImageView();
    if (lcImageViewPerf().isDebugEnabled())
    {
        recordImageViewPerf(
            m_sourcePixelText,
            image.width,
            image.height,
            convertMs,
            profileTimer.elapsed());
    }
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    m_sourcePixelText.clear();
    m_renderPathText.clear();
    m_viewTransform.clear();
    if (!frame.isValid())
    {
        m_rangeHoverFrame = nullptr;
        m_nativeHoverImage = {};
        m_nativeHoverProviderActive = false;
        m_widget->setHoverTextProvider({});
        m_widget->setHoverSourceImage(QImage());
        m_widget->setImage(QImage());
        return;
    }

    m_rangeHoverFrame = &frame;
    m_rangeHoverChannel = channel;
    m_nativeHoverImage = {};
    m_nativeHoverProviderActive = false;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return rangeHoverText(pixel);
    });

    // Apply physical aspect ratio (yScale / xScale)
    const qreal aspect = (frame.xScaleMm > 0.0) ? (frame.yScaleMm / frame.xScaleMm) : 1.0;
    m_widget->setPixelAspectRatio(aspect);

    const QImage rangeImage = m_rangeImageConverter.convert(frame, channel, m_rangeDisplayOptions);
    m_renderPathText = rangeImage.isNull() ? QString() : tr("CPU");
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
    m_renderPathText.clear();
    m_rangeHoverFrame = nullptr;
    m_nativeHoverImage = {};
    m_nativeHoverProviderActive = false;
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
        const QSize displaySize = m_widget->displaySize();
        if (displaySize.isValid() && !displaySize.isEmpty())
        {
            return tr("%1x%2")
                .arg(displaySize.width())
                .arg(displaySize.height());
        }
        return tr("No 2D frame");
    }

    return tr("%1x%2")
        .arg(image.width())
        .arg(image.height());
}

QString ImageViewBackend::renderPathText() const
{
    return hasDisplayableImage() ? m_renderPathText : QString();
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
        if (!m_sourcePixelText.isEmpty())
        {
            return m_sourcePixelText;
        }
        return m_viewTransform.viewText();
    }

    if (!m_sourcePixelText.isEmpty())
    {
        return m_sourcePixelText;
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

QString ImageViewBackend::nativeHoverText(const QPoint& pixel) const
{
    return nativeDirectHoverText(m_nativeHoverImage, pixel);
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
    const QSize displaySize = m_widget->displaySize();
    return displaySize.isValid() && !displaySize.isEmpty();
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
