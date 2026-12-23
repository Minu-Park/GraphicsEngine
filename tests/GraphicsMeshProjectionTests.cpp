#ifdef NDEBUG
#undef NDEBUG
#endif

#include "data/GraphicsMeshProjection.h"
#include "engine/GraphicsFrameInternals.h"

#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace
{
using GraphicsRangeGeometry::ProjectionPlane;
using GraphicsRangeGeometry::ProjectionSide;

template <typename T>
GraphicsSpan<T> samples(GraphicsFrameAssembler& builder, std::vector<T> values)
{
    auto storage = builder.adopt(std::move(values));
    assert(storage);
    return std::move(storage).value();
}

SurfaceMeshData makeMesh(GraphicsFrameAssembler& builder, ProjectionPlane plane,
                         const std::vector<float>& uvDepth, std::vector<std::uint32_t> indices,
                         GraphicsLengthUnit unit = GraphicsLengthUnit::Micrometer)
{
    std::vector<float> xyz;
    xyz.reserve(uvDepth.size());
    for (std::size_t i = 0; i < uvDepth.size(); i += 3U)
    {
        const float u = uvDepth[i];
        const float v = uvDepth[i + 1U];
        const float z = uvDepth[i + 2U];
        if (plane == ProjectionPlane::XY) xyz.insert(xyz.end(), {u, v, z});
        if (plane == ProjectionPlane::XZ) xyz.insert(xyz.end(), {u, z, v});
        if (plane == ProjectionPlane::YZ) xyz.insert(xyz.end(), {z, u, v});
    }
    SurfaceMeshData result;
    result.coordinateUnit = unit;
    result.xyz = samples(builder, std::move(xyz));
    result.triangles = samples(builder, std::move(indices));
    return result;
}

class TrackingAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t align) noexcept override
    {
        if (++count == denied) return GraphicsFrameError::Capacity;
        auto result = GraphicsFrameContext::local().allocate(bytes, align);
        if (result && count == 1U) first = result.value().backing->life();
        return result;
    }

    unsigned denied = 0;
    unsigned count = 0;
    GraphicsAllocationLifeRef first;
};

void allPlanesSidesAndLifetime()
{
    constexpr float nearDepth[]{-5.0F, -3.0F, -1.0F, -1.0F, 1.0F, 0.0F, 3.0F, 0.0F, 0.0F};
    constexpr std::uint8_t mask[]{1, 1, 1, 1, 1, 0, 1, 0, 0};

    for (const auto plane : {ProjectionPlane::XY, ProjectionPlane::XZ, ProjectionPlane::YZ})
    {
        auto allocator = std::make_shared<TrackingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsAllocationLifeRef donor;
        RangeFrame retained;
        {
            GraphicsFrameAssembler source;
            // Includes both CCW and CW windings on the foreground layer.
            const auto surface = makeMesh(
                source, plane,
                {-4, 6, -5, -2, 6, -1, -4, 8, 3, -4, 6, 6, -2, 6, 10, -4, 8, 14},
                {0, 1, 2, 3, 5, 4, 3, 4, 5});
            donor = surface.xyz.allocation()->life();

            GraphicsFrameAssembler destination(context);
            const auto back = GraphicsMeshProjection::project(destination, surface, {plane, ProjectionSide::Negative, 1.0});
            const auto front = GraphicsMeshProjection::project(destination, surface, {plane, ProjectionSide::Positive, 1.0});
            assert(back && front && allocator->count == 4U && destination.openWriteRegions() == 0U);

            for (const auto* output : {&back.value(), &front.value()})
            {
                assert(output->isValid() && output->lengthUnit == GraphicsLengthUnit::Micrometer);
                assert(output->width == 3 && output->height == 3);
                assert(output->xOffset == -4.0 && output->yOffset == 6.0);
                assert(output->xScale == 1.0 && output->yScale == 1.0 && output->zScale == 1.0 && output->zOffset == 0.0);
                for (std::size_t i = 0; i < 9U; ++i)
                {
                    assert(output->validMask[i] == mask[i]);
                    if (mask[i])
                    {
                        const float expected = nearDepth[i] + (output == &front.value() ? 11.0F : 0.0F);
                        assert(std::abs(output->zValues[i] - expected) < 1.0e-5F);
                    }
                    else
                    {
                        assert(std::isnan(output->zValues[i]));
                    }
                }
            }

            assert(front.value().zValues.allocation().get() != surface.xyz.allocation().get());
            destination.addRange("mesh-rays", front.value());
            const auto frame = std::move(destination).publish();
            assert(frame);
            retained = frame.value().ranges().front().payload;
        }
        assert(!donor.alive() && retained.isValid());
        assert(retained.zValues[4] == 12.0F && std::isnan(retained.zValues[8]));
    }
}

void deterministicBoundaryAndSharedEdges()
{
    // Shared diagonal edge x + y == 2 between two adjacent triangles forming a sloped plane z = 2*x + 3*y + 1.
    GraphicsFrameAssembler source;
    const auto quad = makeMesh(
        source, ProjectionPlane::XY,
        {0, 0, 1, 2, 0, 5, 0, 2, 7, 2, 2, 11},
        {0, 1, 2, 1, 3, 2});
    GraphicsFrameAssembler destination;
    const auto projected = GraphicsMeshProjection::project(
        destination, quad, {ProjectionPlane::XY, ProjectionSide::Positive, 0.5});
    assert(projected);
    const auto& range = projected.value();
    assert(range.width == 5 && range.height == 5);
    for (int row = 0; row < range.height; ++row)
    {
        for (int col = 0; col < range.width; ++col)
        {
            const std::size_t idx = static_cast<std::size_t>(row) * static_cast<std::size_t>(range.width)
                + static_cast<std::size_t>(col);
            assert(range.validMask[idx] == 1U);
            const double x = range.xOffset + col * range.xScale;
            const double y = range.yOffset + row * range.yScale;
            const float expected = static_cast<float>(2.0 * x + 3.0 * y + 1.0);
            assert(std::abs(range.zValues[idx] - expected) < 1.0e-5F);
        }
    }

    // Diagonal boundary policy: foreground triangle has diagonal x + y == 1 at z = 10 over background z = 0.
    // Exact on-edge sample (0.5, 0.5) is included (z = 10); genuinely outside sample (0.500000001, 0.500000001)
    // is excluded from the foreground triangle and cleanly hits the background (z = 0).
    const auto layered = makeMesh(
        source, ProjectionPlane::XY,
        {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 10, 1, 0, 10, 0, 1, 10},
        {0, 1, 2, 1, 3, 2, 4, 5, 6});
    const auto onEdge = GraphicsMeshProjection::project(
        destination, layered, {ProjectionPlane::XY, ProjectionSide::Positive, 0.5});
    const auto outsideEdge = GraphicsMeshProjection::project(
        destination, layered, {ProjectionPlane::XY, ProjectionSide::Positive, 0.500000001});
    assert(onEdge && outsideEdge);
    assert(onEdge.value().width == 3 && outsideEdge.value().width == 3);
    const std::size_t diagIdx = 1U + static_cast<std::size_t>(onEdge.value().width);
    assert(onEdge.value().validMask[diagIdx] == 1U && onEdge.value().zValues[diagIdx] == 10.0F);
    assert(outsideEdge.value().validMask[diagIdx] == 1U && outsideEdge.value().zValues[diagIdx] == 0.0F);
}

void offRayDonorTrianglesDoNotAffectHits()
{
    // Regression for the historical vtkStaticCellLocator automatic binning discrepancy:
    // adding unrelated off-ray triangles must never change whether a sample hits foreground (+10) or misses.
    const auto evaluate = [&](const bool addDonors, const bool addBack, const bool foregroundCoversProbe) {
        const float edgeU = foregroundCoversProbe ? 0.0F : -1.0e-6F;
        std::vector<float> coords{-1.0F, 0.0F, 10.0F, edgeU, 0.0F, 10.0F, edgeU, 2.0F, 10.0F};
        std::vector<std::uint32_t> tris{0, 1, 2};
        if (addBack)
        {
            coords.insert(coords.end(), {-1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, -1.0F, 2.0F, 0.0F, 1.0F, 2.0F, 0.0F});
            tris.insert(tris.end(), {3, 4, 5, 4, 6, 5});
        }
        if (addDonors)
        {
            for (int i = 0; i < 20; ++i)
            {
                const float u = static_cast<float>(-100.0 + 200.0 * i / 19.0);
                const float left = u >= 0.0F ? u - 0.25F : u;
                const float right = u >= 0.0F ? u : u + 0.25F;
                const auto base = static_cast<std::uint32_t>(coords.size() / 3U);
                coords.insert(coords.end(), {left, 0.0F, 0.0F, right, 0.0F, 0.0F, left, 0.125F, 0.0F});
                tris.insert(tris.end(), {base, base + 1U, base + 2U});
            }
        }
        GraphicsFrameAssembler source;
        const auto surface = makeMesh(source, ProjectionPlane::XY, coords, std::move(tris));
        GraphicsFrameAssembler destination;
        const auto result = GraphicsMeshProjection::project(
            destination, surface, {ProjectionPlane::XY, ProjectionSide::Positive, 1.0});
        assert(result);
        const auto& range = result.value();
        const int col = static_cast<int>(-range.xOffset);
        assert(range.yOffset == 0.0 && col >= 0 && col < range.width && range.height > 1);
        const std::size_t idx = static_cast<std::size_t>(range.width) + static_cast<std::size_t>(col);
        return std::make_pair(range.validMask[idx], range.zValues[idx]);
    };

    // When foreground triangle reaches x == 0, sample (0, 1) hits +10 with or without donor triangles.
    const auto [mNoDonors, zNoDonors] = evaluate(false, true, true);
    const auto [mWithDonors, zWithDonors] = evaluate(true, true, true);
    assert(mNoDonors == 1U && zNoDonors == 10.0F);
    assert(mWithDonors == 1U && zWithDonors == 10.0F);

    // When foreground stops at -1e-6, sample (0, 1) cleanly falls through to back (0) or misses (NaN),
    // identically with or without donor triangles.
    const auto [mBackNoDonors, zBackNoDonors] = evaluate(false, true, false);
    const auto [mBackWithDonors, zBackWithDonors] = evaluate(true, true, false);
    assert(mBackNoDonors == 1U && zBackNoDonors == 0.0F);
    assert(mBackWithDonors == 1U && zBackWithDonors == 0.0F);

    const auto [mMissNoDonors, zMissNoDonors] = evaluate(false, false, false);
    const auto [mMissWithDonors, zMissWithDonors] = evaluate(true, false, false);
    assert(mMissNoDonors == 0U && std::isnan(zMissNoDonors));
    assert(mMissWithDonors == 0U && std::isnan(zMissWithDonors));
}

void degenerateAndNonFiniteInputs()
{
    GraphicsFrameAssembler source;
    GraphicsFrameAssembler destination;

    // Coincident / collinear / vertical-in-XY triangles alone produce no coverage -> InvalidInput.
    const auto coincident = makeMesh(source, ProjectionPlane::XY, {1, 1, 5, 1, 1, 5, 1, 1, 5}, {0, 1, 2});
    const auto collinear = makeMesh(source, ProjectionPlane::XY, {0, 0, 1, 1, 1, 2, 2, 2, 3}, {0, 1, 2});
    const auto verticalWall = makeMesh(source, ProjectionPlane::XY, {0, 0, 0, 0, 2, 0, 0, 2, 5}, {0, 1, 2});
    assert(GraphicsMeshProjection::project(destination, coincident, {}).error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsMeshProjection::project(destination, collinear, {}).error() == GraphicsFrameError::InvalidInput);
    assert(GraphicsMeshProjection::project(destination, verticalWall, {}).error() == GraphicsFrameError::InvalidInput);
    assert(destination.openWriteRegions() == 0U);

    // Degenerate triangle mixed with a valid triangle is skipped cleanly.
    const auto mixed = makeMesh(
        source, ProjectionPlane::XY,
        {0, 0, 0, 0, 2, 0, 0, 2, 5, 0, 0, 3, 2, 0, 3, 0, 2, 3},
        {0, 1, 2, 3, 4, 5});
    const auto mixedRes = GraphicsMeshProjection::project(
        destination, mixed, {ProjectionPlane::XY, ProjectionSide::Positive, 1.0});
    assert(mixedRes && mixedRes.value().validMask[0] == 1U && mixedRes.value().zValues[0] == 3.0F);

    // Non-finite vertex coordinates (NaN / +Inf / -Inf) are rejected with InvalidInput.
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()})
    {
        const auto badMesh = makeMesh(source, ProjectionPlane::XY, {0, 0, bad, 2, 0, 1, 0, 2, 1}, {0, 1, 2});
        assert(GraphicsMeshProjection::project(destination, badMesh, {}).error() == GraphicsFrameError::InvalidInput);
        assert(destination.openWriteRegions() == 0U);
    }
}

void failuresAndCancellationDoNotPublish()
{
    GraphicsFrameAssembler source;
    const auto surface = makeMesh(source, ProjectionPlane::XY, {0, 0, 0, 2, 0, 0, 0, 2, 0}, {0, 1, 2});

    for (const unsigned denied : {1U, 2U})
    {
        auto allocator = std::make_shared<TrackingAllocator>();
        allocator->denied = denied;
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler destination(context);
        assert(GraphicsMeshProjection::project(destination, surface, {}).error() == GraphicsFrameError::Capacity);
        assert(allocator->count == denied && !allocator->first.alive() && destination.openWriteRegions() == 0U);
    }

    auto allocator = std::make_shared<TrackingAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler destination(context);
    const std::atomic_bool cancelled{true};
    assert(GraphicsMeshProjection::project(destination, surface, {}, &cancelled).error() == GraphicsFrameError::InvalidInput);
    assert(allocator->count == 0U && destination.openWriteRegions() == 0U);
}
}

int main()
{
    allPlanesSidesAndLifetime();
    deterministicBoundaryAndSharedEdges();
    offRayDonorTrianglesDoNotAffectHits();
    degenerateAndNonFiniteInputs();
    failuresAndCancellationDoNotPublish();
    return 0;
}
