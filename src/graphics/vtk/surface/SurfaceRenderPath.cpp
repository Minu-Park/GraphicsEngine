#include "SurfaceRenderPath.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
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
#define GRAPHICSENGINE_OMP_PARALLEL_FOR _Pragma("omp parallel for")

constexpr std::size_t kMaxSurfaceDisplayPoints = 150000U;

[[nodiscard]] int surfaceSampleStep(const int width, const int height) noexcept
{
    int step = 1;
    while (((static_cast<std::size_t>(width) + static_cast<std::size_t>(step) - 1U)
                / static_cast<std::size_t>(step))
               * ((static_cast<std::size_t>(height) + static_cast<std::size_t>(step) - 1U)
                  / static_cast<std::size_t>(step))
           > kMaxSurfaceDisplayPoints)
    {
        ++step;
    }
    return step;
}

[[nodiscard]] double clampUnit(const double value) noexcept
{
    return std::clamp(value, 0.0, 1.0);
}

[[nodiscard]] double scalarRangeMax(const double minValue, const double maxValue) noexcept
{
    return (maxValue > minValue) ? maxValue : (minValue + 1.0);
}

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
        || m_renderOptions.fixedScalarMin != options.fixedScalarMin
        || m_renderOptions.fixedScalarMax != options.fixedScalarMax
        || m_renderOptions.colorMode != options.colorMode;

    m_renderOptions = options;
    if (scalarPolicyChanged)
    {
        resetScalarRangeState();
    }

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
    const int sampleStep = surfaceSampleStep(frame.width, frame.height);
    const bool hasValidMask = !frame.validMask.empty();
    const bool usesExplicitCoordinates = !frame.xValues.empty() || !frame.yValues.empty();

    bool topologyChanged = m_cacheWidth != frame.width
        || m_cacheHeight != frame.height
        || m_cacheSampleStep != sampleStep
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

    const bool useHeightScalars = shouldUseRangeHeightScalars();
    const bool scanScalarRange = useHeightScalars && needsScalarRangeScan();
    bool foundValue = false;
    double minValue = std::numeric_limits<double>::max();
    double maxValue = std::numeric_limits<double>::lowest();

    if (topologyChanged)
    {
        for (int y = 0; y < frame.height; y += sampleStep)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x < frame.width; x += sampleStep)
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
                if (scanScalarRange)
                {
                    minValue = std::min(minValue, worldZ);
                    maxValue = std::max(maxValue, worldZ);
                    foundValue = true;
                }
            }
        }

        const std::size_t sampledWidth =
            (static_cast<std::size_t>(frame.width) + static_cast<std::size_t>(sampleStep) - 1U)
            / static_cast<std::size_t>(sampleStep);
        const std::size_t sampledHeight =
            (static_cast<std::size_t>(frame.height) + static_cast<std::size_t>(sampleStep) - 1U)
            / static_cast<std::size_t>(sampleStep);
        const std::size_t maximumTriangleCount =
            sampledWidth > 1U && sampledHeight > 1U
            ? (sampledWidth - 1U) * (sampledHeight - 1U) * 2U
            : 0U;
        m_triangles->AllocateEstimate(static_cast<vtkIdType>(maximumTriangleCount), 3);

        for (int y = 0; y + sampleStep < frame.height; y += sampleStep)
        {
            const std::size_t rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width);
            const std::size_t nextRowOffset =
                rowOffset + static_cast<std::size_t>(sampleStep) * static_cast<std::size_t>(frame.width);
            for (int x = 0; x + sampleStep < frame.width; x += sampleStep)
            {
                const std::size_t index00 = rowOffset + static_cast<std::size_t>(x);
                const std::size_t index10 = index00 + static_cast<std::size_t>(sampleStep);
                const std::size_t index01 = nextRowOffset + static_cast<std::size_t>(x);
                const std::size_t index11 = index01 + static_cast<std::size_t>(sampleStep);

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
        m_cacheSampleStep = sampleStep;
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
            if (scanScalarRange)
            {
                GRAPHICSENGINE_OMP_PARALLEL_FOR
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
                }

                if (validPointCount > 0)
                {
                    const auto scalarRange = std::minmax_element(scalarData, scalarData + validPointCount);
                    minValue = *scalarRange.first;
                    maxValue = *scalarRange.second;
                }
            }
            else
            {
                GRAPHICSENGINE_OMP_PARALLEL_FOR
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
                }
            }

            foundValue = scanScalarRange && validPointCount > 0;
        }
    }

    m_points->Modified();
    m_scalars->Modified();
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_data->Modified();

    if (useHeightScalars)
    {
        applyMappedScalarMode(foundValue, minValue, maxValue);
    }
    else
    {
        applySolidColorMode();
    }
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
    property->SetColor(clampUnit(m_renderOptions.solidColor[0]),
                       clampUnit(m_renderOptions.solidColor[1]),
                       clampUnit(m_renderOptions.solidColor[2]));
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

void SurfaceRenderPath::applySolidColorMode()
{
    m_mapper->ScalarVisibilityOff();
}

void SurfaceRenderPath::applyDirectRgbMode()
{
    m_mapper->ScalarVisibilityOn();
    m_mapper->UseLookupTableScalarRangeOff();
    m_mapper->SetColorModeToDirectScalars();
}

void SurfaceRenderPath::applyMappedScalarMode(const bool hasValues, const double minValue, const double maxValue)
{
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();

    if (m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::Fixed)
    {
        const double rangeMin = m_renderOptions.fixedScalarMin;
        const double rangeMax = scalarRangeMax(rangeMin, m_renderOptions.fixedScalarMax);
        m_lookupTable->SetRange(rangeMin, rangeMax);
        m_mapper->SetScalarRange(rangeMin, rangeMax);
        m_hasPinnedScalarRange = true;
        return;
    }

    if (!hasValues || (m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::FirstFrame && m_hasPinnedScalarRange))
    {
        return;
    }

    const double rangeMax = scalarRangeMax(minValue, maxValue);
    m_lookupTable->SetRange(minValue, rangeMax);
    m_mapper->SetScalarRange(minValue, rangeMax);
    if (m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::FirstFrame)
    {
        m_hasPinnedScalarRange = true;
    }
}

void SurfaceRenderPath::applyExternalColorMapping()
{
    vtkDataArray* scalars = (m_data != nullptr && m_data->GetPointData() != nullptr)
        ? m_data->GetPointData()->GetScalars()
        : nullptr;
    if (scalars == nullptr || m_renderOptions.colorMode == SurfaceColorMode::Solid)
    {
        applySolidColorMode();
        return;
    }

    const bool hasDirectRgb = vtkUnsignedCharArray::SafeDownCast(scalars) != nullptr
        && scalars->GetNumberOfComponents() >= 3;
    if ((m_renderOptions.colorMode == SurfaceColorMode::Auto || m_renderOptions.colorMode == SurfaceColorMode::Rgb)
        && hasDirectRgb)
    {
        applyDirectRgbMode();
        return;
    }

    if (m_renderOptions.colorMode == SurfaceColorMode::Rgb)
    {
        applySolidColorMode();
        return;
    }

    double range[2]{0.0, 1.0};
    bool hasValues = false;
    if (needsScalarRangeScan() && scalars->GetNumberOfComponents() == 1)
    {
        scalars->GetRange(range, 0);
        hasValues = true;
    }
    applyMappedScalarMode(hasValues, range[0], range[1]);
}

void SurfaceRenderPath::applyRangeColorMapping()
{
    if (!shouldUseRangeHeightScalars())
    {
        applySolidColorMode();
        return;
    }

    double range[2]{0.0, 1.0};
    bool hasValues = false;
    if (needsScalarRangeScan() && m_scalars != nullptr && m_scalars->GetNumberOfTuples() > 0)
    {
        m_scalars->GetRange(range, 0);
        hasValues = true;
    }
    applyMappedScalarMode(hasValues, range[0], range[1]);
}

void SurfaceRenderPath::applyMeshColorMapping(const std::size_t pointCount)
{
    if (shouldUseMeshRgb(pointCount))
    {
        auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
        colors->SetName("RGB");
        colors->SetNumberOfComponents(3);
        colors->SetArray(m_meshRgb.data(), static_cast<vtkIdType>(m_meshRgb.size()), 1);
        m_data->GetPointData()->SetScalars(colors);
        applyDirectRgbMode();
        return;
    }

    if (m_renderOptions.colorMode == SurfaceColorMode::Height)
    {
        ensureMeshHeightScalars(pointCount);
    }

    if (shouldUseMeshScalars(pointCount))
    {
        std::vector<float>& activeScalars = (m_renderOptions.colorMode == SurfaceColorMode::Height)
            ? m_meshHeightScalars
            : m_meshScalars;
        m_scalars = vtkSmartPointer<vtkFloatArray>::New();
        m_scalars->SetName("Scalar");
        m_scalars->SetNumberOfComponents(1);
        m_scalars->SetArray(activeScalars.data(), static_cast<vtkIdType>(activeScalars.size()), 1);
        m_data->GetPointData()->SetScalars(m_scalars);

        bool hasValues = false;
        double minValue = 0.0;
        double maxValue = 1.0;
        if (needsScalarRangeScan() && !activeScalars.empty())
        {
            const auto minmax = std::minmax_element(activeScalars.begin(), activeScalars.end());
            minValue = *minmax.first;
            maxValue = *minmax.second;
            hasValues = true;
        }
        applyMappedScalarMode(hasValues, minValue, maxValue);
        return;
    }

    m_data->GetPointData()->SetScalars(nullptr);
    applySolidColorMode();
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

bool SurfaceRenderPath::needsScalarRangeScan() const noexcept
{
    return m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::FrameAuto
        || (m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::FirstFrame && !m_hasPinnedScalarRange);
}

bool SurfaceRenderPath::shouldUseRangeHeightScalars() const noexcept
{
    return m_renderOptions.colorMode == SurfaceColorMode::Auto
        || m_renderOptions.colorMode == SurfaceColorMode::Scalar
        || m_renderOptions.colorMode == SurfaceColorMode::Height;
}

bool SurfaceRenderPath::shouldUseMeshRgb(const std::size_t pointCount) const noexcept
{
    const bool hasRgb = m_meshRgb.size() == pointCount * 3U;
    return hasRgb
        && (m_renderOptions.colorMode == SurfaceColorMode::Auto
            || m_renderOptions.colorMode == SurfaceColorMode::Rgb);
}

bool SurfaceRenderPath::shouldUseMeshScalars(const std::size_t pointCount) const noexcept
{
    const bool hasScalars = (m_renderOptions.colorMode == SurfaceColorMode::Height)
        ? m_meshHeightScalars.size() == pointCount
        : m_meshScalars.size() == pointCount;
    if (!hasScalars)
    {
        return false;
    }

    switch (m_renderOptions.colorMode)
    {
    case SurfaceColorMode::Auto:
        return !shouldUseMeshRgb(pointCount);
    case SurfaceColorMode::Scalar:
    case SurfaceColorMode::Height:
        return true;
    case SurfaceColorMode::Rgb:
    case SurfaceColorMode::Solid:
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
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    applyRangeColorMapping();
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
    m_cacheSampleStep = 1;
    m_cacheHasValidMask = false;
    m_cacheUsesExplicitCoordinates = false;
}

void SurfaceRenderPath::clearMeshBuffers()
{
    m_meshXyz.clear();
    m_meshScalars.clear();
    m_meshHeightScalars.clear();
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
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    applyMeshColorMapping(pointCount);
    m_data->Modified();
    m_usingExternalPolyData = false;
    invalidateCache();
}

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
