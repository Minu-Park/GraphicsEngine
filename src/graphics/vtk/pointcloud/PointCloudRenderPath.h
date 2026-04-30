#pragma once

#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include <vtkSmartPointer.h>
#include <vtkType.h>

class vtkActor;
class vtkCellArray;
class vtkFloatArray;
class vtkPolyData;
class vtkPolyDataMapper;
class vtkPoints;
class vtkUnsignedCharArray;

class PointCloudRenderPath final
{
public:
    PointCloudRenderPath();

    void clear();
    void setPointCloud(const PointCloudData& cloud);
    void setPointCloud(PointCloudData&& cloud);
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] std::size_t pointCount() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;

private:
    void resetLiveData();
    void bindOwnedArrays(std::size_t pointCount, bool hasRgb);
    void rebuildVertexCells(std::size_t pointCount);
    void updateScalarVisibility(bool hasRgb);

private:
    std::vector<float> m_xyz;
    std::vector<std::uint8_t> m_rgb;
    std::vector<vtkIdType> m_vertexIds;
    std::size_t m_pointCount = 0;
    std::size_t m_boundPointCount = 0;
    bool m_boundHasRgb = false;
    bool m_usingExternalPolyData = false;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkFloatArray> m_coordinates;
    vtkSmartPointer<vtkUnsignedCharArray> m_colors;
    vtkSmartPointer<vtkCellArray> m_vertices;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
};
