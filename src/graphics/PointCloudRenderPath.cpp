#include "PointCloudRenderPath.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkUnsignedCharArray.h>

#include <numeric>
#include <utility>

PointCloudRenderPath::PointCloudRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_coordinates(vtkSmartPointer<vtkFloatArray>::New())
    , m_colors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_vertices(vtkSmartPointer<vtkCellArray>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<vtkActor>::New())
{
    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);

    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);

    m_mapper->SetInputData(m_data);
    m_mapper->SetColorModeToDirectScalars();
    m_mapper->SetScalarModeToUsePointData();
    m_mapper->SetVBOShiftScaleMethod(vtkPolyDataMapper::DISABLE_SHIFT_SCALE);
    m_mapper->InterpolateScalarsBeforeMappingOff();
    m_mapper->UseLookupTableScalarRangeOff();

    m_actor->SetMapper(m_mapper);
    m_actor->GetProperty()->SetRepresentationToPoints();
    m_actor->GetProperty()->SetPointSize(1.0);
    m_actor->GetProperty()->SetRenderPointsAsSpheres(false);
    m_actor->GetProperty()->LightingOff();
    m_actor->GetProperty()->SetColor(0.90, 0.90, 0.95);
}

void PointCloudRenderPath::clear()
{
    m_xyz.clear();
    m_rgb.clear();
    m_vertexIds.clear();
    m_pointCount = 0;
    m_boundPointCount = 0;
    m_boundHasRgb = false;
    m_usingExternalPolyData = false;
    resetLiveData();
}

void PointCloudRenderPath::setPointCloud(const PointCloudData& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = cloud.xyz;
    if (hasRgb)
    {
        m_rgb = cloud.rgb;
    }
    else
    {
        m_rgb.clear();
    }
    bindOwnedArrays(pointCount, hasRgb);
}

void PointCloudRenderPath::setPointCloud(PointCloudData&& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = std::move(cloud.xyz);
    if (hasRgb)
    {
        m_rgb = std::move(cloud.rgb);
    }
    else
    {
        m_rgb.clear();
    }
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
    m_data = std::move(polyData);
    m_pointCount = static_cast<std::size_t>(m_data->GetNumberOfPoints());
    m_boundPointCount = m_pointCount;
    m_boundHasRgb = m_data->GetPointData() != nullptr && m_data->GetPointData()->GetScalars() != nullptr;
    m_usingExternalPolyData = true;
    if (m_pointCount > 0 && m_data->GetNumberOfVerts() == 0)
    {
        rebuildVertexCells(m_pointCount);
        m_data->SetVerts(m_vertices);
    }
    m_mapper->SetInputData(m_data);
    m_mapper->StaticOn();
    updateScalarVisibility(m_boundHasRgb);
    m_data->Modified();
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

void PointCloudRenderPath::resetLiveData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_coordinates = vtkSmartPointer<vtkFloatArray>::New();
    m_colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_vertices = vtkSmartPointer<vtkCellArray>::New();

    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);

    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);
    m_data->GetPointData()->SetScalars(nullptr);
    m_mapper->SetInputData(m_data);
    m_mapper->StaticOff();
    updateScalarVisibility(false);
    m_boundPointCount = 0;
    m_boundHasRgb = false;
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
    if (layoutChanged)
    {
        m_coordinates->SetNumberOfComponents(3);
    }
    m_coordinates->SetArray(m_xyz.data(), static_cast<vtkIdType>(m_xyz.size()), 1);

    if (hasRgb)
    {
        if (layoutChanged)
        {
            m_colors->SetNumberOfComponents(3);
        }
        m_colors->SetArray(m_rgb.data(), static_cast<vtkIdType>(m_rgb.size()), 1);
    }

    if (layoutChanged)
    {
        m_points->SetData(m_coordinates);
        m_data->SetPoints(m_points);
        rebuildVertexCells(pointCount);
        m_data->SetVerts(m_vertices);
        m_data->GetPointData()->SetScalars(hasRgb ? m_colors.GetPointer() : nullptr);
        updateScalarVisibility(hasRgb);
        m_data->Modified();
        m_boundPointCount = pointCount;
        m_boundHasRgb = hasRgb;
    }

    m_coordinates->Modified();
    m_points->Modified();
    if (hasRgb)
    {
        m_colors->Modified();
    }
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

void PointCloudRenderPath::updateScalarVisibility(const bool hasRgb)
{
    if (hasRgb)
    {
        m_mapper->ScalarVisibilityOn();
    }
    else
    {
        m_mapper->ScalarVisibilityOff();
        m_actor->GetProperty()->SetColor(0.90, 0.90, 0.95);
    }
}
