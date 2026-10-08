#pragma once

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include <vtkSmartPointer.h>
#include <vtkType.h>

class vtkActor;
class vtkCellArray;
class vtkDataArray;
class vtkFloatArray;
class vtkLookupTable;
class vtkPolyData;
class vtkPolyDataMapper;
class vtkPoints;
class vtkUnsignedCharArray;

struct GraphicsDiagnosticBuffers;

class PointCloudRenderPath final
{
public:
    /** @brief Appends retained CPU array spans on the GUI thread for optional diagnostics. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const;

    PointCloudRenderPath();

    void clear();
    void setPointCloud(const PointCloudData& cloud);
    void setPointCloud(PointCloudData&& cloud);
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);
    void setRenderOptions(const PointCloudRenderOptions& options);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] std::size_t pointCount() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;
    [[nodiscard]] const PointCloudRenderOptions& renderOptions() const noexcept;

private:
    void resetLiveData();
    void bindOwnedArrays(std::size_t pointCount, bool hasRgb);
    void rebuildVertexCells(std::size_t pointCount);
    void refreshColorMapping();
    void refreshLookupTable();
    /** Applies PointCloudRenderOptions::recenterCoordinates to the mapper's vertex buffer. */
    void applyCoordinateRecentering();
    void applyActorOptions();
    void applyUnavailableColor();
    void applyDirectRgb();
    void applyMappedScalars(const std::vector<float>& values, RainbowRangeKey rangeKey);
    void applyMappedScalars(vtkDataArray* values, RainbowRangeKey rangeKey);
    void applyScalarRange(double minValue, double maxValue, bool hasValues,
                          RainbowRangeKey rangeKey);
    void rebuildHeightScalars();
    [[nodiscard]] const std::vector<float>* selectedScalarValues() const noexcept;
    [[nodiscard]] bool hasSelectedScalarValues() const noexcept;

private:
    std::vector<float> m_xyz;
    std::vector<std::uint8_t> m_rgb;
    std::vector<ScalarField> m_scalarFields;
    std::vector<float> m_heightScalars;
    std::vector<vtkIdType> m_vertexIds;
    std::size_t m_pointCount = 0;
    std::size_t m_boundPointCount = 0;
    bool m_boundHasRgb = false;
    bool m_usingExternalPolyData = false;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkFloatArray> m_coordinates;
    vtkSmartPointer<vtkUnsignedCharArray> m_colors;
    vtkSmartPointer<vtkFloatArray> m_scalars;
    vtkSmartPointer<vtkCellArray> m_vertices;
    vtkSmartPointer<vtkDataArray> m_externalScalars;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
    PointCloudRenderOptions m_renderOptions;
    bool m_hasPinnedScalarRange = false;
};
