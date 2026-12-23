#include "RhiDrawCore.h"

#include "data/detail/GraphicsRangePointIdentity.h"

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

namespace GraphicsRangeGeometry::detail
{
struct RangeCoordinateAccess
{
    static std::array<double,3> at(const RangeFrame& frame, std::size_t sample)
    {
        constexpr auto unit = GraphicsLengthUnit::Millimeter;
        const auto columns = static_cast<std::size_t>(frame.width);
        const auto x = static_cast<int>(sample % columns), y = static_cast<int>(sample / columns);
        return {frame.usesPixelGridXY() ? double(x) : frame.precisePhysicalXAt(sample,x,unit),
                frame.usesPixelGridXY() ? double(y) : frame.precisePhysicalYAt(sample,y,unit),
                frame.precisePhysicalZAt(sample,unit)};
    }
};
}

namespace ge::rhi {
namespace {

struct Uniforms
{
    float mvp[16];
    float view[16];
    float params[4];
    float pointSpriteStep[4];
};
static_assert(sizeof(Uniforms) == 160);
static_assert(std::is_standard_layout_v<Vertex> && sizeof(Vertex) == 40);

template<class PositionAt, class Colors>
std::optional<DrawPayload> packVertices(std::size_t count, PositionAt positionAt, const Colors& colors,
    const std::array<double, 3>& origin, const std::atomic<bool>* cancelled = nullptr)
{
    if (!count || (!colors.empty() && colors.size() != count * 3U)
        || count > (std::numeric_limits<quint32>::max)() / sizeof(Vertex))
        return std::nullopt;
    // Cancellation is observed at a coarse interval so a superseded or
    // cancelled build stops packing instead of running to completion.
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    if (stopped()) return std::nullopt;

    DrawPayload out;
    out.vertices.resize(count);
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    std::array<double, 3> minimum{low, low, low}, maximum{high, high, high};
    for (std::size_t i = 0; i < count; ++i) {
        if ((i & 65535U) == 0 && stopped()) return std::nullopt;
        auto& vertex = out.vertices[i];
        const auto position = positionAt(i);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const double value = position[axis] - origin[axis];
            if (!std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
                return std::nullopt;
            vertex.position[axis] = static_cast<float>(value);
            minimum[axis] = std::min(minimum[axis], double(vertex.position[axis]));
            maximum[axis] = std::max(maximum[axis], double(vertex.position[axis]));
        }
        low = std::min(low, double(vertex.position[2]));
        high = std::max(high, double(vertex.position[2]));
    }
    out.boundsMinimum = minimum;
    out.boundsMaximum = maximum;
    for (std::size_t i = 0; i < count; ++i) {
        if ((i & 65535U) == 0 && stopped()) return std::nullopt;
        auto& vertex = out.vertices[i];
        const auto normalized = low < high ? (vertex.position[2] - low) / (high - low) : .5;
        const auto rgb = sampleRainbow(normalized);
        for (std::size_t axis = 0; axis < 3; ++axis)
            vertex.color[axis] = colors.empty() ? float(rgb[axis]) : colors[i*3+axis] / 255.f;
        vertex.color[3] = 1.f;
    }
    return out;
}

template<class Coordinates, class Colors>
std::optional<DrawPayload> packVertexSpan(const Coordinates& xyz, const Colors& colors,
    GraphicsLengthUnit coordinateUnit, const std::array<double, 3>& origin,
    const std::atomic<bool>* cancelled = nullptr)
{
    return packVertices(xyz.size() / 3U, [&](std::size_t point) {
        const auto base = point * 3U;
        const auto mm = [&](auto axis) {
            return convertGraphicsLength(xyz[base + axis],coordinateUnit,GraphicsLengthUnit::Millimeter);
        };
        return std::array<double,3>{mm(0),mm(1),mm(2)};
    },colors,origin,cancelled);
}

QVector3D vector(const float* x) { return {x[0], x[1], x[2]}; }
QVector3D vector(const std::array<double, 3>& x) { return {float(x[0]), float(x[1]), float(x[2])}; }
QVector3D relative(const std::array<double, 3>& p, const std::array<double, 3>& o)
{
    return {float(p[0] - o[0]), float(p[1] - o[1]), float(p[2] - o[2])};
}

QShader loadShader(const char* resource)
{
    QFile file(QString::fromLatin1(resource));
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader{};
}

bool validOrigin(const std::array<double, 3>& origin)
{
    return std::all_of(origin.begin(), origin.end(), [](double value) { return std::abs(value) <= 1.e15; });
}

// The scene unit is the millimetre, so 1 nm is 1e-6. QVector3D::normalized()
// and QMatrix4x4::lookAt() treat lengths up to 1e-5 as zero; lengths and
// directions of the scene therefore use double, without an absolute threshold.
struct Vec3
{
    double x, y, z;

    Vec3 operator-(Vec3 rhs) const { return {x - rhs.x, y - rhs.y, z - rhs.z}; }
    Vec3 cross(Vec3 rhs) const { return {y * rhs.z - z * rhs.y,
                                       z * rhs.x - x * rhs.z, x * rhs.y - y * rhs.x}; }
    double dot(Vec3 rhs) const { return x * rhs.x + y * rhs.y + z * rhs.z; }
    // Zero only for a zero vector.
    Vec3 unit() const
    {
        const double length = std::sqrt(dot(*this));
        return length > 0.0 ? Vec3{x / length, y / length, z / length} : Vec3{0.0, 0.0, 0.0};
    }
};

Vec3 vec3(const float* v) { return {v[0], v[1], v[2]}; }
Vec3 vec3(const std::array<double, 3>& v) { return {v[0], v[1], v[2]}; }

// The view matrix of a valid camera whose positions are relative to the draw origin.
QMatrix4x4 lookAt(Vec3 eye, Vec3 target, Vec3 viewUp)
{
    const auto back = (eye - target).unit();
    const auto right = viewUp.unit().cross(back).unit();
    const auto up = back.cross(right);
    const auto row = [eye](Vec3 axis) {
        return QVector4D(float(axis.x), float(axis.y), float(axis.z), float(-axis.dot(eye)));
    };
    QMatrix4x4 view;
    view.setRow(0, row(right));
    view.setRow(1, row(up));
    view.setRow(2, row(back));
    return view;
}

bool accumulateSurfaceNormals(DrawPayload& out, const std::atomic<bool>* cancelled = nullptr)
{
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    if (stopped()) return false;
    std::size_t triangles = 0;
    for (std::size_t i = 0; i < out.indices.size(); i += 3) {
        if ((++triangles & 65535U) == 0 && stopped()) return false;
        auto& a = out.vertices[out.indices[i]];
        auto& b = out.vertices[out.indices[i + 1]];
        auto& c = out.vertices[out.indices[i + 2]];
        const auto origin = vec3(a.position);
        const auto n = (vec3(b.position) - origin).unit().cross((vec3(c.position) - origin).unit());
        for (auto* v : {&a,&b,&c}) {
            v->normal[0] += float(n.x);
            v->normal[1] += float(n.y);
            v->normal[2] += float(n.z);
        }
    }
    for (std::size_t i = 0; i < out.vertices.size(); ++i) {
        if ((i & 65535U) == 0 && stopped()) return false;
        auto& v = out.vertices[i];
        // The sum has no length unit. Opposite faces cancel to rounding noise,
        // which is not a direction; the shader then uses its facing normal.
        const auto sum = vec3(v.normal);
        const auto n = sum.dot(sum) > 1.e-10 ? sum.unit() : Vec3{0.0, 0.0, 0.0};
        v.normal[0] = float(n.x);
        v.normal[1] = float(n.y);
        v.normal[2] = float(n.z);
    }
    return true;
}

std::optional<QVector3D> projectPosition(QVector3D position, const QMatrix4x4& transform, QSize viewport)
{
    const auto clip = transform * QVector4D(position, 1.f);
    if (!(clip.w() > 0.f)) return std::nullopt;
    const auto ndc = clip.toVector3DAffine();
    if (!std::isfinite(ndc.x()) || !std::isfinite(ndc.y()) || !std::isfinite(ndc.z()))
        return std::nullopt;

    return QVector3D{(ndc.x() + 1.f) * .5f * viewport.width(),
                     (1.f - ndc.y()) * .5f * viewport.height(), ndc.z()};
}

std::optional<QVector3D> projectVertex(const Vertex& vertex, const QMatrix4x4& transform, QSize viewport)
{
    return projectPosition(vector(vertex.position), transform, viewport);
}

std::optional<std::size_t> pickVisibleSurfaceVertex(const DrawPayload& draw,
    const QMatrix4x4& transform, QSize viewport, double x, double y, bool cullBackfaces)
{
    // Let the same submitted matrix serve orthographic and perspective views.
    // Use an interior depth point for the ray, since far-plane unprojection
    // can round to infinity for valid perspective clipping ranges.
    bool invertible = false;
    const auto inverse = transform.inverted(&invertible);
    if (!invertible) return std::nullopt;
    const auto xy = QPointF(2.0 * x / viewport.width() - 1.0, 1.0 - 2.0 * y / viewport.height());
    const auto unproject = [&](float depth) -> std::optional<Vec3> {
        const auto point = inverse * QVector4D(float(xy.x()), float(xy.y()), depth, 1.f);
        if (!std::isfinite(point.w()) || point.w() == 0.f) return std::nullopt;
        const Vec3 result{double(point.x()) / point.w(), double(point.y()) / point.w(),
                          double(point.z()) / point.w()};
        if (!std::isfinite(result.x) || !std::isfinite(result.y) || !std::isfinite(result.z))
            return std::nullopt;
        return result;
    };
    const auto start = unproject(-1.f), inside = unproject(0.f);
    if (!start || !inside) return std::nullopt;
    const auto direction = *inside - *start;
    const auto position = [&](std::uint32_t index) -> Vec3 {
        const auto& point = draw.vertices[index].position;
        return {point[0], point[1], point[2]};
    };

    const std::uint32_t* pickedFace = nullptr;
    std::array<double, 3> pickedWeights{};
    double nearest = (std::numeric_limits<double>::infinity)();
    for (std::size_t i = 0; i < draw.indices.size(); i += 3) {
        const auto* face = draw.indices.data() + i;
        const auto a = position(face[0]);
        const auto ab = position(face[1]) - a, ac = position(face[2]) - a;
        const auto h = direction.cross(ac);
        const double determinant = ab.dot(h);
        // The projected reflection changes winding in raster space, not the
        // original face normal. The ray therefore retains the source winding.
        if (determinant == 0.0 || (cullBackfaces && determinant < 0.0)) continue;
        const auto offset = *start - a;
        const auto q = offset.cross(ab);
        const double u = offset.dot(h) / determinant;
        const double v = direction.dot(q) / determinant;
        const double t = ac.dot(q) / determinant;
        if (!(u >= 0.0 && v >= 0.0 && u + v <= 1.0 && t >= 0.0 && t < nearest)) continue;
        const auto hit = transform * QVector4D(float(start->x + t * direction.x),
            float(start->y + t * direction.y), float(start->z + t * direction.z), 1.f);
        if (!(hit.w() > 0.f && hit.z() >= -hit.w() && hit.z() < hit.w())) continue;
        nearest = t;
        pickedFace = face;
        pickedWeights = {1.0 - u - v, u, v};
    }
    if (!pickedFace) return std::nullopt;

    // Nearest visible corner of the hit face; never interpolate source
    // measurements from the face, or select a vertex on a hidden layer.
    std::optional<std::uint32_t> picked;
    double distance = (std::numeric_limits<double>::infinity)();
    for (int i = 0; i < 3; ++i) {
        const auto projected = projectVertex(draw.vertices[pickedFace[i]], transform, viewport);
        if (!projected || projected->z() < -1.f || projected->z() > 1.f) continue;
        const double dx = projected->x() - x, dy = projected->y() - y;
        const double d = dx * dx + dy * dy;
        if (d < distance) { distance = d; picked = pickedFace[i]; }
    }
    // A clipped face can cross the entire visible interval without containing
    // an unclipped corner. It still has exact original vertices to inspect.
    if (!picked) picked = pickedFace[std::max_element(pickedWeights.begin(), pickedWeights.end()) - pickedWeights.begin()];
    return *picked;
}

std::optional<std::size_t> pickVisiblePoint(const DrawPayload& draw, const QMatrix4x4& transform,
    QSize viewport, float x, float y, QSize pointSize)
{
    std::optional<std::size_t> picked;
    float nearest = 1.f;
    for (std::size_t i = 0; i < draw.vertices.size(); ++i) {
        const auto point = projectVertex(draw.vertices[i], transform, viewport);
        if (!point || point->x() < 0 || point->x() > viewport.width()
            || point->y() < 0 || point->y() > viewport.height()
            || point->z() < -1.f || point->z() >= nearest)
            continue;
        if (std::abs(x - point->x()) > pointSize.width() * .5f
            || std::abs(y - point->y()) > pointSize.height() * .5f)
            continue;
        picked = i;
        nearest = point->z();
    }
    return picked;
}

std::array<double, 3> geometryOrigin(const GraphicsSpan<float>& xyz, GraphicsLengthUnit unit)
{
    return {convertGraphicsLength(xyz[0], unit, GraphicsLengthUnit::Millimeter),
            convertGraphicsLength(xyz[1], unit, GraphicsLengthUnit::Millimeter),
            convertGraphicsLength(xyz[2], unit, GraphicsLengthUnit::Millimeter)};
}

} // namespace

std::optional<DrawPayload> makeDrawPayload(const PointCloudData& points, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    if (!points.isValid()) return std::nullopt;
    const auto origin = revision ? geometryOrigin(points.xyz, points.coordinateUnit) : std::array<double, 3>{};
    if (!validOrigin(origin)) return std::nullopt;
    auto out = packVertexSpan(points.xyz, points.rgb, points.coordinateUnit, origin, cancelled);
    if (out && revision) out->source = GeometryVertexSource{
        points.xyz, points.rgb, {}, points.coordinateUnit, revision, origin};
    return out;
}

std::optional<DrawPayload> makeDrawPayload(const PointCloudData& points, OrganizedSource source,
    const std::atomic<bool>* cancelled)
{
    using namespace GraphicsRangeGeometry::detail;
    const auto* rows = std::get_if<OrganizedSource::RowStarts>(&source.identity);
    const auto count = points.xyz.size() / 3U;
    if (!points.isValid() || !source.range || source.revision == 0 || !rows
        || !hasPointRowStarts(*source.range, *rows, count))
        return std::nullopt;
    const auto& range = *source.range;
    const auto first = sourceSampleForPoint(range, *rows, 0);
    if (!first) return std::nullopt;
    source.renderOrigin = RangeCoordinateAccess::at(range, *first);
    if (!validOrigin(source.renderOrigin)) return std::nullopt;

    // Walk renderable samples once in the existing compact cloud's order.
    // Do not round calibrated absolute coordinates or store a second ID map.
    auto sample = *first;
    auto result = packVertices(count, [&](std::size_t) {
        while (sample < range.zValues.size() && !range.physicalPointIsRenderable(sample)) ++sample;
        if (sample < range.zValues.size()) return RangeCoordinateAccess::at(range, sample++);
        return std::array<double,3>{std::numeric_limits<double>::quiet_NaN(),0,0};
    }, points.rgb, source.renderOrigin, cancelled);
    if (!result) return std::nullopt;
    result->source = std::move(source);
    return result;
}

std::optional<DrawPayload> makeDrawPayload(const SurfaceMeshData& mesh, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    if (!mesh.isValid() || mesh.triangles.size() > (std::numeric_limits<quint32>::max)() / sizeof(std::uint32_t))
        return std::nullopt;
    const auto origin = revision ? geometryOrigin(mesh.xyz, mesh.coordinateUnit) : std::array<double, 3>{};
    if (!validOrigin(origin)) return std::nullopt;
    auto out = packVertexSpan(mesh.xyz, mesh.rgb, mesh.coordinateUnit, origin, cancelled);
    if (!out) return std::nullopt;
    out->indices.assign(mesh.triangles.data(), mesh.triangles.data() + mesh.triangles.size());
    if (revision) out->source = GeometryVertexSource{
        mesh.xyz, mesh.rgb, mesh.scalars, mesh.coordinateUnit, revision, origin};
    if (!accumulateSurfaceNormals(*out, cancelled)) return std::nullopt;
    return out;
}

std::optional<DrawPayload> makeDrawPayload(const NativeRangeSurface& prepared,
    std::shared_ptr<const RangeFrame> range, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    using GraphicsRangeGeometry::detail::RangeCoordinateAccess;
    const auto& topology = prepared.topology;
    if (!range || !range->canDeriveSurface() || !topology || !revision
        || range->width != topology->width || range->height != topology->height
        || topology->validIndices.empty() || topology->validIndices.size() != prepared.xyz.size() / 3U)
        return std::nullopt;
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    if (stopped()) return std::nullopt;
    const auto count = topology->validIndices.size();
    for (std::size_t i = 0; i < count; ++i) {
        if ((i & 65535U) == 0 && stopped()) return std::nullopt;
        const auto sample = topology->validIndices[i];
        if (sample >= range->zValues.size() || sample >= topology->pointIds.size()
            || topology->pointIds[sample] < 0 || static_cast<std::size_t>(topology->pointIds[sample]) != i)
            return std::nullopt;
    }
    const auto origin = RangeCoordinateAccess::at(*range, topology->validIndices.front());
    if (!validOrigin(origin)) return std::nullopt;
    auto out = packVertices(count, [&](std::size_t point) {
        return RangeCoordinateAccess::at(*range, topology->validIndices[point]);
    },prepared.rgb,origin,cancelled);
    if (!out) return std::nullopt;
    const bool haveTriangles = std::visit([&](const auto& cells) {
        const auto& indices = cells.connectivity;
        if (indices.empty() || indices.size() % 3U
            || indices.size() > (std::numeric_limits<quint32>::max)() / sizeof(std::uint32_t))
            return false;
        for (std::size_t i = 0; i < indices.size(); ++i) {
            if ((i & 65535U) == 0 && stopped()) return false;
            if (indices[i] < 0 || static_cast<std::size_t>(indices[i]) >= count)
                return false;
        }
        if (stopped()) return false;
        out->indices.assign(indices.begin(), indices.end());
        return true;
    }, topology->cells);
    if (!haveTriangles) return std::nullopt;

    out->source = OrganizedSource{std::move(range), OrganizedSource::SurfaceTopology{topology}, revision, origin};
    if (!accumulateSurfaceNormals(*out, cancelled)) return std::nullopt;
    return out;
}

std::optional<DrawPayload> makeScalarImagePayload(GraphicsImage image, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    auto topology = GraphicsGeometryDetail::prepareScalarImageSurface(image, cancelled);
    if (!revision || !topology || topology->samples.empty()
        || topology->samples.size() > (std::numeric_limits<quint32>::max)() / sizeof(Vertex))
        return std::nullopt;

    const auto first = topology->pixel(image, 0);
    if (!first) return std::nullopt;
    const std::array<double,3> origin{0.0, 0.0, first->value};
    DrawPayload out;
    out.vertices.resize(topology->samples.size());
    float low = 0.f, high = 0.f;
    bool firstVertex = true;
    for (std::size_t i = 0; i < out.vertices.size(); ++i) {
        if ((i & 65535U) == 0 && stopped()) return std::nullopt;
        const auto pixel = topology->pixel(image, i);
        if (!pixel) return std::nullopt;
        const double z = pixel->value - origin[2];
        if (std::abs(z) > (std::numeric_limits<float>::max)()) return std::nullopt;
        auto& vertex = out.vertices[i];
        vertex.position[0] = float(pixel->x);
        vertex.position[1] = float(pixel->y);
        vertex.position[2] = float(z);
        low = std::min(low, vertex.position[2]);
        high = std::max(high, vertex.position[2]);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            out.boundsMinimum[axis] = firstVertex
                ? double(vertex.position[axis])
                : std::min(out.boundsMinimum[axis], double(vertex.position[axis]));
            out.boundsMaximum[axis] = firstVertex
                ? double(vertex.position[axis])
                : std::max(out.boundsMaximum[axis], double(vertex.position[axis]));
        }
        firstVertex = false;
    }
    if (stopped()) return std::nullopt;
    for (auto& vertex : out.vertices) {
        const auto color = sampleRainbow(low < high
            ? (double(vertex.position[2]) - low) / (double(high) - low) : .5);
        for (std::size_t axis = 0; axis < 3; ++axis) vertex.color[axis] = float(color[axis]);
        vertex.color[3] = 1.f;
    }
    if (stopped()) return std::nullopt;
    std::size_t triangleCount = 0;
    topology->visitTriangles([&](auto, auto, auto) { ++triangleCount; });
    if (!triangleCount || triangleCount > (std::numeric_limits<quint32>::max)() / sizeof(std::uint32_t) / 3U)
        return std::nullopt;
    if (stopped()) return std::nullopt;
    out.indices.reserve(triangleCount * 3U);
    topology->visitTriangles([&](auto a, auto b, auto c) {
        out.indices.insert(out.indices.end(), {static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b),
                                               static_cast<std::uint32_t>(c)});
    });

    if (!accumulateSurfaceNormals(out, cancelled)) return std::nullopt;
    out.source = ScalarImageSource{std::move(image),std::move(*topology),revision,origin};
    return out;
}

DrawCore::DrawCore() = default;
DrawCore::~DrawCore() = default;

namespace
{
bool drawableCamera(const GraphicsCameraState& camera)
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
        || camera.clippingRange[0] < minimumCameraLength || camera.parallelScale < minimumCameraLength
        || camera.parallelScale > 1.e15
        || float(camera.clippingRange[0]) == float(camera.clippingRange[1])
        || relative(camera.position, camera.focalPoint).isNull() || vector(camera.viewUp).isNull()) return false;
    return true;
}
}

DrawCore::Scene* DrawCore::newestScene()
{
    if (m_waiting) return &*m_waiting;
    if (m_upload) return &*m_upload;
    return m_shown ? &*m_shown : nullptr;
}

bool DrawCore::setCamera(const GraphicsCameraState& camera)
{
    if (!drawableCamera(camera)) return false;
    m_camera = camera;
    if (auto* scene = newestScene()) scene->camera = camera;
    return true;
}

void DrawCore::moveRetainedCameras(const CameraMotion& motion)
{
    const auto* newest = newestScene();
    for (auto* scene : {&m_shown, &m_upload}) {
        if (!*scene || &**scene == newest || !(*scene)->camera) continue;
        const auto camera = motion(*(*scene)->camera, *(*scene)->payload);
        if (drawableCamera(camera)) (*scene)->camera = camera;
    }
}

void DrawCore::setScreenProjection(const GraphicsScreenProjection::Transform projection)
{
    m_screenProjection = projection;
    if (auto* scene = newestScene()) scene->projection = projection;
}

void DrawCore::setBackfaceCulling(const bool enabled)
{
    m_cullBackfaces = enabled;
}

void DrawCore::setPayload(DrawPayload data)
{
    if (data.vertices.empty()) {
        m_shown.reset();
        m_upload.reset();
        m_waiting.reset();
        return;
    }
    Scene scene;
    scene.payload = std::make_shared<const DrawPayload>(std::move(data));
    scene.camera = m_camera;
    scene.projection = m_screenProjection;
    // Finish a running upload first; restarting it for every payload would
    // never show anything. A change between points and triangles is a view
    // change, so the old upload is worth nothing.
    if (m_upload && m_upload->uploadedBytes > 0 && m_upload->indexed() == scene.indexed()) {
        m_waiting = std::move(scene);
        return;
    }
    m_upload = std::move(scene);
    m_waiting.reset();
}

void DrawCore::setPointCloudOpacity(float opacity)
{
    m_pointCloudOpacity = opacity;
}

void DrawCore::resetGraphics()
{
    m_pipeline.reset();
    m_bindings.reset();
    m_uniforms.reset();
    for (auto* scene : {&m_shown, &m_upload, &m_waiting}) {
        if (!*scene) continue;
        (*scene)->indices.reset();
        (*scene)->vertices.reset();
        (*scene)->uploadedBytes = 0;
    }
    m_pipelineKey = {};
    m_encoded.reset();
    m_submitted.reset();
    m_rhi = nullptr;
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

bool DrawCore::ensurePipeline(const PipelineKey& key)
{
    if (!ensureUniforms()) return false;
    if (m_pipeline && m_pipelineKey == key) return true;
    const auto vertex = loadShader(":/ge/rhi/rhi3d.vert.qsb");
    const auto fragment = loadShader(":/ge/rhi/rhi3d.frag.qsb");
    if (!vertex.isValid() || !fragment.isValid()) return false;

    std::unique_ptr<QRhiGraphicsPipeline> pipeline(m_rhi->newGraphicsPipeline());
    pipeline->setShaderStages({{QRhiShaderStage::Vertex,vertex},{QRhiShaderStage::Fragment,fragment}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{sizeof(Vertex), key.pointSprites ? QRhiVertexInputBinding::PerInstance
                                                      : QRhiVertexInputBinding::PerVertex}});
    layout.setAttributes({{0,0,QRhiVertexInputAttribute::Float3,offsetof(Vertex,position)},
                          {0,1,QRhiVertexInputAttribute::Float3,offsetof(Vertex,normal)},
                          {0,2,QRhiVertexInputAttribute::Float4,offsetof(Vertex,color)}});
    pipeline->setVertexInputLayout(layout);
    pipeline->setShaderResourceBindings(m_bindings.get());
    pipeline->setTopology(key.indexed ? QRhiGraphicsPipeline::Triangles
        : key.pointSprites ? QRhiGraphicsPipeline::TriangleStrip : QRhiGraphicsPipeline::Points);
    pipeline->setCullMode(key.cullBackfaces ? QRhiGraphicsPipeline::Back : QRhiGraphicsPipeline::None);
    // Keep original front faces front-facing after a mirrored screen transform.
    pipeline->setFrontFace(key.reflected ? QRhiGraphicsPipeline::CW : QRhiGraphicsPipeline::CCW);
    pipeline->setDepthTest(true);
    pipeline->setDepthWrite(true);
    pipeline->setRenderPassDescriptor(key.renderPass);
    pipeline->setSampleCount(key.samples);
    if (key.translucent) {
        // The fragment shader writes straight alpha. Like the ordinary
        // translucent pass, do not use one translucent point to mask others.
        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;
        blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
        pipeline->setTargetBlends({blend});
        pipeline->setDepthWrite(false);
    }
    if (!pipeline->create()) return false;
    m_pipelineKey = key;
    m_pipeline = std::move(pipeline);
    return true;
}

bool DrawCore::invisible(const Scene& scene) const
{
    return scene.indexed() ? m_surfaceHidden : m_pointCloudOpacity == 0.f;
}

bool DrawCore::ensureBuffers(Scene& scene)
{
    if (scene.vertices) return true;
    const auto vbytes = scene.vertexBytes();
    const auto ibytes = scene.bytes() - vbytes;
    constexpr auto max = (std::numeric_limits<quint32>::max)();
    if (vbytes > max || ibytes > max) return false;
    std::unique_ptr<QRhiBuffer> vertices(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(vbytes)));
    if (!vertices->create()) return false;
    std::unique_ptr<QRhiBuffer> indices;
    if (scene.indexed()) {
        indices.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(ibytes)));
        if (!indices->create()) return false;
    }
    scene.vertices = std::move(vertices);
    scene.indices = std::move(indices);
    return true;
}

void DrawCore::uploadNextPiece(Scene& scene, QRhiResourceUpdateBatch& updates)
{
    const auto vbytes = scene.vertexBytes();
    const auto end = std::min(scene.bytes(), scene.uploadedBytes + uploadPieceBytes);
    while (scene.uploadedBytes < end) {
        const bool inVertices = scene.uploadedBytes < vbytes;
        const auto offset = inVertices ? scene.uploadedBytes : scene.uploadedBytes - vbytes;
        const auto size = (inVertices ? std::min(end, vbytes) : end) - scene.uploadedBytes;
        const auto* data = inVertices ? reinterpret_cast<const char*>(scene.payload->vertices.data())
                                      : reinterpret_cast<const char*>(scene.payload->indices.data());
        updates.uploadStaticBuffer(inVertices ? scene.vertices.get() : scene.indices.get(),
                                   quint32(offset), quint32(size), data + offset);
        scene.uploadedBytes += size;
    }
}

bool DrawCore::draw(QRhi& rhi, QRhiRenderTarget& target, QRhiCommandBuffer& commands,
                   QSize logicalSize)
{
    if (m_rhi != &rhi) {
        resetGraphics();
        m_rhi = &rhi;
    }
    const auto size = target.pixelSize();
    if (size.isEmpty() || logicalSize.isEmpty()) return false;
    auto* newest = newestScene();
    if (!newest || invisible(*newest)) {
        // Nothing to see: the upload waits until the geometry is visible.
        if (newest && (!m_shown || newest != &*m_shown)) {
            Scene hidden = std::move(*newest);
            m_shown = std::move(hidden);
            m_upload.reset();
            m_waiting.reset();
        }
        commands.beginPass(&target,clearColor,{1.f,0});
        commands.endPass();
        m_encoded.reset();
        return true;
    }
    if (m_shown && m_shown->uploadedBytes < m_shown->bytes()) {
        // Hidden before its upload finished, or the device is new.
        if (!m_upload) m_upload = std::move(m_shown);
        m_shown.reset();
    }
    // The last piece and the first draw of a geometry share one frame.
    const bool completes = m_upload && m_upload->bytes() - m_upload->uploadedBytes <= uploadPieceBytes;
    Scene* drawn = completes ? &*m_upload : m_shown ? &*m_shown : nullptr;
    if (drawn && invisible(*drawn)) drawn = nullptr;
    const Scene& scene = drawn ? *drawn : *m_upload;
    const bool indexed = scene.indexed();
    const auto rasterWidth = [&](int pixels, int logical) {
        return std::max(1,qRound(double(m_logicalPointSize) * pixels / logical));
    };
    const QSize pointSize = indexed ? QSize(1,1) : QSize(rasterWidth(size.width(),logicalSize.width()),
                                                        rasterWidth(size.height(),logicalSize.height()));
    // Keep the hardware point fast path for the default single pixel and for
    // small HiDPI squares on devices that support the existing point shader.
    const int width = pointSize.width();
    const bool nativePoint = width == pointSize.height() && (width == 1
        || (width <= 3 && rhi.isFeatureSupported(QRhi::VertexShaderPointSize)));
    const bool pointSprites = !indexed && !nativePoint;
    if (!scene.camera || (pointSprites && !rhi.isFeatureSupported(QRhi::Instancing))
        || !ensurePipeline({target.renderPassDescriptor(), target.sampleCount(), indexed, pointSprites,
                            indexed && m_cullBackfaces, m_cullBackfaces && scene.projection.reflected,
                            !indexed && m_pointCloudOpacity < 1.f})) return false;
    const auto& camera = *scene.camera;
    const auto& payload = scene.payload;
    const auto origin = payload->source
        ? std::visit([](const auto& source) { return source.renderOrigin; }, *payload->source)
        : std::array<double,3>{};
    const auto eye = vec3(camera.position) - vec3(origin);
    const auto targetPoint = vec3(camera.focalPoint) - vec3(origin);

    if (m_upload && !ensureBuffers(*m_upload)) return false;

    auto* updates = rhi.nextResourceUpdateBatch();
    if (m_upload) uploadNextPiece(*m_upload, *updates);
    const auto view = lookAt(eye,targetPoint,vec3(camera.viewUp));
    const float aspect = float(size.width()) / float(size.height());
    QMatrix4x4 projection;
    const float scale = float(camera.parallelScale);
    const float zNear = float(camera.clippingRange[0]), zFar = float(camera.clippingRange[1]);
    if (camera.parallelProjection)
        projection.ortho(-scale*aspect,scale*aspect,-scale,scale,zNear,zFar);
    else
        projection.perspective(float(camera.viewAngle),aspect,zNear,zFar);
    const auto values = GraphicsScreenProjection::normalizedDeviceMatrix(
        scene.projection, size.width(), size.height());
    std::array<float,16> screen{};
    std::transform(values.begin(), values.end(), screen.begin(),
                   [](double value) { return static_cast<float>(value); });
    const auto cameraProjection = QMatrix4x4(screen.data()) * projection * view;
    const auto mvp = rhi.clipSpaceCorrMatrix() * cameraProjection;
    Uniforms uniforms{};
    std::memcpy(uniforms.mvp,mvp.constData(),sizeof(uniforms.mvp));
    std::memcpy(uniforms.view,view.constData(),sizeof(uniforms.view));
    uniforms.params[0] = pointSprites ? 1.f : float(width);
    if (pointSprites) {
        uniforms.pointSpriteStep[0] = float(pointSize.width()) / size.width();
        uniforms.pointSpriteStep[1] = float(pointSize.height()) / size.height();
    }
    uniforms.params[1] = indexed ? 1.f : 0.f;
    uniforms.params[2] = indexed ? 1.f : m_pointCloudOpacity;
    uniforms.params[3] = indexed ? 1.f : 0.f;
    updates->updateDynamicBuffer(m_uniforms.get(),0,sizeof(uniforms),&uniforms);

    commands.beginPass(&target,clearColor,{1.f,0},updates);
    commands.setGraphicsPipeline(m_pipeline.get());
    commands.setViewport(QRhiViewport(0,0,float(size.width()),float(size.height())));
    commands.setShaderResources();
    if (m_upload && !completes) {
        // QRhi on Metal writes a static buffer only when it is bound. Without
        // this, every piece would be written in the frame that first draws it.
        const QRhiCommandBuffer::VertexInput pending(m_upload->vertices.get(),0);
        commands.setVertexInput(0,1,&pending,m_upload->indices.get(),0,QRhiCommandBuffer::IndexUInt32);
    }
    if (!drawn) {
        commands.endPass();
        m_encoded.reset();
        return true;
    }
    const QRhiCommandBuffer::VertexInput vertex(scene.vertices.get(),0);
    if (indexed) {
        commands.setVertexInput(0,1,&vertex,scene.indices.get(),0,QRhiCommandBuffer::IndexUInt32);
        commands.drawIndexed(quint32(payload->indices.size()));
    } else {
        commands.setVertexInput(0,1,&vertex);
        const auto count = quint32(payload->vertices.size());
        if (pointSprites) commands.draw(4,count);
        else commands.draw(count);
    }
    commands.endPass();
    if (payload->source)
        m_encoded = InspectableDraw{payload, cameraProjection, size, pointSize, m_cullBackfaces};
    else
        m_encoded.reset();
    if (completes) {
        ++m_geometryUploads;
        m_shown = std::exchange(m_upload, std::exchange(m_waiting, std::nullopt));
    }
    return true;
}

void DrawCore::didSubmit()
{
    m_submitted = m_encoded;
}

std::optional<SubmittedCalibratedRange> DrawCore::submittedCalibratedRange() const
{
    if (!m_submitted) return std::nullopt;
    const auto* source = std::get_if<OrganizedSource>(&*m_submitted->payload->source);
    if (!source || source->inspectionResource.isEmpty() || source->range->usesPixelGridXY()
        || source->range->lengthUnit == GraphicsLengthUnit::Unspecified) return std::nullopt;
    return SubmittedCalibratedRange{source->inspectionResource, source->revision};
}

std::uint64_t DrawCore::submittedInspectionRevision() const
{
    return m_submitted ? std::visit([](const auto& source) { return source.revision; },
                                    *m_submitted->payload->source) : 0U;
}

std::optional<QPointF> DrawCore::submittedMarkerPosition(const InspectionSample& hit, QSize logicalSize) const
{
    if (!m_submitted || logicalSize.isEmpty()
        || inspectionRevision(hit) != submittedInspectionRevision())
        return std::nullopt;

    const auto& draw = *m_submitted;
    QVector3D local;
    if (const auto* range = std::get_if<PickedRangeSample>(&hit)) {
        const auto& source = std::get<OrganizedSource>(*draw.payload->source);
        // The organized draw repacks exactly these original calibrated values
        // relative to the same origin. No inverse row scan or second ID map.
        local = relative(range->position, source.renderOrigin);
    } else if (const auto* scalar = std::get_if<PickedScalarImagePixel>(&hit)) {
        const auto& source = std::get<ScalarImageSource>(*draw.payload->source);
        local = {float(scalar->pixel.x), float(scalar->pixel.y),
                 float(scalar->pixel.value - source.renderOrigin[2])};
    } else {
        const auto& vertex = std::get<PickedGeometryVertex>(hit);
        local = vector(draw.payload->vertices[vertex.vertex].position);
    }
    const auto projected = projectPosition(local, draw.projection, draw.pixels);
    if (!projected || projected->z() < -1.f || projected->z() > 1.f
        || projected->x() < 0.f || projected->x() >= draw.pixels.width()
        || projected->y() < 0.f || projected->y() >= draw.pixels.height())
        return std::nullopt;
    return QPointF(double(projected->x()) * logicalSize.width() / draw.pixels.width(),
                   double(projected->y()) * logicalSize.height() / draw.pixels.height());
}

namespace {
PickedRangeSample readRangePick(const OrganizedSource& source, std::size_t sample)
{
    const auto& range = *source.range;
    const auto width = static_cast<std::size_t>(range.width);
    PickedRangeSample result{source.revision, sample,
        GraphicsRangeGeometry::detail::RangeCoordinateAccess::at(range,sample),
        range.usesPixelGridXY(), range.lengthUnit,
        range.zValues[sample], std::nullopt, std::nullopt, std::nullopt,
        {source.inspectionResource, int(sample % width), int(sample / width)}};
    if (!range.rangeRaw.empty()) result.rawSensorDepth = range.rangeRaw[sample];
    if (range.intensitySampleIsValid(sample)) result.intensity = range.intensity[sample];
    if (!range.rgb.empty()) {
        const auto base = sample * 3U;
        result.rgb = std::array<std::uint8_t, 3>{range.rgb[base], range.rgb[base + 1U], range.rgb[base + 2U]};
    }
    return result;
}
}

RangePickUpdate DrawCore::followRangePick(const RangePickAnchor& anchor) const
{
    if (!m_submitted || anchor.resource.isEmpty()) return {};
    const auto* source = std::get_if<OrganizedSource>(&*m_submitted->payload->source);
    if (!source || source->inspectionResource != anchor.resource) return {};
    const auto& range = *source->range;
    if (anchor.column < 0 || anchor.row < 0 || anchor.column >= range.width || anchor.row >= range.height)
        return {true, std::nullopt};
    const auto sample = static_cast<std::size_t>(anchor.row) * range.width + anchor.column;
    // This is a source identity lookup, not a second screen-space hit test.
    // Surface sample IDs are sorted; the cloud uses its geometry predicate.
    const auto* surface = std::get_if<OrganizedSource::SurfaceTopology>(&source->identity);
    const bool rendered = surface
        ? std::binary_search((*surface)->validIndices.begin(), (*surface)->validIndices.end(), sample)
        : range.physicalPointIsRenderable(sample, anchor.column, anchor.row);
    return {true, rendered ? std::optional<PickedRangeSample>{readRangePick(*source,sample)} : std::nullopt};
}

std::optional<InspectionSample> DrawCore::inspect(const QPointF logical, const QSize logicalSize) const
{
    if (!m_submitted || logicalSize.isEmpty()
        || !(logical.x() >= 0 && logical.y() >= 0
             && logical.x() < logicalSize.width() && logical.y() < logicalSize.height()))
        return std::nullopt;

    // Convert to the center of the painted physical pixel, not to a guessed DPR.
    const auto& draw = *m_submitted;
    const float x = float(std::floor(logical.x() * draw.pixels.width() / logicalSize.width()) + .5);
    const float y = float(std::floor(logical.y() * draw.pixels.height() / logicalSize.height()) + .5);
    const auto& payload = *draw.payload;
    const auto pickSurface = [&] {
        return pickVisibleSurfaceVertex(payload, draw.projection, draw.pixels, x, y, draw.cullBackfaces);
    };
    if (const auto* scalar = std::get_if<ScalarImageSource>(&*payload.source)) {
        const auto vertex = pickSurface();
        if (!vertex) return std::nullopt;
        const auto pixel = scalar->topology.pixel(scalar->image, *vertex);
        if (!pixel) return std::nullopt;
        return PickedScalarImagePixel{scalar->revision, *pixel};
    }
    if (const auto* source = std::get_if<GeometryVertexSource>(&*payload.source)) {
        const bool mesh = !payload.indices.empty();
        const auto vertex = mesh ? pickSurface()
                                 : pickVisiblePoint(payload, draw.projection, draw.pixels, x, y, draw.pointSize);
        if (!vertex) return std::nullopt;
        PickedGeometryVertex result{source->revision, *vertex, {},
            source->coordinateUnit, std::nullopt, std::nullopt};
        const auto first = 3U * (*vertex);
        for (std::size_t axis = 0; axis < 3U; ++axis)
            result.position[axis] = convertGraphicsLength(source->xyz[first + axis],
                source->coordinateUnit, GraphicsLengthUnit::Millimeter);
        if (!source->scalar.empty()) result.scalar = source->scalar[*vertex];
        if (!source->rgb.empty()) result.rgb = std::array<std::uint8_t, 3>{
            source->rgb[first], source->rgb[first + 1U], source->rgb[first + 2U]};
        return result;
    }
    const auto& source = std::get<OrganizedSource>(*payload.source);
    const auto& range = *source.range;
    std::optional<std::size_t> sample;
    if (const auto* topology = std::get_if<OrganizedSource::SurfaceTopology>(&source.identity)) {
        const auto vertex = pickSurface();
        if (vertex) sample = (*topology)->validIndices[*vertex];
    } else {
        const auto picked = pickVisiblePoint(payload, draw.projection, draw.pixels, x, y, draw.pointSize);
        if (picked)
            sample = GraphicsRangeGeometry::detail::sourceSampleForPoint(
                range, std::get<OrganizedSource::RowStarts>(source.identity), *picked);
    }
    if (!sample) return std::nullopt;

    return readRangePick(source,*sample);
}

} // namespace ge::rhi
