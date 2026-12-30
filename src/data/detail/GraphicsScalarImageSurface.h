#pragma once

#include "data/GraphicsImageReader.h"

#include "data/detail/GraphicsOrganizedQuad.h"
#include "engine/GraphicsImageScalar.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <vector>

namespace GraphicsGeometryDetail
{
struct ScalarSurfacePixel
{
    int x = 0;
    int y = 0;
    double value = 0; // Nearest double for drawing.
    GraphicsNumber storedValue; // Stored sample for the detailed readout.
    GraphicsSampleType type = GraphicsSampleType::Unknown;
    unsigned bits = 0U;
};

// Renderer-independent compact topology. It owns no image data or numeric
// staging array. Callers read samples from the same immutable source image.
template<class Index = std::int64_t>
struct ScalarImageSurface
{
    static_assert(std::is_integral_v<Index> && std::is_signed_v<Index>);

    int width = 0;
    int height = 0;
    std::vector<Index> pointIds;
    std::vector<std::size_t> samples;

    [[nodiscard]] std::optional<ScalarSurfacePixel> pixel(
        const GraphicsImageReader& source, const std::size_t point) const noexcept
    {
        if (source.width != width || source.height != height || point >= samples.size())
            return std::nullopt;
        const auto columns = static_cast<std::size_t>(width);
        const int x = static_cast<int>(samples[point] % columns);
        const int y = static_cast<int>(samples[point] / columns);
        // Do not recover this measurement from a transformed Float32 vertex.
        const auto& channel = source.channel(0);
        if (source.info.family == GraphicsImagePixelFamily::Channels)
        {
            const auto exact = source.samples(0).exactValue(x, y);
            if (!exact || !std::isfinite(exact->toDouble())) return std::nullopt;
            return ScalarSurfacePixel{x, y, exact->toDouble(), *exact, channel.type, channel.bits};
        }
        const double value = graphicsImageScalarAt(source, x, y);
        if (!std::isfinite(value)) return std::nullopt;
        return ScalarSurfacePixel{x, y, value, GraphicsNumber(value), channel.type, channel.bits};
    }

    template<class Append>
    void visitTriangles(Append&& append) const
    {
        for (int y = 0; y < height - 1; ++y) {
            for (int x = 0; x < width - 1; ++x) {
                const auto sample = static_cast<std::size_t>(y) * width + x;
                visitOrganizedQuadTriangles(pointIds[sample], pointIds[sample + 1],
                    pointIds[sample + width], pointIds[sample + width + 1], append);
            }
        }
    }
};

template<class Index = std::int64_t>
[[nodiscard]] std::optional<ScalarImageSurface<Index>> prepareScalarImageSurface(
    const GraphicsImageReader& image, const std::atomic<bool>* cancelled = nullptr)
{
    if (!graphicsImageCanFormSurface(image)) return std::nullopt;

    ScalarImageSurface<Index> result;
    result.width = image.width;
    result.height = image.height;
    const auto count = static_cast<std::size_t>(image.width) * image.height;
    result.pointIds.resize(count, Index{-1});
    result.samples.reserve(count);
    for (int y = 0; y < image.height; ++y) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) return std::nullopt;
        for (int x = 0; x < image.width; ++x) {
            const auto sample = static_cast<std::size_t>(y) * image.width + x;
            if (std::isfinite(graphicsImageScalarAt(image, x, y))) {
                result.pointIds[sample] = static_cast<Index>(result.samples.size());
                result.samples.push_back(sample);
            }
        }
    }
    return result;
}
}
