#pragma once

#include "graphics/data/GraphicsViewportState.h"

#include <QColor>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct PointCloudData;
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

struct DrawPayload
{
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices; // Empty for points.
};

// Pack the accepted GE data in millimetres; never change or retain the input.
// RGB remains original; numeric-only data uses the shared Rainbow ramp.
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const PointCloudData&);
[[nodiscard]] std::optional<DrawPayload> makeDrawPayload(const SurfaceMeshData&);

inline const QColor clearColor{22, 26, 33};

class DrawCore final
{
public:
    DrawCore();
    ~DrawCore();

    bool setCamera(const GraphicsCameraState&);
    void setPayload(DrawPayload);
    // The host calls resetGraphics before its QRhi dies or changes. CPU data
    // remains available for the next context. No QWidget/QQuick state is owned.
    void resetGraphics();
    bool draw(QRhi&, QRhiRenderTarget&, QRhiCommandBuffer&);
    [[nodiscard]] std::size_t geometryUploads() const { return m_geometryUploads; }

private:
    bool ensurePipeline(QRhiRenderTarget&);
    bool ensureUniforms();

    DrawPayload m_payload;
    std::optional<GraphicsCameraState> m_camera;
    QRhi* m_rhi = nullptr;
    QRhiRenderPassDescriptor* m_renderPass = nullptr;
    int m_samples = 0;
    bool m_needsUpload = true;
    std::size_t m_geometryUploads = 0;
    std::unique_ptr<QRhiBuffer> m_vertices;
    std::unique_ptr<QRhiBuffer> m_indices;
    std::unique_ptr<QRhiBuffer> m_uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> m_bindings;
    std::unique_ptr<QRhiGraphicsPipeline> m_pipeline;
};

} // namespace ge::rhi
