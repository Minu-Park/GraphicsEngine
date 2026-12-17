#ifdef NDEBUG
#undef NDEBUG
#endif

#include <data/GraphicsMeshProjection.h>
#include <engine/GraphicsFrameBuilder.h>

#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <memory>
#include <iostream>
#include <iomanip>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

std::optional<float> legacyXyPositiveRay(const SurfaceMeshData& mesh, double x, double y, double spacing);

namespace
{
using GraphicsRangeGeometry::ProjectionPlane;
using GraphicsRangeGeometry::ProjectionSide;

template <typename T>
GraphicsSpan<T> samples(GraphicsFrameBuilder& builder, std::vector<T> values)
{
    auto storage = builder.adopt(std::move(values));
    assert(storage);
    return std::move(storage).value();
}

SurfaceMeshData mesh(GraphicsFrameBuilder& builder, ProjectionPlane plane,
                     const std::vector<float>& uvDepth, std::vector<std::uint32_t> indices)
{
    std::vector<float> xyz;
    for (std::size_t i = 0; i < uvDepth.size(); i += 3) {
        const auto u = uvDepth[i], v = uvDepth[i + 1], z = uvDepth[i + 2];
        if (plane == ProjectionPlane::XY) xyz.insert(xyz.end(), {u, v, z});
        if (plane == ProjectionPlane::XZ) xyz.insert(xyz.end(), {u, z, v});
        if (plane == ProjectionPlane::YZ) xyz.insert(xyz.end(), {z, u, v});
    }
    SurfaceMeshData result;
    result.coordinateUnit = GraphicsLengthUnit::Micrometer;
    result.xyz = samples(builder, std::move(xyz));
    result.triangles = samples(builder, std::move(indices));
    return result;
}

class Grants final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t align) noexcept override
    {
        if (++count == denied) return GraphicsFrameError::Capacity;
        auto result = GraphicsFrameContext::local().allocate(bytes, align);
        if (result && count == 1) first = result.value().backing->life();
        return result;
    }
    unsigned denied = 0;
    unsigned count = 0;
    GraphicsAllocationLifeRef first;
};

#ifdef _WIN32
void checkLoadedWindowsModules()
{
    HANDLE snapshot = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 4; ++attempt) {
        snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        if (snapshot != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH)
            break;
    }
    assert(snapshot != INVALID_HANDLE_VALUE);
    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    assert(Module32FirstW(snapshot, &module));
    unsigned verified = 0;
    do {
        std::wstring name(module.szModule);
        for (auto& c : name)
            if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (name.compare(0, 3, L"lib") == 0) name.erase(0, 3);
        constexpr const wchar_t* forbidden[]{L"qt", L"vtkrendering", L"vtkinteraction", L"vtkviews",
            L"vtkguisupport", L"opengl", L"glx", L"egl", L"gl.", L"gles", L"gldispatch", L"x11",
            L"xcb", L"wayland", L"d3d", L"dxgi", L"dcomp", L"dwmapi"};
        for (const auto* prefix : forbidden) {
            if (name.find(prefix) == 0) {
                std::wcerr << L"Unexpected graphics module loaded: " << module.szModule << L'\n';
                assert(false);
            }
        }
        ++verified;
    } while (Module32NextW(snapshot, &module));
    const DWORD ended = GetLastError();
    CloseHandle(snapshot);
    assert(ended == ERROR_NO_MORE_FILES && verified != 0);
    std::cout << "Verified " << verified << " loaded Windows modules after mesh projection\n";
}
#endif

void layersAndLifetime()
{
    constexpr float nearDepth[]{-5, -3, -1, -1, 1, 0, 3, 0, 0};
    constexpr std::uint8_t mask[]{1, 1, 1, 1, 1, 0, 1, 0, 0};
    for (auto plane : {ProjectionPlane::XY, ProjectionPlane::XZ, ProjectionPlane::YZ}) {
        auto allocator = std::make_shared<Grants>();
        GraphicsFrameContext context(allocator);
        GraphicsAllocationLifeRef donor;
        RangeFrame retained;
        {
            GraphicsFrameBuilder source;
            const auto surface = mesh(source, plane, {-4, 6, -5, -2, 6, -1, -4, 8, 3,
                -4, 6, 6, -2, 6, 10, -4, 8, 14}, {0, 1, 2, 3, 5, 4, 3, 4, 5});
            donor = surface.xyz.allocation()->life();
            GraphicsFrameBuilder destination(context);
            const auto back = GraphicsMeshProjection::project(destination, surface, {plane, ProjectionSide::Negative, 1});
            const auto front = GraphicsMeshProjection::project(destination, surface, {plane, ProjectionSide::Positive, 1});
            assert(back && front && allocator->count == 4 && destination.openWriteRegions() == 0);
            for (const auto* output : {&back.value(), &front.value()}) {
                assert(output->isValid() && output->lengthUnit == GraphicsLengthUnit::Micrometer);
                assert(output->width == 3 && output->height == 3);
                assert(output->xOffset == -4 && output->yOffset == 6);
                assert(output->xScale == 1 && output->yScale == 1 && output->zScale == 1 && output->zOffset == 0);
                for (std::size_t i = 0; i < 9; ++i) {
                    assert(output->validMask[i] == mask[i]);
                    if (mask[i])
                        assert(std::abs(output->zValues[i] - (nearDepth[i] + (output == &front.value() ? 11 : 0))) < 1.0e-5F);
                    else
                        assert(std::isnan(output->zValues[i]));
                }
            }
            assert(front.value().zValues.allocation().get() != surface.xyz.allocation().get());
            destination.addRange("mesh-rays", front.value());
            const auto frame = std::move(destination).publish();
            assert(frame);
            retained = frame.value().ranges().front().payload;
        }
        assert(!donor.alive() && retained.isValid());
        assert(retained.zValues[4] == 12 && std::isnan(retained.zValues[8]));
    }
}

void nearEdgeUsesVtkTolerance()
{
    constexpr auto plane = ProjectionPlane::XY;
    GraphicsFrameBuilder source;
    // Above a solid square, the triangle's diagonal is exactly x+y==1.
    const auto surface = mesh(source, plane, {0,0,0, 1,0,0, 0,1,0, 1,1,0, 0,0,10, 1,0,10, 0,1,10},
        {0,1,2, 1,3,2, 4,5,6});
    GraphicsFrameBuilder destination;
    const auto belowTolerance = GraphicsMeshProjection::project(
        destination, surface, {plane, ProjectionSide::Positive, .500000001});
    const auto aboveTolerance = GraphicsMeshProjection::project(
        destination, surface, {plane, ProjectionSide::Positive, .500000010});
    assert(belowTolerance && aboveTolerance);
    const auto index = 1U + static_cast<unsigned>(belowTolerance.value().width);
    assert(belowTolerance.value().width == 3 && aboveTolerance.value().width == 3);
    assert(belowTolerance.value().validMask[index] == 1 && aboveTolerance.value().validMask[index] == 1);
    for (const auto& probe : {std::make_pair(.500000001, &belowTolerance.value()),
                              std::make_pair(.500000010, &aboveTolerance.value())}) {
        const auto expected = legacyXyPositiveRay(surface, probe.first, probe.first, probe.first);
        assert(expected && probe.second->zValues[index] == *expected);
        std::cout << "Legacy near-edge ray (spacing " << std::setprecision(12) << probe.first
                  << "): " << *expected << '\n';
    }
}

void spatialBinsPreserveLegacyNearEdgeHits()
{
    constexpr auto plane = ProjectionPlane::XY;
    const auto depthAtProbe = [&](bool addDonors, bool addBack) {
        std::vector<float> coordinates{-1,0,10, -1.0e-9F,0,10, -1.0e-9F,2,10};
        std::vector<std::uint32_t> triangles{0, 1, 2};
        if (addBack) {
            coordinates.insert(coordinates.end(), {-1,0,0, 1,0,0, -1,2,0, 1,2,0});
            triangles.insert(triangles.end(), {3,4,5, 4,6,5});
        }
        if (addDonors)
            for (int i = 0; i < 20; ++i) {
                const float u = static_cast<float>(-100.0 + 200.0 * i / 19.0);
                const float left = u >= 0 ? u - .25F : u;
                const float right = u >= 0 ? u : u + .25F;
                const auto base = static_cast<std::uint32_t>(coordinates.size() / 3);
                coordinates.insert(coordinates.end(), {left,0,0, right,0,0, left,.125F,0});
                triangles.insert(triangles.end(), {base, base + 1, base + 2});
            }
        GraphicsFrameBuilder source;
        const auto surface = mesh(source, plane, coordinates, std::move(triangles));
        GraphicsFrameBuilder destination;
        const auto result = GraphicsMeshProjection::project(destination, surface, {plane, ProjectionSide::Positive, 1});
        assert(result);
        const auto& range = result.value();
        const auto column = static_cast<int>(-range.xOffset);
        assert(range.yOffset == 0 && column >= 0 && column < range.width && range.height > 1);
        const auto index = static_cast<std::size_t>(range.width + column);
        const auto expected = legacyXyPositiveRay(surface, 0, 1, 1);
        assert((range.validMask[index] != 0) == expected.has_value());
        if (expected) assert(range.zValues[index] == *expected);
        else assert(std::isnan(range.zValues[index]));
        return expected;
    };
    // Off-ray cells change vtkStaticCellLocator's automatic partitioning.
    // Do not replace locator behavior by triangle-footprint membership.
    const auto noDonors = depthAtProbe(false, true);
    const auto throughToBack = depthAtProbe(true, true);
    const auto miss = depthAtProbe(true, false);
    // The historical outcomes differ across VTK versions. Keep the
    // observation in the log and require parity within the active version.
    const auto report = [](std::optional<float> depth) {
        return depth ? std::to_string(*depth) : std::string("miss");
    };
    std::cout << "Legacy bin ray (no donors, donors/back, donors/no back): "
              << report(noDonors) << ", " << report(throughToBack) << ", " << report(miss) << '\n';
}

void failuresDoNotPublish()
{
    constexpr auto plane = ProjectionPlane::XY;
    GraphicsFrameBuilder source;
    const auto surface = mesh(source, plane, {0,0,0, 2,0,0, 0,2,0}, {0,1,2});
    const auto coincident = mesh(source, plane, {1,1,5, 1,1,5, 1,1,5}, {0,1,2});
    for (auto denied : {1U, 2U}) {
        auto allocator = std::make_shared<Grants>();
        allocator->denied = denied;
        GraphicsFrameContext context(allocator);
        GraphicsFrameBuilder destination(context);
        assert(GraphicsMeshProjection::project(destination, surface, {}).error() == GraphicsFrameError::Capacity);
        assert(allocator->count == denied && !allocator->first.alive() && destination.openWriteRegions() == 0);
    }
    auto allocator = std::make_shared<Grants>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameBuilder destination(context);
    const std::atomic_bool cancelled{true};
    assert(GraphicsMeshProjection::project(destination, surface, {}, &cancelled).error() == GraphicsFrameError::InvalidInput);
    assert(allocator->count == 0);
    assert(GraphicsMeshProjection::project(destination, coincident, {}).error() == GraphicsFrameError::InvalidInput);
    assert(!allocator->first.alive() && destination.openWriteRegions() == 0);
}
}

int main()
{
    layersAndLifetime();
    nearEdgeUsesVtkTolerance();
    spatialBinsPreserveLegacyNearEdgeHits();
    failuresDoNotPublish();
#ifdef _WIN32
    checkLoadedWindowsModules();
#endif
}
