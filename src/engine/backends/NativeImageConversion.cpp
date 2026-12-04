#include "engine/backends/NativeImageConversion.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/backends/ImageConversionPolicy.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"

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
using ImageDisplayPlan::Decoder;
using ImageDisplayPlan::MonoRows;
using ImageDisplayPlan::Plan;
using namespace NativeImageConversion;

namespace
{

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
    return std::min(
        sourceExtent - 1,
        static_cast<int>(
            static_cast<qint64>(outputCoordinate) * sourceExtent / outputExtent));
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

template<int Bits>
[[nodiscard]] unsigned packedMonoCode(const uchar* row, const int x)
{
    const auto bitOffset = static_cast<std::size_t>(x) * Bits;
    const auto* sample = row + bitOffset / 8U;
    const auto shift = bitOffset % 8U;
    unsigned word = readLittleEndian16(sample);
    if constexpr (Bits == 14)
    {
        if (shift > 2U)
            word |= static_cast<unsigned>(sample[2]) << 16U;
    }
    return (word >> shift) & ((1U << Bits) - 1U);
}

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
                    const unsigned middle = bytes[1];
                    target[x] = mapCode(bytes[0] | ((middle & 0xFU) << 8U));
                    target[x + 1] = mapCode((middle >> 4U) | (static_cast<unsigned>(bytes[2]) << 4U));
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
    const auto storageBits = plan.tile.wordAligned ? 16 : plan.componentBits;
    const auto offset = static_cast<std::size_t>(rect.x()) * storageBits / 8U;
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
        switch (plan.componentBits)
        {
        case 10: run(packedMonoCode<10>); break;
        case 12: writeMonoRows<12>(rows, output, threads, threshold,
                                  packedMonoCode<12>, mapCode); break;
        case 14: run(packedMonoCode<14>); break;
        }
        break;
    case MonoRows::WordLsb:
    {
        const unsigned mask = (1U << plan.componentBits) - 1U;
        run([mask](const uchar* row, const int x) {
            return readLittleEndian16(row + static_cast<std::size_t>(x) * 2U) & mask;
        });
        break;
    }
    case MonoRows::WordMsb:
    {
        const int shift = 16 - plan.componentBits;
        run([shift](const uchar* row, const int x) {
            return readLittleEndian16(row + static_cast<std::size_t>(x) * 2U) >> shift;
        });
        break;
    }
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
                                       const ImageColorView& view)
{
    const auto bounds=view.scalarAutoRange ? graphicsImageScalarRange(frame)
        : std::make_pair(view.scalarMinimum,view.scalarMaximum);
    const QSize size=conversionSizeFor(frame,presentationSize);
    QImage output(size, sampleFormat);
    if(output.isNull()) return {};
    for(int y=0;y<size.height();++y) {
        auto* row=output.scanLine(y);
        const int sy=sourceCoordinate(y,size.height(),frame.height);
        for(int x=0;x<size.width();++x) {
            const double value=graphicsImageScalarAt(frame,sourceCoordinate(x,size.width(),frame.width),sy);
            double level=0.0;
            if(std::isfinite(value) && std::isfinite(bounds.first) && std::isfinite(bounds.second)) {
                if(bounds.second>bounds.first) level=std::clamp((value-bounds.first)/(bounds.second-bounds.first),0.0,1.0)*255.0;
                else level=127.0;
            }
            row[x]=static_cast<uchar>(std::lround(level));
        }
    }
    return output;
}

[[nodiscard]] QImage convertBinaryImage(
    const GraphicsImage& frame,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0)
{
    if (frame.stride * 8 < frame.width)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    QImage converted(conversionSize, sampleFormat);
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
    const bool hasAlpha,
    const QImage::Format sampleFormat,
    const QSize& presentationSize,
    const int maxWorkerThreads = 0,
    const quint8 rgbMask = kRgbChannelMask)
{
    if (frame.stride * 8 < frame.width * componentBits * componentCount)
    {
        return {};
    }
    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, sampleFormat);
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
                output + x * outputComponents,
                scaleToByte(r, componentBits),
                scaleToByte(g, componentBits),
                scaleToByte(b, componentBits),
                rgbMask);
            if (hasAlpha)
                output[x * outputComponents + 3] = scaleToByte(readComponent(
                    input, componentIndex + 3, componentBits, frame.bitAlignment, wordAligned), componentBits);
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
    if (bytesPerComponent <= 0 || frame.stride < frame.width * bytesPerPixel)
    {
        return {};
    }

    const QSize conversionSize = conversionSizeFor(frame, presentationSize);
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, sampleFormat);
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
                output + x * outputComponents,
                scaleToByte(red, componentBits),
                scaleToByte(green, componentBits),
                scaleToByte(blue, componentBits),
                rgbMask);
            if (hasAlpha)
                output[x * outputComponents + 3] = scaleToByte(readComponent(
                    pixel, 3, componentBits, GraphicsImageBitAlignment::Packed, false), componentBits);
        }
    }
    return converted;
}

void convertBayer8FullInto(
    const GraphicsImage& frame,
    const BayerPattern pattern,
    const int maxWorkerThreads,
    QImage& output)
{
    const int width = frame.width;
    const int height = frame.height;
    const int stride = frame.stride;
    const auto* const source = frame.data();
    const auto raw = [&](const int x, const int y) -> std::uint32_t
    {
        return source[static_cast<std::size_t>(y) * stride + x];
    };
    const auto neighborMean = [&](const int x, const int y,
                                  const BayerChannel wanted) -> uchar
    {
        std::uint32_t total = 0U;
        std::uint32_t count = 0U;
        for (int dy = -1; dy <= 1; ++dy)
        {
            const int ny = y + dy;
            if (ny < 0 || ny >= height) continue;
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int nx = x + dx;
                if (nx < 0 || nx >= width || bayerChannelAt(pattern, nx, ny) != wanted)
                    continue;
                total += raw(nx, ny);
                ++count;
            }
        }
        return count > 0U ? static_cast<uchar>((total + count / 2U) / count)
                          : static_cast<uchar>(0);
    };
    const auto genericPixel = [&](const int x, const int y, uchar* const outputRow)
    {
        const BayerChannel own = bayerChannelAt(pattern, x, y);
        const auto value = [&](const BayerChannel wanted) -> uchar
        {
            return own == wanted ? static_cast<uchar>(raw(x, y))
                                 : neighborMean(x, y, wanted);
        };
        outputRow[x * 3] = value(BayerChannel::Red);
        outputRow[x * 3 + 1] = value(BayerChannel::Green);
        outputRow[x * 3 + 2] = value(BayerChannel::Blue);
    };
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(output.size(), kExpensiveOpenMpPixelThreshold))
    for (int y = 0; y < height; ++y)
    {
        auto* const outputRow = output.scanLine(y);
        if (y == 0 || y == height - 1 || width < 3)
        {
            for (int x = 0; x < width; ++x) genericPixel(x, y, outputRow);
            continue;
        }
        genericPixel(0, y, outputRow);
        genericPixel(width - 1, y, outputRow);
        const auto* const centerLine =
            source + static_cast<std::size_t>(y) * stride;
        const auto* const upLine = centerLine - stride;
        const auto* const downLine = centerLine + stride;
        for (int parity = 0; parity < 2; ++parity)
        {
            const int start = parity == 0 ? 2 : 1;
            if (start >= width - 1) continue;
            const BayerChannel own = bayerChannelAt(pattern, start, y);
            if (own == BayerChannel::Green)
            {
                const bool redRow = bayerChannelAt(pattern, start + 1, y)
                    == BayerChannel::Red;
                for (int x = start; x < width - 1; x += 2)
                {
                    const std::uint32_t center = centerLine[x];
                    const std::uint32_t left = centerLine[x - 1];
                    const std::uint32_t right = centerLine[x + 1];
                    const std::uint32_t up = upLine[x];
                    const std::uint32_t down = downLine[x];
                    outputRow[x * 3 + 1] = static_cast<uchar>(center);
                    if (redRow)
                    {
                        outputRow[x * 3] = static_cast<uchar>((left + right + 1U) / 2U);
                        outputRow[x * 3 + 2] = static_cast<uchar>((up + down + 1U) / 2U);
                    }
                    else
                    {
                        outputRow[x * 3] = static_cast<uchar>((up + down + 1U) / 2U);
                        outputRow[x * 3 + 2] = static_cast<uchar>((left + right + 1U) / 2U);
                    }
                }
            }
            else
            {
                for (int x = start; x < width - 1; x += 2)
                {
                    const std::uint32_t center = centerLine[x];
                    const std::uint32_t left = centerLine[x - 1];
                    const std::uint32_t right = centerLine[x + 1];
                    const std::uint32_t up = upLine[x];
                    const std::uint32_t down = downLine[x];
                    const std::uint32_t diagonal =
                        (upLine[x - 1] + upLine[x + 1] + downLine[x - 1]
                         + downLine[x + 1] + 2U) / 4U;
                    outputRow[x * 3 + 1] =
                        static_cast<uchar>((left + right + up + down + 2U) / 4U);
                    outputRow[x * 3] = static_cast<uchar>(
                        own == BayerChannel::Red ? center : diagonal);
                    outputRow[x * 3 + 2] = static_cast<uchar>(
                        own == BayerChannel::Blue ? center : diagonal);
                }
            }
        }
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
    const QImage::Format sampleFormat,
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
    if (componentBits == 8
        && rgbMask == kRgbChannelMask
        && region == frameRect
        && conversionSize == frameRect.size()
        && frame.width > 0
        && frame.height > 0)
    {
        QImage fast = makeBayerOutput(frame.width, frame.height);
        if (!fast.isNull())
        {
            convertBayer8FullInto(frame, pattern, maxWorkerThreads, fast);
            return fast;
        }
    }
    QImage converted(conversionSize, sampleFormat);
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
    const QImage::Format sampleFormat,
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
    QImage converted(conversionSize, sampleFormat);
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
        || (width & 1) != 0 || stride < width * 2)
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
    if (outputBase == nullptr || outputStride < conversionSize.width() * 4)
    {
        return {};
    }

    const YcbcrLookup& lookup = ycbcrLookup();
    const auto convertRow = [&](const int y)
    {
        const int sourceY = std::min(
            height - 1,
            static_cast<int>(static_cast<qint64>(y) * height / conversionSize.height()));
        const auto* input =
            sourceData + static_cast<std::size_t>(sourceY) * static_cast<std::size_t>(stride);
        auto* output = outputBase + static_cast<qsizetype>(y) * outputStride;
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = std::min(
                width - 1,
                static_cast<int>(static_cast<qint64>(x) * width / conversionSize.width()));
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
        return convertMono32Image(frame, plan.sampleFormat, presentationSize, scalarView);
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

std::optional<GraphicsImage> copyNativeTileSource(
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

    const int bitsPerPixel = layout.wordAligned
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
    GraphicsFrameBuilder builder;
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

/**
 * Demosaics one Bayer tile. The crop carries an aligned margin of at least one
 * sample, so interpolation at the tile border reads the true neighbors and
 * adjacent tiles meet without a seam. The margin keeps the CFA phase because
 * phase-sensitive crops start on even coordinates.
 */
QImage convertBayerTile(
    const GraphicsImage& source,
    const Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask)
{
    const QRect rect = normalizedNativeTileRect(source, plan, sourceRect);
    if (plan.decoder != Decoder::Bayer || !rect.isValid())
    {
        return {};
    }
    const QRect expanded = normalizedNativeTileRect(source, plan, rect.adjusted(-2, -2, 2, 2));
    const std::optional<GraphicsImage> cropped = copyNativeTileSource(source, plan, expanded);
    if (!cropped.has_value())
    {
        return {};
    }
    return convertBayerImage(
        *cropped,
        plan.bayerPattern,
        plan.componentBits,
        plan.sampleFormat,
        presentationSize.isValid() ? presentationSize : rect.size(),
        maxWorkerThreads,
        rgbMask,
        rect.translated(-expanded.topLeft()));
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

QString graphicsImageFormatName(const GraphicsImagePixelFormat format)
{
    return QString::fromLatin1(graphicsImagePixelFormatInfo(format).name);
}

}
