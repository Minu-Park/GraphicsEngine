#include "PointCloudRenderPath.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkLookupTable.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace
{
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

/**
 * @brief Scans the finite range of a one-component external scalar array.
 * @return False for null, multi-component, empty, or all-non-finite arrays.
 * @note vtkDataArray::GetRange() skips NaN but keeps infinities and returns an
 *       inverted range for empty input, which would corrupt the lookup table.
 */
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
}

PointCloudRenderPath::PointCloudRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_coordinates(vtkSmartPointer<vtkFloatArray>::New())
    , m_colors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_scalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_vertices(vtkSmartPointer<vtkCellArray>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);

    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);

    m_lookupTable->SetNumberOfTableValues(256);
    refreshLookupTable();

    m_mapper->SetInputData(m_data);
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetVBOShiftScaleMethod(vtkPolyDataMapper::DISABLE_SHIFT_SCALE);
    m_mapper->InterpolateScalarsBeforeMappingOff();

    m_actor->SetMapper(m_mapper);
    applyActorOptions();
}

void PointCloudRenderPath::clear()
{
    m_xyz.clear();
    m_rgb.clear();
    m_scalarFields.clear();
    m_heightScalars.clear();
    m_vertexIds.clear();
    m_pointCount = 0;
    m_boundPointCount = 0;
    m_boundHasRgb = false;
    m_usingExternalPolyData = false;
    // A cleared view starts a new stream; FirstFrame must pin again, matching
    // SurfaceRenderPath::clear().
    m_hasPinnedScalarRange = false;
    resetLiveData();
}

void PointCloudRenderPath::setPointCloud(const PointCloudData& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = cloud.xyz;
    m_rgb = hasRgb ? cloud.rgb : std::vector<std::uint8_t>();
    m_scalarFields = cloud.scalarFields;
    bindOwnedArrays(pointCount, hasRgb);
}

void PointCloudRenderPath::setPointCloud(PointCloudData&& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = std::move(cloud.xyz);
    m_rgb = hasRgb ? std::move(cloud.rgb) : std::vector<std::uint8_t>();
    m_scalarFields = std::move(cloud.scalarFields);
    bindOwnedArrays(pointCount, hasRgb);
}

void PointCloudRenderPath::setPolyData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clear();
        return;
    }

    m_xyz.clear();
    m_rgb.clear();
    m_scalarFields.clear();
    m_heightScalars.clear();
    m_data = std::move(polyData);
    m_externalScalars = m_data->GetPointData() != nullptr
        ? m_data->GetPointData()->GetScalars()
        : nullptr;
    m_pointCount = static_cast<std::size_t>(m_data->GetNumberOfPoints());
    m_boundPointCount = m_pointCount;
    m_boundHasRgb = false;
    m_usingExternalPolyData = true;
    if (m_pointCount > 0 && m_data->GetNumberOfVerts() == 0)
    {
        rebuildVertexCells(m_pointCount);
        m_data->SetVerts(m_vertices);
    }
    m_mapper->SetInputData(m_data);
    m_mapper->StaticOn();
    refreshColorMapping();
}

void PointCloudRenderPath::setRenderOptions(const PointCloudRenderOptions& options)
{
    const bool scalarPolicyChanged = m_renderOptions.scalarRangeMode != options.scalarRangeMode
        || m_renderOptions.rainbowRanges != options.rainbowRanges
        || m_renderOptions.colorMode != options.colorMode
        || m_renderOptions.scalarSource != options.scalarSource;
    m_renderOptions = options;
    if (scalarPolicyChanged)
    {
        m_hasPinnedScalarRange = false;
    }
    refreshLookupTable();
    applyActorOptions();
    refreshColorMapping();
}

bool PointCloudRenderPath::hasData() const noexcept
{
    return m_data != nullptr && m_data->GetNumberOfPoints() > 0;
}

std::size_t PointCloudRenderPath::pointCount() const noexcept
{
    return m_pointCount;
}

vtkActor* PointCloudRenderPath::actor() const noexcept
{
    return m_actor;
}

vtkPolyData* PointCloudRenderPath::polyData() const noexcept
{
    return m_data;
}

const PointCloudRenderOptions& PointCloudRenderPath::renderOptions() const noexcept
{
    return m_renderOptions;
}

void PointCloudRenderPath::resetLiveData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_externalScalars = nullptr;
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_coordinates = vtkSmartPointer<vtkFloatArray>::New();
    m_colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_vertices = vtkSmartPointer<vtkCellArray>::New();

    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);
    m_data->GetPointData()->SetScalars(nullptr);
    m_mapper->SetInputData(m_data);
    m_mapper->StaticOff();
    m_boundPointCount = 0;
    m_boundHasRgb = false;
    applyActorOptions();
}

void PointCloudRenderPath::bindOwnedArrays(const std::size_t pointCount, const bool hasRgb)
{
    if (m_usingExternalPolyData)
    {
        resetLiveData();
        m_usingExternalPolyData = false;
    }

    const bool layoutChanged = m_boundPointCount != pointCount || m_boundHasRgb != hasRgb;
    m_pointCount = pointCount;
    m_mapper->StaticOff();
    m_coordinates->SetArray(m_xyz.data(), static_cast<vtkIdType>(m_xyz.size()), 1);

    if (hasRgb)
    {
        m_colors->SetArray(m_rgb.data(), static_cast<vtkIdType>(m_rgb.size()), 1);
    }

    if (layoutChanged)
    {
        m_points->SetData(m_coordinates);
        m_data->SetPoints(m_points);
        rebuildVertexCells(pointCount);
        m_data->SetVerts(m_vertices);
        m_boundPointCount = pointCount;
        m_boundHasRgb = hasRgb;
    }

    // Height scalars are derived in refreshColorMapping() only when Height is shown.
    m_coordinates->Modified();
    m_points->Modified();
    if (hasRgb)
    {
        m_colors->Modified();
    }
    refreshColorMapping();
}

void PointCloudRenderPath::rebuildVertexCells(const std::size_t pointCount)
{
    m_vertices = vtkSmartPointer<vtkCellArray>::New();
    m_vertexIds.resize(pointCount);
    std::iota(m_vertexIds.begin(), m_vertexIds.end(), vtkIdType{0});

    const auto vtkPointCount = static_cast<vtkIdType>(pointCount);
    if (vtkPointCount <= 0)
    {
        m_vertices->AllocateExact(0, 0);
        return;
    }

    m_vertices->AllocateExact(1, vtkPointCount);
    m_vertices->InsertNextCell(vtkPointCount, m_vertexIds.data());
}

void PointCloudRenderPath::refreshColorMapping()
{
    if (!hasData())
    {
        return;
    }

    if (m_usingExternalPolyData)
    {
        vtkDataArray* values = m_externalScalars;
        const bool hasRgb = vtkUnsignedCharArray::SafeDownCast(values) != nullptr
            && values->GetNumberOfComponents() >= 3;
        const bool hasScalar = values != nullptr && !hasRgb;
        const bool hasHeight = m_data->GetPoints() != nullptr
            && m_data->GetNumberOfPoints() > 0;
        const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
        if (resolved == ResolvedColorSource::Rgb && hasRgb)
        {
            m_data->GetPointData()->SetScalars(values);
            m_mapper->SetColorModeToDirectScalars();
            m_mapper->ScalarVisibilityOn();
        }
        else if (resolved == ResolvedColorSource::Scalar && hasScalar)
        {
            applyMappedScalars(values, RainbowRangeKey::Scalar);
        }
        else if (resolved == ResolvedColorSource::Height && hasHeight)
        {
            rebuildHeightScalars();
            applyMappedScalars(m_heightScalars, RainbowRangeKey::Height);
        }
        else
        {
            applyUnavailableColor();
        }
        return;
    }

    const std::vector<float>* scalarValues = selectedScalarValues();
    const bool hasRgb = m_rgb.size() == m_pointCount * 3U;
    const bool hasScalar = scalarValues != nullptr && hasSelectedScalarValues();
    // Height comes from XYZ, so it is available whenever points are.
    const bool hasHeight = m_pointCount > 0 && m_xyz.size() == m_pointCount * 3U;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    switch (resolved)
    {
    case ResolvedColorSource::Rgb:
        if (hasRgb)
        {
            m_data->GetPointData()->SetScalars(m_colors);
            applyDirectRgb();
            break;
        }
        applyUnavailableColor();
        break;

    case ResolvedColorSource::Scalar:
        if (hasScalar)
        {
            applyMappedScalars(*scalarValues,
                               rainbowRangeKeyFor(m_renderOptions.scalarSource));
            break;
        }
        applyUnavailableColor();
        break;

    case ResolvedColorSource::Height:
        if (hasHeight)
        {
            rebuildHeightScalars();
            applyMappedScalars(m_heightScalars, RainbowRangeKey::Height);
            break;
        }
        applyUnavailableColor();
        break;

    case ResolvedColorSource::Unavailable:
        applyUnavailableColor();
        break;
    }

    m_data->Modified();
}

void PointCloudRenderPath::refreshLookupTable()
{
    if (m_lookupTable == nullptr)
    {
        return;
    }

    m_lookupTable->SetNumberOfTableValues(256);
    for (int index = 0; index < 256; ++index)
    {
        const auto color = sampleRainbow(static_cast<double>(index) / 255.0);
        m_lookupTable->SetTableValue(index, color[0], color[1], color[2], 1.0);
    }
    m_lookupTable->SetNanColor(kInvalidDataColor[0], kInvalidDataColor[1], kInvalidDataColor[2], 1.0);
    m_lookupTable->Build();
}

void PointCloudRenderPath::applyActorOptions()
{
    if (m_actor == nullptr || m_actor->GetProperty() == nullptr)
    {
        return;
    }

    auto* property = m_actor->GetProperty();
    property->SetRepresentationToPoints();
    property->SetPointSize(std::max(1.0, m_renderOptions.pointSize));
    property->SetOpacity(clampUnit(m_renderOptions.opacity));
    property->SetRenderPointsAsSpheres(m_renderOptions.renderPointsAsSpheres);
    if (m_renderOptions.lighting)
    {
        property->LightingOn();
    }
    else
    {
        property->LightingOff();
    }
}

void PointCloudRenderPath::applyUnavailableColor()
{
    m_mapper->ScalarVisibilityOff();
    const auto& color = kInvalidDataColor;
    m_actor->GetProperty()->SetColor(clampUnit(color[0]), clampUnit(color[1]), clampUnit(color[2]));
}

void PointCloudRenderPath::applyDirectRgb()
{
    m_mapper->SetColorModeToDirectScalars();
    m_mapper->ScalarVisibilityOn();
}

void PointCloudRenderPath::applyMappedScalars(const std::vector<float>& values,
                                              const RainbowRangeKey rangeKey)
{
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);
    m_scalars->SetArray(const_cast<float*>(values.data()), static_cast<vtkIdType>(values.size()), 1);
    m_data->GetPointData()->SetScalars(m_scalars);
    double minValue = 0.0;
    double maxValue = 1.0;
    const bool hasValues = scanFiniteRange(values, minValue, maxValue);
    applyScalarRange(minValue, maxValue, hasValues, rangeKey);
}

void PointCloudRenderPath::applyMappedScalars(vtkDataArray* values,
                                              const RainbowRangeKey rangeKey)
{
    if (values == nullptr || values->GetNumberOfComponents() != 1)
    {
        applyUnavailableColor();
        return;
    }

    m_data->GetPointData()->SetScalars(values);
    double range[2]{0.0, 1.0};
    const bool hasValues = scanFiniteRange(values, range[0], range[1]);
    applyScalarRange(range[0], range[1], hasValues, rangeKey);
}

void PointCloudRenderPath::applyScalarRange(const double minValue,
                                            const double maxValue,
                                            const bool hasValues,
                                            const RainbowRangeKey rangeKey)
{
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();
    m_mapper->ScalarVisibilityOn();

    if (m_renderOptions.scalarRangeMode == ScalarRangeMode::Fixed)
    {
        const auto& manualRange = m_renderOptions.rainbowRanges.at(rangeKey);
        const double rangeMin = manualRange.minimum;
        const double rangeMax = scalarRangeMax(rangeMin, manualRange.maximum);
        m_lookupTable->SetRange(rangeMin, rangeMax);
        m_mapper->SetScalarRange(rangeMin, rangeMax);
        return;
    }

    if (!hasValues)
    {
        return;
    }

    if (m_renderOptions.scalarRangeMode == ScalarRangeMode::FirstFrame && m_hasPinnedScalarRange)
    {
        return;
    }

    const double rangeMax = scalarRangeMax(minValue, maxValue);
    m_lookupTable->SetRange(minValue, rangeMax);
    m_mapper->SetScalarRange(minValue, rangeMax);
    if (m_renderOptions.scalarRangeMode == ScalarRangeMode::FirstFrame)
    {
        m_hasPinnedScalarRange = true;
    }
}

void PointCloudRenderPath::rebuildHeightScalars()
{
    const std::size_t pointCount = m_usingExternalPolyData
        ? static_cast<std::size_t>(m_data->GetNumberOfPoints())
        : m_pointCount;
    m_heightScalars.resize(pointCount);
    if (m_usingExternalPolyData)
    {
        double point[3]{};
        for (std::size_t index = 0; index < pointCount; ++index)
        {
            m_data->GetPoint(static_cast<vtkIdType>(index), point);
            m_heightScalars[index] = static_cast<float>(point[2]);
        }
        return;
    }

    for (std::size_t index = 0; index < pointCount; ++index)
    {
        m_heightScalars[index] = m_xyz[index * 3U + 2U];
    }
}

const std::vector<float>* PointCloudRenderPath::selectedScalarValues() const noexcept
{
    if (m_renderOptions.scalarSource == ScalarFieldSource::Intensity)
    {
        for (const ScalarField& field : m_scalarFields)
        {
            if (field.name == "Intensity")
            {
                return &field.values;
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Confidence)
    {
        for (const ScalarField& field : m_scalarFields)
        {
            if (field.name == "Confidence")
            {
                return &field.values;
            }
        }
        return nullptr;
    }

    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && !m_scalarFields.empty())
    {
        return &m_scalarFields.front().values;
    }

    return nullptr;
}

bool PointCloudRenderPath::hasSelectedScalarValues() const noexcept
{
    const std::vector<float>* values = selectedScalarValues();
    return values != nullptr && values->size() == m_pointCount;
}
