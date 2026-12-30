#pragma once

#include "GraphicsResourceHandle.h"
#include "detail/GraphicsImageCodeReaders.h"

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/** One channel of an image. Positions are in bits and only known if the rows can be read directly.
 * For split pairs the two low fields start at 8 and 12, the high bytes at 0 and 16. */
struct GraphicsImageChannel
{
    GraphicsChannelRole role = GraphicsChannelRole::Unknown;
    GraphicsSampleType type = GraphicsSampleType::Unsigned;
    unsigned bits = 0;
    unsigned firstBit = 0;
    unsigned step = 0;
    unsigned columnsPerSample = 1;
    bool splitPair = false;
};

/** Which loop reads the samples. */
enum class GraphicsImagePixelFamily : std::uint8_t
{
    Unknown,
    Mono,
    Binary,
    Rgb,
    YCbCr422,
    Bayer,
    BiColor,
    Jpeg,
    /** Any other arrangement: each channel has its own reader, and the display shows a converted copy. */
    Channels
};

struct GraphicsImageLayout
{
    GraphicsImagePixelFamily family = GraphicsImagePixelFamily::Unknown;
    /** Also set for a verified Bayer or BiColor arrangement read through generic Channels. */
    GraphicsImageCfaPattern cfa = GraphicsImageCfaPattern::None;
    GraphicsSampleType type = GraphicsSampleType::Unsigned;
    int componentBits = 0;
    int componentCount = 0;
    bool bgr = false;
    bool alpha = false;
    bool cbFirst = false;
    /** One number per pixel that visitScalar() reads. */
    bool scalar = false;

    bool biColor() const noexcept
    {
        using Phase = GraphicsImageCfaPattern;
        return cfa == Phase::RGBG || cfa == Phase::GRGB || cfa == Phase::BGRG || cfa == Phase::GBGR;
    }
    bool mono(int bits) const noexcept
    {
        return family == GraphicsImagePixelFamily::Mono && componentBits == bits;
    }
    bool sameFormat(const GraphicsImageLayout& other) const noexcept
    {
        return family == other.family && cfa == other.cfa && type == other.type
            && componentBits == other.componentBits && componentCount == other.componentCount
            && bgr == other.bgr && alpha == other.alpha && cbFirst == other.cbFirst && scalar == other.scalar;
    }
    bool rgba32() const noexcept
    {
        return alpha && !bgr && componentBits == 8;
    }
    /** Rows that Qt shows as they are. */
    bool raster() const noexcept
    {
        return mono(8) || mono(16) || (family == GraphicsImagePixelFamily::Rgb
            && componentBits == 8 && componentCount == 3);
    }
};

/**
 * @brief Reads the samples of an image. Open it once per operation and do not store it.
 *
 * The usual arrangements have `data()` and `stride`, so that loops read their rows directly. All others, and images with
 * missing samples, have the family Channels and no `data()`: visit() and stored() read them through their channels.
 */
class GraphicsImageReader
{
public:
    GraphicsImageReader(const GraphicsImageHandle& source);

    bool isValid() const noexcept { return valid; }
    /** First row, or the first byte of a JPEG image. Null for the family Channels. */
    const std::uint8_t* data() const noexcept { return bytes.data(); }
    /** Readable bytes from data(). The last row can end without padding. */
    std::size_t size() const noexcept { return bytes.size(); }
    std::size_t channelCount() const noexcept { return count; }
    const GraphicsImageChannel& channel(std::size_t i) const noexcept { return channels[i]; }
    std::optional<std::size_t> find(GraphicsChannelRole role) const noexcept
    {
        for (std::size_t i = 0; i < count; ++i)
            if (channels[i].role == role) return i;
        return std::nullopt;
    }
    /** The reader of a channel of the family Channels, in the order of channel(). */
    const GraphicsChannelReader& samples(std::size_t i) const noexcept { return readers[i]; }
    /** The name of a standard format, or what the samples are. */
    std::string_view name() const noexcept;
    bool isStandardFormat() const noexcept;
    /** The colors of luma and chroma that the producer or the name of the format states. */
    GraphicsColorDescription color() const noexcept;
    /** Whether luma and chroma are shown with a matrix or a range that nobody stated. */
    bool assumesColor() const noexcept;

    /** The same rows without their surroundings. The first pixel must begin at a byte. Nothing is copied. */
    GraphicsImageReader cropped(int x, int y, int columns, int rows) const
    {
        GraphicsImageReader result = *this;
        const auto first = std::size_t(y) * stride + std::size_t(x) * storedBits / 8U;
        const auto last = std::size_t(rows - 1) * stride + (std::size_t(columns) * storedBits + 7U) / 8U;
        result.bytes = bytes.subspan(first, last);
        result.width = columns;
        result.height = rows;
        return result;
    }

    // For scalar images. Keep the original non-finite value in profiles.
    template<class Body>
    void visitScalar(Body&& body) const
    {
        if (!valid || !info.scalar) return;
        if (info.mono(8)) body(Words<std::uint8_t>{data(), stride});
        else if (info.mono(16)) body(Words<std::uint16_t>{data(), stride});
        else if (info.mono(32)) {
            if (info.type == GraphicsSampleType::Signed) body(Words<std::int32_t>{data(), stride});
            else if (info.type == GraphicsSampleType::Float) body(Words<float>{data(), stride});
            else body(Words<std::uint32_t>{data(), stride});
        }
        else if (info.mono(64)) body(Words<double>{data(), stride});
        else readers.front().visit(body);
    }

    /** The visitor reads in-bounds coordinates. A non-finite result is invalid. */
    template<class Body>
    void visit(std::size_t index, Body&& body) const
    {
        if (!valid || index >= count) return;
        const auto& c = channels[index];
        if (info.family == GraphicsImagePixelFamily::Channels) readers[index].visit(body);
        else if (info.scalar) visitScalar(body);
        else if (c.bits == 1) body(Binary{*this});
        else GraphicsCpu::detail::withComponentReader(c.bits, packing, [&](auto read) {
            const unsigned word = storedBits / info.componentCount;
            body(Components<decltype(read)>{*this, c.firstBit / word, c.step / word, c.columnsPerSample, read});
        });
    }

    /** A single in-bounds code of a validated mono or Bayer image, at most 16 bits. */
    GRAPHICSENGINE_SAMPLE_INLINE unsigned code(int x, int y) const noexcept
    {
        return GraphicsCpu::detail::readComponent(row(y), x, info.componentBits, packing);
    }

    double stored(std::size_t index, int x, int y) const noexcept
    {
        double value = invalid();
        if (x < 0 || y < 0 || x >= width || y >= height) return value;
        if (info.family == GraphicsImagePixelFamily::Channels) {
            if (index < count) value = readers[index].value(x, y).value_or(invalid());
        }
        else
            visit(index, [&](const auto& samples) { value = samples(x, y); });
        return std::isfinite(value) ? value : invalid();
    }

    GraphicsImageHandle handle;
    GraphicsImageLayout info;
    /** `storedBits` lie between two pixels of a row. */
    int width = 0, height = 0, stride = 0, storedBits = 0;
    /** Bits that the sensor delivers, or zero if it is not known that they are fewer. */
    std::uint8_t significantBits = 0;
    ImageSampleOrder packing = ImageSampleOrder::Packed;

private:
    static constexpr double invalid() noexcept { return std::numeric_limits<double>::quiet_NaN(); }
    const std::uint8_t* row(int y) const noexcept { return data() + static_cast<std::size_t>(y) * stride; }
    template<class T> struct Words {
        const std::uint8_t* data;
        int stride;
        GRAPHICSENGINE_SAMPLE_INLINE T operator()(int x, int y) const noexcept
        {
            const auto* pixel = data + std::size_t(y) * stride + std::size_t(x) * sizeof(T);
            if constexpr (sizeof(T) == 2) return GraphicsCpu::detail::readLittleEndian16(pixel);
            T value;
            std::memcpy(&value, pixel, sizeof(T));
            return value;
        }
    };
    struct Binary {
        const GraphicsImageReader& image;
        GRAPHICSENGINE_SAMPLE_INLINE double operator()(int x, int y) const noexcept { return (image.row(y)[x / 8] >> (x % 8)) & 1; }
    };
    template<class Read> struct Components {
        const GraphicsImageReader& image;
        unsigned offset, step, period;
        Read read;
        GRAPHICSENGINE_SAMPLE_INLINE double operator()(int x, int y) const noexcept
        {
            return read(image.row(y), std::size_t(x / period) * step + offset);
        }
    };
    bool openRows(const GraphicsSampleComponent& component, const GraphicsChannelLayout& layout);
    const GraphicsRegisteredFormat* standardFormat() const noexcept;

    GraphicsSpan<std::uint8_t> bytes;
    std::array<GraphicsImageChannel, 4> channels{};
    std::vector<GraphicsChannelReader> readers;
    const GraphicsSampleComponent* component = nullptr;
    std::size_t count = 0;
    bool valid = false;
};

#include "detail/GraphicsImageReaderOpen.h"

/** The standard name of the format of @p image, or what its samples are and how many bits each has. */
[[nodiscard]] inline std::string graphicsImageFormatDescription(const GraphicsImageReader& image)
{
    std::string text(image.name());
    if (!image.isStandardFormat() && image.info.componentBits != 0)
    {
        text += ' ';
        text += std::to_string(image.info.componentBits);
    }
    return text;
}
