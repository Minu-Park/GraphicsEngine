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
    void setRenderOptions(const SurfaceRenderOptions& options);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;
    [[nodiscard]] const SurfaceRenderOptions& renderOptions() const noexcept;

private:
    void resetOwnedData();
    void invalidateCache();
    void clearMeshBuffers();
    void clearRangeBuffers();
    void resetScalarRangeState();
    void applyActorOptions();
    void refreshColorMapping();
    void refreshLookupTable();
    void applyUnavailableColorMode();
    void applyDirectRgbMode();
    void applyMappedScalarMode(bool hasValues, double minValue, double maxValue,
                               RainbowRangeKey rangeKey);
    void applyExternalColorMapping();
    void applyRangeColorMapping();
    void applyMeshColorMapping(std::size_t pointCount);
    void updateRangeColorBuffers(const RangeFrame& frame);
    void ensureMeshHeightScalars(std::size_t pointCount);
    [[nodiscard]] const std::vector<float>* selectedRangeScalarValues() const noexcept;
    [[nodiscard]] const std::vector<float>* selectedMeshScalarValues() const noexcept;
    [[nodiscard]] bool needsScalarRangeScan() const noexcept;
    [[nodiscard]] bool shouldUseRangeHeightScalars() const noexcept;
    [[nodiscard]] bool shouldUseMeshRgb(std::size_t pointCount) const noexcept;
    [[nodiscard]] bool shouldUseMeshScalars(std::size_t pointCount) const noexcept;
    void setSurfaceMeshBuffers(std::vector<float>&& xyz,
                               std::vector<std::uint32_t>&& triangles,
                               std::vector<float>&& scalars,
                               std::vector<std::uint8_t>&& rgb,
                               std::vector<ScalarField>&& scalarFields);

private:
    std::vector<vtkIdType> m_pointIds;
    std::vector<std::size_t> m_validIndices;
    std::vector<std::uint8_t> m_validMask;
    // When no explicit mask is supplied, finite XYZ/Z occupancy is still part
    // of the cached topology.  This prevents a NaN-to-finite change from
    // reusing a stale point/cell layout.
    std::vector<std::uint8_t> m_renderableMask;
    std::vector<float> m_meshXyz;
    std::vector<float> m_meshScalars;
    std::vector<float> m_meshHeightScalars;
    std::vector<std::uint8_t> m_meshRgb;
    std::vector<ScalarField> m_meshScalarFields;
    std::vector<float> m_rangeIntensityScalars;
    std::vector<float> m_rangeConfidenceScalars;
    std::vector<std::uint8_t> m_rangeRgb;
    std::vector<vtkIdType> m_meshTriangleCells;
    int m_cacheWidth = 0;
    int m_cacheHeight = 0;
    bool m_cacheUsesExplicitCoordinates = false;
    bool m_cacheHasValidMask = false;
    bool m_usingExternalPolyData = false;
    bool m_hasPinnedScalarRange = false;
    SurfaceRenderOptions m_renderOptions;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkCellArray> m_triangles;
    vtkSmartPointer<vtkFloatArray> m_scalars;
    vtkSmartPointer<vtkFloatArray> m_mappingScalars;
    vtkSmartPointer<vtkUnsignedCharArray> m_colors;
    vtkSmartPointer<vtkDataArray> m_externalScalars;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
};
