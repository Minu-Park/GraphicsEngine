#include "engine/backends/NativeImageConversion.h"

#include "data/detail/BayerRasterRows.h"
#include "data/detail/ColorDecodeRows.h"

#include "engine/GraphicsFrameInternals.h"
#include "engine/backends/ImageConversionPolicy.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"

#include <QBitArray>
#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <omp.h>
#include <utility>
#include <vector>

using namespace NativePixelDecoding;
using GraphicsCpu::detail::packedMono12Pair;
using GraphicsCpu::detail::packedMonoCode;
using GraphicsCpu::detail::withComponentReader;
using GraphicsCpu::detail::readRgbCodes;
using ImageDisplayPlan::Decoder;
using ImageDisplayPlan::MonoRows;
using ImageDisplayPlan::Plan;
using namespace NativeImageConversion;

namespace
{

// Non-const scanLine() detaches and updates QImage state even for a unique
// image. Resolve writable storage once before workers write independent rows.
struct WritableImageRows
{
    explicit WritableImageRows(QImage& image) noexcept
        : base(image.bits()), stride(image.bytesPerLine())
    {}

    [[nodiscard]] explicit operator bool() const noexcept { return base != nullptr && stride > 0; }
    [[nodiscard]] uchar* operator[](const int row) const noexcept
    {
        return base + static_cast<qsizetype>(row) * stride;
    }

    uchar* const base;
    const qsizetype stride;
};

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

[[nodiscard]] uchar scaleToByte(const std::uint32_t value, const int bitCount)
{
    if (bitCount <= 8)
    {
        return static_cast<uchar>(value & 0xFFU);
    }
    return static_cast<uchar>(value >> (bitCount - 8));
}

using ConversionOutputKey = std::tuple<int, int, int>;

struct ConversionOutputLease
{
    class ConversionOutputPool* pool;
    ConversionOutputKey key;
    std::vector<uchar> bytes;
};

class ConversionOutputPool
{
public:
    /** @param maximumFreeBytes Upper bound of released bytes kept for reuse. */
    explicit ConversionOutputPool(const std::size_t maximumFreeBytes)
        : _maximumFreeBytes(maximumFreeBytes)
    {
        _free.reserve(kMaximumFreeBuffers);
    }

    [[nodiscard]] std::vector<uchar> take(
        const ConversionOutputKey key, const std::size_t bytes) noexcept
    {
        try
        {
            std::lock_guard lock(_mutex);
            if (_key != key)
            {
                _key = key;
                _free.clear();
                _freeBytes = 0;
            }
            if (!_free.empty())
            {
                auto result = std::move(_free.back());
                _free.pop_back();
                _freeBytes -= result.size();
                return result;
            }
            std::vector<uchar> result;
            result.resize(bytes);
            return result;
        }
        catch (...)
        {
            return {};
        }
    }

    void release(const ConversionOutputKey key, std::vector<uchar>&& bytes) noexcept
    {
        try
        {
            std::lock_guard lock(_mutex);
            if (_key != key || _free.size() >= kMaximumFreeBuffers
                || _freeBytes > _maximumFreeBytes
                || bytes.size() > _maximumFreeBytes - _freeBytes)
            {
                return;
            }
            const auto size = bytes.size();
            _free.push_back(std::move(bytes));
            _freeBytes += size;
        }
        catch (...)
        {
        }
    }

private:
    static constexpr std::size_t kMaximumFreeBuffers = 2U;
    const std::size_t _maximumFreeBytes;
    std::mutex _mutex;
    std::optional<ConversionOutputKey> _key;
    std::vector<std::vector<uchar>> _free;
    std::size_t _freeBytes = 0;
};

// The Bayer pool outlives QImage cleanup callbacks during static teardown.
[[nodiscard]] ConversionOutputPool* bayerOutputPool() noexcept
{
    static auto* const pool = []() noexcept -> ConversionOutputPool* {
        try
        {
            return new (std::nothrow) ConversionOutputPool(384U * 1024U * 1024U);
        }
        catch (...)
        {
            return nullptr;
        }
    }();
    return pool;
}

void releaseConversionOutput(void* const lease) noexcept
{
    auto* const output = static_cast<ConversionOutputLease*>(lease);
    if (output->pool != nullptr)
    {
        output->pool->release(output->key, std::move(output->bytes));
    }
    delete output;
}

[[nodiscard]] QImage makeBayerOutput(const int width, const int height)
{
    const auto layout = bayerOutputLayout(width, height);
    if (!layout)
        return {};
    auto* const pool = bayerOutputPool();
    if (pool == nullptr)
    {
        return {};
    }
    const ConversionOutputKey key{width, height, layout->stride};
    auto* const lease = new (std::nothrow) ConversionOutputLease{
        pool, key, pool->take(key, layout->bytes)};
    if (lease == nullptr)
    {
        return {};
    }
    if (lease->bytes.empty())
    {
        delete lease;
        return {};
    }
    QImage output(
        lease->bytes.data(), width, height, layout->stride,
        QImage::Format_RGB888,
        releaseConversionOutput, lease);
    if (output.isNull())
    {
        releaseConversionOutput(lease);
        return {};
    }
    return output;
}

}

namespace NativeImageConversion
{

std::optional<BayerOutputLayout> bayerOutputLayout(
    const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return std::nullopt;
    }
    const std::int64_t widthBytes = static_cast<std::int64_t>(width) * 3;
    const std::int64_t alignedStride = (widthBytes + 3) & ~std::int64_t{3};
    if (alignedStride > (std::numeric_limits<int>::max)())
    {
        return std::nullopt;
    }
    const int stride = static_cast<int>(alignedStride);
    if (height > (std::numeric_limits<int>::max)() / stride)
    {
        return std::nullopt;
    }
    return BayerOutputLayout{stride,
                             static_cast<std::size_t>(stride)
                                 * static_cast<std::size_t>(height)};
}

}

namespace
{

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
    return GraphicsCpu::detail::nearestSourceCoordinate(outputCoordinate, outputExtent, sourceExtent);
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
    GraphicsAllocationRef allocation;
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
        new ImageStorageLease{frame.pixels.allocation()});
}

void ensureConversionBuffer(QImage& buffer, const QSize size, const QImage::Format format)
{
    if (buffer.size() == size && buffer.format() == format)
    {
        return;
    }

    buffer = QImage(size, format);
}

[[nodiscard]] QImage decodeJpegImage(const GraphicsImage& frame)
{
    if (frame.data() == nullptr
        || frame.pixels.empty()
        || frame.pixels.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return {};
    }

    return QImage::fromData(
        reinterpret_cast<const uchar*>(frame.data()),
        static_cast<int>(frame.pixels.size()),
        "JPEG");
}

struct MonoSourceRows
{
    const uchar* bits;
    qsizetype stride;
    QSize size;
};

struct MonoWindow
{
    explicit MonoWindow(const ImageColorView& view)
        : mask((1U << view.monoWindowBits) - 1U),
          shift(view.monoShift),
          scale(8 - view.monoWindowBits)
    {}

    [[nodiscard]] uchar operator()(const unsigned code) const noexcept
    {
        return static_cast<uchar>(((code >> shift) & mask) << scale);
    }

    unsigned mask;
    int shift;
    int scale;
};

// Resolve the reader and writer before entering the loop. The same walk
// handles full rasters, clipped/aligned tiles and nearest-source sampling.
template<int PackedBits = 0, typename ReadCode, typename MapCode>
void writeMonoRows(const MonoSourceRows& source, QImage& output, const int workerThreadCount,
                   const std::size_t parallelThreshold, const ReadCode readCode, const MapCode mapCode)
{
    using Pixel = decltype(mapCode(0U));
    uchar* const outputBits = output.bits();
    const qsizetype outputStride = output.bytesPerLine();
    const QSize size = output.size();
    const bool oneToOne = size == source.size;
    const int width = size.width();
    const int height = size.height();

#pragma omp parallel for schedule(static) num_threads(workerThreadCount) if(workerThreadCount > 1 && shouldParallelizeRows(size, parallelThreshold))
    for (int y = 0; y < height; ++y)
    {
        const int sourceY = oneToOne ? y : sourceCoordinate(y, height, source.size.height());
        const auto* row = source.bits + static_cast<qsizetype>(sourceY) * source.stride;
        auto* target = reinterpret_cast<Pixel*>(outputBits + static_cast<qsizetype>(y) * outputStride);
        int x = 0;
        if constexpr (PackedBits == 12)
        {
            // 12-bit pairs share a byte. The last odd pixel uses the same
            // bounded single-code reader as sampled rows.
            if (oneToOne)
            {
                const auto* bytes = row;
                for (; x + 1 < width; x += 2, bytes += 3)
                {
                    const auto codes = packedMono12Pair(bytes);
                    target[x] = mapCode(codes[0]);
                    target[x + 1] = mapCode(codes[1]);
                }
            }
        }
        for (; x < width; ++x)
        {
            const int sourceX = oneToOne ? x : sourceCoordinate(x, width, source.size.width());
            target[x] = mapCode(readCode(row, sourceX));
        }
    }
}

template<typename MapCode>
void writeNativeMonoRows(const GraphicsImage& frame, const Plan& plan, const QRect& rect,
                         QImage& output, const int maxWorkerThreads, const MapCode mapCode)
{
    const auto storedBits = GraphicsImageValidation::storedBitsPerPixel(frame.pixelFormat, frame.packing);
    const auto offset = static_cast<std::size_t>(rect.x()) * static_cast<unsigned>(storedBits) / 8U;
    const auto* firstRow = frame.data() + static_cast<std::size_t>(rect.y()) * frame.stride;
    const MonoSourceRows rows{firstRow + offset, frame.stride, rect.size()};
    const bool packedFormat = plan.decoder == Decoder::PackedMono;
    const auto threshold = packedFormat ? kLightweightOpenMpPixelThreshold : kStandardOpenMpPixelThreshold;
    const int threads = maxWorkerThreads > 0 || packedFormat
        ? conversionWorkerThreadCount(maxWorkerThreads) : omp_get_max_threads();
    const auto run = [&](auto readCode) {
        writeMonoRows(rows, output, threads, threshold, readCode, mapCode);
    };

    switch (plan.monoRows)
    {
    case MonoRows::Packed:
        if (plan.componentBits == 12)
        {
            writeMonoRows<12>(rows, output, threads, threshold, packedMonoCode<12>, mapCode);
            break;
        }
        [[fallthrough]];
    case MonoRows::LowBits:
    case MonoRows::HighBits:
    case MonoRows::PackedPairs:
        withComponentReader(plan.componentBits, frame.packing, run);
        break;
    case MonoRows::LittleEndian16:
        run([](const uchar* row, const int x) {
            return readLittleEndian16(row + static_cast<std::size_t>(x) * 2U);
        });
        break;
    default:
        break;
    }
}

[[nodiscard]] QImage convertPackedMonoImage(const GraphicsImage& frame, const Plan& plan,
                                           const QSize& presentationSize, const int maxWorkerThreads)
{
    QImage output(conversionSizeFor(frame, presentationSize), plan.sampleFormat);
    if (!output.isNull())
    {
        writeNativeMonoRows(frame, plan, QRect(0, 0, frame.width, frame.height),
                            output, maxWorkerThreads,
                            [](const unsigned code) { return static_cast<quint16>(code); });
    }
    return output;
}

/** Maps exact source scalars to a finite grayscale display window. */
[[nodiscard]] QImage convertMono32Image(const GraphicsImage& frame, const QImage::Format sampleFormat,
                                       const QSize& presentationSize,
                                       const ImageColorView& view, const bool markUnavailableSamples)
{
    const auto bounds=view.scalarAutoRange ? graphicsImageScalarRange(frame)
        : std::make_pair(view.scalarMinimum,view.scalarMaximum);
    const QSize size=conversionSizeFor(frame,presentationSize);
    QImage output(size, sampleFormat);
    if(output.isNull()) return {};
    // Allocate only when an interactive presentation actually contains missing values.
    QBitArray unavailable;
    qsizetype position = 0;
    for(int y=0;y<size.height();++y) {
        auto* row=output.scanLine(y);
        const int sy=sourceCoordinate(y,size.height(),frame.height);
        for(int x=0;x<size.width();++x,++position) {
            const double value=graphicsImageScalarAt(frame,sourceCoordinate(x,size.width(),frame.width),sy);
            double level=0.0;
            const bool finite = std::isfinite(value);
            if (markUnavailableSamples && !finite) {
                if (unavailable.isEmpty())
                    unavailable.resize(static_cast<qsizetype>(size.width()) * size.height());
                unavailable.setBit(position);
            }
            if(finite && std::isfinite(bounds.first) && std::isfinite(bounds.second)) {
                if(bounds.second>bounds.first) level=std::clamp((value-bounds.first)/(bounds.second-bounds.first),0.0,1.0)*255.0;
                else level=127.0;
            }
            row[x]=static_cast<uchar>(std::lround(level));
        }
    }
    if (unavailable.isEmpty()) return output;
    // Grayscale has no spare code distinct from a valid measured shade.
    // Only a presentation containing unavailable values needs a color raster.
    QImage marked = output.convertToFormat(QImage::Format_RGB888);
    if (marked.isNull()) return {};
    // Reuse the presentation positions observed during grayscale conversion.
    // No second pass over the original source samples is needed.
    position = 0;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x, ++position) {
            if (unavailable.testBit(position))
                marked.setPixelColor(x, y, QColor(Qt::magenta));
        }
    }
    return marked;
}

[[nodiscard]] QImage convertBinaryImage(
    const GraphicsImage& frame,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0)
{
    if (static_cast<std::int64_t>(frame.stride) * 8 < frame.width)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, sampleFormat);
    const WritableImageRows outputRows(converted);
    if (!outputRows)
        return {};
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = outputRows[y];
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
    const bool hasAlpha,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask,
    const QRect& sourceRect = {})
{
    if (static_cast<std::int64_t>(frame.stride) * 8
            < static_cast<std::int64_t>(frame.width) * componentBits * componentCount)
    {
        return {};
    }
    const QRect area = sourceRect.isNull() ? QRect(0, 0, frame.width, frame.height) : sourceRect;
    const QSize conversionSize = presentationSize.isValid() ? presentationSize : area.size();
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, sampleFormat);
    const WritableImageRows outputRows(converted);
    if (!outputRows)
        return {};
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = area.y() + sourceCoordinate(
            y, conversionSize.height(), area.height());
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = outputRows[y];
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = area.x() + sourceCoordinate(
                x, conversionSize.width(), area.width());
            const auto codes = readRgbCodes(input, static_cast<std::size_t>(sourceX), componentBits,
                componentCount, bgrOrder, hasAlpha, frame.packing);
            auto* pixel = output + static_cast<std::size_t>(x) * outputComponents;
            writeRgb888(pixel, scaleToByte(codes.red, componentBits), scaleToByte(codes.green, componentBits),
                        scaleToByte(codes.blue, componentBits), rgbMask);
            if (hasAlpha)
                pixel[3] = scaleToByte(codes.alpha, componentBits);
        }
    }
    return converted;
}

[[nodiscard]] QImage convertInterleavedRgbImage(
    const GraphicsImage& frame,
    const int componentBits,
    const bool bgrOrder,
    const int componentCount,
    const bool hasAlpha,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
{
    const int bytesPerComponent = componentBits / 8;
    const int bytesPerPixel = bytesPerComponent * componentCount;
    if (bytesPerComponent <= 0
        || frame.stride < static_cast<std::int64_t>(frame.width) * bytesPerPixel)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, sampleFormat);
    const WritableImageRows outputRows(converted);
    if (!outputRows)
        return {};
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kStandardOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = sourceCoordinate(
            y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = outputRows[y];
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = sourceCoordinate(
                x, conversionSize.width(), frame.width);
            const auto codes = readRgbCodes(input, static_cast<std::size_t>(sourceX), componentBits,
                componentCount, bgrOrder, hasAlpha, GraphicsImagePacking::Packed);
            auto* pixel = output + static_cast<std::size_t>(x) * outputComponents;
            writeRgb888(pixel, scaleToByte(codes.red, componentBits), scaleToByte(codes.green, componentBits),
                        scaleToByte(codes.blue, componentBits), rgbMask);
            if (hasAlpha)
                pixel[3] = scaleToByte(codes.alpha, componentBits);
        }
    }
    return converted;
}

[[nodiscard]] constexpr GraphicsImageCfaPattern bayerPhase(const BayerPattern pattern) noexcept
{
    using Phase = GraphicsImageCfaPattern;
    switch (pattern)
    {
    case BayerPattern::RG: return Phase::RG;
    case BayerPattern::GR: return Phase::GR;
    case BayerPattern::GB: return Phase::GB;
    case BayerPattern::BG: return Phase::BG;
    }
    return Phase::None;
}

bool convertBayer8FullInto(
    const GraphicsImage& frame,
    const BayerPattern pattern,
    const int maxWorkerThreads,
    QImage& output)
{
    const WritableImageRows outputRows(output);
    if (!outputRows)
        return false;
    const auto size = output.size();
    const graphics::detail::Bayer8Rows rows{
        frame.data(), static_cast<std::size_t>(frame.stride), frame.width, frame.height,
        graphics::detail::bayer8Cell(bayerPhase(pattern))};
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(size, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < frame.height; ++y)
    {
        graphics::detail::demosaicBayer8Row(rows, y, outputRows[y]);
    }
    return true;
}

/**
 * Demosaics Bayer data into RGB888.
 *
 * @param region Source samples shown by the output, in frame coordinates; an
 *        invalid rect means the whole frame. Samples around the region are
 *        read as interpolation neighbors, so adjacent tiles meet without a seam.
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
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask,
    QRect region = QRect())
{
    if (static_cast<std::int64_t>(frame.stride) * 8 < static_cast<std::int64_t>(frame.width) * componentBits)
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
    if (componentBits == 8
        && rgbMask == kRgbChannelMask
        && region == frameRect
        && conversionSize == frameRect.size()
        && frame.width > 0
        && frame.height > 0)
    {
        QImage fast = makeBayerOutput(frame.width, frame.height);
        if (convertBayer8FullInto(frame, pattern, maxWorkerThreads, fast))
            return fast;
    }
    QImage converted(conversionSize, sampleFormat);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
    const WritableImageRows outputRows(converted);
    if (!outputRows)
        return {};
    const graphics::detail::BayerRasterRows rows(frame, bayerPhase(pattern), componentBits,
        {region.x(), region.y(), region.width(), region.height(),
         conversionSize.width(), conversionSize.height(), rgbMask});
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        rows.write(y, outputRows[y]);
    }
    return converted;
}

[[nodiscard]] QImage convertBiColorImage(
    const GraphicsImage& frame,
    const BiColorPattern pattern,
    const int componentBits,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
{
    if (std::int64_t{frame.stride} * 8 < std::int64_t{frame.width} * componentBits * 2)
    {
        return {};
    }

    const QSize conversionSize = presentationSize.isValid()
        ? presentationSize : QSize(frame.width, frame.height);
    QImage converted(conversionSize, sampleFormat);
    // Complete QImage's writable detach on the caller thread.
    auto* const outputBase = converted.bits();
    const auto outputStride = converted.bytesPerLine();
    if (!outputBase || outputStride / 3 < conversionSize.width())
        return {};

    using Phase = GraphicsImageCfaPattern;
    const auto phase = [pattern] {
        switch (pattern)
        {
        case BiColorPattern::RGBG: return Phase::RGBG;
        case BiColorPattern::GRGB: return Phase::GRGB;
        case BiColorPattern::BGRG: return Phase::BGRG;
        case BiColorPattern::GBGR: return Phase::GBGR;
        }
        return Phase::None;
    }();
    const graphics::detail::BiColorRows rows(frame, phase, componentBits,
        {0, 0, frame.width, frame.height, conversionSize.width(), conversionSize.height(), rgbMask});
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
        rows.write(y, outputBase + static_cast<qsizetype>(y) * outputStride);
    return converted;
}

[[nodiscard]] QImage convertYcbcr422Rows(
    const std::uint8_t* const sourceData,
    const int width,
    const int height,
    const int stride,
    const bool cbFirst,
    const QImage::Format sampleFormat,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask)
{
    if (sourceData == nullptr || width <= 0 || height <= 0
        || (width & 1) != 0 || stride / 2 < width)
    {
        return {};
    }
    const QSize conversionSize = presentationSize.isValid()
        ? presentationSize
        : QSize(width, height);
    ensureConversionBuffer(conversionBuffer, conversionSize, sampleFormat);
    if (conversionBuffer.isNull())
    {
        return {};
    }

    // QImage may detach when obtaining writable data. Complete that work on
    // the caller thread before workers write independent output rows.
    uchar* const outputBase = conversionBuffer.bits();
    const qsizetype outputStride = conversionBuffer.bytesPerLine();
    if (outputBase == nullptr || outputStride / 4 < conversionSize.width())
        return {};

    const graphics::detail::Ycbcr422Rows rows(sourceData, static_cast<std::size_t>(stride), cbFirst,
        {0, 0, width, height, conversionSize.width(), conversionSize.height(), rgbMask});
    const auto convertRow = [&](const int y)
    {
        rows.write(y, outputBase + static_cast<qsizetype>(y) * outputStride);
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

}

namespace NativeImageConversion
{

QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask,
    const ImageColorView& scalarView)
{
    const Plan plan = ImageDisplayPlan::forNativeDecode(
        ImageDisplayPlan::resolve(frame, {}, presentationSize), frame, presentationSize, rgbMask);
    return convertGraphicsImageToQImage(
        frame, plan, conversionBuffer, presentationSize, maxWorkerThreads, scalarView);
}

QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    const Plan& plan,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const ImageColorView& scalarView)
{
    if (!frame.isValid())
        return {};

    switch (plan.decoder)
    {
    case Decoder::SourceView:
    case Decoder::Rgba32View:
        return makeImageView(frame, plan.sampleFormat,
                             plan.componentCount * (plan.componentBits / 8U));
    case Decoder::Jpeg:
        return decodeJpegImage(frame);
    case Decoder::PackedMono:
        return convertPackedMonoImage(frame, plan, presentationSize, maxWorkerThreads);
    case Decoder::WideScalar:
        return convertMono32Image(frame, plan.sampleFormat, presentationSize, scalarView,
                                 plan.markUnavailableSamples && plan.floatingScalar);
    case Decoder::Binary:
        return convertBinaryImage(frame, plan.sampleFormat, presentationSize, maxWorkerThreads);
    case Decoder::InterleavedRgb:
        return convertInterleavedRgbImage(
            frame, plan.componentBits, plan.bgr, plan.componentCount, plan.alpha, plan.sampleFormat,
            presentationSize, maxWorkerThreads, plan.rgbMask);
    case Decoder::PackedRgb:
        return convertPackedRgbImage(
            frame, plan.componentBits, plan.bgr, plan.componentCount, plan.alpha, plan.sampleFormat,
            presentationSize, maxWorkerThreads, plan.rgbMask);
    case Decoder::Bayer:
        return convertBayerImage(frame, plan.bayerPattern, plan.componentBits, plan.sampleFormat,
                                 presentationSize, maxWorkerThreads, plan.rgbMask);
    case Decoder::BiColor:
        return convertBiColorImage(frame, plan.biColorPattern, plan.componentBits, plan.sampleFormat,
                                   presentationSize, maxWorkerThreads, plan.rgbMask);
    case Decoder::YCbCr422:
        return convertYcbcr422Rows(
            frame.data(), frame.width, frame.height, frame.stride, plan.cbFirst, plan.sampleFormat,
            conversionBuffer, presentationSize, maxWorkerThreads, plan.rgbMask);
    default:
        return {};
    }
}

QImage convertNativeMonoWindow(const GraphicsImage& source, const Plan& plan,
                               const QRect& rect, const QSize& presentationSize,
                               const int maxWorkerThreads, ImageBufferPair* const buffers)
{
    if (!source.isValid() || !rect.isValid()
        || !QRect(0, 0, source.width, source.height).contains(rect)
        || plan.stage != ImageDisplayPlan::Stage::MonoWindow)
        return {};

    // Direct Mono16 has always ignored a requested preview size.
    const QSize size = plan.decoder != Decoder::SourceView && presentationSize.isValid()
        ? presentationSize : rect.size();
    QImage local;
    QImage& output = buffers ? buffers->acquire(size, plan.displayFormat) : local;
    if (!buffers)
        output = QImage(size, plan.displayFormat);
    if (!output.isNull())
        writeNativeMonoRows(source, plan, rect, output, maxWorkerThreads, MonoWindow(plan.view));
    return output;
}

QImage windowMonoRaster(const QImage& source, const Plan& plan, ImageBufferPair& buffers)
{
    if (plan.monoRows != MonoRows::HostEndian16)
        return {};
    QImage& output = buffers.acquire(source.size(), plan.displayFormat);
    if (!output.isNull())
    {
        const MonoSourceRows rows{source.constBits(), source.bytesPerLine(), source.size()};
        writeMonoRows(rows, output, omp_get_max_threads(), kStandardOpenMpPixelThreshold,
                      [](const uchar* row, const int x) { return reinterpret_cast<const quint16*>(row)[x]; },
                      MonoWindow(plan.view));
    }
    return output;
}

QRect normalizedNativeTileRect(const GraphicsImage& source, const Plan& plan, QRect rect)
{
    const auto& layout = plan.tile;
    if (layout.componentBits <= 0 || layout.componentCount <= 0)
        return {};

    rect = rect.intersected(QRect(0, 0, source.width, source.height));
    if (!rect.isValid())
    {
        return {};
    }

    const int xAlignment = plan.tileAlignment;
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

}

namespace
{

[[nodiscard]] QImage convertYcbcrTile(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask = kRgbChannelMask)
{
    const QRect rect = normalizedNativeTileRect(source, plan, sourceRect);
    if (!rect.isValid() || !hasReadableRows(source))
    {
        return {};
    }

    const std::size_t byteOffset = static_cast<std::size_t>(rect.y())
            * static_cast<std::size_t>(source.stride)
        + static_cast<std::size_t>(rect.x()) * 2U;
    if (byteOffset >= source.pixels.size())
    {
        return {};
    }

    QImage conversionBuffer;
    return convertYcbcr422Rows(
        source.data() + byteOffset,
        rect.width(),
        rect.height(),
        source.stride,
        plan.cbFirst,
        plan.sampleFormat,
        conversionBuffer,
        presentationSize,
        maxWorkerThreads,
        rgbMask);
}

}

namespace NativeImageConversion
{

namespace
{
struct NativeTileSourceLayout
{
    QRect rect;
    std::size_t rowBytes;
    std::size_t sourceByteOffset;
    std::size_t totalBytes;
};

[[nodiscard]] std::optional<NativeTileSourceLayout> describeNativeTileSource(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect)
{
    const auto& layout = plan.tile;
    const QRect rect = normalizedNativeTileRect(source, plan, sourceRect);
    if (!rect.isValid() || !hasReadableRows(source))
    {
        return std::nullopt;
    }

    const int bitsPerPixel = layout.storedBitsPerPixel;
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
    return NativeTileSourceLayout{rect, rowBytes, sourceByteOffset, totalBytes};
}
}

std::optional<GraphicsImage> copyNativeTileSource(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect)
{
    const auto crop = describeNativeTileSource(source, plan, sourceRect);
    if (!crop) return std::nullopt;
    const auto& rect = crop->rect;
    const auto rowBytes = crop->rowBytes;
    const auto sourceByteOffset = crop->sourceByteOffset;
    const auto totalBytes = crop->totalBytes;
    GraphicsFrameAssembler builder;
    auto reserved = builder.reserve<std::uint8_t>(totalBytes);
    if (!reserved)
    {
        return std::nullopt;
    }
    GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
    for (int y = 0; y < rect.height(); ++y)
    {
        const auto* sourceRow = source.data()
            + static_cast<std::size_t>(rect.y() + y) * source.stride
            + sourceByteOffset;
        std::memcpy(
            region.data() + static_cast<std::size_t>(y) * rowBytes,
            sourceRow,
            rowBytes);
    }

    GraphicsImage cropped = source;
    cropped.pixels = builder.seal(std::move(region));
    cropped.width = rect.width();
    cropped.height = rect.height();
    cropped.stride = static_cast<int>(rowBytes);
    return cropped;
}

QImage convertBayerTile(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask)
{
    const QRect rect = normalizedNativeTileRect(source, plan, sourceRect);
    if (plan.decoder != Decoder::Bayer || !rect.isValid() || !hasReadableRows(source))
    {
        return {};
    }
    return convertBayerImage(
        source,
        plan.bayerPattern,
        plan.componentBits,
        plan.sampleFormat,
        presentationSize.isValid() ? presentationSize : rect.size(),
        maxWorkerThreads,
        rgbMask,
        rect);
}

QImage convertNativeTile(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const ImageColorView& colorView,
    const int maxWorkerThreads)
{
    if (plan.stage == ImageDisplayPlan::Stage::MonoWindow)
    {
        // Tiles read the source rows in place, so they use the source's row
        // reader. A narrow edge tile is no different from the full frame.
        const QRect rect = normalizedNativeTileRect(source, plan, sourceRect);
        return convertNativeMonoWindow(source, plan, rect, presentationSize, maxWorkerThreads);
    }

    QImage image;
    switch (plan.decoder)
    {
    case Decoder::YCbCr422:
        image = convertYcbcrTile(source, plan, sourceRect, presentationSize, maxWorkerThreads, plan.rgbMask);
        break;
    case Decoder::Bayer:
        image = convertBayerTile(source, plan, sourceRect, presentationSize, maxWorkerThreads, plan.rgbMask);
        break;
    case Decoder::PackedRgb:
    {
        // Use the same normalized crop and layout acceptance as the old
        // materialized source tile. RGB has no neighbouring-pixel conversion;
        // the existing packed/word reader can address the original row directly.
        const auto crop = describeNativeTileSource(source, plan, sourceRect);
        if (!crop || GraphicsImageValidation::layoutFailure(
                source.pixelFormat, source.packing, crop->rect.width(), crop->rect.height(),
                static_cast<int>(crop->rowBytes), crop->totalBytes) != GraphicsImageFailure::None
            || static_cast<std::int64_t>(crop->rowBytes) * 8
                < static_cast<std::int64_t>(crop->rect.width()) * plan.componentBits * plan.componentCount)
            return {};
        image = convertPackedRgbImage(source, plan.componentBits, plan.bgr, plan.componentCount,
            plan.alpha, plan.sampleFormat, presentationSize, maxWorkerThreads, plan.rgbMask, crop->rect);
        break;
    }
    default:
    {
        const auto cropped = copyNativeTileSource(source, plan, sourceRect);
        if (!cropped)
            return {};

        ImageColorView window = colorView;
        if (plan.decoder == Decoder::WideScalar && window.scalarAutoRange)
        {
            const auto bounds = graphicsImageScalarRange(source);
            window.scalarAutoRange = false;
            window.scalarMinimum = bounds.first;
            window.scalarMaximum = bounds.second;
        }
        const Plan decodePlan = ImageDisplayPlan::forNativeDecode(
            plan, *cropped, presentationSize, plan.rgbMask);
        QImage conversionBuffer;
        image = convertGraphicsImageToQImage(
            *cropped, decodePlan, conversionBuffer, presentationSize, maxWorkerThreads, window);
        break;
    }
    }
    if (image.isNull() || plan.stage == ImageDisplayPlan::Stage::RgbMask)
        return image; // The tile decoder already applied its RGB write mask.

    ImageDisplayTransform transform;
    transform.setSourceImage(image, plan);
    return transform.displayImage();
}

QString graphicsImageFormatName(const GraphicsImage& image)
{
    const auto& info = graphicsImagePixelFormatInfo(image.pixelFormat);
    const QString name = QString::fromLatin1(info.name);
    if (info.componentBits <= 8U || info.componentBits >= 16U)
        return name;
    switch (image.packing)
    {
    case GraphicsImagePacking::Packed: return name + QStringLiteral(" Packed");
    case GraphicsImagePacking::PackedPairs: return name + QStringLiteral(" Packed Pairs");
    case GraphicsImagePacking::LowBits:
    case GraphicsImagePacking::HighBits: break;
    }
    return name;
}

}
