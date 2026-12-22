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
#include <memory>
#include <optional>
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
class QRhiShaderResourceBindings;

namespace ge::rhi {

struct Vertex
{
    float position[3]{};
    float normal[3]{};
    float color[4]{};
};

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
    bool hasLengthUnit;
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
    std::array<double, 3> position; // Original coordinates, converted to mm if calibrated.
    bool calibrated;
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
    void setPayload(DrawPayload);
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
    bool ensurePipeline(QRhiRenderTarget&, bool pointSprites);
    bool ensureUniforms();

    struct InspectableDraw
    {
        std::shared_ptr<const DrawPayload> payload;
        QMatrix4x4 projection;
        QSize pixels;
        QSize pointSize;
        bool cullBackfaces;
    };
    std::shared_ptr<const DrawPayload> m_payload;
    std::optional<InspectableDraw> m_encoded;
    std::optional<InspectableDraw> m_submitted;
    std::optional<GraphicsCameraState> m_camera;
    GraphicsScreenProjection::Transform m_screenProjection;
    QRhi* m_rhi = nullptr;
    QRhiRenderPassDescriptor* m_renderPass = nullptr;
    int m_samples = 0;
    int m_logicalPointSize = 1;
    bool m_pointSprites = false;
    bool m_needsUpload = true;
    bool m_cullBackfaces = false;
    bool m_surfaceHidden = false;
    std::size_t m_geometryUploads = 0;
    float m_pointCloudOpacity = 1.f;
    std::unique_ptr<QRhiBuffer> m_vertices;
    std::unique_ptr<QRhiBuffer> m_indices;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
};

} // namespace ge::rhi
