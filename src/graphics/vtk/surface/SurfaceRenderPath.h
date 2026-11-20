#pragma once

#include "graphics/data/GraphicsData.h"
#include "RangeSurfaceGeometry.h"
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
    /** Binds worker-prepared CPU arrays on the GUI thread without copying. */
    void setPreparedRange(RangeSurfaceGeometry&& geometry);
    /** @brief Builds exact pixel/value geometry; allocation failure clears it and logs not-rendered. */
    void setScalarImage(const GraphicsImage& image);
    [[nodiscard]] bool isScalarImageSurface() const noexcept { return m_scalarImageBacked; }
    void setSurfaceMesh(const SurfaceMeshData& mesh);
    void setSurfaceMesh(SurfaceMeshData&& mesh);
    void setRenderOptions(const SurfaceRenderOptions& options);
    void setScreenReflected(bool enabled);
    /** @brief Reports whether the reflected front-face swap is armed. */
    [[nodiscard]] bool screenReflected() const noexcept;
    /**
     * @brief Front-face values read and written during reflected renders.
     * @details Observability for a native test that also verifies the rendered
     *          pixels; a value here is only produced by real GL calls.
     */
    struct WindingEvidence
    {
        int renders = 0;
        int seenBefore = 0;
        int applied = 0;
    };
    [[nodiscard]] static WindingEvidence windingEvidence() noexcept;

    [[nodiscard]] bool hasData() const noexcept;
    [[nodiscard]] vtkActor* actor() const noexcept;
    [[nodiscard]] vtkPolyData* polyData() const noexcept;
    [[nodiscard]] const SurfaceRenderOptions& renderOptions() const noexcept;

    /**
     * @brief Returns the grid sample count of a range or scalar-image surface.
     * @return Zero for meshes.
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
    /** @brief Installs exact double-precision geometry built from one scalar image. */
    void installScalarImageData(vtkSmartPointer<vtkPolyData> polyData);
    /** @brief Discards failed scalar geometry without allocating replacement arrays. */
    void discardFailedScalarImage();
    void resetOwnedData();
    void invalidateCache();
    void clearMeshBuffers();
    void clearRangeBuffers();
    void resetScalarRangeState();
    void applyActorOptions();
    void refreshColorMapping();
    /** @brief Maps a retained scalar span using the selected range policy. */
    void bindMappedScalars(const char* name, const std::vector<float>& values, RainbowRangeKey rangeKey);
    void bindMappedScalars(const char* name, const GraphicsSampleBuffer<float>& values, RainbowRangeKey rangeKey);
    /** @brief Maps the retained scalar-image values without a float conversion. */
    void applyScalarImageColorMapping();
    void applyRangeColorMapping();
    void applyMeshColorMapping(std::size_t pointCount);
    void ensureMeshHeightScalars(std::size_t pointCount);
    [[nodiscard]] const std::vector<float>* selectedRangeScalarValues() const noexcept;
    [[nodiscard]] const GraphicsSampleBuffer<float>* selectedMeshScalarValues() const noexcept;
    void setSurfaceMeshBuffers(GraphicsSampleBuffer<float> xyz,
                               GraphicsSampleBuffer<std::uint32_t> triangles,
                               GraphicsSampleBuffer<float> scalars,
                               GraphicsSampleBuffer<std::uint8_t> rgb,
                               std::vector<ScalarField> scalarFields);

private:
    std::vector<vtkIdType> m_pointIds;
    std::vector<std::size_t> m_validIndices;
    RangeSurfaceGeometry m_rangeGeometry;
    std::shared_ptr<RangeSurfaceTopology> m_boundRangeTopology;
    GraphicsSampleBuffer<float> m_meshXyz;
    GraphicsSampleBuffer<float> m_meshScalars;
    std::vector<float> m_meshHeightScalars;
    GraphicsSampleBuffer<std::uint8_t> m_meshRgb;
    std::vector<ScalarField> m_meshScalarFields;
    int m_cacheWidth = 0;
    int m_cacheHeight = 0;
    bool m_scalarImageBacked = false;
    bool m_hasPinnedScalarRange = false;
    SurfaceRenderOptions m_renderOptions;

    vtkSmartPointer<vtkPolyData> m_data;
    vtkSmartPointer<vtkPoints> m_points;
    vtkSmartPointer<vtkCellArray> m_triangles;
    vtkSmartPointer<vtkFloatArray> m_scalars;
    vtkSmartPointer<vtkFloatArray> m_mappingScalars;
    vtkSmartPointer<vtkUnsignedCharArray> m_colors;
    vtkSmartPointer<vtkDataArray> m_scalarImageValues;
    vtkSmartPointer<vtkPolyDataMapper> m_mapper;
    vtkSmartPointer<vtkActor> m_actor;
    vtkSmartPointer<vtkLookupTable> m_lookupTable;
};
