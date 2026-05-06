#include "SurfaceRenderPath.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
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
#if defined(GRAPHICSENGINE_HAS_OPENMP)
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX _Pragma("omp parallel for reduction(min:minValue) reduction(max:maxValue)")
#else
#define GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
#endif

[[nodiscard]] double rangeFrameWorldX(const RangeFrame& frame, const std::size_t index, const int x) noexcept
{
    if (!frame.xValues.empty())
    {
        return frame.xValues[index];
    }

    return frame.xOffsetMm + static_cast<double>(x) * frame.xScaleMm;
}

[[nodiscard]] double rangeFrameWorldY(const RangeFrame& frame, const std::size_t index, const int y) noexcept
{
    if (!frame.yValues.empty())
    {
        return frame.yValues[index];
    }

    return frame.yOffsetMm + static_cast<double>(y) * frame.yScaleMm;
}

[[nodiscard]] double rangeFrameWorldZ(const RangeFrame& frame, const std::size_t index) noexcept
{
    return frame.zOffsetMm + static_cast<double>(frame.zValues[index]) * frame.zScaleMm;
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

    const double worldX = rangeFrameWorldX(frame, index, x);
    const double worldY = rangeFrameWorldY(frame, index, y);
    const double worldZ = rangeFrameWorldZ(frame, index);
    return std::isfinite(worldX) && std::isfinite(worldY) && std::isfinite(worldZ);
}

}

SurfaceRenderPath::SurfaceRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_triangles(vtkSmartPointer<vtkCellArray>::New())
    , m_scalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");

    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);

    m_lookupTable->SetNumberOfTableValues(256);
    m_lookupTable->SetHueRange(0.667, 0.0);
    m_lookupTable->Build();

    m_mapper->SetInputData(m_data);
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();

    m_actor->SetMapper(m_mapper);
    m_actor->GetProperty()->SetInterpolationToPhong();
}

void SurfaceRenderPath::clear()
{
    resetOwnedData();
    m_data->Initialize();
}

void SurfaceRenderPath::setRangeFrame(const RangeFrame& frame)
{
    if (m_usingExternalPolyData || !m_meshXyz.empty() || !m_meshTriangleCells.empty())
    {
        resetOwnedData();
    }

    const std::size_t expectedPoints = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
    const bool hasValidMask = !frame.validMask.empty();
    const bool usesExplicitCoordinates = !frame.xValues.empty() || !frame.yValues.empty();

    bool topologyChanged = m_cacheWidth != frame.width
        || m_cacheHeight != frame.height
        || m_cacheHasValidMask != hasValidMask
        || m_cacheUsesExplicitCoordinates != usesExplicitCoordinates
        || m_pointIds.size() != expectedPoints
        || m_points == nullptr
        || m_triangles == nullptr
        || m_scalars == nullptr;

    if (!topologyChanged && hasValidMask)
    {
        topologyChanged = (m_validMask != frame.validMask);
    }

    if (topologyChanged)
    {
        m_points = vtkSmartPointer<vtkPoints>::New();
        m_triangles = vtkSmartPointer<vtkCellArray>::New();
        m_scalars = vtkSmartPointer<vtkFloatArray>::New();
        m_points->SetDataTypeToFloat();
        m_scalars->SetName("Height");
        m_points->Allocate(static_cast<vtkIdType>(expectedPoints));
        m_scalars->Allocate(static_cast<vtkIdType>(expectedPoints));
        m_pointIds.assign(expectedPoints, -1);
        m_validIndices.clear();
        m_validIndices.reserve(expectedPoints);
    }

    bool foundValue = false;
    double minValue = std::numeric_limits<double>::max();
    double maxValue = std::numeric_limits<double>::lowest();

    if (topologyChanged)
    {
        for (int y = 0; y < frame.height; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = rowOffset + static_cast<std::size_t>(x);
                if (!isSurfacePointRenderable(frame, index, x, y))
                {
                    continue;
                }

                const double worldX = rangeFrameWorldX(frame, index, x);
                const double worldY = rangeFrameWorldY(frame, index, y);
                const double worldZ = rangeFrameWorldZ(frame, index);

                const vtkIdType pointId = m_points->InsertNextPoint(worldX, worldY, worldZ);
                m_scalars->InsertNextValue(static_cast<float>(worldZ));
                m_pointIds[index] = pointId;
                m_validIndices.push_back(index);
                minValue = std::min(minValue, worldZ);
                maxValue = std::max(maxValue, worldZ);
                foundValue = true;
            }
        }

        for (int y = 0; y < frame.height - 1; ++y)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            const std::size_t nextRowOffset = rowOffset + static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width - 1; ++x)
            {
                const std::size_t index00 = rowOffset + static_cast<std::size_t>(x);
                const std::size_t index10 = index00 + 1U;
                const std::size_t index01 = nextRowOffset + static_cast<std::size_t>(x);
                const std::size_t index11 = index01 + 1U;

                const vtkIdType p00 = m_pointIds[index00];
                const vtkIdType p10 = m_pointIds[index10];
                const vtkIdType p01 = m_pointIds[index01];
                const vtkIdType p11 = m_pointIds[index11];

                if (p00 >= 0 && p10 >= 0 && p11 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleA{p00, p10, p11};
                    m_triangles->InsertNextCell(3, triangleA.data());
                }

                if (p00 >= 0 && p11 >= 0 && p01 >= 0)
                {
                    const std::array<vtkIdType, 3> triangleB{p00, p11, p01};
                    m_triangles->InsertNextCell(3, triangleB.data());
                }
            }
        }

        m_cacheWidth = frame.width;
        m_cacheHeight = frame.height;
        m_cacheHasValidMask = hasValidMask;
        m_cacheUsesExplicitCoordinates = usesExplicitCoordinates;
        m_validMask = frame.validMask;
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
            GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
            for (vtkIdType pointId = 0; pointId < validPointCount; ++pointId)
            {
                const std::size_t index = m_validIndices[static_cast<std::size_t>(pointId)];
                const int x = static_cast<int>(index % static_cast<std::size_t>(width));
                const int y = static_cast<int>(index / static_cast<std::size_t>(width));
                const double worldX = rangeFrameWorldX(frame, index, x);
                const double worldY = rangeFrameWorldY(frame, index, y);
                const double worldZ = rangeFrameWorldZ(frame, index);
                const vtkIdType tupleOffset = pointId * 3;

                pointData[tupleOffset] = static_cast<float>(worldX);
                pointData[tupleOffset + 1] = static_cast<float>(worldY);
                pointData[tupleOffset + 2] = static_cast<float>(worldZ);
                scalarData[pointId] = static_cast<float>(worldZ);
                minValue = std::min(minValue, worldZ);
                maxValue = std::max(maxValue, worldZ);
            }

            foundValue = validPointCount > 0;
        }
    }

    m_points->Modified();
    m_scalars->Modified();
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_data->Modified();

    if (foundValue)
    {
        maxValue = (maxValue > minValue) ? maxValue : (minValue + 1.0);
        m_mapper->SetScalarRange(minValue, maxValue);
    }
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();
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
                          std::vector<std::uint8_t>(mesh.rgb));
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
                          std::move(mesh.rgb));
}

void SurfaceRenderPath::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clear();
        return;
    }

    invalidateCache();
    m_data = std::move(polyData);
    m_mapper->SetInputData(m_data);
    m_usingExternalPolyData = true;

    if (m_data->GetPointData() == nullptr || m_data->GetPointData()->GetScalars() == nullptr)
    {
        m_mapper->ScalarVisibilityOff();
        m_actor->GetProperty()->SetColor(0.82, 0.82, 0.86);
    }
    else
    {
        m_mapper->ScalarVisibilityOn();
    }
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

void SurfaceRenderPath::resetOwnedData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_triangles = vtkSmartPointer<vtkCellArray>::New();
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_mapper->SetInputData(m_data);
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    invalidateCache();
    clearMeshBuffers();
    m_usingExternalPolyData = false;
}

void SurfaceRenderPath::invalidateCache()
{
    m_pointIds.clear();
    m_validIndices.clear();
    m_validMask.clear();
    m_cacheWidth = 0;
    m_cacheHeight = 0;
    m_cacheHasValidMask = false;
    m_cacheUsesExplicitCoordinates = false;
}

void SurfaceRenderPath::clearMeshBuffers()
{
    m_meshXyz.clear();
    m_meshScalars.clear();
    m_meshRgb.clear();
    m_meshTriangleCells.clear();
}

void SurfaceRenderPath::setSurfaceMeshBuffers(std::vector<float>&& xyz,
                                              std::vector<std::uint32_t>&& triangles,
                                              std::vector<float>&& scalars,
                                              std::vector<std::uint8_t>&& rgb)
{
    resetOwnedData();

    m_meshXyz = std::move(xyz);
    m_meshScalars = std::move(scalars);
    m_meshRgb = std::move(rgb);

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

    if (m_meshRgb.size() == pointCount * 3U)
    {
        auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
        colors->SetName("RGB");
        colors->SetNumberOfComponents(3);
        colors->SetArray(m_meshRgb.data(), static_cast<vtkIdType>(m_meshRgb.size()), 1);
        m_data->GetPointData()->SetScalars(colors);
        m_mapper->ScalarVisibilityOn();
        m_mapper->SetColorModeToDirectScalars();
    }
    else if (m_meshScalars.size() == pointCount)
    {
        m_scalars = vtkSmartPointer<vtkFloatArray>::New();
        m_scalars->SetName("Scalar");
        m_scalars->SetNumberOfComponents(1);
        m_scalars->SetArray(m_meshScalars.data(), static_cast<vtkIdType>(m_meshScalars.size()), 1);
        m_data->GetPointData()->SetScalars(m_scalars);
        const auto minmax = std::minmax_element(m_meshScalars.begin(), m_meshScalars.end());
        m_mapper->SetScalarRange(*minmax.first, *minmax.second > *minmax.first ? *minmax.second : *minmax.first + 1.0);
        m_mapper->ScalarVisibilityOn();
        m_mapper->SetLookupTable(m_lookupTable);
        m_mapper->UseLookupTableScalarRangeOn();
        m_mapper->SetColorModeToMapScalars();
    }
    else
    {
        m_mapper->ScalarVisibilityOff();
        m_actor->GetProperty()->SetColor(0.82, 0.82, 0.86);
    }

    m_mapper->SetInputData(m_data);
    m_data->Modified();
    m_usingExternalPolyData = false;
    invalidateCache();
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR_MINMAX
