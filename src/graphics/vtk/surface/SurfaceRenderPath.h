#pragma once

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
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
struct GraphicsImage;

struct GraphicsDiagnosticBuffers;

class SurfaceRenderPath final
{
public:
    /** @brief Appends retained CPU array spans on the GUI thread for optional diagnostics. */
    void appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const;

    SurfaceRenderPath();

    void clear();
    /** Updates full-grid geometry, rebuilding topology when effective XYZ validity changes. */
    void setRangeFrame(const RangeFrame& frame);
    /** @brief Builds pixel X/Y and exact raw-value Z geometry; never creates a RangeFrame. */
    void setScalarImage(const GraphicsImage& image);
    [[nodiscard]] bool isScalarImageSurface() const noexcept { return m_scalarImageBacked; }
    void setSurfaceMesh(const SurfaceMeshData& mesh);
    void setSurfaceMesh(SurfaceMeshData&& mesh);
    void setPolyData(vtkSmartPointer<vtkPolyData> polyData);
    void setRenderOptions(const SurfaceRenderOptions& options);

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;
    [[nodiscard]] const SurfaceRenderOptions& renderOptions() const noexcept;

    /**
     * @brief Returns the grid sample count of a range or scalar-image surface.
     * @return Zero for meshes and unorganized poly data.
     */
    [[nodiscard]] std::size_t rangeSampleCount() const noexcept;

    /** @brief Returns organized width and height, or zeros for other geometry. */
    [[nodiscard]] std::array<int, 2> rangeGridSize() const noexcept;

    /**
     * @brief Returns the row-major grid sample shown by a point.
     * @return No value for unorganized geometry or an out-of-range @p pointId.
     */
    [[nodiscard]] std::optional<std::size_t> rangeSampleIndex(vtkIdType pointId) const noexcept;

    /**
     * @brief Returns the point that shows a row-major grid sample.
     * @return -1 when the sample is not rendered in the current topology.
     */
    [[nodiscard]] vtkIdType rangePointId(std::size_t sampleIndex) const noexcept;

private:
    void installPolyData(vtkSmartPointer<vtkPolyData> polyData, bool scalarImage);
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
    /** @brief Maps a retained scalar span using the selected range policy. */
    void bindMappedScalars(const char* name, const std::vector<float>& values, RainbowRangeKey rangeKey);
    void applyExternalColorMapping();
    void applyRangeColorMapping();
    void applyMeshColorMapping(std::size_t pointCount);
    void updateRangeColorBuffers(const RangeFrame& frame);
    /**
     * @brief Rebuilds points, Height scalars, and triangle cells for a new topology.
     * @param renderable One flag per grid sample; nonzero samples become points.
     * @param parallel Whether row-parallel OpenMP loops are used.
     * @note Output order matches a serial row-major build, so parallelism does not
     *       change point IDs or cell order.
     */
    void rebuildRangeTopology(const RangeFrame& frame,
                              const std::vector<std::uint8_t>& renderable,
                              bool parallel);
    void ensureMeshHeightScalars(std::size_t pointCount);
    [[nodiscard]] const std::vector<float>* selectedRangeScalarValues() const noexcept;
    [[nodiscard]] const std::vector<float>* selectedMeshScalarValues() const noexcept;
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
    // Finite XYZ/Z occupancy and the optional mask define the cached topology.
    // This prevents a NaN-to-finite change from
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
    bool m_usingExternalPolyData = false;
    bool m_scalarImageBacked = false;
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
