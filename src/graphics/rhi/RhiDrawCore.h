#pragma once

#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "data/detail/GraphicsScalarImageSurface.h"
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

struct PointCloudData;
struct RangeFrame;
struct SurfaceMeshData;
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
    float color[4]{};
};

/** A QRhi buffer size is a 32-bit byte count, which bounds one draw. */
inline constexpr std::size_t kMaximumDrawVertices = (std::numeric_limits<std::uint32_t>::max)() / sizeof(Vertex);
inline constexpr std::size_t kMaximumDrawIndices = (std::numeric_limits<std::uint32_t>::max)() / sizeof(std::uint32_t);

using NativeRangeSurface = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;

struct OrganizedSource
{
    std::shared_ptr<const RangeFrame> range;
    using RowStarts = std::vector<std::size_t>;
    using SurfaceTopology = std::shared_ptr<const NativeRangeSurface::Topology>;
    std::variant<RowStarts, SurfaceTopology> identity;
    std::uint64_t revision = 0;
    std::array<double, 3> renderOrigin{}; // Draw coordinates; does not change source values.
    QString inspectionResource; // Empty for a draw without an active Viewer Range page.
};

struct ScalarImageSource
{
    GraphicsImage image;
    GraphicsGeometryDetail::ScalarImageSurface<> topology;
    std::uint64_t revision = 0;
    std::array<double, 3> renderOrigin{};
};

struct GeometryVertexSource
{
    GraphicsSpan<float> xyz;
    GraphicsSpan<std::uint8_t> rgb;
    GraphicsSpan<float> scalar;
    GraphicsLengthUnit coordinateUnit;
    std::uint64_t revision;
    std::array<double, 3> renderOrigin;
};

using InspectionSource = std::variant<OrganizedSource, ScalarImageSource, GeometryVertexSource>;

struct DrawPayload
{
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices; // Empty for points.
    // Bounds of the packed vertex positions, computed while packing so the
    // presenting widget never rescans the vertices.
    std::array<double, 3> boundsMinimum{};
    std::array<double, 3> boundsMaximum{};
    std::optional<InspectionSource> source;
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

struct PickedRangeSample
{
    std::uint64_t revision;
    std::size_t sample;
    std::array<double, 3> position; // Physical mm, except PixelGrid X/Y are columns/rows.
    bool pixelGridXY;
    GraphicsLengthUnit lengthUnit; // Of the source; Unspecified means unitless numbers.
    float depthSample;
    std::optional<std::uint16_t> rawSensorDepth;
    std::optional<float> intensity;
    std::optional<std::array<std::uint8_t, 3>> rgb;
    RangePickAnchor anchor;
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
};
struct PickedGeometryVertex
{
    std::uint64_t revision;
    std::size_t vertex;
    std::array<double, 3> position; // Original coordinates, converted to mm if it has a unit.
    GraphicsLengthUnit lengthUnit;     // Of the source.
    std::optional<float> scalar;
    std::optional<std::array<std::uint8_t, 3>> rgb;
};
using InspectionSample = std::variant<PickedRangeSample, PickedScalarImagePixel, PickedGeometryVertex>;

inline std::uint64_t inspectionRevision(const InspectionSample& sample)
{
    return std::visit([](const auto& value) { return value.revision; }, sample);
}

// Pack the accepted GE data in millimetres without changing its source.
// RGB remains original; numeric-only data uses the shared Rainbow ramp.
// An optional revision retains the exact original views for native inspection.
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const PointCloudData&, std::uint64_t revision = 0,
    const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(
    const PointCloudData&, OrganizedSource, const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const SurfaceMeshData&, std::uint64_t revision = 0,
    const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const NativeRangeSurface&,
    std::shared_ptr<const RangeFrame>, std::uint64_t revision,
    const std::atomic<bool>* cancelled = nullptr);
[[nodiscard]] std::optional<DrawPayload> makeScalarImagePayload(GraphicsImage, std::uint64_t revision,
    const std::atomic<bool>* cancelled = nullptr);

inline const QColor clearColor{22, 26, 33};

// Smallest near plane and parallel scale that DrawCore::setCamera accepts, in
// mm. It is a thousandth of 1 nm, so a view can zoom far into a 1 nm grid.
inline constexpr double minimumCameraLength = 1.e-9;

class DrawCore final
{
public:
    DrawCore();
    ~DrawCore();

    void setPointCloudOpacity(float opacity);
    bool setCamera(const GraphicsCameraState&);
    void setScreenProjection(GraphicsScreenProjection::Transform);
    void setBackfaceCulling(bool enabled);
    void setSurfaceHidden(bool hidden) { m_surfaceHidden = hidden; }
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
    void setPointCloudSize(int logicalPixels) { m_logicalPointSize = logicalPixels; }
    bool draw(QRhi&, QRhiRenderTarget&, QRhiCommandBuffer&, QSize logicalSize);
    // The host acknowledges composition, not publication or command recording.
    void didSubmit();
    // Top-left logical widget coordinates. A staged camera or frame is not
    // pickable; the last submitted viewport matrix and source are one pair.
    [[nodiscard]] std::optional<InspectionSample> inspect(QPointF, QSize logicalSize) const;
    [[nodiscard]] std::optional<QPointF> submittedMarkerPosition(const InspectionSample&, QSize logicalSize) const;
    [[nodiscard]] RangePickUpdate followRangePick(const RangePickAnchor&) const;
    [[nodiscard]] std::optional<SubmittedCalibratedRange> submittedCalibratedRange() const;
    [[nodiscard]] std::uint64_t submittedInspectionRevision() const;
    [[nodiscard]] std::size_t geometryUploads() const { return m_geometryUploads; }

private:
    // One geometry, the view it is drawn with and its GPU copy.
    struct Scene
    {
        std::shared_ptr<const DrawPayload> payload;
        std::optional<GraphicsCameraState> camera;
        GraphicsScreenProjection::Transform projection;
        std::unique_ptr<QRhiBuffer> vertices;
        std::unique_ptr<QRhiBuffer> indices;
        std::size_t uploadedBytes = 0;

        [[nodiscard]] bool indexed() const { return !payload->indices.empty(); }
        [[nodiscard]] std::size_t vertexBytes() const { return payload->vertices.size() * sizeof(Vertex); }
        [[nodiscard]] std::size_t bytes() const
        { return vertexBytes() + payload->indices.size() * sizeof(std::uint32_t); }
    };
    // The pipeline is rebuilt when any of these changes.
    struct PipelineKey
    {
        QRhiRenderPassDescriptor* renderPass = nullptr;
        int samples = 0;
        bool indexed = false;
        bool pointSprites = false;
        bool cullBackfaces = false;
        bool reflected = false;
        bool translucent = false;
        bool operator==(const PipelineKey& other) const
        {
            const auto fields = [](const PipelineKey& key) {
                return std::tie(key.renderPass, key.samples, key.indexed, key.pointSprites,
                                key.cullBackfaces, key.reflected, key.translucent);
            };
            return fields(*this) == fields(other);
        }
    };
    [[nodiscard]] Scene* newestScene();
    [[nodiscard]] bool invisible(const Scene&) const;
    bool ensurePipeline(const PipelineKey&);
    bool ensureUniforms();
    bool ensureBuffers(Scene&);
    static void uploadNextPiece(Scene&, QRhiResourceUpdateBatch&);

    struct InspectableDraw
    {
        std::shared_ptr<const DrawPayload> payload;
        QMatrix4x4 projection;
        QSize pixels;
        QSize pointSize;
        bool cullBackfaces;
    };
    std::optional<Scene> m_shown;
    std::optional<Scene> m_upload;
    std::optional<Scene> m_waiting; // Only behind a running upload.
    std::optional<InspectableDraw> m_encoded;
    std::optional<InspectableDraw> m_submitted;
    std::optional<GraphicsCameraState> m_camera;
    GraphicsScreenProjection::Transform m_screenProjection;
    QRhi* m_rhi = nullptr;
    PipelineKey m_pipelineKey;
    int m_logicalPointSize = 1;
    bool m_cullBackfaces = false;
    bool m_surfaceHidden = false;
    std::size_t m_geometryUploads = 0;
    float m_pointCloudOpacity = 1.f;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
};

} // namespace ge::rhi
