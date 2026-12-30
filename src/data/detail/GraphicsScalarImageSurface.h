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
// The one rule for which cells of a scalar image take part in 3D geometry
// and picking. Explicit coverage excludes cells that are not Measured; an
// absent report keeps the existing finite-sample rule.
[[nodiscard]] inline bool scalarImageCellTakesPart(
    const GraphicsImageReader& image,
    const GraphicsRasterCoverageReport* const coverage,
    const int x, const int y) noexcept
{
    if (!std::isfinite(graphicsImageScalarAt(image, x, y))) return false;
    if (coverage == nullptr) return true;
    return graphicsRasterCoverageAt(coverage->coverage, static_cast<std::uint64_t>(x),
        static_cast<std::uint64_t>(y)) == GraphicsRasterSampleCoverage::Measured;
}

struct ScalarSurfacePixel
{
    int x = 0;
    int y = 0;
    double value = 0;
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
    const GraphicsRasterCoverageReport* coverage = nullptr;

    [[nodiscard]] std::optional<ScalarSurfacePixel> pixel(
        const GraphicsImageReader& source, const std::size_t point) const noexcept
    {
        if (source.width != width || source.height != height || point >= samples.size())
            return std::nullopt;
        const auto columns = static_cast<std::size_t>(width);
        const int x = static_cast<int>(samples[point] % columns);
        const int y = static_cast<int>(samples[point] / columns);
        if (!scalarImageCellTakesPart(source, coverage, x, y)) return std::nullopt;
        // Do not recover this measurement from a transformed Float32 vertex.
        return ScalarSurfacePixel{x, y, graphicsImageScalarAt(source, x, y)};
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
    const GraphicsImageReader& image, const std::atomic<bool>* cancelled = nullptr,
    const GraphicsRasterCoverageReport* const coverage = nullptr)
{
    if (!graphicsImageCanFormSurface(image)) return std::nullopt;

    ScalarImageSurface<Index> result;
    result.width = image.width;
    result.height = image.height;
    result.coverage = coverage;
    const auto count = static_cast<std::size_t>(image.width) * image.height;
    result.pointIds.resize(count, Index{-1});
    result.samples.reserve(count);
    for (int y = 0; y < image.height; ++y) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) return std::nullopt;
        for (int x = 0; x < image.width; ++x) {
            const auto sample = static_cast<std::size_t>(y) * image.width + x;
            if (scalarImageCellTakesPart(image, coverage, x, y)) {
                result.pointIds[sample] = static_cast<Index>(result.samples.size());
                result.samples.push_back(sample);
            }
        }
    }
    return result;
}
}
