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
class vtkIdTypeArray;
class vtkLookupTable;
class vtkPolyData;
class vtkPolyDataMapper;
class vtkPoints;
class vtkUnsignedCharArray;

class SurfaceRenderPath final
{
public:
    SurfaceRenderPath();

    void clear();
    void setRangeFrame(const RangeFrame& frame);
    void setSurfaceMesh(const SurfaceMeshData& mesh);
    void setSurfaceMesh(SurfaceMeshData&& mesh);
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;

private:
    void resetOwnedData();
    void invalidateCache();
    void clearMeshBuffers();
    void setSurfaceMeshBuffers(std::vector<float>&& xyz,
                               std::vector<std::uint32_t>&& triangles,
                               std::vector<float>&& scalars,
                               std::vector<std::uint8_t>&& rgb);

private:
    std::vector<vtkIdType> m_pointIds;
    std::vector<std::size_t> m_validIndices;
    std::vector<std::uint8_t> m_validMask;
    std::vector<float> m_meshXyz;
    std::vector<float> m_meshScalars;
    std::vector<std::uint8_t> m_meshRgb;
    std::vector<vtkIdType> m_meshTriangleCells;
    int m_cacheWidth = 0;
    int m_cacheHeight = 0;
    bool m_cacheUsesExplicitCoordinates = false;
    bool m_cacheHasValidMask = false;
    bool m_usingExternalPolyData = false;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkCellArray> m_triangles;
    vtkSmartPointer<vtkFloatArray> m_scalars;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
};
