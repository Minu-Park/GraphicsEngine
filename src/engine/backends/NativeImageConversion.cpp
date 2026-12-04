#include "engine/backends/NativeImageConversion.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/backends/ImageConversionPolicy.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/ImageRenderingPolicy.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/NativePixelDecoding.h"

#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

using namespace NativePixelDecoding;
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

/** Output container with its own buffer pool, so conversions never evict each other. */
enum class ConversionOutputFormat : std::uint8_t
{
    Rgb888,
    Grayscale16
};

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

    [[nodiscard]] std::size_t freeBytes() noexcept
    {
        std::lock_guard lock(_mutex);
        return _freeBytes;
    }

private:
    static constexpr std::size_t kMaximumFreeBuffers = 2U;
    const std::size_t _maximumFreeBytes;
    std::mutex _mutex;
    std::optional<ConversionOutputKey> _key;
    std::vector<std::vector<uchar>> _free;
    std::size_t _freeBytes = 0;
};

/**
 * One static pool per output container, allocated once and never deleted: a
 * QImage cleanup can run during static teardown, after any owner is gone.
 *
 * The RGB888 pool keeps up to 384 MiB of released Bayer output. The
 * Grayscale16 pool keeps released packed-Mono output only within the adaptive
 * full-frame conversion budget, so a one-off full-resolution conversion (for
 * example a save) frees its raster when the last reference goes away.
 */
[[nodiscard]] ConversionOutputPool* conversionOutputPool(
    const ConversionOutputFormat format) noexcept
{
    static const auto pools = []() noexcept {
        std::array<ConversionOutputPool*,
                   static_cast<std::size_t>(ConversionOutputFormat::Grayscale16) + 1U>
            result{};
        try
        {
            result[static_cast<std::size_t>(ConversionOutputFormat::Rgb888)] =
                new (std::nothrow) ConversionOutputPool(384U * 1024U * 1024U);
            result[static_cast<std::size_t>(ConversionOutputFormat::Grayscale16)] =
                new (std::nothrow) ConversionOutputPool(
                    static_cast<std::size_t>(ImageRenderingPolicy::kConversionBudgetBytes));
        }
        catch (...)
        {
        }
        return result;
    }();
    return pools[static_cast<std::size_t>(format)];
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

[[nodiscard]] QImage makePooledOutput(
    const ConversionOutputFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t bytes)
{
    auto* const pool = conversionOutputPool(format);
    if (pool == nullptr)
    {
        return {};
    }
    const ConversionOutputKey key{width, height, stride};
    auto* const lease = new (std::nothrow) ConversionOutputLease{
        pool, key, pool->take(key, bytes)};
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
        lease->bytes.data(), width, height, stride,
        format == ConversionOutputFormat::Rgb888 ? QImage::Format_RGB888
                                                 : QImage::Format_Grayscale16,
        releaseConversionOutput, lease);
    if (output.isNull())
    {
        releaseConversionOutput(lease);
        return {};
    }
    return output;
}

[[nodiscard]] QImage makeBayerOutput(const int width, const int height)
{
    const auto layout = NativeImageConversion::bayerOutputLayout(width, height);
    if (!layout.has_value())
    {
        return {};
    }
    return makePooledOutput(ConversionOutputFormat::Rgb888, width, height,
                            layout->stride, layout->bytes);
}

/** @brief Checked Grayscale16 output layout with Qt's 4-byte row alignment. */
struct MonoOutputLayout
{
    int stride = 0;
    std::size_t bytes = 0;
};

[[nodiscard]] std::optional<MonoOutputLayout> monoOutputLayout(
    const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0)
    {
        return std::nullopt;
    }
    const std::int64_t widthBytes = static_cast<std::int64_t>(width) * 2;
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
    return MonoOutputLayout{stride,
                            static_cast<std::size_t>(stride)
                                * static_cast<std::size_t>(height)};
}

[[nodiscard]] QImage makeMonoOutput(const int width, const int height)
{
    const auto layout = monoOutputLayout(width, height);
    if (!layout.has_value())
    {
        return {};
    }
    return makePooledOutput(ConversionOutputFormat::Grayscale16, width, height,
                            layout->stride, layout->bytes);
}

}

namespace NativeImageConversion
{

std::size_t pooledConversionOutputFreeBytes(const QImage::Format format) noexcept
{
    ConversionOutputPool* pool = nullptr;
    if (format == QImage::Format_RGB888)
        pool = conversionOutputPool(ConversionOutputFormat::Rgb888);
    else if (format == QImage::Format_Grayscale16)
        pool = conversionOutputPool(ConversionOutputFormat::Grayscale16);
    return pool != nullptr ? pool->freeBytes() : 0U;
}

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

/**
 * @brief Returns the mono code width that selects the 16-bit Mono window.
 * @note The decoded container decides whether a width above 8 bits is usable:
 *       only Mono formats stored wider than 8 and no wider than 16 decode into
 *       a Grayscale16 image. Mono8 and Binary decode to Grayscale8, and Mono32
 *       is not a 16-bit container, so their declared widths stay metadata.
 */
quint8 declaredMonoSourceBitsFor(const GraphicsImage& image) noexcept
{
    const GraphicsImagePixelFormatInfo& info =
        graphicsImagePixelFormatInfo(image.pixelFormat);
    if (info.family != GraphicsImagePixelFamily::Mono
        || info.componentBits <= 8U
        || info.componentBits > 16U)
    {
        return 0U;
    }
    if (image.declaredMonoSourceBits > 0U && image.declaredMonoSourceBits <= 16U)
    {
        return image.declaredMonoSourceBits;
    }
    return info.componentBits;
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

[[nodiscard]] quint8 rgbWriteMask(const ImageColorView& view) noexcept
{
    if (view.model != ColorLayerModel::RGB)
    {
        return kRgbChannelMask;
    }

    const quint8 mask = static_cast<quint8>(view.mask & kRgbChannelMask);
    return mask == 0U ? kRgbChannelMask : mask;
}

/**
 * Unpacks one packed Mono row to 16-bit codes at 1:1.
 *
 * The bit order matches readPackedBits exactly: little-endian groups with
 * component i starting at bit i * componentBits. A whole group (2 pixels per
 * 3 bytes for 12-bit, 4 pixels per 5 or 7 bytes for 10- or 14-bit) reads only
 * the bytes its final sample occupies, so it stays inside the row's
 * width * componentBits bits even at the minimal stride. The last 1..3
 * samples of the row fall back to readComponent.
 */
void unpackPackedMonoRow(
    const std::uint8_t* const input,
    quint16* const output,
    const int width,
    const int componentBits,
    const GraphicsImageBitAlignment alignment)
{
    int x = 0;
    if (componentBits == 12)
    {
        for (int group = 0; group < width / 2; ++group)
        {
            const auto* const bytes = input + static_cast<std::size_t>(group) * 3U;
            const std::uint32_t middle = bytes[1];
            output[x++] = static_cast<quint16>(
                bytes[0] | ((middle & 0x0FU) << 8));
            output[x++] = static_cast<quint16>(
                (middle >> 4) | (static_cast<std::uint32_t>(bytes[2]) << 4));
        }
    }
    else if (componentBits == 10 || componentBits == 14)
    {
        const int groupBytes = componentBits == 10 ? 5 : 7;
        const std::uint64_t mask = (std::uint64_t{1U} << componentBits) - 1U;
        for (int group = 0; group < width / 4; ++group)
        {
            const auto* const bytes =
                input + static_cast<std::size_t>(group) * static_cast<std::size_t>(groupBytes);
            std::uint64_t packed = 0U;
            for (int byte = 0; byte < groupBytes; ++byte)
            {
                packed |= static_cast<std::uint64_t>(bytes[byte]) << (byte * 8);
            }
            for (int lane = 0; lane < 4; ++lane)
            {
                output[x++] = static_cast<quint16>(
                    (packed >> (componentBits * lane)) & mask);
            }
        }
    }
    for (; x < width; ++x)
    {
        output[x] = static_cast<quint16>(
            readComponent(input, x, componentBits, alignment, false));
    }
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
    const bool fullFrame = conversionSize == QSize(frame.width, frame.height);
    QImage converted;
    if (fullFrame)
    {
        // Lease pooled Grayscale16 rows so a live stream does not allocate
        // and fault fresh pages for every frame.
        converted = makeMonoOutput(frame.width, frame.height);
    }
    if (converted.isNull())
    {
        converted = QImage(conversionSize, QImage::Format_Grayscale16);
    }
    const bool wordAligned = usesWordAlignedComponents(frame, componentBits, 1);
    const int workerThreadCount = conversionWorkerThreadCount(maxWorkerThreads);
#pragma omp parallel for num_threads(workerThreadCount) if(shouldParallelizeRows(conversionSize, kLightweightOpenMpPixelThreshold))
    for (int y = 0; y < conversionSize.height(); ++y)
    {
        const int sourceY = fullFrame
            ? y
            : sourceCoordinate(y, conversionSize.height(), frame.height);
        const auto* input =
            frame.data() + static_cast<std::size_t>(sourceY) * frame.stride;
        auto* output = reinterpret_cast<quint16*>(converted.scanLine(y));
        if (fullFrame && !wordAligned)
        {
            unpackPackedMonoRow(
                input, output, frame.width, componentBits, frame.bitAlignment);
            continue;
        }
        for (int x = 0; x < conversionSize.width(); ++x)
        {
            const int sourceX = fullFrame
                ? x
                : sourceCoordinate(x, conversionSize.width(), frame.width);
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

/** Maps exact source scalars to a finite grayscale display window. */
[[nodiscard]] QImage convertMono32Image(const GraphicsImage& frame, const QSize& presentationSize,
                                       const ImageColorView& view)
{
    const auto bounds=view.scalarAutoRange ? graphicsImageScalarRange(frame)
        : std::make_pair(view.scalarMinimum,view.scalarMaximum);
    const QSize size=conversionSizeFor(frame,presentationSize);
    QImage output(size,QImage::Format_Grayscale8);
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
    const bool hasAlpha = graphicsImagePixelFormatInfo(frame.pixelFormat).alpha;
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, hasAlpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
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
    const bool hasAlpha = graphicsImagePixelFormatInfo(frame.pixelFormat).alpha;
    const int outputComponents = hasAlpha ? 4 : 3;
    QImage converted(conversionSize, hasAlpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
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

[[nodiscard]] QImage convertYcbcr422Rows(
    const std::uint8_t* const sourceData,
    const int width,
    const int height,
    const int stride,
    const bool cbFirst,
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

bool canViewRgba32(const GraphicsImage& frame) noexcept
{
    constexpr std::size_t alignment = 4;
    return frame.pixelFormat == GraphicsImagePixelFormat::RGBA32
        && reinterpret_cast<std::uintptr_t>(frame.data()) % alignment == 0
        && frame.stride % alignment == 0;
}

QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask,
    const ImageColorView& scalarView)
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
    case GraphicsImagePixelFormat::Mono32Signed:
    case GraphicsImagePixelFormat::Mono32Float:
        return convertMono32Image(frame, presentationSize, scalarView);
    case GraphicsImagePixelFormat::Binary:
        return convertBinaryImage(frame, presentationSize, maxWorkerThreads);
    case GraphicsImagePixelFormat::RGB24:
        return makeImageView(frame, QImage::Format_RGB888, 3U);
    case GraphicsImagePixelFormat::BGR24:
        return makeImageView(frame, QImage::Format_BGR888, 3U);
    case GraphicsImagePixelFormat::RGBA32:
        if (canViewRgba32(frame)
            && conversionSizeFor(frame, presentationSize) == QSize(frame.width, frame.height)
            && (rgbMask & kRgbChannelMask) == kRgbChannelMask)
        {
            return makeImageView(frame, QImage::Format_RGBA8888, 4U);
        }
        break;
    case GraphicsImagePixelFormat::YCbCr422_8:
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY:
        return convertYcbcr422Rows(
            frame.data(),
            frame.width,
            frame.height,
            frame.stride,
            graphicsImagePixelFormatInfo(frame.pixelFormat).cbFirst,
            conversionBuffer,
            presentationSize,
            maxWorkerThreads,
            rgbMask);
    default:
        break;
    }

    // Remaining formats decode by family; the table supplies bits, component
    // count, component order, and CFA phase.
    const GraphicsImagePixelFormatInfo& info = graphicsImagePixelFormatInfo(frame.pixelFormat);
    switch (info.family)
    {
    case GraphicsImagePixelFamily::Rgb:
        // RGB24 and BGR24 are direct views above; 8- and 16-bit components
        // are byte or word interleaved, 10/12/14-bit components are packed.
        if (info.componentBits == 8U || info.componentBits == 16U)
        {
            return convertInterleavedRgbImage(
                frame, info.componentBits, info.bgr, info.componentCount,
                presentationSize, maxWorkerThreads, rgbMask);
        }
        return convertPackedRgbImage(
            frame, info.componentBits, info.bgr, info.componentCount,
            presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFamily::Bayer:
        return convertBayerImage(
            frame, *bayerPatternFor(frame.pixelFormat), info.componentBits,
            presentationSize, maxWorkerThreads, rgbMask);
    case GraphicsImagePixelFamily::BiColor:
        return convertBiColorImage(
            frame, *biColorPatternFor(frame.pixelFormat), info.componentBits,
            presentationSize, maxWorkerThreads, rgbMask);
    default:
        return {};
    }
}

NativeTileLayout nativeTileLayout(const GraphicsImagePixelFormat format)
{
    // Direct-only QImage formats keep the full frame and never use native tiles.
    const GraphicsImagePixelFormatInfo& info = graphicsImagePixelFormatInfo(format);
    if (info.directQImageView || info.componentBits == 0U)
    {
        return {};
    }
    return {info.componentBits,
            info.componentCount,
            info.family == GraphicsImagePixelFamily::Bayer
                || info.family == GraphicsImagePixelFamily::BiColor,
            info.family == GraphicsImagePixelFamily::YCbCr422};
}

}

namespace
{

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

}

namespace NativeImageConversion
{

QRect normalizedNativeTileRect(const GraphicsImage& source, QRect rect)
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

}

namespace
{

[[nodiscard]] QImage convertYcbcrTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const int maxWorkerThreads,
    const quint8 rgbMask = kRgbChannelMask)
{
    const QRect rect = normalizedNativeTileRect(source, sourceRect);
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
        graphicsImagePixelFormatInfo(source.pixelFormat).cbFirst,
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

QImage convertNativeTile(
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
            *cropped, conversionBuffer, presentationSize, maxWorkerThreads, mask,
            [&]() {
                ImageColorView window=colorView;
                if(graphicsImageHasWideScalar(source.pixelFormat) && window.scalarAutoRange) {
                    const auto bounds=graphicsImageScalarRange(source);
                    window.scalarAutoRange=false; window.scalarMinimum=bounds.first; window.scalarMaximum=bounds.second;
                }
                return window;
            }());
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

QString graphicsImageFormatName(const GraphicsImagePixelFormat format)
{
    return QString::fromLatin1(graphicsImagePixelFormatInfo(format).name);
}

}
