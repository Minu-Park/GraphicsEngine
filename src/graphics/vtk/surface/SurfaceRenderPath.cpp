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

[[nodiscard]] double clampUnit(const double value) noexcept
{
    return std::clamp(value, 0.0, 1.0);
}

[[nodiscard]] double scalarRangeMax(const double minValue, const double maxValue) noexcept
{
    return (maxValue > minValue) ? maxValue : (minValue + 1.0);
}

[[nodiscard]] bool scanFiniteRange(const std::vector<float>& values,
                                   double& minValue,
                                   double& maxValue) noexcept
{
    bool foundValue = false;
    minValue = std::numeric_limits<double>::max();
    maxValue = std::numeric_limits<double>::lowest();
    for (const float value : values)
    {
        if (!std::isfinite(value))
        {
            continue;
        }
        minValue = std::min(minValue, static_cast<double>(value));
        maxValue = std::max(maxValue, static_cast<double>(value));
        foundValue = true;
    }
    return foundValue;
}

[[nodiscard]] bool scanFiniteRange(vtkDataArray* values,
                                   double& minValue,
                                   double& maxValue) noexcept
{
    if (values == nullptr || values->GetNumberOfComponents() != 1)
    {
        return false;
    }

    bool foundValue = false;
    minValue = std::numeric_limits<double>::max();
    maxValue = std::numeric_limits<double>::lowest();
    for (vtkIdType index = 0; index < values->GetNumberOfTuples(); ++index)
    {
        const double value = values->GetComponent(index, 0);
        if (!std::isfinite(value))
        {
            continue;
        }
        minValue = std::min(minValue, value);
        maxValue = std::max(maxValue, value);
        foundValue = true;
    }
    return foundValue;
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
        || m_renderOptions.fixedScalarMin != options.fixedScalarMin
        || m_renderOptions.fixedScalarMax != options.fixedScalarMax
        || m_renderOptions.colorMode != options.colorMode
        || m_renderOptions.scalarSource != options.scalarSource
        || m_renderOptions.colorMap != options.colorMap;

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

    const bool useHeightScalars = shouldUseRangeHeightScalars();
    const bool scanScalarRange = useHeightScalars && needsScalarRangeScan();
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
                if (scanScalarRange)
                {
                    minValue = std::min(minValue, worldZ);
                    maxValue = std::max(maxValue, worldZ);
                    foundValue = true;
                }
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

void SurfaceRenderPath::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clear();
        return;
    }

    invalidateCache();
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

void SurfaceRenderPath::applySolidColorMode(const bool invalidFallback)
{
    m_mapper->ScalarVisibilityOff();
    const auto& color = invalidFallback ? m_renderOptions.invalidColor : m_renderOptions.solidColor;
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

    m_lookupTable->SetNumberOfTableValues(256);
    for (int index = 0; index < 256; ++index)
    {
        const auto color = sampleGraphicsColorMap(
            m_renderOptions.colorMap,
            static_cast<double>(index) / 255.0);
        m_lookupTable->SetTableValue(index, color[0], color[1], color[2], 1.0);
    }
    m_lookupTable->Build();
}

void SurfaceRenderPath::applyMappedScalarMode(const bool hasValues,
                                              const double minValue,
                                              const double maxValue)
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

    if (!hasValues || (m_renderOptions.scalarRangeMode == SurfaceScalarRangeMode::FirstFrame
                       && m_hasPinnedScalarRange))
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
    vtkDataArray* values = m_externalScalars;
    const bool hasRgb = vtkUnsignedCharArray::SafeDownCast(values) != nullptr
        && values->GetNumberOfComponents() >= 3;
    const bool hasScalar = values != nullptr && !hasRgb && values->GetNumberOfComponents() == 1;
    const bool hasHeight = m_data != nullptr && m_data->GetNumberOfPoints() > 0;
    const ColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    const bool invalidFallback = !isColorSourceAvailable(m_renderOptions.colorMode,
                                                           hasRgb,
                                                           hasScalar,
                                                           hasHeight)
        && m_renderOptions.missingDataFallback == MissingColorDataFallback::Invalid;

    if (resolved == ColorSource::Rgb && hasRgb)
    {
        m_data->GetPointData()->SetScalars(values);
        applyDirectRgbMode();
        return;
    }

    if (resolved == ColorSource::Scalar && hasScalar)
    {
        m_data->GetPointData()->SetScalars(values);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(values, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1]);
        return;
    }

    if (resolved == ColorSource::Height && hasHeight)
    {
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
        applyMappedScalarMode(hasValues, range[0], range[1]);
        return;
    }

    applySolidColorMode(invalidFallback);
}

void SurfaceRenderPath::applyRangeColorMapping()
{
    const std::size_t pointCount = m_scalars != nullptr
        ? static_cast<std::size_t>(m_scalars->GetNumberOfTuples())
        : 0U;
    const bool hasRgb = m_rangeRgb.size() == pointCount * 3U;
    const std::vector<float>* scalarValues = selectedRangeScalarValues();
    const bool hasHeight = pointCount > 0;
    const bool hasScalar = (scalarValues != nullptr && scalarValues->size() == pointCount)
        || (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && hasHeight);
    const ColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    const bool invalidFallback = !isColorSourceAvailable(m_renderOptions.colorMode,
                                                           hasRgb,
                                                           hasScalar,
                                                           hasHeight)
        && m_renderOptions.missingDataFallback == MissingColorDataFallback::Invalid;

    if (resolved == ColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(m_rangeRgb.data(), static_cast<vtkIdType>(m_rangeRgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgbMode();
        return;
    }

    const bool useExplicitScalar = resolved == ColorSource::Scalar
        && scalarValues != nullptr
        && scalarValues->size() == pointCount;
    if (resolved == ColorSource::Scalar || resolved == ColorSource::Height)
    {
        if (resolved == ColorSource::Scalar && !useExplicitScalar
            && m_renderOptions.scalarSource != ScalarFieldSource::Scalar)
        {
            applySolidColorMode(invalidFallback);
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
            applyMappedScalarMode(hasValues, range[0], range[1]);
            return;
        }

        if (m_scalars != nullptr && m_scalars->GetNumberOfTuples() == static_cast<vtkIdType>(pointCount))
        {
            m_data->GetPointData()->SetScalars(m_scalars);
            double range[2]{0.0, 1.0};
            m_scalars->GetRange(range, 0);
            applyMappedScalarMode(true, range[0], range[1]);
            return;
        }
    }

    applySolidColorMode(invalidFallback);
}

void SurfaceRenderPath::applyMeshColorMapping(const std::size_t pointCount)
{
    ensureMeshHeightScalars(pointCount);

    const bool hasRgb = m_meshRgb.size() == pointCount * 3U;
    const std::vector<float>* scalarValues = selectedMeshScalarValues();
    const bool hasScalar = scalarValues != nullptr && scalarValues->size() == pointCount;
    const bool hasHeight = m_meshHeightScalars.size() == pointCount;
    const ColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    const bool invalidFallback = !isColorSourceAvailable(m_renderOptions.colorMode,
                                                           hasRgb,
                                                           hasScalar,
                                                           hasHeight)
        && m_renderOptions.missingDataFallback == MissingColorDataFallback::Invalid;

    if (resolved == ColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(m_meshRgb.data(), static_cast<vtkIdType>(m_meshRgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgbMode();
        return;
    }

    if (resolved == ColorSource::Scalar && hasScalar)
    {
        m_mappingScalars->SetName("Scalar");
        m_mappingScalars->SetNumberOfComponents(1);
        m_mappingScalars->SetArray(const_cast<float*>(scalarValues->data()),
                                   static_cast<vtkIdType>(scalarValues->size()),
                                   1);
        m_data->GetPointData()->SetScalars(m_mappingScalars);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(*scalarValues, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1]);
        return;
    }

    if (resolved == ColorSource::Height && hasHeight)
    {
        m_mappingScalars->SetName("Height");
        m_mappingScalars->SetNumberOfComponents(1);
        m_mappingScalars->SetArray(m_meshHeightScalars.data(),
                                   static_cast<vtkIdType>(m_meshHeightScalars.size()),
                                   1);
        m_data->GetPointData()->SetScalars(m_mappingScalars);
        double range[2]{0.0, 1.0};
        const bool hasValues = scanFiniteRange(m_meshHeightScalars, range[0], range[1]);
        applyMappedScalarMode(hasValues, range[0], range[1]);
        return;
    }

    applySolidColorMode(invalidFallback);
}

void SurfaceRenderPath::updateRangeColorBuffers(const RangeFrame& frame)
{
    const std::size_t expected = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);

    if (frame.intensity.size() == expected)
    {
        m_rangeIntensityScalars.resize(m_validIndices.size());
        for (std::size_t pointId = 0; pointId < m_validIndices.size(); ++pointId)
        {
            m_rangeIntensityScalars[pointId] = frame.intensity[m_validIndices[pointId]];
        }
    }
    else
    {
        m_rangeIntensityScalars.clear();
    }

    if (frame.confidence.size() == expected)
    {
        m_rangeConfidenceScalars.resize(m_validIndices.size());
        for (std::size_t pointId = 0; pointId < m_validIndices.size(); ++pointId)
        {
            m_rangeConfidenceScalars[pointId] = frame.confidence[m_validIndices[pointId]];
        }
    }
    else
    {
        m_rangeConfidenceScalars.clear();
    }

    if (frame.rgb.size() == expected * 3U)
    {
        m_rangeRgb.resize(m_validIndices.size() * 3U);
        for (std::size_t pointId = 0; pointId < m_validIndices.size(); ++pointId)
        {
            const std::size_t sourceOffset = m_validIndices[pointId] * 3U;
            const std::size_t targetOffset = pointId * 3U;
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

#undef GRAPHICSENGINE_OMP_PARALLEL_FOR
