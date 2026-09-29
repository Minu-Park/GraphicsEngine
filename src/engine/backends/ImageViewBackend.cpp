#include "ImageViewBackend.h"

#include "engine/color/ColorLayerCatalog.h"
#include "graphics/image/ImageViewWidget.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsSaveFormatPlan.h"

#include <QDir>
#include <QFileDialog>
#include <QSize>
#include <QThread>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace
{
constexpr std::size_t kLightweightOpenMpPixelThreshold = 1024U * 1024U;
constexpr std::size_t kStandardOpenMpPixelThreshold = 512U * 1024U;
constexpr std::size_t kExpensiveOpenMpPixelThreshold = 256U * 1024U;
constexpr int kNativeTileConcurrentJobs = 1;
constexpr int kNativeTileOpenMpThreadLimit = 0;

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

[[nodiscard]] int conversionWorkerThreadCount(const int requestedLimit) noexcept
{
    return requestedLimit > 0
        ? requestedLimit
        : std::max(1, QThread::idealThreadCount());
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

/**
 * @brief Returns the mono code width that selects the 16-bit Mono window.
 * @note Only formats decoded into a Grayscale16 container may carry a declared
 *       width above 8 bits. Mono8, Mono32, and Binary decode to Grayscale8, so
 *       their declared width is reported as metadata only and never drives the
 *       16-bit window reader.
 */
[[nodiscard]] quint8 declaredMonoSourceBitsFor(const GraphicsImage& image) noexcept
{
    const bool sixteenBitContainer =
        image.pixelFormat == GraphicsImagePixelFormat::Mono10Packed
        || image.pixelFormat == GraphicsImagePixelFormat::Mono12Packed
        || image.pixelFormat == GraphicsImagePixelFormat::Mono14Packed
        || image.pixelFormat == GraphicsImagePixelFormat::Mono16;
    if (sixteenBitContainer
        && image.declaredMonoSourceBits > 0U
        && image.declaredMonoSourceBits <= 16U)
    {
        return image.declaredMonoSourceBits;
    }

    switch (image.pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono10Packed:
        return 10U;
    case GraphicsImagePixelFormat::Mono12Packed:
        return 12U;
    case GraphicsImagePixelFormat::Mono14Packed:
        return 14U;
    case GraphicsImagePixelFormat::Mono16:
        return 16U;
    default:
        return 0U;
    }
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
    // GraphicsImage owns the single format-aware, overflow-safe storage and
    // row-layout contract. Keep this local name for the conversion call sites.
    return frame.isValid();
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

constexpr quint8 kRgbChannelMask = 0x07;

[[nodiscard]] quint8 rgbWriteMask(const ImageColorView& view) noexcept
{
    if (view.model != ColorLayerModel::RGB)
    {
        return kRgbChannelMask;
    }

    const quint8 mask = static_cast<quint8>(view.mask & kRgbChannelMask);
    return mask == 0U ? kRgbChannelMask : mask;
}

inline void writeRgb888(
    uchar* pixel,
    const uchar red,
    const uchar green,
    const uchar blue,
    const quint8 rgbMask) noexcept
{
    pixel[0] = (rgbMask & 0x01U) != 0U ? red : static_cast<uchar>(0);
    pixel[1] = (rgbMask & 0x02U) != 0U ? green : static_cast<uchar>(0);
    pixel[2] = (rgbMask & 0x04U) != 0U ? blue : static_cast<uchar>(0);
}

inline void writeYcbcrPixel(
    uchar* destination,
    const int y,
    const int cb,
    const int cr,
    const YcbcrLookup& lookup,
    const quint8 rgbMask = kRgbChannelMask)
{
    const uchar red = clampToByte(y + lookup.redFromCr[cr]);
    const uchar green = clampToByte(
        y - ((lookup.greenFromCb[cb] + lookup.greenFromCr[cr] + 128) >> 8));
    const uchar blue = clampToByte(y + lookup.blueFromCb[cb]);
    writeRgb888(destination, red, green, blue, rgbMask);
    destination[3] = 255;
}

[[nodiscard]] QImage convertPackedMonoImage(
    const GraphicsImage& frame,
    const int componentBits,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0)
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale16);
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = reinterpret_cast<quint16*>(converted.scanLine(y));
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            output[x] = static_cast<quint16>(readComponent(
                input,
                sourceX,
                componentBits,
                frame.bitAlignment,
                wordAligned));
        }
    }
    return converted;
}

[[nodiscard]] QImage convertMono32Image(
    const GraphicsImage& frame,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0)
{
    if (frame.stride < frame.width * 4)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale8);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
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
    const QSize& presentationSize,
    const int maxWorkerThreads = 0)
{
    if (frame.stride * 8 < frame.width)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_Grayscale8);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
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
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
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
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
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
            writeRgb888(
                output + x * 3,
                scaleToByte(r, componentBits),
                scaleToByte(g, componentBits),
                scaleToByte(b, componentBits),
                rgbMask);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertInterleavedRgbImage(
    const GraphicsImage& frame,
    const int componentBits,
    const bool bgrOrder,
    const int componentCount,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
{
    const int bytesPerComponent = componentBits / 8;
    const int bytesPerPixel = bytesPerComponent * componentCount;
    if (bytesPerComponent <= 0 || frame.stride < frame.width * bytesPerPixel)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, QImage::Format_RGB888);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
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
            writeRgb888(
                output + x * 3,
                scaleToByte(red, componentBits),
                scaleToByte(green, componentBits),
                scaleToByte(blue, componentBits),
                rgbMask);
        }
    }
    return converted;
}

/**
 * CFA color at a sample. The pattern names the top-left 2x2 cell (GR means
 * G at (0,0) and R at (1,0)); coordinates are relative to that cell phase.
 */
[[nodiscard]] BayerChannel bayerChannelAt(const BayerPattern pattern, const int x, const int y) noexcept
{
    const bool oddX = (x & 1) != 0;
    const bool oddY = (y & 1) != 0;
    const bool green = oddX != oddY
        ? (pattern == BayerPattern::RG || pattern == BayerPattern::BG)
        : (pattern == BayerPattern::GR || pattern == BayerPattern::GB);
    if (green)
    {
        return BayerChannel::Green;
    }
    // A non-green sample is red on the red row of the pattern.
    const bool redRow = (pattern == BayerPattern::GR || pattern == BayerPattern::RG) != oddY;
    return redRow ? BayerChannel::Red : BayerChannel::Blue;
}

[[nodiscard]] std::optional<BayerPattern> bayerPatternFor(const GraphicsImagePixelFormat format) noexcept
{
    switch (format)
    {
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerGR16:
        return BayerPattern::GR;
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerRG16:
        return BayerPattern::RG;
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerGB16:
        return BayerPattern::GB;
    case GraphicsImagePixelFormat::BayerBG8:
    case GraphicsImagePixelFormat::BayerBG10:
    case GraphicsImagePixelFormat::BayerBG12:
    case GraphicsImagePixelFormat::BayerBG14:
    case GraphicsImagePixelFormat::BayerBG16:
        return BayerPattern::BG;
    default:
        return std::nullopt;
    }
}

/**
 * Demosaics Bayer data into RGB888.
 *
 * @param region Source samples shown by the output, in frame coordinates; an
 *        invalid rect means the whole frame. Samples around the region may be
 *        read as interpolation neighbors, so a tile crop can carry a margin.
 *
 * At a presentation scale of at least 0.5 every output pixel is interpolated
 * per CFA phase (bilinear: each missing color is the mean of its nearest
 * same-color samples in the 3x3 neighborhood). Frame edges, including odd
 * widths and heights, average only the neighbors that exist, so a missing
 * color is never taken from another channel. Downsampled views keep the
 * cheaper 2x2 cell demosaic (D5).
 */
[[nodiscard]] QImage convertBayerImage(
    const GraphicsImage& frame,
    const BayerPattern pattern,
    const int componentBits,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask,
    QRect region = QRect())
{
    if (frame.stride * 8 < frame.width * componentBits)
    {
        return {};
    }

    const QRect frameRect(0, 0, frame.width, frame.height);
    region = region.isValid() ? region.intersected(frameRect) : frameRect;
    if (!region.isValid())
    {
        return {};
    }
    const QSize conversionSize = presentationSize.isValid()
        ? presentationSize
        : region.size();
    QImage converted(conversionSize, QImage::Format_RGB888);
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
    const auto raw = [&](const int x, const int y) -> std::uint32_t
    {
        const auto* line =
            frame.data() + static_cast<std::size_t>(y) * frame.stride;
        return readComponent(line, x, componentBits, frame.bitAlignment, wordAligned);
    };
    const auto sample = [&](const int x, const int y) -> uchar
    {
        return scaleToByte(
            raw(clampedCoordinate(x, frame.width), clampedCoordinate(y, frame.height)),
            componentBits);
    };
    const auto sourceXFor = [&](const int x)
    {
        return region.x() + std::min(
            region.width() - 1,
            static_cast<int>(static_cast<qint64>(x) * region.width() / conversionSize.width()));
    };
    const auto sourceYFor = [&](const int y)
    {
        return region.y() + std::min(
            region.height() - 1,
            static_cast<int>(static_cast<qint64>(y) * region.height() / conversionSize.height()));
    };

    const bool interpolate = conversionSize.width() * 2 >= region.width()
        && conversionSize.height() * 2 >= region.height();
    if (interpolate)
    {
        // Mean of the same-color samples in the 3x3 neighborhood that lie
        // inside the frame. Inside the frame this is bilinear demosaicing.
        const auto neighborMean = [&](const int x, const int y, const BayerChannel wanted) -> uchar
        {
            std::uint32_t total = 0U;
            std::uint32_t count = 0U;
            for (int dy = -1; dy <= 1; ++dy)
            {
                const int ny = y + dy;
                if (ny < 0 || ny >= frame.height)
                {
                    continue;
                }
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const int nx = x + dx;
                    if (nx < 0 || nx >= frame.width || bayerChannelAt(pattern, nx, ny) != wanted)
                    {
                        continue;
                    }
                    total += raw(nx, ny);
                    ++count;
                }
            }
            // Only a 1-pixel frame lacks a color entirely; show black then.
            return count > 0U
                ? scaleToByte((total + count / 2U) / count, componentBits)
                : static_cast<uchar>(0);
        };

        const auto read = [&](const std::uint8_t* line, const int x) -> std::uint32_t
        {
            return readComponent(line, x, componentBits, frame.bitAlignment, wordAligned);
        };
        const auto mean2 = [](const std::uint32_t a, const std::uint32_t b) { return (a + b + 1U) / 2U; };
        const auto mean4 = [](const std::uint32_t a, const std::uint32_t b, const std::uint32_t c, const std::uint32_t d)
        {
            return (a + b + c + d + 2U) / 4U;
        };

#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
        for (int y = 0; y < conversionSize.height(); ++y)
        {
            auto* output = converted.scanLine(y);
            const int sourceY = sourceYFor(y);
            const bool interiorRow = sourceY > 0 && sourceY + 1 < frame.height;
            const std::uint8_t* const centerLine = frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
            const std::uint8_t* const upLine = interiorRow ? centerLine - frame.stride : nullptr;
            const std::uint8_t* const downLine = interiorRow ? centerLine + frame.stride : nullptr;
            for (int x = 0; x < conversionSize.width(); ++x)
            {
                const int sourceX = sourceXFor(x);
                const BayerChannel own = bayerChannelAt(pattern, sourceX, sourceY);
                std::uint32_t red = 0U;
                std::uint32_t green = 0U;
                std::uint32_t blue = 0U;
                if (interiorRow && sourceX > 0 && sourceX + 1 < frame.width)
                {
                    // Interior: the neighbors of each CFA phase are fixed, so
                    // the same-color means need no per-neighbor channel test.
                    const std::uint32_t center = read(centerLine, sourceX);
                    const std::uint32_t left = read(centerLine, sourceX - 1);
                    const std::uint32_t right = read(centerLine, sourceX + 1);
                    const std::uint32_t up = read(upLine, sourceX);
                    const std::uint32_t down = read(downLine, sourceX);
                    if (own == BayerChannel::Green)
                    {
                        // Horizontal neighbors carry this row's non-green color.
                        const bool redRow = bayerChannelAt(pattern, sourceX + 1, sourceY) == BayerChannel::Red;
                        green = center;
                        red = redRow ? mean2(left, right) : mean2(up, down);
                        blue = redRow ? mean2(up, down) : mean2(left, right);
                    }
                    else
                    {
                        const std::uint32_t diagonal = mean4(
                            read(upLine, sourceX - 1), read(upLine, sourceX + 1),
                            read(downLine, sourceX - 1), read(downLine, sourceX + 1));
                        green = mean4(left, right, up, down);
                        red = own == BayerChannel::Red ? center : diagonal;
                        blue = own == BayerChannel::Blue ? center : diagonal;
                    }
                    writeRgb888(
                        output + x * 3,
                        scaleToByte(red, componentBits),
                        scaleToByte(green, componentBits),
                        scaleToByte(blue, componentBits),
                        rgbMask);
                    continue;
                }

                const auto channelValue = [&](const BayerChannel wanted, const quint8 bit) -> uchar
                {
                    if ((rgbMask & bit) == 0U)
                    {
                        return 0;
                    }
                    return own == wanted
                        ? scaleToByte(raw(sourceX, sourceY), componentBits)
                        : neighborMean(sourceX, sourceY, wanted);
                };
                writeRgb888(
                    output + x * 3,
                    channelValue(BayerChannel::Red, 0x01U),
                    channelValue(BayerChannel::Green, 0x02U),
                    channelValue(BayerChannel::Blue, 0x04U),
                    kRgbChannelMask);
            }
        }
        return converted;
    }

#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        auto* output = converted.scanLine(y);
        const int sourceY = sourceYFor(y);
        // An odd last row or column has no complete cell; use the previous
        // one so every color still comes from its own CFA sample.
        const int cellY = std::min(sourceY & ~1, std::max(0, frame.height - 2) & ~1);
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceXFor(x);
            const int cellX = std::min(sourceX & ~1, std::max(0, frame.width - 2) & ~1);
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

            writeRgb888(output + x * 3, red, green, blue, rgbMask);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertBiColorImage(
    const GraphicsImage& frame,
    const BiColorPattern pattern,
    const int componentBits,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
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
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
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

#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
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
            const auto channelValue = [&](const BayerChannel wanted, const quint8 bit) -> uchar
            {
                if ((rgbMask & bit) == 0U)
                {
                    return 0;
                }
                return channel == wanted
                    ? sample(sourceX, sourceY)
                    : averageChannel(sourceX, sourceY, wanted);
            };
            writeRgb888(
                output + x * 3,
                channelValue(BayerChannel::Red, 0x01U),
                channelValue(BayerChannel::Green, 0x02U),
                channelValue(BayerChannel::Blue, 0x04U),
                kRgbChannelMask);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
{
    if (!frame.isValid())
    {
        return {};
    }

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
        return convertPackedMonoImage(frame, 10, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::Mono12Packed:
        return convertPackedMonoImage(frame, 12, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::Mono14Packed:
        return convertPackedMonoImage(frame, 14, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::Mono16:
        return makeImageView(frame, QImage::Format_Grayscale16, 2U);
    case GraphicsImagePixelFormat::Mono32:
        return convertMono32Image(frame, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::Binary:
        return convertBinaryImage(frame, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::RGB24:
        return makeImageView(frame, QImage::Format_RGB888, 3U);
    case GraphicsImagePixelFormat::BGR24:
        return makeImageView(frame, QImage::Format_BGR888, 3U);
    case GraphicsImagePixelFormat::RGBA32:
        return convertInterleavedRgbImage(frame, 8, false, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGRA32:
        return convertInterleavedRgbImage(frame, 8, true, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGBX32:
        return convertInterleavedRgbImage(frame, 8, false, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
        return convertPackedRgbImage(frame, 10, false, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGB12Packed:
        return convertPackedRgbImage(frame, 12, false, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGB14Packed:
        return convertPackedRgbImage(frame, 14, false, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGR10Packed:
        return convertPackedRgbImage(frame, 10, true, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGR12Packed:
        return convertPackedRgbImage(frame, 12, true, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGR14Packed:
        return convertPackedRgbImage(frame, 14, true, 3, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return convertPackedRgbImage(frame, 10, false, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return convertPackedRgbImage(frame, 12, false, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return convertPackedRgbImage(frame, 14, false, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGRA10Packed:
        return convertPackedRgbImage(frame, 10, true, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGRA12Packed:
        return convertPackedRgbImage(frame, 12, true, 4, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BGRA14Packed:
        return convertPackedRgbImage(frame, 14, true, 4, presentationSize, maxWorkerThreads, rgbMask);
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
        const auto convertRow = [&](const int y)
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
                    lookup,
                    rgbMask);
            }
        };
        if (maxWorkerThreads > 0)
        {
#pragma omp parallel for schedule(static) num_threads(maxWorkerThreads) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
            for (int y = 0; y < conversionSize.height(); ++y)
            {
                convertRow(y);
            }
        }
        else
        {
#pragma omp parallel for schedule(static) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
        for (int y = 0; y < conversionSize.height(); ++y)
        {
            convertRow(y);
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
            frame, 16, bgr, components, presentationSize, maxWorkerThreads, rgbMask);
    }
    case GraphicsImagePixelFormat::BayerGR8:
        return convertBayerImage(frame, BayerPattern::GR, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGR10:
        return convertBayerImage(frame, BayerPattern::GR, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGR12:
        return convertBayerImage(frame, BayerPattern::GR, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGR14:
        return convertBayerImage(frame, BayerPattern::GR, 14, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGR16:
        return convertBayerImage(frame, BayerPattern::GR, 16, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerRG8:
        return convertBayerImage(frame, BayerPattern::RG, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerRG10:
        return convertBayerImage(frame, BayerPattern::RG, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerRG12:
        return convertBayerImage(frame, BayerPattern::RG, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerRG14:
        return convertBayerImage(frame, BayerPattern::RG, 14, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerRG16:
        return convertBayerImage(frame, BayerPattern::RG, 16, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGB8:
        return convertBayerImage(frame, BayerPattern::GB, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGB10:
        return convertBayerImage(frame, BayerPattern::GB, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGB12:
        return convertBayerImage(frame, BayerPattern::GB, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGB14:
        return convertBayerImage(frame, BayerPattern::GB, 14, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerGB16:
        return convertBayerImage(frame, BayerPattern::GB, 16, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerBG8:
        return convertBayerImage(frame, BayerPattern::BG, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerBG10:
        return convertBayerImage(frame, BayerPattern::BG, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerBG12:
        return convertBayerImage(frame, BayerPattern::BG, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerBG14:
        return convertBayerImage(frame, BayerPattern::BG, 14, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BayerBG16:
        return convertBayerImage(frame, BayerPattern::BG, 16, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorRGBG8:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorRGBG10:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorRGBG12:
        return convertBiColorImage(frame, BiColorPattern::RGBG, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGRGB8:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGRGB10:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGRGB12:
        return convertBiColorImage(frame, BiColorPattern::GRGB, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorBGRG8:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorBGRG10:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorBGRG12:
        return convertBiColorImage(frame, BiColorPattern::BGRG, 12, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGBGR8:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 8, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGBGR10:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 10, presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFormat::BiColorGBGR12:
        return convertBiColorImage(frame, BiColorPattern::GBGR, 12, presentationSize, maxWorkerThreads, rgbMask);
    default:
        return {};
    }
}

struct NativeTileLayout
{
    int componentBits = 0;
    int componentCount = 0;
    bool phaseSensitive = false;
    bool ycbcr422 = false;
};

[[nodiscard]] NativeTileLayout nativeTileLayout(const GraphicsImagePixelFormat format)
{
    switch (format)
    {
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
        return {8, 2, false, true};
    case GraphicsImagePixelFormat::Mono10Packed:
        return {10, 1};
    case GraphicsImagePixelFormat::Mono12Packed:
        return {12, 1};
    case GraphicsImagePixelFormat::Mono14Packed:
        return {14, 1};
    case GraphicsImagePixelFormat::Mono32:
        return {32, 1};
    case GraphicsImagePixelFormat::Binary:
        return {1, 1};
    case GraphicsImagePixelFormat::RGBA32:
    case GraphicsImagePixelFormat::BGRA32:
    case GraphicsImagePixelFormat::RGBX32:
        return {8, 4};
    case GraphicsImagePixelFormat::RGB30:
    case GraphicsImagePixelFormat::RGB10Packed:
    case GraphicsImagePixelFormat::BGR10Packed:
        return {10, 3};
    case GraphicsImagePixelFormat::RGB12Packed:
    case GraphicsImagePixelFormat::BGR12Packed:
        return {12, 3};
    case GraphicsImagePixelFormat::RGB14Packed:
    case GraphicsImagePixelFormat::BGR14Packed:
        return {14, 3};
    case GraphicsImagePixelFormat::RGBA10Packed:
    case GraphicsImagePixelFormat::BGRA10Packed:
    case GraphicsImagePixelFormat::RGBX10Packed:
        return {10, 4};
    case GraphicsImagePixelFormat::RGBA12Packed:
    case GraphicsImagePixelFormat::BGRA12Packed:
    case GraphicsImagePixelFormat::RGBX12Packed:
        return {12, 4};
    case GraphicsImagePixelFormat::RGBA14Packed:
    case GraphicsImagePixelFormat::BGRA14Packed:
    case GraphicsImagePixelFormat::RGBX14Packed:
        return {14, 4};
    case GraphicsImagePixelFormat::RGB48:
    case GraphicsImagePixelFormat::BGR48:
        return {16, 3};
    case GraphicsImagePixelFormat::RGBA64:
    case GraphicsImagePixelFormat::BGRA64:
    case GraphicsImagePixelFormat::RGBX64:
        return {16, 4};
    case GraphicsImagePixelFormat::BayerGR8:
    case GraphicsImagePixelFormat::BayerRG8:
    case GraphicsImagePixelFormat::BayerGB8:
    case GraphicsImagePixelFormat::BayerBG8:
    case GraphicsImagePixelFormat::BiColorRGBG8:
    case GraphicsImagePixelFormat::BiColorGRGB8:
    case GraphicsImagePixelFormat::BiColorBGRG8:
    case GraphicsImagePixelFormat::BiColorGBGR8:
        return {8, 1, true};
    case GraphicsImagePixelFormat::BayerGR10:
    case GraphicsImagePixelFormat::BayerRG10:
    case GraphicsImagePixelFormat::BayerGB10:
    case GraphicsImagePixelFormat::BayerBG10:
    case GraphicsImagePixelFormat::BiColorRGBG10:
    case GraphicsImagePixelFormat::BiColorGRGB10:
    case GraphicsImagePixelFormat::BiColorBGRG10:
    case GraphicsImagePixelFormat::BiColorGBGR10:
        return {10, 1, true};
    case GraphicsImagePixelFormat::BayerGR12:
    case GraphicsImagePixelFormat::BayerRG12:
    case GraphicsImagePixelFormat::BayerGB12:
    case GraphicsImagePixelFormat::BayerBG12:
    case GraphicsImagePixelFormat::BiColorRGBG12:
    case GraphicsImagePixelFormat::BiColorGRGB12:
    case GraphicsImagePixelFormat::BiColorBGRG12:
    case GraphicsImagePixelFormat::BiColorGBGR12:
        return {12, 1, true};
    case GraphicsImagePixelFormat::BayerGR14:
    case GraphicsImagePixelFormat::BayerRG14:
    case GraphicsImagePixelFormat::BayerGB14:
    case GraphicsImagePixelFormat::BayerBG14:
        return {14, 1, true};
    case GraphicsImagePixelFormat::BayerGR16:
    case GraphicsImagePixelFormat::BayerRG16:
    case GraphicsImagePixelFormat::BayerGB16:
    case GraphicsImagePixelFormat::BayerBG16:
        return {16, 1, true};
    default:
        return {};
    }
}

[[nodiscard]] int greatestCommonDivisor(int left, int right) noexcept
{
    while (right != 0)
    {
        const int remainder = left % right;
        left = right;
        right = remainder;
    }
    return std::max(left, 1);
}

[[nodiscard]] int leastCommonMultiple(const int left, const int right) noexcept
{
    return left / greatestCommonDivisor(left, right) * right;
}

[[nodiscard]] int tilePixelAlignment(
    const GraphicsImage& source,
    const NativeTileLayout& layout) noexcept
{
    if (layout.ycbcr422)
    {
        return 2;
    }

    const bool wordAligned = usesWordAlignedComponents(
        source, layout.componentBits, layout.componentCount);
    if (wordAligned)
    {
        return layout.phaseSensitive ? 2 : 1;
    }

    const int bitsPerPixel = layout.componentBits * layout.componentCount;
    const int byteAlignment = 8 / greatestCommonDivisor(bitsPerPixel, 8);
    return layout.phaseSensitive ? leastCommonMultiple(byteAlignment, 2) : byteAlignment;
}

[[nodiscard]] QRect normalizedNativeTileRect(const GraphicsImage& source, QRect rect)
{
    const NativeTileLayout layout = nativeTileLayout(source.pixelFormat);
    if (layout.componentBits <= 0 || layout.componentCount <= 0)
    {
        return {};
    }

    rect = rect.intersected(QRect(0, 0, source.width, source.height));
    if (!rect.isValid())
    {
        return {};
    }

    const int xAlignment = tilePixelAlignment(source, layout);
    int left = rect.left() / xAlignment * xAlignment;
    int right = ((rect.right() + 1 + xAlignment - 1) / xAlignment) * xAlignment;
    right = std::min(right, source.width);
    if (layout.ycbcr422 && ((right - left) & 1) != 0)
    {
        --right;
    }

    int top = rect.top();
    int bottom = rect.bottom() + 1;
    if (layout.phaseSensitive)
    {
        top &= ~1;
        bottom = std::min(source.height, (bottom + 1) & ~1);
    }
    return right > left && bottom > top ? QRect(left, top, right - left, bottom - top) : QRect();
}

[[nodiscard]] QImage convertYcbcrTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask = kRgbChannelMask)
{
    const QRect rect = normalizedNativeTileRect(source, sourceRect);
    if (!rect.isValid() || !source.storage)
    {
        return {};
    }

    const std::size_t byteOffset = static_cast<std::size_t>(rect.y())
            * static_cast<std::size_t>(source.stride)
        + static_cast<std::size_t>(rect.x()) * 2U;
    if (byteOffset >= source.size)
    {
        return {};
    }

    GraphicsImage cropped = source;
    cropped.storage = std::shared_ptr<const std::uint8_t>(
        source.storage,
        source.data() + byteOffset);
    // `hasReadableRows()` measures complete stride rows from the virtual view
    // start. The view begins inside each source row, while the converter only
    // reads `rect.width()` pixels, so retain that skipped prefix in the
    // advertised row capacity without extending the aliased memory access.
    cropped.size = source.size - byteOffset + static_cast<std::size_t>(rect.x()) * 2U;
    cropped.width = rect.width();
    cropped.height = rect.height();

    QImage conversionBuffer;
    return convertGraphicsImageToQImage(
        cropped,
        conversionBuffer,
        presentationSize,
        maxWorkerThreads,
        rgbMask);
}

[[nodiscard]] std::optional<GraphicsImage> copyNativeTileSource(
    const GraphicsImage& source,
    const QRect& sourceRect)
{
    const NativeTileLayout layout = nativeTileLayout(source.pixelFormat);
    const QRect rect = normalizedNativeTileRect(source, sourceRect);
    if (!rect.isValid() || !hasReadableRows(source))
    {
        return std::nullopt;
    }

    const bool wordAligned = usesWordAlignedComponents(
        source, layout.componentBits, layout.componentCount);
    const int bitsPerPixel = wordAligned
        ? layout.componentCount * 16
        : layout.componentBits * layout.componentCount;
    const std::size_t width = static_cast<std::size_t>(rect.width());
    const std::size_t height = static_cast<std::size_t>(rect.height());
    const std::size_t bitsPerPixelSize = static_cast<std::size_t>(bitsPerPixel);
    if (bitsPerPixel <= 0
        || width > (std::numeric_limits<std::size_t>::max)() / bitsPerPixelSize)
    {
        return std::nullopt;
    }

    const std::size_t rowBits = width * bitsPerPixelSize;
    const std::size_t rowBytes = (rowBits + 7U) / 8U;
    const std::size_t sourceBitOffset = static_cast<std::size_t>(rect.x()) * bitsPerPixelSize;
    if ((sourceBitOffset & 7U) != 0U
        || rowBytes == 0U
        || rowBytes > static_cast<std::size_t>(source.stride)
        || height > (std::numeric_limits<std::size_t>::max)() / rowBytes
        || rowBytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return std::nullopt;
    }

    const std::size_t sourceByteOffset = sourceBitOffset / 8U;
    if (sourceByteOffset > static_cast<std::size_t>(source.stride)
        || rowBytes > static_cast<std::size_t>(source.stride) - sourceByteOffset)
    {
        return std::nullopt;
    }

    const std::size_t totalBytes = rowBytes * height;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(totalBytes);
    for (int y = 0; y < rect.height(); ++y)
    {
        const auto* sourceRow = source.data()
            + static_cast<std::size_t>(rect.y() + y) * source.stride
            + sourceByteOffset;
        std::memcpy(
            bytes->data() + static_cast<std::size_t>(y) * rowBytes,
            sourceRow,
            rowBytes);
    }

    GraphicsImage cropped = source;
    cropped.storage = std::shared_ptr<const std::uint8_t>(bytes, bytes->data());
    cropped.size = totalBytes;
    cropped.width = rect.width();
    cropped.height = rect.height();
    cropped.stride = static_cast<int>(rowBytes);
    return cropped;
}

/**
 * Demosaics one Bayer tile. The crop carries an aligned margin of at least one
 * sample, so interpolation at the tile border reads the true neighbors and
 * adjacent tiles meet without a seam. The margin keeps the CFA phase because
 * phase-sensitive crops start on even coordinates.
 */
[[nodiscard]] QImage convertBayerTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask)
{
    const std::optional<BayerPattern> pattern = bayerPatternFor(source.pixelFormat);
    const NativeTileLayout layout = nativeTileLayout(source.pixelFormat);
    const QRect rect = normalizedNativeTileRect(source, sourceRect);
    if (!pattern.has_value() || !rect.isValid())
    {
        return {};
    }
    const QRect expanded = normalizedNativeTileRect(source, rect.adjusted(-2, -2, 2, 2));
    const std::optional<GraphicsImage> cropped = copyNativeTileSource(source, expanded);
    if (!cropped.has_value())
    {
        return {};
    }
    return convertBayerImage(
        *cropped,
        *pattern,
        layout.componentBits,
        presentationSize.isValid() ? presentationSize : rect.size(),
        maxWorkerThreads,
        rgbMask,
        rect.translated(-expanded.topLeft()));
}

[[nodiscard]] QImage convertNativeTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const ImageColorView& colorView,
    const quint8 monoSourceBits,
    const int maxWorkerThreads)
{
    const quint8 mask = rgbWriteMask(colorView);
    const NativeTileLayout layout = nativeTileLayout(source.pixelFormat);
    QImage image;
    if (layout.ycbcr422)
    {
        image = convertYcbcrTile(
            source, sourceRect, presentationSize, maxWorkerThreads, mask);
    }
    else if (bayerPatternFor(source.pixelFormat).has_value())
    {
        image = convertBayerTile(source, sourceRect, presentationSize, maxWorkerThreads, mask);
    }
    else
    {
        const std::optional<GraphicsImage> cropped = copyNativeTileSource(source, sourceRect);
        if (!cropped.has_value())
        {
            return {};
        }
        QImage conversionBuffer;
        image = convertGraphicsImageToQImage(
            *cropped, conversionBuffer, presentationSize, maxWorkerThreads, mask);
    }
    if (image.isNull())
    {
        return {};
    }

    // A dropped RGB channel is already zero at the conversion store. Skip the
    // second ARGB/QColor pass that would otherwise run for every tile.
    const bool bakedRgbMask = mask != kRgbChannelMask
        && (image.format() == QImage::Format_RGB888
            || image.format() == QImage::Format_RGBA8888);
    if (bakedRgbMask)
    {
        return image;
    }

    ImageDisplayTransform transform;
    transform.setSourceImage(image, monoSourceBits);
    transform.setView(colorView);
    return transform.displayImage();
}

[[nodiscard]] QString graphicsImageFormatName(const GraphicsImagePixelFormat format)
{
    switch (format)
    {
    case GraphicsImagePixelFormat::Mono8: return QStringLiteral("Mono 8");
    case GraphicsImagePixelFormat::Mono10Packed: return QStringLiteral("Mono 10 Packed");
    case GraphicsImagePixelFormat::Mono12Packed: return QStringLiteral("Mono 12 Packed");
    case GraphicsImagePixelFormat::Mono14Packed: return QStringLiteral("Mono 14 Packed");
    case GraphicsImagePixelFormat::Mono16: return QStringLiteral("Mono 16");
    case GraphicsImagePixelFormat::Mono32: return QStringLiteral("Mono 32");
    case GraphicsImagePixelFormat::Binary: return QStringLiteral("Binary");
    case GraphicsImagePixelFormat::RGB24: return QStringLiteral("RGB 24");
    case GraphicsImagePixelFormat::BGR24: return QStringLiteral("BGR 24");
    case GraphicsImagePixelFormat::YCbCr422_8: return QStringLiteral("YCbCr 422 8");
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY: return QStringLiteral("YCbCr 422 CbYCrY 8");
    case GraphicsImagePixelFormat::RGBA32: return QStringLiteral("RGBA 32");
    case GraphicsImagePixelFormat::RGB30: return QStringLiteral("RGB 30");
    case GraphicsImagePixelFormat::RGB48: return QStringLiteral("RGB 48");
    case GraphicsImagePixelFormat::BGR48: return QStringLiteral("BGR 48");
    case GraphicsImagePixelFormat::RGB10Packed: return QStringLiteral("RGB 10 Packed");
    case GraphicsImagePixelFormat::RGB12Packed: return QStringLiteral("RGB 12 Packed");
    case GraphicsImagePixelFormat::RGB14Packed: return QStringLiteral("RGB 14 Packed");
    case GraphicsImagePixelFormat::BGR10Packed: return QStringLiteral("BGR 10 Packed");
    case GraphicsImagePixelFormat::BGR12Packed: return QStringLiteral("BGR 12 Packed");
    case GraphicsImagePixelFormat::BGR14Packed: return QStringLiteral("BGR 14 Packed");
    case GraphicsImagePixelFormat::RGBA10Packed: return QStringLiteral("RGBA 10 Packed");
    case GraphicsImagePixelFormat::RGBA12Packed: return QStringLiteral("RGBA 12 Packed");
    case GraphicsImagePixelFormat::RGBA14Packed: return QStringLiteral("RGBA 14 Packed");
    case GraphicsImagePixelFormat::RGBA64: return QStringLiteral("RGBA 64");
    case GraphicsImagePixelFormat::BGRA32: return QStringLiteral("BGRA 32");
    case GraphicsImagePixelFormat::BGRA10Packed: return QStringLiteral("BGRA 10 Packed");
    case GraphicsImagePixelFormat::BGRA12Packed: return QStringLiteral("BGRA 12 Packed");
    case GraphicsImagePixelFormat::BGRA14Packed: return QStringLiteral("BGRA 14 Packed");
    case GraphicsImagePixelFormat::BGRA64: return QStringLiteral("BGRA 64");
    case GraphicsImagePixelFormat::RGBX32: return QStringLiteral("RGBX 32");
    case GraphicsImagePixelFormat::RGBX10Packed: return QStringLiteral("RGBX 10 Packed");
    case GraphicsImagePixelFormat::RGBX12Packed: return QStringLiteral("RGBX 12 Packed");
    case GraphicsImagePixelFormat::RGBX14Packed: return QStringLiteral("RGBX 14 Packed");
    case GraphicsImagePixelFormat::RGBX64: return QStringLiteral("RGBX 64");
    case GraphicsImagePixelFormat::BayerGR8: return QStringLiteral("Bayer GR 8");
    case GraphicsImagePixelFormat::BayerGR10: return QStringLiteral("Bayer GR 10");
    case GraphicsImagePixelFormat::BayerGR12: return QStringLiteral("Bayer GR 12");
    case GraphicsImagePixelFormat::BayerGR14: return QStringLiteral("Bayer GR 14");
    case GraphicsImagePixelFormat::BayerGR16: return QStringLiteral("Bayer GR 16");
    case GraphicsImagePixelFormat::BayerRG8: return QStringLiteral("Bayer RG 8");
    case GraphicsImagePixelFormat::BayerRG10: return QStringLiteral("Bayer RG 10");
    case GraphicsImagePixelFormat::BayerRG12: return QStringLiteral("Bayer RG 12");
    case GraphicsImagePixelFormat::BayerRG14: return QStringLiteral("Bayer RG 14");
    case GraphicsImagePixelFormat::BayerRG16: return QStringLiteral("Bayer RG 16");
    case GraphicsImagePixelFormat::BayerGB8: return QStringLiteral("Bayer GB 8");
    case GraphicsImagePixelFormat::BayerGB10: return QStringLiteral("Bayer GB 10");
    case GraphicsImagePixelFormat::BayerGB12: return QStringLiteral("Bayer GB 12");
    case GraphicsImagePixelFormat::BayerGB14: return QStringLiteral("Bayer GB 14");
    case GraphicsImagePixelFormat::BayerGB16: return QStringLiteral("Bayer GB 16");
    case GraphicsImagePixelFormat::BayerBG8: return QStringLiteral("Bayer BG 8");
    case GraphicsImagePixelFormat::BayerBG10: return QStringLiteral("Bayer BG 10");
    case GraphicsImagePixelFormat::BayerBG12: return QStringLiteral("Bayer BG 12");
    case GraphicsImagePixelFormat::BayerBG14: return QStringLiteral("Bayer BG 14");
    case GraphicsImagePixelFormat::BayerBG16: return QStringLiteral("Bayer BG 16");
    case GraphicsImagePixelFormat::BiColorRGBG8: return QStringLiteral("BiColor RGBG 8");
    case GraphicsImagePixelFormat::BiColorRGBG10: return QStringLiteral("BiColor RGBG 10");
    case GraphicsImagePixelFormat::BiColorRGBG12: return QStringLiteral("BiColor RGBG 12");
    case GraphicsImagePixelFormat::BiColorGRGB8: return QStringLiteral("BiColor GRGB 8");
    case GraphicsImagePixelFormat::BiColorGRGB10: return QStringLiteral("BiColor GRGB 10");
    case GraphicsImagePixelFormat::BiColorGRGB12: return QStringLiteral("BiColor GRGB 12");
    case GraphicsImagePixelFormat::BiColorBGRG8: return QStringLiteral("BiColor BGRG 8");
    case GraphicsImagePixelFormat::BiColorBGRG10: return QStringLiteral("BiColor BGRG 10");
    case GraphicsImagePixelFormat::BiColorBGRG12: return QStringLiteral("BiColor BGRG 12");
    case GraphicsImagePixelFormat::BiColorGBGR8: return QStringLiteral("BiColor GBGR 8");
    case GraphicsImagePixelFormat::BiColorGBGR10: return QStringLiteral("BiColor GBGR 10");
    case GraphicsImagePixelFormat::BiColorGBGR12: return QStringLiteral("BiColor GBGR 12");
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
    m_nativeTileThreadPool.setMaxThreadCount(kNativeTileConcurrentJobs);

    connect(m_widget, &ImageViewWidget::hoverInfoChanged, this, &ImageViewBackend::hoverInfoChanged);
    connect(m_widget, &ImageViewWidget::zoomChanged, this, &ImageViewBackend::zoomChanged);
    connect(m_widget,
            &ImageViewWidget::analysisRequestCreated,
            this,
            [this](AnalysisRequest request)
            {
                // Capture the channel/model that was visible when the region action was invoked.
                request.colorView = colorView();
                request.rangeChannel = analysisRangeChannel();
                emit analysisRequestCreated(std::move(request));
            });
    connect(m_widget,
            &ImageViewWidget::analysisResultsClearRequested,
            this,
            &ImageViewBackend::analysisResultsClearRequested);
    connect(m_widget, &ImageViewWidget::lineProfileRemoved, this, &ImageViewBackend::lineProfileRemoved);
    connect(m_widget,
            &ImageViewWidget::tileViewportChanged,
            this,
            [this](
                const QRect& logicalRect,
                const QSize& presentationSize,
                const bool forceRender)
            {
                requestNativeTile(logicalRect, presentationSize, forceRender);
            });
    connect(m_widget, &ImageViewWidget::zoomChanged, this, [this](qreal)
    {
        if (!m_nativeSourceImage.has_value())
        {
            return;
        }

        if (canUseNativeTiles() && !m_nativeTilesActive)
        {
            activateNativeTiles();
        }
        else if (m_nativeTilesActive && !canUseNativeTiles())
        {
            deactivateNativeTiles();
        }
    });
    connect(&m_nativeTileWatcher,
            &QFutureWatcher<NativeTileResult>::finished,
            this,
            &ImageViewBackend::handleNativeTileFinished);
}

void ImageViewBackend::setImage(const QImage& image, const QString& sourcePixelText)
{
    cancelPresentationWaiters();
    setNativeTileDisplayed(false);
    m_nativeTilesActive = false;
    ++m_nativeTileGeneration;
    m_pendingNativeTile.reset();
    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    clearHoverProvider();
    m_nativeSourceImage.reset();
    m_viewTransform.setSourceImage(image);
    m_colorView = m_viewTransform.view();
    m_displayLogicalSize = image.size();
    m_widget->setPixelAspectRatio(1.0); // Normal images use 1:1 pixel aspect
    refreshImageView();
}

void ImageViewBackend::setImage(
    const GraphicsImage& image,
    const QString& sourcePixelText)
{
    cancelPresentationWaiters();
    if (!image.isValid())
    {
        clearData();
        return;
    }

    m_sourcePixelText = sourcePixelText;
    m_rangeHoverFrame = nullptr;
    const QSize previousDisplayLogicalSize = m_displayLogicalSize;
    const bool nativeTilesWereActive = m_nativeTilesActive;
    m_nativeSourceImage = image;
    const quint8 monoSourceBits = declaredMonoSourceBitsFor(image);
    normalizeNativeColorView(monoSourceBits);
    ++m_nativeSourceSerial;
    m_pendingNativeTile.reset();
    const QSize declaredSize(image.width, image.height);
    const bool geometryChanged = previousDisplayLogicalSize != declaredSize;
    m_displayLogicalSize = declaredSize;
    m_widget->setPixelAspectRatio(1.0);

    if (canUseNativeTiles())
    {
        if (!m_nativeTilesActive)
        {
            activateNativeTiles();
        }
        else
        {
            // A live source must not drop its hover provider on every frame;
            // otherwise the pointer readout is cleared until the next mouse
            // move and then samples the tile instead of the source pixel.
            installNativeHoverProvider();
            if (geometryChanged)
            {
                // A live source can change ROI/resolution while the previous
                // native tile is still visible. Reset the widget scene bounds
                // before calculating the next viewport request so old tiles
                // cannot be accepted against the new geometry.
                ++m_nativeTileGeneration;
                setNativeTileDisplayed(false);
                m_displayedNativeTileSourceSerial = 0;
                m_displayedNativeTileRect = QRect();
                m_widget->beginTiledContent(declaredSize);
            }
            requestNativeTile(
                m_widget->visibleLogicalRect(),
                m_widget->presentationSizeFor(m_widget->visibleLogicalRect()));
        }
        return;
    }

    if (nativeTilesWereActive)
    {
        ++m_nativeTileGeneration;
    }
    m_nativeTilesActive = false;
    setNativeTileDisplayed(false);
    m_displayedNativeTileSourceSerial = 0;
    m_displayedNativeTileRect = QRect();
    QImage displayImage = convertGraphicsImageToQImage(
        image,
        m_nativeConversionBuffer,
        m_widget->fitPresentationSize(declaredSize));
    m_displayLogicalSize = image.pixelFormat == GraphicsImagePixelFormat::Jpeg
        ? displayImage.size()
        : declaredSize;
    m_viewTransform.setSourceImage(std::move(displayImage), monoSourceBits);
    m_viewTransform.setView(m_colorView);
    m_colorView = m_viewTransform.view();
    refreshImageView();
}

void ImageViewBackend::whenPresented(std::function<void()> completion)
{
    if (!completion)
    {
        return;
    }
    if (m_nativeTileWatcher.isRunning() || m_pendingNativeTile.has_value())
    {
        m_presentationCompletions.push_back(std::move(completion));
        return;
    }
    m_widget->whenPresented(std::move(completion));
}

void ImageViewBackend::normalizeNativeColorView(const quint8 monoSourceBits)
{
    if (monoSourceBits > 8U)
    {
        if (m_colorView.model != ColorLayerModel::Mono)
        {
            m_colorView = ColorLayerCatalog::defaultViewForModel(ColorLayerModel::Mono);
        }
        m_colorView.monoSourceBits = monoSourceBits;
        m_colorView.monoWindowBits = 8U;
        m_colorView.monoShift = static_cast<quint8>(std::min<int>(
            m_colorView.monoShift,
            static_cast<int>(monoSourceBits) - 8));
        return;
    }

    // A Mono window cannot be applied to an 8-bit source.  Keep the source
    // view so the status/menu correctly hides the Mono shift control.
    if (m_colorView.model == ColorLayerModel::Mono)
    {
        m_colorView = {};
    }
}

bool ImageViewBackend::canUseNativeTiles() const
{
    if (!m_nativeSourceImage.has_value()
        || !m_nativeSourceImage->isValid()
        || m_widget->isFitMode())
    {
        return false;
    }

    const NativeTileLayout layout = nativeTileLayout(m_nativeSourceImage->pixelFormat);
    return layout.componentBits > 0 && layout.componentCount > 0;
}

void ImageViewBackend::installNativeHoverProvider()
{
    if (m_nativeHoverProviderInstalled)
    {
        return;
    }
    m_nativeHoverProviderInstalled = true;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return nativeHoverText(pixel);
    });
}

void ImageViewBackend::clearHoverProvider()
{
    m_nativeHoverProviderInstalled = false;
    m_widget->setHoverTextProvider({});
}

void ImageViewBackend::activateNativeTiles()
{
    if (!canUseNativeTiles() || m_nativeTilesActive)
    {
        return;
    }

    m_nativeTilesActive = true;
    ++m_nativeTileGeneration;
    m_pendingNativeTile.reset();
    setNativeTileDisplayed(false);
    m_displayedNativeTileSourceSerial = 0;
    m_displayedNativeTileRect = QRect();
    m_viewTransform.clear();
    m_widget->setHoverSourceImage(QImage());
    installNativeHoverProvider();
    m_widget->beginTiledContent(m_displayLogicalSize);
}

void ImageViewBackend::deactivateNativeTiles()
{
    if (!m_nativeTilesActive)
    {
        return;
    }

    const ImageColorView activeView = m_colorView;
    m_nativeTilesActive = false;
    ++m_nativeTileGeneration;
    m_pendingNativeTile.reset();
    setNativeTileDisplayed(false);
    m_displayedNativeTileSourceSerial = 0;
    m_displayedNativeTileRect = QRect();
    clearHoverProvider();
    if (!m_nativeSourceImage.has_value() || !m_nativeSourceImage->isValid())
    {
        m_widget->setImage(QImage());
        return;
    }

    QImage displayImage = convertGraphicsImageToQImage(
        *m_nativeSourceImage,
        m_nativeConversionBuffer,
        m_widget->fitPresentationSize(m_displayLogicalSize));
    m_viewTransform.setSourceImage(
        std::move(displayImage),
        declaredMonoSourceBitsFor(*m_nativeSourceImage));
    // Fit, Original, and manual zoom are presentation choices only.  A Mono
    // window selected while native tiles were active must survive the return
    // to the full-image path.
    m_viewTransform.setView(activeView);
    refreshImageView();
}

void ImageViewBackend::requestNativeTile(
    const QRect& sourceRect,
    const QSize& presentationSize,
    const bool forceRender)
{
    if (!m_nativeTilesActive
        || !m_nativeSourceImage.has_value()
        || !m_nativeSourceImage->isValid()
        || !sourceRect.isValid()
        || !presentationSize.isValid())
    {
        return;
    }

    NativeTileRequest request;
    request.source = *m_nativeSourceImage;
    request.sourceRect = normalizedNativeTileRect(request.source, sourceRect);
    request.presentationSize = presentationSize;
    request.colorView = m_colorView;
    request.monoSourceBits = declaredMonoSourceBitsFor(request.source);
    request.generation = m_nativeTileGeneration;
    request.sourceSerial = m_nativeSourceSerial;
    if (!request.sourceRect.isValid())
    {
        return;
    }

    const auto sameScale = [](const QRect& leftRect, const QSize& leftSize,
                              const QRect& rightRect, const QSize& rightSize)
    {
        return static_cast<qint64>(leftSize.width()) * rightRect.width()
                == static_cast<qint64>(rightSize.width()) * leftRect.width()
            && static_cast<qint64>(leftSize.height()) * rightRect.height()
                == static_cast<qint64>(rightSize.height()) * leftRect.height();
    };
    const bool displayedMatches =
        m_displayedNativeTileGeneration == request.generation
        && m_displayedNativeTileSourceSerial == request.sourceSerial
        && ColorLayerCatalog::sameView(m_displayedNativeTileColorView, request.colorView)
        && m_displayedNativeTileMonoSourceBits == request.monoSourceBits
        && m_displayedNativeTileRect.contains(sourceRect)
        && sameScale(m_displayedNativeTileRect, m_displayedNativeTilePresentationSize,
                     request.sourceRect, request.presentationSize);
    if (!forceRender && displayedMatches)
    {
        return;
    }

    const bool pendingMatches = m_pendingNativeTile.has_value()
        && m_pendingNativeTile->generation == request.generation
        && m_pendingNativeTile->sourceSerial == request.sourceSerial
        && ColorLayerCatalog::sameView(m_pendingNativeTile->colorView, request.colorView)
        && m_pendingNativeTile->monoSourceBits == request.monoSourceBits
        && m_pendingNativeTile->sourceRect.contains(sourceRect)
        && sameScale(m_pendingNativeTile->sourceRect, m_pendingNativeTile->presentationSize,
                     request.sourceRect, request.presentationSize);
    if (!forceRender && pendingMatches)
    {
        return;
    }

    if (m_nativeTileWatcher.isRunning())
    {
        m_pendingNativeTile = std::move(request);
        return;
    }

    startNativeTile(std::move(request));
}

void ImageViewBackend::startNativeTile(NativeTileRequest request)
{
    m_nativeTileWatcher.setFuture(QtConcurrent::run(&m_nativeTileThreadPool, [request = std::move(request)]() mutable
    {
        NativeTileResult result;
        result.sourceRect = request.sourceRect;
        result.presentationSize = request.presentationSize;
        result.colorView = request.colorView;
        result.monoSourceBits = request.monoSourceBits;
        result.generation = request.generation;
        result.sourceSerial = request.sourceSerial;
        result.image = convertNativeTile(
            request.source,
            request.sourceRect,
            request.presentationSize,
            request.colorView,
            request.monoSourceBits,
            kNativeTileOpenMpThreadLimit);
        return result;
    }));
}

void ImageViewBackend::handleNativeTileFinished()
{
    const NativeTileResult result = m_nativeTileWatcher.result();
    if (m_nativeTilesActive
        && result.generation == m_nativeTileGeneration
        && !result.image.isNull()
        && m_widget->setTileImage(result.image, result.sourceRect))
    {
        m_displayedNativeTileSourceSerial = result.sourceSerial;
        m_displayedNativeTileGeneration = result.generation;
        m_displayedNativeTileRect = result.sourceRect;
        m_displayedNativeTilePresentationSize = result.presentationSize;
        m_displayedNativeTileColorView = result.colorView;
        m_displayedNativeTileMonoSourceBits = result.monoSourceBits;
        setNativeTileDisplayed(true);
    }

    if (m_pendingNativeTile.has_value())
    {
        NativeTileRequest next = std::move(*m_pendingNativeTile);
        m_pendingNativeTile.reset();
        startNativeTile(std::move(next));
    }
    else
    {
        completePresentationWaiters();
    }
}

void ImageViewBackend::setRangeFrame(const RangeFrame& frame, const RangeFrameChannel channel)
{
    setRangeFrame(
        frame.isValid() ? std::make_shared<const RangeFrame>(frame) : nullptr,
        channel);
}

void ImageViewBackend::setRangeFrame(
    std::shared_ptr<const RangeFrame> sharedFrame,
    const RangeFrameChannel channel)
{
    static const RangeFrame kEmptyFrame;
    const RangeFrame& frame = sharedFrame != nullptr ? *sharedFrame : kEmptyFrame;
    cancelPresentationWaiters();
    setNativeTileDisplayed(false);
    m_nativeTilesActive = false;
    ++m_nativeTileGeneration;
    m_pendingNativeTile.reset();
    m_displayedNativeTileSourceSerial = 0;
    m_displayedNativeTileRect = QRect();
    m_sourcePixelText.clear();
    m_nativeSourceImage.reset();
    m_displayLogicalSize = frame.isValid() ? QSize(frame.width, frame.height) : QSize();
    if (!frame.isValid())
    {
        m_rangeHoverFrame = nullptr;
        clearHoverProvider();
        m_widget->setHoverSourceImage(QImage());
        m_widget->setImage(QImage());
        return;
    }

    m_rangeHoverFrame = std::move(sharedFrame);
    m_rangeHoverChannel = channel;
    m_nativeHoverProviderInstalled = false;
    m_widget->setHoverTextProvider([this](const QPoint& pixel)
    {
        return rangeHoverText(pixel);
    });

    // Apply physical aspect ratio (yScale / xScale)
    const qreal aspect = frame.hasUniformPhysicalXY()
        ? (frame.yScale / frame.xScale) : 1.0;
    m_widget->setPixelAspectRatio(aspect);

    const QImage rangeImage = m_rangeImageConverter.convert(frame, channel, m_rangeDisplayOptions);
    // Range2D color mapping always produces RGB; the Mono MSB/LSB transform
    // remains available only for ordinary Image2D sources.
    m_viewTransform.setSourceImage(rangeImage, 0U);
    m_colorView = m_viewTransform.view();
    m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    m_widget->setImage(m_viewTransform.displayImage());
}

void ImageViewBackend::setColorView(const ImageColorView view)
{
    const ImageColorView previousView = m_colorView;
    m_colorView = view;

    if (!m_nativeTilesActive && canUseNativeTiles())
    {
        activateNativeTiles();
        return;
    }

    if (m_nativeTilesActive)
    {
        // The crop conversion applies the selected channels. A subset must not
        // fall back to a full-frame convert.
        ++m_nativeTileGeneration;
        requestNativeTile(
            m_widget->visibleLogicalRect(),
            m_widget->presentationSizeFor(m_widget->visibleLogicalRect()),
            true);
        return;
    }

    m_viewTransform.setView(m_colorView);
    const ImageColorView nextView = m_viewTransform.view();
    m_colorView = nextView;
    if (previousView.model == nextView.model
        && previousView.mask == nextView.mask
        && previousView.monoShift == nextView.monoShift
        && previousView.monoWindowBits == nextView.monoWindowBits)
    {
        return;
    }

    if (m_rangeHoverFrame != nullptr)
    {
        m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
        m_widget->setImage(m_viewTransform.displayImage());
        return;
    }

    refreshImageView();
}

void ImageViewBackend::setRangeDisplayOptions(const RangeImageDisplayOptions& options)
{
    m_rangeDisplayOptions = options;
    m_rangeImageConverter.resetPinnedRange();
    if (m_rangeHoverFrame != nullptr)
    {
        std::shared_ptr<const RangeFrame> frame = m_rangeHoverFrame;
        setRangeFrame(std::move(frame), m_rangeHoverChannel);
    }
}

void ImageViewBackend::resetRangeDisplayState()
{
    m_rangeImageConverter.resetPinnedRange();
}

void ImageViewBackend::setAnalysisAvailabilityCallback(std::function<bool()> callback)
{
    m_widget->setAnalysisAvailabilityCallback(std::move(callback));
}

void ImageViewBackend::setLineProfileLine(const std::uint64_t lineProfileId, const QLine& line)
{
    m_widget->setLineProfileLineFromExternal(lineProfileId, line);
}

void ImageViewBackend::setActiveAnalysisRegion(const std::uint64_t regionId)
{
    m_widget->setActiveAnalysisRegion(regionId);
}

void ImageViewBackend::clearData()
{
    cancelPresentationWaiters();
    setNativeTileDisplayed(false);
    m_nativeTilesActive = false;
    ++m_nativeTileGeneration;
    m_pendingNativeTile.reset();
    m_displayedNativeTileSourceSerial = 0;
    m_displayedNativeTileRect = QRect();
    m_sourcePixelText.clear();
    m_rangeHoverFrame = nullptr;
    m_viewTransform.clear();
    m_colorView = {};
    m_nativeSourceImage.reset();
    m_nativeFullResolutionBuffer = QImage();
    m_displayLogicalSize = QSize();
    clearHoverProvider();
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
    m_lengthDisplayUnit = options.lengthDisplayUnit;
    if (options.fitOnUpdate && hasDisplayableImage())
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
    QString selectedFilter;
    QString filePath = GraphicsEngineFileDialog::saveFileName(
        parentWidget,
        tr("Save current image"),
        QDir::current().filePath(QStringLiteral("untitled.png")),
        GraphicsImageFileWriter::saveFileFilter(),
        &selectedFilter);
    if (filePath.isEmpty())
    {
        return;
    }
    const QString selectedExtension = GraphicsSaveFormatPlan::extensionForFilter(selectedFilter);
    if (QFileInfo(filePath).suffix().isEmpty() && !selectedExtension.isEmpty())
    {
        filePath += QStringLiteral(".%1").arg(selectedExtension);
    }

    const GraphicsImageFileWriter::SaveResult result =
        GraphicsImageFileWriter::saveImage(image, filePath);
    if (result.success)
    {
        GraphicsEngineMessageBox::information(
            parentWidget,
            tr("Image Saved"),
            tr("The current image was saved to:\n%1").arg(result.filePath));
    }
    else
    {
        const QString detail = result.error.isEmpty()
            ? tr("The image writer rejected the image.")
            : result.error;
        GraphicsEngineMessageBox::critical(
            parentWidget,
            tr("Save Failed"),
            tr("Failed to save the current image.\n%1").arg(detail));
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

ImageColorView ImageViewBackend::colorView() const noexcept
{
    return m_colorView;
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
        const GraphicsImage& source = *m_nativeSourceImage;
        if ((source.pixelFormat == GraphicsImagePixelFormat::Mono16
             || source.pixelFormat == GraphicsImagePixelFormat::Mono32)
            && source.declaredMonoSourceBits > 0U
            && source.declaredMonoSourceBits < static_cast<std::uint8_t>(
                source.pixelFormat == GraphicsImagePixelFormat::Mono16 ? 16U : 32U))
        {
            return tr("Mono %1").arg(source.declaredMonoSourceBits);
        }
        return nativeImageFormatText();
    }

    if (!m_viewTransform.hasViewControls())
    {
        return imageFormatSummary(image);
    }

    if (m_viewTransform.view().model == ColorLayerModel::Mono)
    {
        return tr("Mono %1").arg(image.depth());
    }

    return tr("%1 %2")
        .arg(m_viewTransform.viewText())
        .arg(image.depth());
}

QString ImageViewBackend::nativeImageFormatText() const
{
    return m_nativeSourceImage.has_value()
        ? graphicsImageFormatName(m_nativeSourceImage->pixelFormat)
        : QString();
}

QString ImageViewBackend::nativeHoverText(const QPoint& pixel) const
{
    if (!m_nativeSourceImage.has_value()
        || !m_nativeSourceImage->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= m_nativeSourceImage->width
        || pixel.y() >= m_nativeSourceImage->height)
    {
        return QString();
    }

    const GraphicsImage& image = *m_nativeSourceImage;
    if (const std::optional<BayerPattern> pattern = bayerPatternFor(image.pixelFormat))
    {
        // D5: report the raw CFA code and its color, then the displayed RGB.
        const NativeTileLayout layout = nativeTileLayout(image.pixelFormat);
        const auto* line = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
        const std::uint32_t code = readComponent(
            line,
            pixel.x(),
            layout.componentBits,
            image.bitAlignment,
            usesWordAlignedComponents(image, layout.componentBits, 1));
        const BayerChannel channel = bayerChannelAt(*pattern, pixel.x(), pixel.y());
        const QString channelName = channel == BayerChannel::Red
            ? QStringLiteral("R")
            : (channel == BayerChannel::Green ? QStringLiteral("G") : QStringLiteral("B"));
        QString text = tr("X%1 Y%2 | Raw %3 %4")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName)
            .arg(code);
        const QRect sampleRect = normalizedNativeTileRect(image, QRect(pixel, QSize(1, 1)));
        const QImage sampleImage = convertBayerTile(image, sampleRect, QSize(), 1, kRgbChannelMask);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (!sampleImage.isNull() && sampleImage.rect().contains(localPixel))
        {
            const QColor color = sampleImage.pixelColor(localPixel);
            text += tr(" | RGB %1 %2 %3").arg(color.red()).arg(color.green()).arg(color.blue());
        }
        return text;
    }
    if (image.pixelFormat != GraphicsImagePixelFormat::YCbCr422_8
        && image.pixelFormat != GraphicsImagePixelFormat::YCbCr422_8_CbYCrY)
    {
        const QRect sampleRect = normalizedNativeTileRect(
            image, QRect(pixel, QSize(1, 1)));
        const std::optional<GraphicsImage> cropped = copyNativeTileSource(image, sampleRect);
        if (!cropped.has_value())
        {
            return QString();
        }
        QImage conversionBuffer;
        const QImage sampleImage = convertGraphicsImageToQImage(
            *cropped, conversionBuffer, QSize(), 1);
        const QPoint localPixel = pixel - sampleRect.topLeft();
        if (sampleImage.isNull()
            || localPixel.x() < 0 || localPixel.y() < 0
            || localPixel.x() >= sampleImage.width() || localPixel.y() >= sampleImage.height())
        {
            return tr("X%1 Y%2 | %3")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(nativeImageFormatText());
        }
        const NativeTileLayout layout = nativeTileLayout(image.pixelFormat);
        if (sampleImage.format() == QImage::Format_Grayscale16)
        {
            const auto* row = reinterpret_cast<const quint16*>(
                sampleImage.constScanLine(localPixel.y()));
            const quint16 value = row[localPixel.x()];
            return tr("X%1 Y%2 | Mono %3 (%4)")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(value)
                .arg(QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper());
        }
        const QColor color = sampleImage.pixelColor(localPixel);
        if (layout.componentCount == 1 && !layout.phaseSensitive)
        {
            return tr("X%1 Y%2 | Mono %3")
                .arg(pixel.x())
                .arg(pixel.y())
                .arg(color.value());
        }
        return tr("X%1 Y%2 | RGB %3 %4 %5")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(color.red())
            .arg(color.green())
            .arg(color.blue());
    }

    const auto* row = image.data() + static_cast<std::size_t>(pixel.y()) * image.stride;
    const int pairOffset = (pixel.x() & ~1) * 2;
    const bool cbFirst = image.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY;
    const int y0 = cbFirst ? row[pairOffset + 1] : row[pairOffset];
    const int cb = cbFirst ? row[pairOffset] : row[pairOffset + 1];
    const int y1 = cbFirst ? row[pairOffset + 3] : row[pairOffset + 2];
    const int cr = cbFirst ? row[pairOffset + 2] : row[pairOffset + 3];
    std::array<uchar, 4> rgba{};
    writeYcbcrPixel(
        rgba.data(),
        (pixel.x() & 1) != 0 ? y1 : y0,
        cb,
        cr,
        ycbcrLookup());
    return tr("X%1 Y%2 | RGB %3 %4 %5")
        .arg(pixel.x())
        .arg(pixel.y())
        .arg(rgba[0])
        .arg(rgba[1])
        .arg(rgba[2]);
}

ColorLayerModel ImageViewBackend::colorLayerModel() const
{
    return m_colorView.model;
}

bool ImageViewBackend::hasColorLayerView() const
{
    return m_colorView.model == ColorLayerModel::Mono
        ? m_colorView.monoSourceBits > 8U
        : m_colorView.model != ColorLayerModel::Source;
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
        return tr("Mono %1").arg(image.depth());
    }

    if (image.format() == QImage::Format_Indexed8)
    {
        return tr("Mono %1").arg(image.depth());
    }

    const int channelCount = image.pixelFormat().channelCount();
    if (channelCount > 0)
    {
        return tr("%1 %2").arg(colorFormat).arg(image.depth());
    }

    return tr("%1").arg(colorFormat);
}

QString ImageViewBackend::rangeHoverText(const QPoint& pixel) const
{
    const QString channelName = rangeChannelName();
    if (m_rangeHoverFrame == nullptr
        || !m_rangeHoverFrame->isValid()
        || pixel.x() < 0
        || pixel.y() < 0
        || pixel.x() >= m_rangeHoverFrame->width
        || pixel.y() >= m_rangeHoverFrame->height)
    {
        return tr("X%1 Y%2 | %3 --")
            .arg(pixel.x())
            .arg(pixel.y())
            .arg(channelName);
    }

    const std::size_t index = static_cast<std::size_t>(pixel.y())
        * static_cast<std::size_t>(m_rangeHoverFrame->width)
        + static_cast<std::size_t>(pixel.x());
    const GraphicsLengthUnit displayUnit = resolveGraphicsLengthUnit(
        m_lengthDisplayUnit,
        m_rangeHoverFrame->lengthUnit);
    QString coordinateText = tr("X%1 Y%2")
        .arg(pixel.x())
        .arg(pixel.y());
    if (m_rangeHoverFrame->hasPhysicalXY())
    {
        const float x = m_rangeHoverFrame->physicalXAt(index, pixel.x(), displayUnit);
        const float y = m_rangeHoverFrame->physicalYAt(index, pixel.y(), displayUnit);
        if (std::isfinite(x) && std::isfinite(y))
        {
            const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit));
            coordinateText = tr("X%1 %2 Y%3 %2")
                .arg(QString::number(x, 'g', 8),
                     symbol,
                     QString::number(y, 'g', 8));
        }
    }

    const auto value = rangeChannelValueAt(pixel);
    if (!value.has_value())
    {
        return tr("%1 | %2 --").arg(coordinateText, channelName);
    }

    if (m_rangeHoverChannel == RangeFrameChannel::Range)
    {
        const float displayValue = m_rangeHoverFrame->physicalZAt(
            index,
            displayUnit);
        return tr("%1 | %2 %3 %4")
            .arg(coordinateText,
                 channelName,
                 QString::number(displayValue, 'g', 8),
                 QString::fromUtf8(graphicsLengthUnitSymbol(displayUnit)));
    }

    return tr("%1 | %2 %3")
        .arg(coordinateText, channelName, QString::number(*value, 'g', 6));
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
    if (m_rangeHoverChannel == RangeFrameChannel::Range)
    {
        if (!m_rangeHoverFrame->rangeSampleIsValid(index))
        {
            return std::nullopt;
        }
        const float value = m_rangeHoverFrame->physicalZAt(index);
        return std::isfinite(value) ? std::optional<float>(value) : std::nullopt;
    }

    switch (m_rangeHoverChannel)
    {
    case RangeFrameChannel::Range:
        return std::nullopt;
    case RangeFrameChannel::Intensity:
        return m_rangeHoverFrame->intensitySampleIsValid(index)
            ? std::optional<float>(m_rangeHoverFrame->intensity[index])
            : std::nullopt;
    case RangeFrameChannel::Confidence:
        return m_rangeHoverFrame->confidenceSampleIsValid(index)
            ? std::optional<float>(m_rangeHoverFrame->confidence[index])
            : std::nullopt;
    }

    return std::nullopt;
}

QString ImageViewBackend::rangeChannelName() const
{
    if (m_rangeHoverFrame != nullptr)
    {
        const MeasurementFieldDescriptor* descriptor = nullptr;
        switch (m_rangeHoverChannel)
        {
        case RangeFrameChannel::Range:
            descriptor = &m_rangeHoverFrame->rangeField;
            break;
        case RangeFrameChannel::Intensity:
            descriptor = &m_rangeHoverFrame->intensityField;
            break;
        case RangeFrameChannel::Confidence:
            descriptor = &m_rangeHoverFrame->confidenceField;
            break;
        }

        if (descriptor != nullptr && !descriptor->displayName.empty())
        {
            return QString::fromStdString(descriptor->displayName);
        }
    }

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
    return m_nativeTilesActive || !m_widget->image().isNull();
}

bool ImageViewBackend::nativeTileDisplayed() const noexcept
{
    return m_nativeTileDisplayed;
}

bool ImageViewBackend::fitSamplingDisplayed() const noexcept
{
    if (!m_nativeSourceImage.has_value()
        || !m_nativeSourceImage->isValid()
        || !m_widget->isFitMode())
    {
        return false;
    }

    // Orange marks a real conversion downsample. Direct formats such as Mono8
    // ignore the Fit size and keep the full frame; the view only scales it.
    const NativeTileLayout layout = nativeTileLayout(m_nativeSourceImage->pixelFormat);
    if (layout.componentBits <= 0 || layout.componentCount <= 0)
    {
        return false;
    }

    const QSize sourceSize(m_nativeSourceImage->width, m_nativeSourceImage->height);
    return m_widget->fitPresentationSize(sourceSize) != sourceSize;
}

QRect ImageViewBackend::displayedNativeTileRect() const noexcept
{
    return m_nativeTileDisplayed ? m_displayedNativeTileRect : QRect();
}

void ImageViewBackend::setNativeTileDisplayed(const bool displayed)
{
    if (m_nativeTileDisplayed == displayed)
    {
        return;
    }

    m_nativeTileDisplayed = displayed;
    emit nativeTileDisplayedChanged(displayed);
}

QImage ImageViewBackend::analysisSourceImage() const
{
    return fullResolutionSourceImage();
}

std::optional<GraphicsImage> ImageViewBackend::analysisSourceNativeImage() const
{
    if (m_nativeSourceImage.has_value() && m_nativeSourceImage->isValid())
    {
        return m_nativeSourceImage;
    }

    return std::nullopt;
}

std::optional<RangeFrameChannel> ImageViewBackend::analysisRangeChannel() const noexcept
{
    if (m_rangeHoverFrame == nullptr)
    {
        return std::nullopt;
    }
    return m_rangeHoverChannel;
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
    clearHoverProvider();
    m_widget->setHoverSourceImage(m_viewTransform.sourceImage());
    m_widget->setImage(m_viewTransform.displayImage(), m_displayLogicalSize);
}

void ImageViewBackend::completePresentationWaiters()
{
    auto completions = std::move(m_presentationCompletions);
    m_presentationCompletions.clear();
    for (auto& completion : completions)
    {
        m_widget->whenPresented(std::move(completion));
    }
}

void ImageViewBackend::cancelPresentationWaiters()
{
    auto completions = std::move(m_presentationCompletions);
    m_presentationCompletions.clear();
    for (auto& completion : completions)
    {
        if (completion)
        {
            completion();
        }
    }
}
