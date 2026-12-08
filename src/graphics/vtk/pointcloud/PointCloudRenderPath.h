#pragma once

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <vtkSmartPointer.h>
#include <vtkType.h>

class vtkActor;
class vtkCellArray;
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
    void setRenderOptions(const PointCloudRenderOptions& options);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;
    [[nodiscard]] const PointCloudRenderOptions& renderOptions() const noexcept;

private:
    void resetLiveData();
    void bindOwnedArrays(std::size_t pointCount, bool hasRgb);
    void rebuildVertexCells(std::size_t pointCount);
    void refreshColorMapping();
    /** Applies PointCloudRenderOptions::recenterCoordinates to the mapper's vertex buffer. */
    void applyCoordinateRecentering();
    void applyActorOptions();
    /** Enables the mapper's GPU height color path only when the display can reproduce it. */
    void updateMapperGpuHeightMode(bool resolvedHeight);
    void applyMappedScalars(const std::vector<float>& values, RainbowRangeKey rangeKey,
                            bool hasRange, double minValue, double maxValue);
    void applyMappedScalars(const GraphicsSpan<float>& values, RainbowRangeKey rangeKey,
                            bool hasRange, double minValue, double maxValue);
    [[nodiscard]] const GraphicsSpan<float>* selectedScalarValues() const noexcept;
    [[nodiscard]] bool hasSelectedScalarValues() const noexcept;

private:
    GraphicsSpan<float> m_xyz;
    GraphicsSpan<std::uint8_t> m_rgb;
    std::vector<ScalarField> m_scalarFields;
    std::vector<float> m_heightScalars;
    std::size_t m_pointCount = 0;
    std::size_t m_boundPointCount = 0;
    bool m_boundHasRgb = false;
    /** True while m_heightScalars does not match m_xyz and must be derived again. */
    bool m_heightScalarsDirty = false;
    /** Last color source resolved to Height; decides the mapper's GPU height mode. */
    bool m_resolvedHeightActive = false;
    /** Bounds of the finite xyz points, cached so the mapper never rescans them. */
    bool m_hasCachedBounds = false;
    std::array<double, 6> m_cachedBounds{};
    /** Finite Z range of the bound cloud, reused when Height is mapped again. */
    bool m_hasCachedZRange = false;
    double m_cachedZMin = 0.0;
    double m_cachedZMax = 1.0;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkFloatArray> m_coordinates;
    vtkSmartPointer<vtkUnsignedCharArray> m_colors;
    vtkSmartPointer<vtkFloatArray> m_scalars;
    vtkSmartPointer<vtkCellArray> m_vertices;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
    PointCloudRenderOptions m_renderOptions;
    bool m_hasPinnedScalarRange = false;
};
