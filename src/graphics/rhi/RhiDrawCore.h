#pragma once

#include "data/GraphicsImageReader.h"
#include "data/GraphicsPointReader.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "data/detail/GraphicsScalarImageSurface.h"
#include <GraphicsEngine/GraphicsFrame.h>
#include "graphics/StoredValueText.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "graphics/data/GraphicsViewportState.h"
#include "graphics/data/ScreenProjection.h"

#include <QColor>
#include <QMatrix4x4>
#include <QPoint>
#include <QSize>
#include <QString>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <variant>
#include <vector>

class GraphicsRhiDrawCoreTests;
class QRhi;
class QRhiBuffer;
class QRhiCommandBuffer;
class QRhiGraphicsPipeline;
class QRhiRenderPassDescriptor;
class QRhiRenderTarget;
class QRhiResourceUpdateBatch;
class QRhiShaderResourceBindings;

namespace ge::rhi {

struct Vertex
{
    float position[3]{};
    float normal[3]{};
    std::uint8_t color[4]{0, 0, 0, 255}; // Source RGB; alpha 0 marks a sample without a valid position.
};

/** A QRhi buffer size is a 32-bit byte count, which bounds one draw. */
inline constexpr std::size_t kMaximumDrawVertices = (std::numeric_limits<std::uint32_t>::max)() / sizeof(Vertex);
inline constexpr std::size_t kMaximumDrawIndices = (std::numeric_limits<std::uint32_t>::max)() / sizeof(std::uint32_t);

using NativeRangeSurface = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;

struct OrganizedSource
{
    GraphicsRangeHandle range;
    using RowStarts = std::vector<std::size_t>;
    using SurfaceTopology = std::shared_ptr<const NativeRangeSurface::Topology>;
    std::variant<RowStarts, SurfaceTopology> identity;
    std::uint64_t revision = 0;
    std::array<double, 3> renderOrigin{}; // Draw coordinates; does not change source values.
    QString inspectionResource; // Empty for a draw without an active Viewer Range page.
    std::size_t renderOriginSample = 0U; // Exact original sample for affine XY deltas.
};

struct ScalarImageSource
{
    enum class IntensityMeaning { Unavailable, LegacyScalar, ReportedIntensity };

    GraphicsImageHandle image;
    GraphicsGeometryDetail::ScalarImageSurface<> topology;
    std::uint64_t revision = 0;
    std::array<double, 3> renderOrigin{};
    IntensityMeaning intensity = IntensityMeaning::Unavailable;
};

/** Points that a frame supplies directly. A vertex of the draw is the point with the same index. */
struct GeometryVertexSource
{
    std::variant<GraphicsPointCloudHandle, GraphicsSurfaceHandle> geometry;
    std::uint64_t revision;
    std::array<double, 3> renderOrigin;

    [[nodiscard]] const GraphicsPointSet& points() const
    {
        return std::visit([](const auto& handle) -> const GraphicsPointSet& { return *handle; }, geometry);
    }
    [[nodiscard]] const GraphicsFrame& frame() const
    {
        return std::visit([](const auto& handle) -> const GraphicsFrame& { return handle.frame(); }, geometry);
    }
};

using InspectionSource = std::variant<OrganizedSource, ScalarImageSource, GeometryVertexSource>;

/** The colors of one scalar field for a range of its values. Another range needs other positions. */
struct ScalarChannel
{
    ScalarFieldChoice source;
    // Position in the Rainbow color table for each vertex, in [0, 1].
    // invalidScalar marks a sample that is not a finite measurement.
    std::vector<float> values;
    ScalarRange originalRange; // Of the values; FirstFrame pins it.
    ScalarRange displayRange;  // From the first to the last color.
};

struct DrawPayload
{
    /** A direct measurement may be valid and have nothing to draw. The
     * Viewer may retain the established view only for the same resource. */
    enum class EmptyMode { None, ResetView, PreserveView };

    std::vector<Vertex> vertices;
    bool hasRgb = false;
    std::vector<std::uint32_t> indices; // Empty for points.
    // Bounds of the packed vertex positions, computed while packing so the
    // presenting widget never rescans the vertices.
    std::array<double, 3> boundsMinimum{};
    std::array<double, 3> boundsMaximum{};
    std::optional<ScalarChannel> scalars;
    std::optional<InspectionSource> source;
    EmptyMode emptyMode = EmptyMode::None;

    [[nodiscard]] bool isAcceptedEmpty() const noexcept { return emptyMode != EmptyMode::None; }
};

struct RangePickAnchor
{
    QString resource;
    int column;
    int row;
};

struct SubmittedCalibratedRange
{
    QString resource;
    std::uint64_t revision;
};

/** A valid auxiliary measurement. Stored values retain their native numeric identity; calibration has its own double. */
struct PickedValue
{
    double physical;
    std::optional<graphics::StoredSample> stored;

    [[nodiscard]] QString text(const int calibratedDigits) const
    {
        return stored ? graphics::storedValueText(*stored) : QString::number(physical, 'g', calibratedDigits);
    }

    [[nodiscard]] bool operator==(const PickedValue& other) const
    {
        if (physical != other.physical || stored.has_value() != other.stored.has_value()) return false;
        return !stored || (stored->value == other.stored->value && stored->type == other.stored->type
            && stored->bits == other.stored->bits);
    }
};

struct PickedScalar
{
    QString name;
    PickedValue value;

    [[nodiscard]] bool operator==(const PickedScalar& other) const { return name == other.name && value == other.value; }
};

struct PickedRangeSample
{
    std::uint64_t revision;
    std::size_t sample;
    std::array<double, 3> position; // Physical mm, except PixelGrid X/Y are columns/rows.
    bool pixelGridXY;
    GraphicsLengthUnit lengthUnit; // Of the source; Unspecified means unitless numbers.
    graphics::StoredSample depthSample; // Before calibration.
    bool depthIsCalibrated;     // Whether the calibration changes it, so that it is not the length itself.
    std::optional<PickedValue> intensity;
    std::optional<PickedValue> confidence;
    std::optional<std::array<std::uint8_t, 3>> rgb;
    RangePickAnchor anchor;
    std::vector<PickedScalar> scalars; // Valid values of RangeFrame::scalarFields.
};

struct RangePickUpdate
{
    bool sameResource = false;
    std::optional<PickedRangeSample> sample;
};

struct PickedScalarImagePixel
{
    std::uint64_t revision;
    GraphicsGeometryDetail::ScalarSurfacePixel pixel;
    graphics::StoredSample sample;
};
struct PickedGeometryVertex
{
    std::uint64_t revision;
    std::size_t vertex;
    std::array<double, 3> position; // Original coordinates, converted to mm if it has a unit.
    GraphicsLengthUnit lengthUnit;     // Of the source.
    std::optional<std::array<std::uint8_t, 3>> rgb;
    std::vector<PickedScalar> scalars; // Valid values of the first field and of the one that the colors show.
};
using InspectionSample = std::variant<PickedRangeSample, PickedScalarImagePixel, PickedGeometryVertex>;

inline std::uint64_t inspectionRevision(const InspectionSample& sample)
{
    return std::visit([](const auto& value) { return value.revision; }, sample);
}

// Pack the accepted GE data in millimetres without changing its source.
// Positions and RGB do not depend on the color settings; DrawCore maps the colors.
// A directly supplied cloud or mesh keeps its samples without a finite position,
// so that indices stay source indices, but does not draw them.
// An optional revision keeps the source for native inspection.
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const GraphicsPointCloudHandle&, std::uint64_t revision = 0,
    const std::atomic<bool>* cancelled = nullptr);
/** Packs organized point positions and RGB straight from the retained Range. */
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(
    OrganizedSource, const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const GraphicsSurfaceHandle&, std::uint64_t revision = 0,
    const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const NativeRangeSurface&,
    GraphicsRangeHandle, std::uint64_t revision,
    const std::atomic<bool>* cancelled = nullptr);
/** Packs organized surface positions and RGB directly from the Range and its topology. */
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(OrganizedSource::SurfaceTopology,
    GraphicsRangeHandle, std::uint64_t revision,
    const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeScalarImagePayload(GraphicsImageHandle, std::uint64_t revision,
    const std::atomic<bool>* cancelled = nullptr);

/**
 * Adds the scalar channel that `colors` show for this payload, if any. DrawCore
 * does the same for a payload that lacks it; a worker does it earlier. False
 * only when cancelled.
 */
bool selectScalars(DrawPayload&, const ScalarColors& colors, const std::atomic<bool>* cancelled = nullptr);

inline const QColor clearColor{22, 26, 33};

// Smallest near plane and parallel scale that DrawCore::setCamera accepts, in
// mm. It is a thousandth of 1 nm, so a view can zoom far into a 1 nm grid.
inline constexpr double minimumCameraLength = 1.e-9;

class DrawCore final
{
public:
    DrawCore();
    ~DrawCore();

    // Options must be valid. Opacity 0 draws and picks nothing. Edges and
    // wireframe need a device with line polygons; without it the fill is drawn.
    void setSurfaceOptions(const SurfaceRenderOptions&);
    void setPointCloudOptions(const PointCloudRenderOptions&);
    // The first range of every field that FirstFrame has shown. A worker that packs the
    // next frame needs all of them, because only that frame tells which field it shows.
    [[nodiscard]] const PinnedScalarRanges& pinnedScalarRanges(bool surface) const { return surface ? m_surfacePins : m_cloudPins; }
    bool setCamera(const GraphicsCameraState&);
    void setScreenProjection(GraphicsScreenProjection::Transform);
    // Geometry above uploadPieceBytes reaches the GPU over several draws. Until
    // the last piece, draw() keeps the previous geometry with its own camera and
    // projection. A later payload of the same kind waits for the running upload,
    // and only the newest one waits, so a fast stream still changes the picture.
    // An empty payload drops everything.
    void setPayload(DrawPayload);
    static constexpr std::size_t uploadPieceBytes = std::size_t{32} << 20;
    // After draw(): the newest payload is not on screen yet; draw again.
    [[nodiscard]] bool uploading() const { return m_upload.has_value(); }
    // setCamera() and setScreenProjection() belong to the newest payload. This
    // moves the cameras of the older geometry that is still drawn or uploaded;
    // a camera that setCamera() would refuse is ignored.
    using CameraMotion = std::function<GraphicsCameraState(const GraphicsCameraState&, const DrawPayload&)>;
    void moveRetainedCameras(const CameraMotion&);
    // The host calls resetGraphics before its QRhi dies or changes. CPU data
    // remains available for the next context. No QWidget/QQuick state is owned.
    void resetGraphics();
    bool draw(QRhi&, QRhiRenderTarget&, QRhiCommandBuffer&, QSize logicalSize);
    // The host acknowledges composition, not publication or command recording.
    void didSubmit();
    // Top-left logical widget coordinates. A staged camera or frame is not
    // pickable; the last submitted viewport matrix and source are one pair.
    [[nodiscard]] std::optional<InspectionSample> inspect(QPointF, QSize logicalSize) const;
    // Refresh a retained direct vertex's measured scalar values only from its submitted draw.
    // Returns true when the field or value has changed, without changing the pick's identity.
    bool updatePointScalar(PickedGeometryVertex&) const;
    [[nodiscard]] std::optional<QPointF> submittedMarkerPosition(const InspectionSample&, QSize logicalSize) const;
    [[nodiscard]] RangePickUpdate followRangePick(const RangePickAnchor&) const;
    [[nodiscard]] std::optional<SubmittedCalibratedRange> submittedCalibratedRange() const;
    [[nodiscard]] std::uint64_t submittedInspectionRevision() const;
    [[nodiscard]] std::size_t geometryUploads() const { return m_geometryUploads; }
    // Every payload that is still held, with its scalar channel or null.
    void visitRetained(const std::function<void(const DrawPayload&, const ScalarChannel*)>&) const;

private:
    friend class ::GraphicsRhiDrawCoreTests;
    // One geometry, the view it is drawn with and its GPU copy.
    struct Scene
    {
        std::shared_ptr<const DrawPayload> payload;
        std::optional<GraphicsCameraState> camera;
        GraphicsScreenProjection::Transform projection;
        std::optional<ScalarChannel> scalars;
        // Uploaded in this order, counted by uploadedBytes.
        std::unique_ptr<QRhiBuffer> vertices;
        std::unique_ptr<QRhiBuffer> indices;
        std::unique_ptr<QRhiBuffer> scalarValues;
        std::size_t uploadedBytes = 0;

        [[nodiscard]] bool indexed() const { return !payload->indices.empty(); }
        [[nodiscard]] std::size_t vertexBytes() const { return payload->vertices.size() * sizeof(Vertex); }
        [[nodiscard]] std::size_t geometryBytes() const
        { return vertexBytes() + payload->indices.size() * sizeof(std::uint32_t); }
        [[nodiscard]] std::size_t bytes() const
        { return geometryBytes() + (scalars ? scalars->values.size() * sizeof(float) : 0U); }
    };
    // What the color settings mean for one scene. Height limits are absolute.
    struct ResolvedColor
    {
        ResolvedColorSource source = ResolvedColorSource::Unavailable;
        RainbowRangeKey key = RainbowRangeKey::Height;
        bool hasRange = false;
        double minimum = 0.0;
        double maximum = 1.0;
    };
    // The pipeline is rebuilt when any of these changes.
    struct PipelineKey
    {
        QRhiRenderPassDescriptor* renderPass = nullptr;
        int samples = 0;
        bool indexed = false;
        bool pointSprites = false;
        bool roundPoints = false;
        bool cullBackfaces = false;
        bool reflected = false;
        bool translucent = false;
        bool lines = false;       // Triangle edges instead of the fill.
        bool behindLines = false; // A fill that must not hide its own edges.
        bool operator==(const PipelineKey& other) const
        {
            const auto fields = [](const PipelineKey& key) {
                return std::tie(key.renderPass, key.samples, key.indexed, key.pointSprites, key.roundPoints,
                                key.cullBackfaces, key.reflected, key.translucent, key.lines, key.behindLines);
            };
            return fields(*this) == fields(other);
        }
    };
    struct Pipeline
    {
        PipelineKey key;
        std::unique_ptr<QRhiGraphicsPipeline> pipeline;
    };
    [[nodiscard]] Scene* newestScene();
    [[nodiscard]] bool invisible(const Scene&) const;
    [[nodiscard]] const ColorMappingSettings& colorSettings(const Scene&) const;
    [[nodiscard]] ResolvedColor resolveColor(const Scene&) const;
    void applyColorSettings(Scene&);
    void changeColorSettings(bool surface);
    bool ensurePipeline(Pipeline&, const PipelineKey&);
    bool ensureUniforms();
    bool ensureBuffers(Scene&);
    static void uploadNextPiece(Scene&, QRhiResourceUpdateBatch&, std::size_t limit = uploadPieceBytes);

    struct InspectableDraw
    {
        std::shared_ptr<const DrawPayload> payload;
        QMatrix4x4 projection;
        QSize pixels;
        QSize pointSize;
        bool roundPoints;
        bool cullBackfaces;
        bool wireframe; // Only the triangle edges were drawn.
        std::optional<ScalarFieldChoice> scalarSource; // Field used for the encoded/submitted colors.
    };
    std::optional<Scene> m_shown;
    std::optional<Scene> m_upload;
    std::optional<Scene> m_waiting; // Only behind a running upload.
    std::optional<InspectableDraw> m_encoded;
    std::optional<InspectableDraw> m_submitted;
    std::optional<GraphicsCameraState> m_camera;
    GraphicsScreenProjection::Transform m_screenProjection;
    QRhi* m_rhi = nullptr;
    SurfaceRenderOptions m_surfaceOptions;
    PointCloudRenderOptions m_cloudOptions;
    PinnedScalarRanges m_surfacePins;
    PinnedScalarRanges m_cloudPins;
    std::size_t m_geometryUploads = 0;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    Pipeline m_mainPipeline;
    Pipeline m_edgePipeline;
};

} // namespace ge::rhi
