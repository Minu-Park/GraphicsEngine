#include "engine/GraphicsDiagnosticBuffers.h"
#include "SurfaceRenderPath.h"
#include "engine/GraphicsImageScalar.h"

#include "graphics/vtk/VtkScalarColorMapping.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkDoubleArray.h>
#include <vtkIdTypeArray.h>
#include <vtkLookupTable.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
constexpr std::array<double, 3> kNeutralColor{0.82, 0.82, 0.86};

/**
 * Grid samples below which range loops stay serial. Waking a full OpenMP
 * team costs more than the loop for small grids (GE-41); larger grids keep
 * full-core teams per the measured thread policy (D3).
 */
constexpr std::size_t kParallelSampleThreshold = 65536U;

[[nodiscard]] double clampUnit(const double value) noexcept
{
    return std::clamp(value, 0.0, 1.0);
}

[[nodiscard]] bool isSurfacePointRenderable(const RangeFrame& frame,
                                            const std::size_t index,
                                            const int x,
                                            const int y) noexcept
{
    if (!frame.validMask.empty() && frame.validMask[index] == 0U)
    {
        return false;
    }

    return std::isfinite(frame.heightMapXAt(index, x))
        && std::isfinite(frame.heightMapYAt(index, y))
        && std::isfinite(frame.physicalZAt(index));
}

}

void SurfaceRenderPath::rebuildRangeTopology(const RangeFrame& frame,
                                             const std::vector<std::uint8_t>& renderable,
                                             const bool parallel)
{
    // Output order is identical to a serial row-major build: point IDs follow
    // renderable samples in row-major order, and each grid cell emits triangle
    // A (p00, p10, p11) before triangle B (p00, p11, p01). Per-row counts and a
    // prefix sum give every row a fixed output range, so rows fill in parallel.
    const int width = frame.width;
    const int height = frame.height;
    const std::size_t sampleCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const std::uint8_t* const flags = renderable.data();

    std::vector<vtkIdType> rowPointStart(static_cast<std::size_t>(height) + 1U, 0);
#pragma omp parallel for schedule(static) if(parallel)
    for (int y = 0; y < height; ++y)
    {
        const std::uint8_t* row = flags + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        vtkIdType count = 0;
        for (int x = 0; x < width; ++x)
        {
            count += row[x] != 0U ? 1 : 0;
        }
        rowPointStart[static_cast<std::size_t>(y) + 1U] = count;
    }
    for (int y = 0; y < height; ++y)
    {
        rowPointStart[static_cast<std::size_t>(y) + 1U] += rowPointStart[static_cast<std::size_t>(y)];
    }
    const vtkIdType pointCount = rowPointStart.back();

    m_points = vtkSmartPointer<vtkPoints>::New();
    m_points->SetDataTypeToFloat();
    m_points->SetNumberOfPoints(pointCount);
    float* const xyz = pointCount > 0 ? static_cast<float*>(m_points->GetVoidPointer(0)) : nullptr;
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_scalars->SetName("Height");
    m_scalars->SetNumberOfTuples(pointCount);
    float* const heights = pointCount > 0 ? m_scalars->GetPointer(0) : nullptr;
    m_pointIds.resize(sampleCount);
    m_validIndices.resize(static_cast<std::size_t>(pointCount));
    vtkIdType* const pointIds = m_pointIds.data();
    std::size_t* const validIndices = m_validIndices.data();

#pragma omp parallel for schedule(static) if(parallel)
    for (int y = 0; y < height; ++y)
    {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        vtkIdType pointId = rowPointStart[static_cast<std::size_t>(y)];
        for (int x = 0; x < width; ++x)
        {
            const std::size_t index = rowOffset + static_cast<std::size_t>(x);
            if (flags[index] == 0U)
            {
                pointIds[index] = -1;
                continue;
            }
            const double worldZ = frame.physicalZAt(index);
            float* const tuple = xyz + pointId * 3;
            tuple[0] = static_cast<float>(frame.heightMapXAt(index, x));
            tuple[1] = static_cast<float>(frame.heightMapYAt(index, y));
            tuple[2] = static_cast<float>(worldZ);
            heights[pointId] = static_cast<float>(worldZ);
            pointIds[index] = pointId;
            validIndices[pointId] = index;
            ++pointId;
        }
    }

    const int cellRows = std::max(0, height - 1);
    std::vector<vtkIdType> rowCellStart(static_cast<std::size_t>(cellRows) + 1U, 0);
    const auto allRenderable = [pointIds](const std::size_t i00, const std::size_t i10, const std::size_t i11)
    {
        return pointIds[i00] >= 0 && pointIds[i10] >= 0 && pointIds[i11] >= 0;
    };
#pragma omp parallel for schedule(static) if(parallel)
    for (int y = 0; y < cellRows; ++y)
    {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        const std::size_t nextRowOffset = rowOffset + static_cast<std::size_t>(width);
        vtkIdType count = 0;
        for (int x = 0; x + 1 < width; ++x)
        {
            const std::size_t i00 = rowOffset + static_cast<std::size_t>(x);
            const std::size_t i01 = nextRowOffset + static_cast<std::size_t>(x);
            count += allRenderable(i00, i00 + 1U, i01 + 1U) ? 1 : 0;
            count += allRenderable(i00, i01 + 1U, i01) ? 1 : 0;
        }
        rowCellStart[static_cast<std::size_t>(y) + 1U] = count;
    }
    for (int y = 0; y < cellRows; ++y)
    {
        rowCellStart[static_cast<std::size_t>(y) + 1U] += rowCellStart[static_cast<std::size_t>(y)];
    }
    const vtkIdType cellCount = rowCellStart.back();

    auto offsets = vtkSmartPointer<vtkIdTypeArray>::New();
    offsets->SetNumberOfValues(cellCount + 1);
    auto connectivity = vtkSmartPointer<vtkIdTypeArray>::New();
    connectivity->SetNumberOfValues(cellCount * 3);
    vtkIdType* const offsetData = offsets->GetPointer(0);
    vtkIdType* const connectivityData = cellCount > 0 ? connectivity->GetPointer(0) : nullptr;
#pragma omp parallel for schedule(static) if(parallel)
    for (int y = 0; y < cellRows; ++y)
    {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        const std::size_t nextRowOffset = rowOffset + static_cast<std::size_t>(width);
        vtkIdType cell = rowCellStart[static_cast<std::size_t>(y)];
        const auto emit = [&](const vtkIdType a, const vtkIdType b, const vtkIdType c)
        {
            offsetData[cell] = cell * 3;
            vtkIdType* const triangle = connectivityData + cell * 3;
            triangle[0] = a;
            triangle[1] = b;
            triangle[2] = c;
            ++cell;
        };
        for (int x = 0; x + 1 < width; ++x)
        {
            const std::size_t i00 = rowOffset + static_cast<std::size_t>(x);
            const std::size_t i01 = nextRowOffset + static_cast<std::size_t>(x);
            const vtkIdType p00 = pointIds[i00];
            const vtkIdType p10 = pointIds[i00 + 1U];
            const vtkIdType p01 = pointIds[i01];
            const vtkIdType p11 = pointIds[i01 + 1U];
            if (p00 >= 0 && p10 >= 0 && p11 >= 0)
            {
                emit(p00, p10, p11);
            }
            if (p00 >= 0 && p11 >= 0 && p01 >= 0)
            {
                emit(p00, p11, p01);
            }
        }
    }
    offsetData[cellCount] = cellCount * 3;
    m_triangles = vtkSmartPointer<vtkCellArray>::New();
    m_triangles->SetData(offsets, connectivity);
}

SurfaceRenderPath::SurfaceRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_triangles(vtkSmartPointer<vtkCellArray>::New())
    , m_scalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_mappingScalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_colors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_mappingScalars->SetName("Scalar");
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);

    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);

    m_lookupTable->SetNumberOfTableValues(256);
    refreshLookupTable();

    m_mapper->SetInputData(m_data);
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();

    m_actor->SetMapper(m_mapper);
    applyActorOptions();
}

void SurfaceRenderPath::clear()
{
    resetOwnedData();
    m_data->Initialize();
    resetScalarRangeState();
}

void SurfaceRenderPath::setRenderOptions(const SurfaceRenderOptions& options)
{
    const bool scalarPolicyChanged = m_renderOptions.scalarRangeMode != options.scalarRangeMode
        || m_renderOptions.rainbowRanges != options.rainbowRanges
        || m_renderOptions.colorMode != options.colorMode
        || m_renderOptions.scalarSource != options.scalarSource;

    m_renderOptions = options;
    if (scalarPolicyChanged)
    {
        resetScalarRangeState();
    }

    refreshLookupTable();
    applyActorOptions();
    refreshColorMapping();
}

void SurfaceRenderPath::setRangeFrame(const RangeFrame& frame)
{
    if (m_usingExternalPolyData || !m_meshXyz.empty() || !m_meshTriangleCells.empty())
    {
        resetOwnedData();
    }

    const std::size_t expectedPoints = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    const bool usesExplicitCoordinates = !frame.xValues.empty() || !frame.yValues.empty();
    bool topologyChanged = m_cacheWidth != frame.width
        || m_cacheHeight != frame.height
        || m_cacheUsesExplicitCoordinates != usesExplicitCoordinates
        || m_pointIds.size() != expectedPoints
        || m_renderableMask.size() != expectedPoints
        || m_points == nullptr
        || m_triangles == nullptr
        || m_scalars == nullptr;

    const bool parallel = expectedPoints >= kParallelSampleThreshold;
    // Effective occupancy includes finite XYZ even when a validity mask exists.
    // Update the cached bytes in place so unchanged dimensions need no allocation.
    m_renderableMask.resize(expectedPoints);
    {
        std::uint8_t* const cached = m_renderableMask.data();
        const int width = frame.width;
        const int height = frame.height;
        bool occupancyChanged = false;
#pragma omp parallel for schedule(static) reduction(||:occupancyChanged) if(parallel)
        for (int y = 0; y < height; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            for (int x = 0; x < width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                const std::uint8_t renderable = isSurfacePointRenderable(frame, index, x, y) ? 1U : 0U;
                occupancyChanged = occupancyChanged || cached[index] != renderable;
                cached[index] = renderable;
            }
        }
        topologyChanged = topologyChanged || occupancyChanged;
    }

    if (topologyChanged)
    {
        rebuildRangeTopology(frame, m_renderableMask, parallel);
        m_cacheWidth = frame.width;
        m_cacheHeight = frame.height;
        m_cacheUsesExplicitCoordinates = usesExplicitCoordinates;
    }
    else
    {
        const vtkIdType validPointCount = static_cast<vtkIdType>(m_validIndices.size());
        auto* pointCoordinates = vtkFloatArray::SafeDownCast(m_points->GetData());
        float* pointData = pointCoordinates != nullptr
            ? pointCoordinates->WritePointer(0, validPointCount * 3)
            : nullptr;
        float* scalarData = m_scalars->WritePointer(0, validPointCount);
        const int width = frame.width;

        if (pointData != nullptr && scalarData != nullptr)
        {
            // Stable topology: rewrite coordinates and Height scalars in place.
#pragma omp parallel for schedule(static) if(parallel)
            for (vtkIdType pointId = 0; pointId < validPointCount; ++pointId)
            {
                const std::size_t index = m_validIndices[static_cast<std::size_t>(pointId)];
                const int x = static_cast<int>(index % static_cast<std::size_t>(width));
                const int y = static_cast<int>(index / static_cast<std::size_t>(width));
                const double worldZ = frame.physicalZAt(index);
                const vtkIdType tupleOffset = pointId * 3;

                pointData[tupleOffset] = static_cast<float>(frame.heightMapXAt(index, x));
                pointData[tupleOffset + 1] = static_cast<float>(frame.heightMapYAt(index, y));
                pointData[tupleOffset + 2] = static_cast<float>(worldZ);
                scalarData[pointId] = static_cast<float>(worldZ);
            }
        }
    }

    m_points->Modified();
    m_scalars->Modified();
    updateRangeColorBuffers(frame);
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_data->Modified();

    applyRangeColorMapping();
    m_usingExternalPolyData = false;
}

void SurfaceRenderPath::setSurfaceMesh(const SurfaceMeshData& mesh)
{
    if (!mesh.isValid())
    {
        clear();
        return;
    }

    setSurfaceMeshBuffers(std::vector<float>(mesh.xyz),
                          std::vector<std::uint32_t>(mesh.triangles),
                          std::vector<float>(mesh.scalars),
                          std::vector<std::uint8_t>(mesh.rgb),
                          std::vector<ScalarField>(mesh.scalarFields));
}

void SurfaceRenderPath::setSurfaceMesh(SurfaceMeshData&& mesh)
{
    if (!mesh.isValid())
    {
        clear();
        return;
    }

    setSurfaceMeshBuffers(std::move(mesh.xyz),
                          std::move(mesh.triangles),
                          std::move(mesh.scalars),
                          std::move(mesh.rgb),
                          std::move(mesh.scalarFields));
}

void SurfaceRenderPath::setScalarImage(const GraphicsImage& image)
{
    const bool pinned = m_scalarImageBacked && m_hasPinnedScalarRange;
    clear();
    // Release the previous grid's retained capacities before allocating its replacement.
    std::vector<vtkIdType>().swap(m_pointIds);
    std::vector<std::size_t>().swap(m_validIndices);
    if (!graphicsImageCanFormSurface(image)) return;
    m_hasPinnedScalarRange = pinned;

    const auto count = static_cast<std::size_t>(image.width) * image.height;
    std::vector<vtkIdType> pointIds(count, -1);
    std::vector<std::size_t> sampleIndices;
    sampleIndices.reserve(count);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            const auto sample = static_cast<std::size_t>(y) * image.width + x;
            if (std::isfinite(graphicsImageScalarAt(image, x, y))) {
                pointIds[sample] = static_cast<vtkIdType>(sampleIndices.size());
                sampleIndices.push_back(sample);
            }
        }
    }
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToDouble();
    points->SetNumberOfPoints(static_cast<vtkIdType>(sampleIndices.size()));
    auto values = vtkSmartPointer<vtkDoubleArray>::New();
    values->SetName("Value");
    values->SetNumberOfTuples(static_cast<vtkIdType>(sampleIndices.size()));
    for (std::size_t i = 0; i < sampleIndices.size(); ++i) {
        const int x = static_cast<int>(sampleIndices[i] % image.width);
        const int y = static_cast<int>(sampleIndices[i] / image.width);
        const double value = graphicsImageScalarAt(image, x, y);
        points->SetPoint(static_cast<vtkIdType>(i), x, y, value);
        values->SetValue(static_cast<vtkIdType>(i), value);
    }
    // Allocate exact connectivity once; triangles never cross a missing sample.
    const auto visitTriangles = [&](auto&& emitTriangle) {
        for (int y = 0; y < image.height - 1; ++y) {
            for (int x = 0; x < image.width - 1; ++x) {
                const auto sample = static_cast<std::size_t>(y) * image.width + x;
                const vtkIdType a = pointIds[sample], b = pointIds[sample + 1];
                const vtkIdType c = pointIds[sample + image.width + 1], d = pointIds[sample + image.width];
                if (a >= 0 && b >= 0 && c >= 0) emitTriangle(a, b, c);
                if (a >= 0 && c >= 0 && d >= 0) emitTriangle(a, c, d);
            }
        }
    };
    vtkIdType triangleCount = 0;
    visitTriangles([&](vtkIdType, vtkIdType, vtkIdType) { ++triangleCount; });
    auto offsets = vtkSmartPointer<vtkIdTypeArray>::New();
    auto connectivity = vtkSmartPointer<vtkIdTypeArray>::New();
    offsets->SetNumberOfValues(triangleCount + 1);
    connectivity->SetNumberOfValues(triangleCount * 3);
    vtkIdType triangle = 0;
    visitTriangles([&](vtkIdType a, vtkIdType b, vtkIdType c) {
        offsets->SetValue(triangle, triangle * 3);
        connectivity->SetValue(triangle * 3, a);
        connectivity->SetValue(triangle * 3 + 1, b);
        connectivity->SetValue(triangle * 3 + 2, c);
        ++triangle;
    });
    offsets->SetValue(triangleCount, triangleCount * 3);
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->SetData(offsets, connectivity);
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    data->GetPointData()->SetScalars(values);
    installPolyData(data, true);
    m_pointIds = std::move(pointIds);
    m_validIndices = std::move(sampleIndices);
    m_cacheWidth = image.width;
    m_cacheHeight = image.height;
}

void SurfaceRenderPath::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    installPolyData(std::move(polyData), false);
}

void SurfaceRenderPath::installPolyData(vtkSmartPointer<vtkPolyData> polyData, const bool scalarImage)
{
    if (polyData == nullptr)
    {
        clear();
        return;
    }

    invalidateCache();
    m_scalarImageBacked = scalarImage;
    m_data = std::move(polyData);
    m_externalScalars = m_data->GetPointData() != nullptr
        ? m_data->GetPointData()->GetScalars()
        : nullptr;
    m_mapper->SetInputData(m_data);
    m_usingExternalPolyData = true;
    applyActorOptions();
    applyExternalColorMapping();
}

bool SurfaceRenderPath::hasData() const noexcept
{
    return m_data != nullptr && m_data->GetNumberOfPoints() > 0;
}

vtkActor* SurfaceRenderPath::actor() const noexcept
{
    return m_actor;
}

vtkPolyData* SurfaceRenderPath::polyData() const noexcept
{
    return m_data;
}

const SurfaceRenderOptions& SurfaceRenderPath::renderOptions() const noexcept
{
    return m_renderOptions;
}

std::size_t SurfaceRenderPath::rangeSampleCount() const noexcept
{
    // Unorganized geometry clears these maps; scalar images retain a pixel grid.
    return m_pointIds.size();
}

std::optional<std::size_t> SurfaceRenderPath::rangeSampleIndex(const vtkIdType pointId) const noexcept
{
    if (rangeSampleCount() == 0U || pointId < 0
        || static_cast<std::size_t>(pointId) >= m_validIndices.size())
    {
        return std::nullopt;
    }
    return m_validIndices[static_cast<std::size_t>(pointId)];
}

std::array<int, 2> SurfaceRenderPath::rangeGridSize() const noexcept
{
    return rangeSampleCount() > 0U ? std::array<int, 2>{m_cacheWidth, m_cacheHeight}
                                  : std::array<int, 2>{0, 0};
}

vtkIdType SurfaceRenderPath::rangePointId(const std::size_t sampleIndex) const noexcept
{
    return sampleIndex < rangeSampleCount() ? m_pointIds[sampleIndex] : -1;
}

void SurfaceRenderPath::resetScalarRangeState()
{
    m_hasPinnedScalarRange = false;
}

void SurfaceRenderPath::applyActorOptions()
{
    auto* property = m_actor->GetProperty();
    if (property == nullptr)
    {
        return;
    }

    property->SetOpacity(clampUnit(m_renderOptions.opacity));
    property->SetColor(clampUnit(kNeutralColor[0]),
                       clampUnit(kNeutralColor[1]),
                       clampUnit(kNeutralColor[2]));
    property->SetEdgeColor(clampUnit(m_renderOptions.edgeColor[0]),
                           clampUnit(m_renderOptions.edgeColor[1]),
                           clampUnit(m_renderOptions.edgeColor[2]));
    property->SetEdgeVisibility(m_renderOptions.showEdges && !m_renderOptions.wireframe);
    property->SetBackfaceCulling(m_renderOptions.backfaceCulling);
    if (m_renderOptions.wireframe)
    {
        property->SetRepresentationToWireframe();
    }
    else
    {
        property->SetRepresentationToSurface();
    }

    switch (m_renderOptions.shadingMode)
    {
    case SurfaceShadingMode::Flat:
        property->SetInterpolationToFlat();
        break;

    case SurfaceShadingMode::Gouraud:
        property->SetInterpolationToGouraud();
        break;

    case SurfaceShadingMode::Phong:
        property->SetInterpolationToPhong();
        break;
    }
}

void SurfaceRenderPath::refreshColorMapping()
{
    if (!hasData())
    {
        return;
    }

    if (m_usingExternalPolyData)
    {
        applyExternalColorMapping();
        return;
    }

    if (!m_meshXyz.empty() || !m_meshTriangleCells.empty())
    {
        applyMeshColorMapping(m_meshXyz.size() / 3U);
        return;
    }

    applyRangeColorMapping();
}

void SurfaceRenderPath::applyUnavailableColorMode()
{
    m_mapper->ScalarVisibilityOff();
    const auto& color = kInvalidDataColor;
    m_actor->GetProperty()->SetColor(clampUnit(color[0]),
                                     clampUnit(color[1]),
                                     clampUnit(color[2]));
}

void SurfaceRenderPath::applyDirectRgbMode()
{
    m_mapper->ScalarVisibilityOn();
    m_mapper->UseLookupTableScalarRangeOff();
    m_mapper->SetColorModeToDirectScalars();
}

void SurfaceRenderPath::refreshLookupTable()
{
    if (m_lookupTable == nullptr)
    {
        return;
    }

    // Invalid auxiliary samples are written as NaN and take the shared
    // invalid-data color.
    fillRainbowLookupTable(*m_lookupTable);
}

void SurfaceRenderPath::applyMappedScalarMode(const bool hasValues,
                                              const double minValue,
                                              const double maxValue,
                                              const RainbowRangeKey rangeKey)
{
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();

    if (const auto range = resolveScalarRange(m_renderOptions.scalarRangeMode,
                                              m_renderOptions.rainbowRanges.at(rangeKey),
                                              hasValues,
                                              minValue,
                                              maxValue,
                                              m_hasPinnedScalarRange))
    {
        m_lookupTable->SetRange(range->first, range->second);
        m_mapper->SetScalarRange(range->first, range->second);
    }
}

void SurfaceRenderPath::applyExternalColorMapping()
{
    vtkDataArray* values = m_externalScalars;
    const bool hasRgb = vtkUnsignedCharArray::SafeDownCast(values) != nullptr
        && values->GetNumberOfComponents() >= 3;
    const bool hasScalar = values != nullptr && !hasRgb && values->GetNumberOfComponents() == 1;
    const bool hasHeight = m_data != nullptr && m_data->GetNumberOfPoints() > 0;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    if (resolved == ResolvedColorSource::Rgb && hasRgb)
    {
        m_data->GetPointData()->SetScalars(values);
        applyDirectRgbMode();
        return;
    }

    if (resolved == ResolvedColorSource::Scalar && hasScalar)
    {
        m_data->GetPointData()->SetScalars(values);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(values, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1], RainbowRangeKey::Scalar);
        return;
    }

    if (resolved == ResolvedColorSource::Height && hasHeight)
    {
        if (m_scalarImageBacked && hasScalar) {
            m_data->GetPointData()->SetScalars(values);
            double range[2]{0.0, 1.0};
            const bool hasValues = scanFiniteRange(values, range[0], range[1]);
            applyMappedScalarMode(hasValues, range[0], range[1], RainbowRangeKey::Height);
            return;
        }
        m_meshHeightScalars.resize(static_cast<std::size_t>(m_data->GetNumberOfPoints()));
        double point[3]{};
        for (vtkIdType pointId = 0; pointId < m_data->GetNumberOfPoints(); ++pointId)
        {
            m_data->GetPoint(pointId, point);
            m_meshHeightScalars[static_cast<std::size_t>(pointId)] = static_cast<float>(point[2]);
        }

        m_mappingScalars->SetName("Height");
        m_mappingScalars->SetNumberOfComponents(1);
        m_mappingScalars->SetArray(m_meshHeightScalars.data(),
                                   static_cast<vtkIdType>(m_meshHeightScalars.size()),
                                   1);
        m_data->GetPointData()->SetScalars(m_mappingScalars);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(m_meshHeightScalars, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1], RainbowRangeKey::Height);
        return;
    }

    applyUnavailableColorMode();
}

void SurfaceRenderPath::applyRangeColorMapping()
{
    const std::size_t pointCount = m_scalars != nullptr
        ? static_cast<std::size_t>(m_scalars->GetNumberOfTuples())
        : 0U;
    const bool hasRgb = m_rangeRgb.size() == pointCount * 3U;
    const std::vector<float>* scalarValues = selectedRangeScalarValues();
    const bool hasHeight = pointCount > 0;
    const bool hasScalar = scalarValues != nullptr && scalarValues->size() == pointCount;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    if (resolved == ResolvedColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(m_rangeRgb.data(), static_cast<vtkIdType>(m_rangeRgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgbMode();
        return;
    }

    const bool useExplicitScalar = resolved == ResolvedColorSource::Scalar
        && scalarValues != nullptr
        && scalarValues->size() == pointCount;
    if (resolved == ResolvedColorSource::Scalar || resolved == ResolvedColorSource::Height)
    {
        if (resolved == ResolvedColorSource::Scalar && !useExplicitScalar)
        {
            applyUnavailableColorMode();
            return;
        }

        if (useExplicitScalar)
        {
            m_mappingScalars->SetName("Scalar");
            m_mappingScalars->SetNumberOfComponents(1);
            m_mappingScalars->SetArray(const_cast<float*>(scalarValues->data()),
                                       static_cast<vtkIdType>(scalarValues->size()),
                                       1);
            m_data->GetPointData()->SetScalars(m_mappingScalars);
            double range[2]{0.0, 1.0};
            const bool hasValues = scanFiniteRange(*scalarValues, range[0], range[1]);
            applyMappedScalarMode(hasValues,
                                  range[0],
                                  range[1],
                                  rainbowRangeKeyFor(m_renderOptions.scalarSource));
            return;
        }

        if (resolved == ResolvedColorSource::Height
            && m_scalars != nullptr
            && m_scalars->GetNumberOfTuples() == static_cast<vtkIdType>(pointCount))
        {
            m_data->GetPointData()->SetScalars(m_scalars);
            double range[2]{0.0, 1.0};
            m_scalars->GetRange(range, 0);
            applyMappedScalarMode(true,
                                  range[0],
                                  range[1],
                                  RainbowRangeKey::Height);
            return;
        }
    }

    applyUnavailableColorMode();
}

void SurfaceRenderPath::applyMeshColorMapping(const std::size_t pointCount)
{
    ensureMeshHeightScalars(pointCount);

    const bool hasRgb = m_meshRgb.size() == pointCount * 3U;
    const std::vector<float>* scalarValues = selectedMeshScalarValues();
    const bool hasScalar = scalarValues != nullptr && scalarValues->size() == pointCount;
    const bool hasHeight = m_meshHeightScalars.size() == pointCount;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    if (resolved == ResolvedColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(m_meshRgb.data(), static_cast<vtkIdType>(m_meshRgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgbMode();
        return;
    }

    if (resolved == ResolvedColorSource::Scalar && hasScalar)
    {
        m_mappingScalars->SetName("Scalar");
        m_mappingScalars->SetNumberOfComponents(1);
        m_mappingScalars->SetArray(const_cast<float*>(scalarValues->data()),
                                   static_cast<vtkIdType>(scalarValues->size()),
                                   1);
        m_data->GetPointData()->SetScalars(m_mappingScalars);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(*scalarValues, range[0], range[1]);
        applyMappedScalarMode(hasValues,
                              range[0],
                              range[1],
                              rainbowRangeKeyFor(m_renderOptions.scalarSource));
        return;
    }

    if (resolved == ResolvedColorSource::Height && hasHeight)
    {
        m_mappingScalars->SetName("Height");
        m_mappingScalars->SetNumberOfComponents(1);
        m_mappingScalars->SetArray(m_meshHeightScalars.data(),
                                   static_cast<vtkIdType>(m_meshHeightScalars.size()),
                                   1);
        m_data->GetPointData()->SetScalars(m_mappingScalars);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(m_meshHeightScalars, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1], RainbowRangeKey::Height);
        return;
    }

    applyUnavailableColorMode();
}

void SurfaceRenderPath::updateRangeColorBuffers(const RangeFrame& frame)
{
    const std::size_t expected = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    const std::size_t pointCount = m_validIndices.size();
    const bool parallel = pointCount >= kParallelSampleThreshold;
    const auto signedCount = static_cast<std::ptrdiff_t>(pointCount);

    if (frame.intensity.size() == expected)
    {
        // Field-specific validity: a masked auxiliary sample is not a color
        // value and must not widen the auto range. NaN maps to the lookup
        // table's NaN color and is skipped by scanFiniteRange().
        m_rangeIntensityScalars.resize(pointCount);
#pragma omp parallel for schedule(static) if(parallel)
        for (std::ptrdiff_t pointId = 0; pointId < signedCount; ++pointId)
        {
            const std::size_t index = m_validIndices[static_cast<std::size_t>(pointId)];
            m_rangeIntensityScalars[static_cast<std::size_t>(pointId)] = frame.intensitySampleIsValid(index)
                ? frame.intensity[index]
                : std::numeric_limits<float>::quiet_NaN();
        }
    }
    else
    {
        m_rangeIntensityScalars.clear();
    }

    if (frame.confidence.size() == expected)
    {
        m_rangeConfidenceScalars.resize(pointCount);
#pragma omp parallel for schedule(static) if(parallel)
        for (std::ptrdiff_t pointId = 0; pointId < signedCount; ++pointId)
        {
            const std::size_t index = m_validIndices[static_cast<std::size_t>(pointId)];
            m_rangeConfidenceScalars[static_cast<std::size_t>(pointId)] = frame.confidenceSampleIsValid(index)
                ? frame.confidence[index]
                : std::numeric_limits<float>::quiet_NaN();
        }
    }
    else
    {
        m_rangeConfidenceScalars.clear();
    }

    if (frame.rgb.size() == expected * 3U)
    {
        m_rangeRgb.resize(pointCount * 3U);
#pragma omp parallel for schedule(static) if(parallel)
        for (std::ptrdiff_t pointId = 0; pointId < signedCount; ++pointId)
        {
            const std::size_t sourceOffset = m_validIndices[static_cast<std::size_t>(pointId)] * 3U;
            const std::size_t targetOffset = static_cast<std::size_t>(pointId) * 3U;
            m_rangeRgb[targetOffset] = frame.rgb[sourceOffset];
            m_rangeRgb[targetOffset + 1U] = frame.rgb[sourceOffset + 1U];
            m_rangeRgb[targetOffset + 2U] = frame.rgb[sourceOffset + 2U];
        }
    }
    else
    {
        m_rangeRgb.clear();
    }
}

const std::vector<float>* SurfaceRenderPath::selectedRangeScalarValues() const noexcept
{
    const std::size_t pointCount = m_validIndices.size();
    const auto matches = [pointCount](const std::vector<float>& values) noexcept
    {
        return !values.empty() && values.size() == pointCount;
    };

    switch (m_renderOptions.scalarSource)
    {
    case ScalarFieldSource::Intensity:
        return matches(m_rangeIntensityScalars) ? &m_rangeIntensityScalars : nullptr;
    case ScalarFieldSource::Confidence:
        return matches(m_rangeConfidenceScalars) ? &m_rangeConfidenceScalars : nullptr;
    case ScalarFieldSource::Height:
    case ScalarFieldSource::Scalar:
        return nullptr;
    }

    return nullptr;
}

const std::vector<float>* SurfaceRenderPath::selectedMeshScalarValues() const noexcept
{
    const std::size_t pointCount = m_meshXyz.size() / 3U;
    const auto matches = [pointCount](const std::vector<float>& values) noexcept
    {
        return !values.empty() && values.size() == pointCount;
    };

    if (m_renderOptions.scalarSource == ScalarFieldSource::Intensity)
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (field.name == "Intensity" && matches(field.values))
            {
                return &field.values;
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Confidence)
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (field.name == "Confidence" && matches(field.values))
            {
                return &field.values;
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && matches(m_meshScalars))
    {
        return &m_meshScalars;
    }

    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && !m_meshScalarFields.empty())
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (matches(field.values))
            {
                return &field.values;
            }
        }
    }

    return nullptr;
}

void SurfaceRenderPath::ensureMeshHeightScalars(const std::size_t pointCount)
{
    if (m_meshHeightScalars.size() == pointCount)
    {
        return;
    }

    m_meshHeightScalars.resize(pointCount);
    for (std::size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
    {
        m_meshHeightScalars[pointIndex] = m_meshXyz[pointIndex * 3U + 2U];
    }
}

bool SurfaceRenderPath::shouldUseMeshRgb(const std::size_t pointCount) const noexcept
{
    const bool hasRgb = m_meshRgb.size() == pointCount * 3U;
    return hasRgb
        && (m_renderOptions.colorMode == SurfaceColorMode::Automatic
            || m_renderOptions.colorMode == SurfaceColorMode::Original);
}

bool SurfaceRenderPath::shouldUseMeshScalars(const std::size_t pointCount) const noexcept
{
    const bool hasScalars = (m_renderOptions.scalarSource == ScalarFieldSource::Height)
        ? m_meshHeightScalars.size() == pointCount
        : m_meshScalars.size() == pointCount;
    if (!hasScalars)
    {
        return false;
    }

    switch (m_renderOptions.colorMode)
    {
    case SurfaceColorMode::Automatic:
        return !shouldUseMeshRgb(pointCount);
    case SurfaceColorMode::Rainbow:
        return true;
    case SurfaceColorMode::Original:
        return false;
    }

    return false;
}

void SurfaceRenderPath::resetOwnedData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_triangles = vtkSmartPointer<vtkCellArray>::New();
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_mappingScalars = vtkSmartPointer<vtkFloatArray>::New();
    m_colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_externalScalars = nullptr;
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_mappingScalars->SetName("Scalar");
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    invalidateCache();
    clearRangeBuffers();
    clearMeshBuffers();
    m_usingExternalPolyData = false;
    m_scalarImageBacked = false;
}

void SurfaceRenderPath::invalidateCache()
{
    m_pointIds.clear();
    m_validIndices.clear();
    m_renderableMask.clear();
    m_cacheWidth = 0;
    m_cacheHeight = 0;
    m_cacheUsesExplicitCoordinates = false;
}

void SurfaceRenderPath::clearMeshBuffers()
{
    m_meshXyz.clear();
    m_meshScalars.clear();
    m_meshHeightScalars.clear();
    m_meshRgb.clear();
    m_meshScalarFields.clear();
    m_meshTriangleCells.clear();
}

void SurfaceRenderPath::clearRangeBuffers()
{
    m_rangeIntensityScalars.clear();
    m_rangeConfidenceScalars.clear();
    m_rangeRgb.clear();
}

void SurfaceRenderPath::setSurfaceMeshBuffers(std::vector<float>&& xyz,
                                              std::vector<std::uint32_t>&& triangles,
                                              std::vector<float>&& scalars,
                                              std::vector<std::uint8_t>&& rgb,
                                              std::vector<ScalarField>&& scalarFields)
{
    resetOwnedData();

    m_meshXyz = std::move(xyz);
    m_meshScalars = std::move(scalars);
    m_meshRgb = std::move(rgb);
    m_meshScalarFields = std::move(scalarFields);

    const std::size_t pointCount = m_meshXyz.size() / 3U;
    const std::size_t triangleCount = triangles.size() / 3U;

    auto coordinates = vtkSmartPointer<vtkFloatArray>::New();
    coordinates->SetName("XYZ");
    coordinates->SetNumberOfComponents(3);
    coordinates->SetArray(m_meshXyz.data(), static_cast<vtkIdType>(m_meshXyz.size()), 1);

    m_points = vtkSmartPointer<vtkPoints>::New();
    m_points->SetData(coordinates);

    m_meshTriangleCells.resize(triangleCount * 4U);
    for (std::size_t triangleIndex = 0; triangleIndex < triangleCount; ++triangleIndex)
    {
        const std::size_t sourceOffset = triangleIndex * 3U;
        const std::size_t targetOffset = triangleIndex * 4U;
        m_meshTriangleCells[targetOffset] = 3;
        m_meshTriangleCells[targetOffset + 1U] = static_cast<vtkIdType>(triangles[sourceOffset]);
        m_meshTriangleCells[targetOffset + 2U] = static_cast<vtkIdType>(triangles[sourceOffset + 1U]);
        m_meshTriangleCells[targetOffset + 3U] = static_cast<vtkIdType>(triangles[sourceOffset + 2U]);
    }

    auto cellArray = vtkSmartPointer<vtkIdTypeArray>::New();
    cellArray->SetArray(m_meshTriangleCells.data(), static_cast<vtkIdType>(m_meshTriangleCells.size()), 1);
    m_triangles = vtkSmartPointer<vtkCellArray>::New();
    m_triangles->ImportLegacyFormat(cellArray);

    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    applyMeshColorMapping(pointCount);
    m_data->Modified();
    m_usingExternalPolyData = false;
    invalidateCache();
}

void SurfaceRenderPath::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const
{
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_pointIds, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_validIndices, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_renderableMask, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshXyz, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshHeightScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshRgb, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeIntensityScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeConfidenceScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeRgb, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshTriangleCells, true);
    for (const ScalarField& field : m_meshScalarFields) GraphicsDiagnosticBuffers::addVector(buffers.spans, field.values, true);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_scalars);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_mappingScalars);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_colors);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_externalScalars);
    GraphicsDiagnosticBuffers::addPolyData(buffers.spans, polyData());
}
