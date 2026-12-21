#include "RhiDrawCore.h"

#include "graphics/data/GraphicsData.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QFile>
#include <QMatrix4x4>
#include <QVector3D>
#include <rhi/qrhi.h>
#include <rhi/qshader.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace ge::rhi {
namespace {

struct Uniforms
{
    float mvp[16];
    float view[16];
    float params[4];
};
static_assert(sizeof(Uniforms) == 144);
static_assert(std::is_standard_layout_v<Vertex> && sizeof(Vertex) == 40);

template<class Geometry>
std::optional<DrawPayload> packVertices(const Geometry& geometry)
{
    const auto count = geometry.xyz.size() / 3;
    if (!geometry.isValid() || count > (std::numeric_limits<quint32>::max)() / sizeof(Vertex))
        return std::nullopt;

    DrawPayload out;
    out.vertices.resize(count);
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = out.vertices[i];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const double value = convertGraphicsLength(geometry.xyz[i * 3 + axis],
                geometry.coordinateUnit, GraphicsLengthUnit::Millimeter);
            if (!std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
                return std::nullopt;
            vertex.position[axis] = static_cast<float>(value);
        }
        low = std::min(low, double(vertex.position[2]));
        high = std::max(high, double(vertex.position[2]));
    }
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = out.vertices[i];
        const auto normalized = low < high ? (vertex.position[2] - low) / (high - low) : .5;
        const auto rgb = sampleRainbow(normalized);
        for (std::size_t axis = 0; axis < 3; ++axis)
            vertex.color[axis] = geometry.rgb.empty() ? float(rgb[axis]) : geometry.rgb[i*3+axis] / 255.f;
        vertex.color[3] = 1.f;
    }
    return out;
}

QVector3D vector(const float* x) { return {x[0], x[1], x[2]}; }
QVector3D vector(const std::array<double, 3>& x) { return {float(x[0]), float(x[1]), float(x[2])}; }

QShader loadShader(const char* resource)
{
    QFile file(QString::fromLatin1(resource));
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader{};
}

} // namespace

std::optional<DrawPayload> makeDrawPayload(const PointCloudData& points)
{
    return packVertices(points);
}

std::optional<DrawPayload> makeDrawPayload(const SurfaceMeshData& mesh)
{
    auto out = packVertices(mesh);
    if (!out || mesh.triangles.size() > (std::numeric_limits<quint32>::max)() / sizeof(std::uint32_t))
        return std::nullopt;

    out->indices.assign(mesh.triangles.data(), mesh.triangles.data() + mesh.triangles.size());
    for (std::size_t i = 0; i < out->indices.size(); i += 3) {
        auto& a = out->vertices[out->indices[i]];
        auto& b = out->vertices[out->indices[i + 1]];
        auto& c = out->vertices[out->indices[i + 2]];
        const auto n = QVector3D::crossProduct(
            (vector(b.position) - vector(a.position)).normalized(),
            (vector(c.position) - vector(a.position)).normalized());
        for (auto* v : {&a,&b,&c})
            for (int axis = 0; axis < 3; ++axis) v->normal[axis] += n[axis];
    }
    for (auto& v : out->vertices) {
        const auto n = vector(v.normal).normalized();
        for (int axis = 0; axis < 3; ++axis) v.normal[axis] = n[axis];
    }
    return out;
}

DrawCore::DrawCore() = default;
DrawCore::~DrawCore() = default;

bool DrawCore::setCamera(const GraphicsCameraState& camera)
{
    // The preview supports centered ortho/perspective cameras only. Reject
    // unsupported camera properties instead of silently interpreting them.
    if (!graphicsCameraStateIsValid(camera) || camera.useHorizontalViewAngle
        || camera.windowCenter != std::array<double, 2>{}
        || camera.viewShear != std::array<double, 3>{}) return false;
    const auto validFloats = [](const auto& values) {
        return std::all_of(values.begin(),values.end(),[](double x) { return std::abs(x) <= 1.e15; });
    };
    if (!validFloats(camera.position) || !validFloats(camera.focalPoint)
        || !validFloats(camera.viewUp) || !validFloats(camera.clippingRange)
        || camera.clippingRange[0] < 1.e-6 || camera.parallelScale < 1.e-6
        || camera.parallelScale > 1.e15
        || float(camera.clippingRange[0]) == float(camera.clippingRange[1])
        || vector(camera.position) == vector(camera.focalPoint) || vector(camera.viewUp).isNull()) return false;
    m_camera = camera;
    return true;
}

void DrawCore::setPayload(DrawPayload data)
{
    if (m_payload.indices.empty() != data.indices.empty()) m_pipeline.reset();
    m_payload = std::move(data);
    m_needsUpload = true;
}

void DrawCore::resetGraphics()
{
    m_pipeline.reset();
    m_bindings.reset();
    m_uniforms.reset();
    m_indices.reset();
    m_vertices.reset();
    m_renderPass = nullptr;
    m_rhi = nullptr;
    m_needsUpload = true;
}

bool DrawCore::ensureUniforms()
{
    if (m_bindings) return true;
    std::unique_ptr<QRhiBuffer> uniforms(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(Uniforms)));
    if (!uniforms->create()) return false;
    std::unique_ptr<QRhiShaderResourceBindings> bindings(m_rhi->newShaderResourceBindings());
    bindings->setBindings({QRhiShaderResourceBinding::uniformBuffer(0,
        QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, uniforms.get())});
    if (!bindings->create()) return false;
    m_uniforms = std::move(uniforms);
    m_bindings = std::move(bindings);
    return true;
}

bool DrawCore::ensurePipeline(QRhiRenderTarget& target)
{
    if (!ensureUniforms()) return false;
    if (m_pipeline && m_renderPass == target.renderPassDescriptor() && m_samples == target.sampleCount())
        return true;
    const auto vertex = loadShader(":/ge/rhi/rhi3d.vert.qsb");
    const auto fragment = loadShader(":/ge/rhi/rhi3d.frag.qsb");
    if (!vertex.isValid() || !fragment.isValid()) return false;

    std::unique_ptr<QRhiGraphicsPipeline> pipeline(m_rhi->newGraphicsPipeline());
    pipeline->setShaderStages({{QRhiShaderStage::Vertex,vertex},{QRhiShaderStage::Fragment,fragment}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{sizeof(Vertex)}});
    layout.setAttributes({{0,0,QRhiVertexInputAttribute::Float3,offsetof(Vertex,position)},
                          {0,1,QRhiVertexInputAttribute::Float3,offsetof(Vertex,normal)},
                          {0,2,QRhiVertexInputAttribute::Float4,offsetof(Vertex,color)}});
    pipeline->setVertexInputLayout(layout);
    pipeline->setShaderResourceBindings(m_bindings.get());
    pipeline->setTopology(m_payload.indices.empty() ? QRhiGraphicsPipeline::Points : QRhiGraphicsPipeline::Triangles);
    pipeline->setCullMode(QRhiGraphicsPipeline::None);
    pipeline->setDepthTest(true);
    pipeline->setDepthWrite(true);
    pipeline->setRenderPassDescriptor(target.renderPassDescriptor());
    pipeline->setSampleCount(target.sampleCount());
    if (!pipeline->create()) return false;
    m_renderPass = target.renderPassDescriptor();
    m_samples = target.sampleCount();
    m_pipeline = std::move(pipeline);
    return true;
}

bool DrawCore::draw(QRhi& rhi, QRhiRenderTarget& target, QRhiCommandBuffer& commands)
{
    if (m_rhi != &rhi) {
        resetGraphics();
        m_rhi = &rhi;
    }
    const auto size = target.pixelSize();
    if (!m_camera || size.isEmpty() || m_payload.vertices.empty() || !ensurePipeline(target)) return false;

    const bool indexed = !m_payload.indices.empty();
    if (m_needsUpload) {
        const auto vbytes = m_payload.vertices.size() * sizeof(Vertex);
        const auto ibytes = m_payload.indices.size() * sizeof(std::uint32_t);
        constexpr auto max = (std::numeric_limits<quint32>::max)();
        if (vbytes > max || ibytes > max) return false;
        std::unique_ptr<QRhiBuffer> vertices(rhi.newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(vbytes)));
        if (!vertices->create()) return false;
        std::unique_ptr<QRhiBuffer> indices;
        if (indexed) {
            indices.reset(rhi.newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(ibytes)));
            if (!indices->create()) return false;
        }
        m_vertices = std::move(vertices);
        m_indices = std::move(indices);
    }

    auto* updates = rhi.nextResourceUpdateBatch();
    if (m_needsUpload) {
        updates->uploadStaticBuffer(m_vertices.get(),m_payload.vertices.data());
        if (indexed) updates->uploadStaticBuffer(m_indices.get(),m_payload.indices.data());
        m_needsUpload = false;
        ++m_geometryUploads;
    }
    QMatrix4x4 view;
    const auto& camera = *m_camera;
    view.lookAt(vector(camera.position),vector(camera.focalPoint),vector(camera.viewUp));
    const float aspect = float(size.width()) / float(size.height());
    QMatrix4x4 projection;
    const float scale = float(camera.parallelScale);
    const float zNear = float(camera.clippingRange[0]), zFar = float(camera.clippingRange[1]);
    if (camera.parallelProjection)
        projection.ortho(-scale*aspect,scale*aspect,-scale,scale,zNear,zFar);
    else
        projection.perspective(float(camera.viewAngle),aspect,zNear,zFar);
    const auto mvp = rhi.clipSpaceCorrMatrix() * projection * view;
    Uniforms uniforms{};
    std::memcpy(uniforms.mvp,mvp.constData(),sizeof(uniforms.mvp));
    std::memcpy(uniforms.view,view.constData(),sizeof(uniforms.view));
    uniforms.params[0] = indexed ? 1.f : 3.f;
    uniforms.params[1] = indexed ? 1.f : 0.f;
    uniforms.params[2] = 1.f;
    uniforms.params[3] = indexed ? 1.f : 0.f;
    updates->updateDynamicBuffer(m_uniforms.get(),0,sizeof(uniforms),&uniforms);

    commands.beginPass(&target,clearColor,{1.f,0},updates);
    commands.setGraphicsPipeline(m_pipeline.get());
    commands.setViewport(QRhiViewport(0,0,float(size.width()),float(size.height())));
    commands.setShaderResources();
    const QRhiCommandBuffer::VertexInput vertex(m_vertices.get(),0);
    if (indexed) {
        commands.setVertexInput(0,1,&vertex,m_indices.get(),0,QRhiCommandBuffer::IndexUInt32);
        commands.drawIndexed(quint32(m_payload.indices.size()));
    } else {
        commands.setVertexInput(0,1,&vertex);
        commands.draw(quint32(m_payload.vertices.size()));
    }
    commands.endPass();
    return true;
}

} // namespace ge::rhi
