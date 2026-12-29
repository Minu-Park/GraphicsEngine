#include "RhiDrawCore.h"

#include "data/GraphicsRangeReader.h"
#include "data/detail/GraphicsRangePointIdentity.h"

#include <GraphicsEngine/GraphicsFrame.h>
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
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ge::rhi {
namespace {

// The std140 block of both shaders.
struct Uniforms
{
    float mvp[16];
    float view[16];
    float point[4];
    float style[4];
    float range[4];
    float rangeLow[4];
    float solidColor[4];
};
static_assert(sizeof(Uniforms) == 208);
static_assert(std::is_standard_layout_v<Vertex> && sizeof(Vertex) == 28);

// Values of Uniforms::style[0] and style[1].
enum class ShaderColor { Vertex, Scalar, Height, Solid };
enum class ShaderLight { None, PerVertex, Smooth, Face, Point };

// Shaders cannot test for NaN reliably (Metal compiles with fast math), so an
// invalid sample is a number above every valid one.
constexpr float maximumScalar = 3.e38f;
constexpr float invalidScalar = (std::numeric_limits<float>::max)();

// What packing does with a position that is not finite or exceeds Float32.
enum class InvalidPosition { Refuse, Keep };

// How far from a wireframe vertex a click still selects it, as a part of the viewport diagonal.
constexpr double wireframePickReach = .01;

bool isStopped(const std::atomic<bool>* cancelled)
{
    return cancelled && cancelled->load(std::memory_order_relaxed);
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

template<class Colors>
GraphicsColorBytes colorBytes(const Colors& colors, std::size_t point)
{
    return {colors[point * 3U], colors[point * 3U + 1U], colors[point * 3U + 2U], true};
}

template<bool HasRgb, class PositionAt, class ColorAt>
std::optional<DrawPayload> packVerticesAs(std::size_t count, PositionAt positionAt, ColorAt colorAt,
    const std::array<double, 3>& origin, InvalidPosition invalid, const std::atomic<bool>* cancelled)
{
    if (!count || count > kMaximumDrawVertices)
        return std::nullopt;
    // Cancellation is observed at a coarse interval so a superseded or
    // cancelled build stops packing instead of running to completion.
    if (isStopped(cancelled)) return std::nullopt;

    DrawPayload out;
    out.vertices.resize(count);
    out.hasRgb = HasRgb;
    const Vec3 zero = vec3(origin);
    constexpr double infinity = std::numeric_limits<double>::infinity();
    std::array<double, 3> minimum{infinity, infinity, infinity}, maximum{-infinity, -infinity, -infinity};
    for (std::size_t i = 0; i < count; ++i) {
        if ((i & 65535U) == 0 && isStopped(cancelled)) return std::nullopt;
        auto& vertex = out.vertices[i];
        const Vec3 local = positionAt(i) - zero;
        const auto fits = [](double value) {
            return std::abs(value) <= (std::numeric_limits<float>::max)(); // False for NaN.
        };
        if (!fits(local.x) || !fits(local.y) || !fits(local.z)) {
            if (invalid == InvalidPosition::Refuse) return std::nullopt;
            for (float& value : vertex.position) value = std::numeric_limits<float>::quiet_NaN();
            vertex.color[3] = 0;
            continue;
        }
        vertex.position[0] = static_cast<float>(local.x);
        vertex.position[1] = static_cast<float>(local.y);
        vertex.position[2] = static_cast<float>(local.z);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], double(vertex.position[axis]));
            maximum[axis] = std::max(maximum[axis], double(vertex.position[axis]));
        }
        if constexpr (HasRgb) {
            const GraphicsColorBytes color = colorAt(i);
            vertex.color[0] = color.red;
            vertex.color[1] = color.green;
            vertex.color[2] = color.blue;
        }
    }
    if (!(minimum[0] <= maximum[0])) return std::nullopt; // No valid position.
    out.boundsMinimum = minimum;
    out.boundsMaximum = maximum;
    return out;
}

// A loop of its own for vertices without colors: with the color code in it, compilers keep the
// position of the next sample in memory, and packing takes twice as long.
template<class PositionAt, class ColorAt>
std::optional<DrawPayload> packVertices(std::size_t count, PositionAt positionAt, bool hasRgb, ColorAt colorAt,
    const std::array<double, 3>& origin, InvalidPosition invalid, const std::atomic<bool>* cancelled)
{
    return hasRgb ? packVerticesAs<true>(count, positionAt, colorAt, origin, invalid, cancelled)
                  : packVerticesAs<false>(count, positionAt, colorAt, origin, invalid, cancelled);
}

template<class PositionAt, class Colors>
std::optional<DrawPayload> packVertices(std::size_t count, PositionAt positionAt, const Colors& colors,
    const std::array<double, 3>& origin, InvalidPosition invalid, const std::atomic<bool>* cancelled = nullptr)
{
    if (!colors.empty() && colors.size() != count * 3U) return std::nullopt;
    return packVertices(count, positionAt, !colors.empty(), [&colors](std::size_t point) {
        return colorBytes(colors, point);
    }, origin, invalid, cancelled);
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
        return Vec3{mm(0),mm(1),mm(2)};
    },colors,origin,InvalidPosition::Keep,cancelled);
}

std::array<double, 3> renderOrigin(const DrawPayload& payload)
{
    return payload.source
        ? std::visit([](const auto& source) { return source.renderOrigin; }, *payload.source)
        : std::array<double, 3>{};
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

// A wireframe has no faces to hit, so only a click near a drawn vertex selects
// one. The vertex closest to the click on the screen wins, and the front one of
// those that share a pixel, because its lines cover the others.
std::optional<std::size_t> pickWireframeVertex(const DrawPayload& draw,
    const QMatrix4x4& transform, QSize viewport, double x, double y, bool cullBackfaces)
{
    // A part of the diagonal is the same distance on the screen for every device pixel ratio.
    const double reach = wireframePickReach * std::hypot(viewport.width(), viewport.height());
    struct Hit { double distance; float depth; };
    const auto hitAt = [&](std::size_t vertex) -> std::optional<Hit> {
        const auto point = projectVertex(draw.vertices[vertex], transform, viewport);
        if (!point || point->x() < 0.f || point->x() >= viewport.width()
            || point->y() < 0.f || point->y() >= viewport.height()
            || point->z() < -1.f || point->z() > 1.f)
            return std::nullopt;
        // From pixel center to pixel center.
        const double distance = std::hypot(std::floor(point->x()) + .5 - x, std::floor(point->y()) + .5 - y);
        if (distance > reach) return std::nullopt;
        return Hit{distance, point->z()};
    };
    std::vector<bool> inReach(draw.vertices.size());
    bool any = false;
    for (std::size_t i = 0; i < inReach.size(); ++i)
        if (hitAt(i)) any = inReach[i] = true;
    if (!any) return std::nullopt;

    // The homogeneous eye: a position for a perspective view and the direction
    // towards the viewer for a parallel one. It tells the side of a face for both.
    bool invertible = false;
    const auto eye = transform.inverted(&invertible) * QVector4D(0.f, 0.f, -1.f, 0.f);
    if (cullBackfaces && !invertible) return std::nullopt;
    const auto facesViewer = [&](const std::uint32_t* face) {
        const auto a = vec3(draw.vertices[face[0]].position);
        const auto normal = (vec3(draw.vertices[face[1]].position) - a).cross(vec3(draw.vertices[face[2]].position) - a);
        return normal.dot(Vec3{eye.x(), eye.y(), eye.z()}) > normal.dot(a) * eye.w();
    };

    // Only the corners of drawn triangles are visible.
    std::optional<std::size_t> picked;
    Hit best{};
    for (std::size_t i = 0; i < draw.indices.size(); i += 3) {
        const auto* face = draw.indices.data() + i;
        if (!inReach[face[0]] && !inReach[face[1]] && !inReach[face[2]]) continue;
        if (cullBackfaces && !facesViewer(face)) continue;
        for (int corner = 0; corner < 3; ++corner) {
            if (!inReach[face[corner]]) continue;
            const auto hit = *hitAt(face[corner]);
            if (picked && std::tie(hit.distance, hit.depth) >= std::tie(best.distance, best.depth)) continue;
            picked = face[corner];
            best = hit;
        }
    }
    return picked;
}

std::optional<std::size_t> pickVisiblePoint(const DrawPayload& draw, const QMatrix4x4& transform,
    QSize viewport, float x, float y, QSize pointSize, bool roundPoints)
{
    std::optional<std::size_t> picked;
    float nearest = 1.f;
    for (std::size_t i = 0; i < draw.vertices.size(); ++i) {
        const auto point = projectVertex(draw.vertices[i], transform, viewport);
        if (!point || point->x() < 0 || point->x() > viewport.width()
            || point->y() < 0 || point->y() > viewport.height()
            || point->z() < -1.f || point->z() >= nearest)
            continue;
        const float dx = std::abs(x - point->x()) / (pointSize.width() * .5f);
        const float dy = std::abs(y - point->y()) / (pointSize.height() * .5f);
        if (dx > 1.f || dy > 1.f || (roundPoints && dx * dx + dy * dy > 1.f)) continue;
        picked = i;
        nearest = point->z();
    }
    return picked;
}

// The first finite position, in millimetres; not finite if there is none.
std::array<double, 3> geometryOrigin(const GraphicsSpan<float>& xyz, GraphicsLengthUnit unit)
{
    std::array<double, 3> origin{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
    for (std::size_t base = 0; base + 2U < xyz.size(); base += 3U) {
        if (!std::isfinite(xyz[base]) || !std::isfinite(xyz[base + 1U]) || !std::isfinite(xyz[base + 2U])) continue;
        for (std::size_t axis = 0; axis < 3U; ++axis)
            origin[axis] = convertGraphicsLength(xyz[base + axis], unit, GraphicsLengthUnit::Millimeter);
        break;
    }
    return origin;
}

// Coloring and direct vertex inspection resolve the same original span.
// A primary mesh scalar takes precedence over named fields for Scalar.
struct GeometryScalarSelection
{
    const GraphicsSpan<float>* values = nullptr;
    const ScalarField* named = nullptr;
};

GeometryScalarSelection geometryScalars(const GeometryVertexSource& geometry, ScalarFieldSource source)
{
    const auto count = geometry.xyz.size() / 3U;
    if (source == ScalarFieldSource::Height) return {};
    if (source == ScalarFieldSource::Scalar && !geometry.scalar.empty() && geometry.scalar.size() == count)
        return {&geometry.scalar, nullptr};
    const char* name = source == ScalarFieldSource::Intensity ? "Intensity"
        : source == ScalarFieldSource::Confidence ? "Confidence" : nullptr;
    for (const auto& field : geometry.scalarFields)
        if ((!name || field.name == name) && field.isValidFor(count)) return {&field.values, &field};
    return {};
}

// The range channel that `source` shows on organized geometry. An organized
// cloud has no active field, so Scalar is its first channel; a surface has none.
std::optional<ScalarFieldSource> rangeChannel(const OrganizedSource& source, ScalarFieldSource wanted)
{
    const bool intensity = rangeFrameHasChannel(*source.range, RangeFrameChannel::Intensity);
    const bool confidence = rangeFrameHasChannel(*source.range, RangeFrameChannel::Confidence);
    if (wanted == ScalarFieldSource::Scalar && std::holds_alternative<OrganizedSource::RowStarts>(source.identity))
        wanted = intensity ? ScalarFieldSource::Intensity : ScalarFieldSource::Confidence;
    if (wanted == ScalarFieldSource::Intensity && intensity) return wanted;
    if (wanted == ScalarFieldSource::Confidence && confidence) return wanted;
    return std::nullopt;
}

bool isScalarImage(const DrawPayload& payload)
{
    return payload.source && std::holds_alternative<ScalarImageSource>(*payload.source);
}

// Whether the payload has values for `source`. The value of a scalar image is its height.
bool hasScalarSource(const DrawPayload& payload, ScalarFieldSource source)
{
    if (!payload.source) return false;
    if (const auto* geometry = std::get_if<GeometryVertexSource>(&*payload.source))
        return geometryScalars(*geometry, source).values != nullptr;
    if (const auto* organized = std::get_if<OrganizedSource>(&*payload.source))
        return rangeChannel(*organized, source).has_value();
    return true;
}

ResolvedColorSource resolvedColorSource(const DrawPayload& payload, const ColorMappingSettings& settings)
{
    return resolveColorSource(settings, payload.hasRgb, hasScalarSource(payload, settings.scalarSource), true);
}

// The channel that has to be packed for `settings`, if any.
std::optional<ScalarFieldSource> packedScalarSource(const DrawPayload& payload, const ColorMappingSettings& settings)
{
    if (isScalarImage(payload) || resolvedColorSource(payload, settings) != ResolvedColorSource::Scalar)
        return std::nullopt;
    return settings.scalarSource;
}

// Columns and rows of samples that are asked for in ascending order. A division for each sample would be slower.
class AscendingSamples
{
public:
    explicit AscendingSamples(int width) : m_width(static_cast<std::size_t>(width)) {}

    void moveTo(std::size_t sample)
    {
        while (sample - m_rowStart >= m_width) { m_rowStart += m_width; ++m_row; }
        m_column = static_cast<int>(sample - m_rowStart);
    }
    int column() const { return m_column; }
    int row() const { return m_row; }

private:
    std::size_t m_width;
    std::size_t m_rowStart = 0;
    int m_column = 0;
    int m_row = 0;
};

// The samples of an organized cloud in the order of its points, from the first one.
template<class Positions>
class CloudSamples
{
public:
    CloudSamples(const GraphicsRangeReader& range, const Positions& positions)
        : m_positions(positions), m_width(range.width()), m_height(range.height()) {}

    // The position of the next point. Its sample is at column() and row() then. No position after the last one.
    GraphicsRangePosition next()
    {
        for (;;) {
            if (++m_column == m_width) { m_column = 0; ++m_row; }
            if (m_row >= m_height) return {};
            const auto position = m_positions(m_column, m_row);
            if (position) return position;
        }
    }
    int column() const { return m_column; }
    int row() const { return m_row; }
    std::size_t sample() const
    {
        return static_cast<std::size_t>(m_row) * static_cast<std::size_t>(m_width) + static_cast<std::size_t>(m_column);
    }

private:
    Positions m_positions;
    int m_width;
    int m_height;
    int m_column = -1;
    int m_row = 0;
};

// Calls `fill` with a function that returns the value of each vertex. These are
// functions of their own because MSVC 14.44 fails on generic lambdas in each other.
template<class Values, class Fill>
bool fillSurfaceScalars(const GraphicsRangeReader& range, const std::vector<std::size_t>& validIndices,
                        const Values& values, const Fill& fill)
{
    AscendingSamples samples(range.width());
    return fill([&](std::size_t vertex) {
        samples.moveTo(validIndices[vertex]);
        return static_cast<float>(values(samples.column(), samples.row()));
    });
}

template<class Values, class Fill>
bool fillCloudScalars(const GraphicsRangeReader& range, const Values& values, const Fill& fill)
{
    bool complete = false;
    range.visitPositions([&](const auto& positions) {
        CloudSamples samples(range, positions);
        complete = fill([&](std::size_t) {
            return samples.next() ? static_cast<float>(values(samples.column(), samples.row()))
                                  : std::numeric_limits<float>::quiet_NaN();
        });
    });
    return complete;
}

// No value when cancelled. The payload must have values for `source`.
std::optional<ScalarChannel> packScalars(const DrawPayload& payload, ScalarFieldSource source,
                                         const std::atomic<bool>* cancelled)
{
    ScalarChannel channel;
    channel.source = source;
    channel.values.resize(payload.vertices.size());
    double minimum = std::numeric_limits<double>::infinity(), maximum = -minimum;
    const auto fill = [&](auto valueAt) {
        for (std::size_t i = 0; i < channel.values.size(); ++i) {
            if ((i & 65535U) == 0 && isStopped(cancelled)) return false;
            const float value = valueAt(i);
            if (std::isfinite(value)) {
                minimum = std::min(minimum, double(value));
                maximum = std::max(maximum, double(value));
            }
            channel.values[i] = std::isnan(value) ? invalidScalar : std::clamp(value, -maximumScalar, maximumScalar);
        }
        return true;
    };
    bool complete = false;
    if (const auto* geometry = std::get_if<GeometryVertexSource>(&*payload.source)) {
        const auto& values = *geometryScalars(*geometry, source).values;
        complete = fill([&](std::size_t vertex) { return values[vertex]; });
    } else {
        const auto& organized = std::get<OrganizedSource>(*payload.source);
        const GraphicsRangeReader range(organized.range);
        const auto field = rangeChannel(organized, source) == ScalarFieldSource::Intensity
            ? RangeFrameChannel::Intensity : RangeFrameChannel::Confidence;
        const auto* topology = std::get_if<OrganizedSource::SurfaceTopology>(&organized.identity);
        range.field(field).visitAs<float, std::uint16_t>([&](const auto& values) {
            complete = topology ? fillSurfaceScalars(range, (*topology)->validIndices, values, fill)
                                : fillCloudScalars(range, values, fill);
        });
    }
    if (!complete) return std::nullopt;
    if (minimum <= maximum) {
        channel.hasRange = true;
        channel.minimum = minimum;
        channel.maximum = maximum;
    }
    return channel;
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
        points.xyz, points.rgb, {}, points.scalarFields, points.coordinateUnit, revision, origin};
    return out;
}

namespace
{
// Vertices of an even grid use the exact grid displacement from the origin
// sample before narrowing to float, instead of subtracting absolute rounded XY.
class OrganizedPacking
{
public:
    OrganizedPacking(const GraphicsRangeReader& range, std::size_t originSample)
        : m_range(range), m_column(static_cast<int>(originSample % static_cast<std::size_t>(range.width())))
        , m_row(static_cast<int>(originSample / static_cast<std::size_t>(range.width()))) {}

    Vec3 operator()(const GraphicsRangePosition& position, int column, int row) const
    {
        if (!m_range.hasEvenXY()) return {position.x, position.y, position.height};
        const auto step = m_range.stepXY(column - m_column, row - m_row, GraphicsLengthUnit::Millimeter);
        return {step.x, step.y, position.height};
    }

private:
    const GraphicsRangeReader& m_range;
    int m_column;
    int m_row;
};

// What packed positions are relative to: the displacement of an even grid already is.
std::array<double, 3> organizedPackingOrigin(const GraphicsRangeReader& range, const std::array<double, 3>& renderOrigin)
{
    return range.hasEvenXY() ? std::array<double, 3>{0.0, 0.0, renderOrigin[2]} : renderOrigin;
}

std::optional<DrawPayload> packOrganizedPoints(OrganizedSource source,
    const GraphicsSpan<std::uint8_t>* compactColors, const std::atomic<bool>* cancelled)
{
    using namespace GraphicsRangeGeometry::detail;
    const auto* rows = std::get_if<OrganizedSource::RowStarts>(&source.identity);
    if (!source.range || source.revision == 0 || !rows || rows->empty())
        return std::nullopt;
    const auto count = rows->back();
    if (!hasPointRowStarts(*source.range, *rows, count))
        return std::nullopt;
    const GraphicsRangeReader range(source.range);
    if (!range.hasPhysicalXY()) return std::nullopt;
    // Original row-order samples supply both the position and RGB. Compact
    // coordinates and scalar arrays are unnecessary for the renderer.
    const bool hasRgb = compactColors ? !compactColors->empty() : bool(range.color());
    std::optional<DrawPayload> result;
    range.visitPositions([&](const auto& positions) {
        CloudSamples samples(range, positions);
        const auto first = samples.next();
        if (!first) return;
        source.renderOrigin = first.xyz();
        source.renderOriginSample = samples.sample();
        if (!validOrigin(source.renderOrigin)) return;
        const OrganizedPacking pack(range, source.renderOriginSample);
        result = packVertices(count, [&](std::size_t point) {
            const auto position = point == 0 ? first : samples.next();
            return pack(position, samples.column(), samples.row());
        }, hasRgb, [&](std::size_t point) {
            return compactColors ? colorBytes(*compactColors, point)
                : range.color().at(samples.column(), samples.row());
        }, organizedPackingOrigin(range, source.renderOrigin), InvalidPosition::Refuse, cancelled);
    });
    if (!result) return std::nullopt;
    result->source = std::move(source);
    return result;
}
}

std::optional<DrawPayload> makeDrawPayload(const PointCloudData& points, OrganizedSource source,
    const std::atomic<bool>* cancelled)
{
    const auto* rows = std::get_if<OrganizedSource::RowStarts>(&source.identity);
    if (!points.isValid() || !rows || rows->empty() || rows->back() != points.xyz.size() / 3U)
        return std::nullopt;
    return packOrganizedPoints(std::move(source), &points.rgb, cancelled);
}

std::optional<DrawPayload> makeDrawPayload(OrganizedSource source, const std::atomic<bool>* cancelled)
{
    return packOrganizedPoints(std::move(source), nullptr, cancelled);
}

std::optional<DrawPayload> makeDrawPayload(const SurfaceMeshData& mesh, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    if (!mesh.isValid() || mesh.triangles.size() > kMaximumDrawIndices)
        return std::nullopt;
    const auto origin = revision ? geometryOrigin(mesh.xyz, mesh.coordinateUnit) : std::array<double, 3>{};
    if (!validOrigin(origin)) return std::nullopt;
    auto out = packVertexSpan(mesh.xyz, mesh.rgb, mesh.coordinateUnit, origin, cancelled);
    if (!out) return std::nullopt;
    out->indices.reserve(mesh.triangles.size());
    for (std::size_t i = 0; i < mesh.triangles.size(); i += 3U) {
        // A triangle needs three valid corners.
        const auto valid = [&](std::size_t corner) { return out->vertices[mesh.triangles[i + corner]].color[3] != 0; };
        if (!valid(0) || !valid(1) || !valid(2)) continue;
        for (std::size_t corner = 0; corner < 3U; ++corner) out->indices.push_back(mesh.triangles[i + corner]);
    }
    if (out->indices.empty()) return std::nullopt;
    if (revision) out->source = GeometryVertexSource{
        mesh.xyz, mesh.rgb, mesh.scalars, mesh.scalarFields, mesh.coordinateUnit, revision, origin};
    if (!accumulateSurfaceNormals(*out, cancelled)) return std::nullopt;
    return out;
}

namespace
{
std::optional<DrawPayload> packOrganizedSurface(
    OrganizedSource::SurfaceTopology topology, GraphicsRangeHandle range,
    std::uint64_t revision, const std::vector<std::uint8_t>* compactColors,
    const std::atomic<bool>* cancelled)
{
    if (!range || !range->canDeriveSurface() || !topology || !revision
        || range->width != topology->width || range->height != topology->height
        || topology->validIndices.empty())
        return std::nullopt;
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    if (stopped()) return std::nullopt;
    const auto count = topology->validIndices.size();
    if (topology->pointIds.size() != static_cast<std::size_t>(range->width) * static_cast<std::size_t>(range->height))
        return std::nullopt;
    for (std::size_t i = 0; i < count; ++i) {
        if ((i & 65535U) == 0 && stopped()) return std::nullopt;
        const auto sample = topology->validIndices[i];
        if (sample >= topology->pointIds.size() || (i != 0 && sample <= topology->validIndices[i - 1U])
            || topology->pointIds[sample] < 0 || static_cast<std::size_t>(topology->pointIds[sample]) != i)
            return std::nullopt;
    }
    const auto first = topology->validIndices.front();
    const GraphicsRangeReader reader(range);
    const auto width = static_cast<std::size_t>(range->width);
    const auto origin = reader.position(static_cast<int>(first % width), static_cast<int>(first / width));
    if (!origin || !validOrigin(origin.xyz())) return std::nullopt;
    // The production path reads RGB from the same source sample as position.
    // Explicitly materialized geometry can still supply its compact colors.
    if (compactColors && !compactColors->empty() && compactColors->size() != count * 3U)
        return std::nullopt;
    const bool hasRgb = compactColors ? !compactColors->empty()
        : bool(reader.color());
    std::optional<DrawPayload> out;
    const OrganizedPacking pack(reader, first);
    reader.visitPositions([&](const auto& positions) {
        AscendingSamples samples(range->width);
        out = packVertices(count, [&](std::size_t point) {
            samples.moveTo(topology->validIndices[point]);
            return pack(positions(samples.column(), samples.row()), samples.column(), samples.row());
        }, hasRgb, [&](std::size_t point) {
            return compactColors ? colorBytes(*compactColors, point)
                : reader.color().at(samples.column(), samples.row());
        }, organizedPackingOrigin(reader, origin.xyz()), InvalidPosition::Refuse, cancelled);
    });
    if (!out) return std::nullopt;
    const bool haveTriangles = std::visit([&](const auto& cells) {
        const auto& indices = cells.connectivity;
        if (indices.empty() || indices.size() % 3U
            || indices.size() > kMaximumDrawIndices)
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

    out->source = OrganizedSource{std::move(range), std::move(topology), revision, origin.xyz(), {}, first};
    if (!accumulateSurfaceNormals(*out, cancelled)) return std::nullopt;
    return out;
}
}

std::optional<DrawPayload> makeDrawPayload(const NativeRangeSurface& prepared,
    GraphicsRangeHandle range, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    if (!prepared.topology || prepared.topology->validIndices.size() != prepared.xyz.size() / 3U)
        return std::nullopt;
    return packOrganizedSurface(prepared.topology, std::move(range), revision, &prepared.rgb, cancelled);
}

std::optional<DrawPayload> makeDrawPayload(OrganizedSource::SurfaceTopology topology,
    GraphicsRangeHandle range, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    return packOrganizedSurface(std::move(topology), std::move(range), revision, nullptr, cancelled);
}

std::optional<DrawPayload> makeScalarImagePayload(GraphicsImage image, std::uint64_t revision,
    const std::atomic<bool>* cancelled)
{
    const auto stopped = [cancelled] {
        return cancelled && cancelled->load(std::memory_order_relaxed);
    };
    auto topology = GraphicsGeometryDetail::prepareScalarImageSurface(image, cancelled);
    if (!revision || !topology || topology->samples.empty()
        || topology->samples.size() > kMaximumDrawVertices)
        return std::nullopt;

    const auto first = topology->pixel(image, 0);
    if (!first) return std::nullopt;
    const std::array<double,3> origin{0.0, 0.0, first->value};
    DrawPayload out;
    out.vertices.resize(topology->samples.size());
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
    std::size_t triangleCount = 0;
    topology->visitTriangles([&](auto, auto, auto) { ++triangleCount; });
    if (!triangleCount || triangleCount > kMaximumDrawIndices / 3U)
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

bool selectScalars(DrawPayload& payload, const ColorMappingSettings& settings, const std::atomic<bool>* cancelled)
{
    const auto wanted = packedScalarSource(payload, settings);
    if (!wanted || (payload.scalars && payload.scalars->source == *wanted)) return true;
    payload.scalars = packScalars(payload, *wanted, cancelled);
    return payload.scalars.has_value();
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

void DrawCore::setSurfaceOptions(const SurfaceRenderOptions& options)
{
    const bool colorsChanged = !(static_cast<const ColorMappingSettings&>(options) == m_surfaceOptions);
    m_surfaceOptions = options;
    if (colorsChanged) changeColorSettings(true);
}

void DrawCore::setPointCloudOptions(const PointCloudRenderOptions& options)
{
    const bool colorsChanged = !(static_cast<const ColorMappingSettings&>(options) == m_cloudOptions);
    m_cloudOptions = options;
    if (colorsChanged) changeColorSettings(false);
}

const ColorMappingSettings& DrawCore::colorSettings(const Scene& scene) const
{
    if (scene.indexed()) return m_surfaceOptions;
    return m_cloudOptions;
}

void DrawCore::changeColorSettings(const bool surface)
{
    (surface ? m_surfacePins : m_cloudPins).clear();
    // The newest scene first: it pins the range of the first frame.
    for (auto* scene : {&m_waiting, &m_upload, &m_shown})
        if (*scene && (*scene)->indexed() == surface) applyColorSettings(**scene);
}

void DrawCore::applyColorSettings(Scene& scene)
{
    const auto& settings = colorSettings(scene);
    const auto wanted = packedScalarSource(*scene.payload, settings);
    if (wanted && (!scene.scalars || scene.scalars->source != *wanted)) {
        // Only after a change of the settings; a worker packs the scalars of new frames.
        scene.scalars.reset();
        scene.scalarValues.reset();
        scene.uploadedBytes = std::min(scene.uploadedBytes, scene.geometryBytes());
        try {
            scene.scalars = packScalars(*scene.payload, *wanted, nullptr);
        } catch (const std::bad_alloc&) {
            // The geometry stays visible in the color of unavailable data.
        }
    }
    if (settings.scalarRangeMode != ScalarRangeMode::FirstFrame) return;
    const auto color = resolveColor(scene);
    if (color.hasRange)
        (scene.indexed() ? m_surfacePins : m_cloudPins).try_emplace(color.key, RainbowRange{color.minimum, color.maximum});
}

DrawCore::ResolvedColor DrawCore::resolveColor(const Scene& scene) const
{
    const auto& settings = colorSettings(scene);
    const auto& payload = *scene.payload;
    ResolvedColor color;
    color.source = resolvedColorSource(payload, settings);
    if (color.source == ResolvedColorSource::Scalar && !isScalarImage(payload)
        && (!scene.scalars || scene.scalars->source != settings.scalarSource))
        color.source = ResolvedColorSource::Unavailable;
    if (color.source == ResolvedColorSource::Rgb || color.source == ResolvedColorSource::Unavailable) return color;

    if (color.source == ResolvedColorSource::Scalar) {
        color.key = isScalarImage(payload) ? RainbowRangeKey::Scalar : rainbowRangeKeyFor(settings.scalarSource);
    }
    if (color.source == ResolvedColorSource::Scalar && !isScalarImage(payload)) {
        color.hasRange = scene.scalars->hasRange;
        if (color.hasRange) {
            color.minimum = scene.scalars->minimum;
            color.maximum = scene.scalars->maximum;
        }
    } else {
        const double origin = renderOrigin(payload)[2];
        color.hasRange = true;
        color.minimum = origin + payload.boundsMinimum[2];
        color.maximum = origin + payload.boundsMaximum[2];
    }
    const auto& pins = scene.indexed() ? m_surfacePins : m_cloudPins;
    if (settings.scalarRangeMode == ScalarRangeMode::Fixed) {
        const auto& fixed = settings.rainbowRanges.at(color.key);
        color.minimum = fixed.minimum;
        color.maximum = fixed.maximum;
    } else if (settings.scalarRangeMode == ScalarRangeMode::FirstFrame) {
        if (const auto pin = pins.find(color.key); pin != pins.end()) {
            color.minimum = pin->second.minimum;
            color.maximum = pin->second.maximum;
        }
    }
    return color;
}

void DrawCore::visitRetained(const std::function<void(const DrawPayload&, const ScalarChannel*)>& visit) const
{
    for (const auto* scene : {&m_shown, &m_upload, &m_waiting})
        if (*scene) visit(*(*scene)->payload, (*scene)->scalars ? &*(*scene)->scalars : nullptr);
}

void DrawCore::setPayload(DrawPayload data)
{
    if (data.vertices.empty()) {
        m_shown.reset();
        m_upload.reset();
        m_waiting.reset();
        m_surfacePins.clear();
        m_cloudPins.clear();
        return;
    }
    Scene scene;
    scene.scalars = std::exchange(data.scalars, std::nullopt);
    scene.payload = std::make_shared<const DrawPayload>(std::move(data));
    scene.camera = m_camera;
    scene.projection = m_screenProjection;
    applyColorSettings(scene);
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

void DrawCore::resetGraphics()
{
    m_mainPipeline = {};
    m_edgePipeline = {};
    m_bindings.reset();
    m_uniforms.reset();
    for (auto* scene : {&m_shown, &m_upload, &m_waiting}) {
        if (!*scene) continue;
        (*scene)->scalarValues.reset();
        (*scene)->indices.reset();
        (*scene)->vertices.reset();
        (*scene)->uploadedBytes = 0;
    }
    m_encoded.reset();
    m_submitted.reset();
    m_rhi = nullptr;
}

bool DrawCore::ensureUniforms()
{
    if (m_bindings) return true;
    // One block for the fill or the points, one for the edges.
    std::unique_ptr<QRhiBuffer> uniforms(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
        quint32(m_rhi->ubufAligned(sizeof(Uniforms))) * 2U));
    if (!uniforms->create()) return false;
    std::unique_ptr<QRhiShaderResourceBindings> bindings(m_rhi->newShaderResourceBindings());
    bindings->setBindings({QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(0,
        QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
        uniforms.get(), sizeof(Uniforms))});
    if (!bindings->create()) return false;
    m_uniforms = std::move(uniforms);
    m_bindings = std::move(bindings);
    return true;
}

bool DrawCore::ensurePipeline(Pipeline& slot, const PipelineKey& key)
{
    if (!ensureUniforms()) return false;
    if (slot.pipeline && slot.key == key) return true;
    const auto vertex = loadShader(":/ge/rhi/rhi3d.vert.qsb");
    const auto fragment = loadShader(key.roundPoints ? ":/ge/rhi/rhi3d_round.frag.qsb" : ":/ge/rhi/rhi3d.frag.qsb");
    if (!vertex.isValid() || !fragment.isValid()) return false;

    std::unique_ptr<QRhiGraphicsPipeline> pipeline(m_rhi->newGraphicsPipeline());
    pipeline->setShaderStages({{QRhiShaderStage::Vertex,vertex},{QRhiShaderStage::Fragment,fragment}});
    QRhiVertexInputLayout layout;
    const auto step = key.pointSprites ? QRhiVertexInputBinding::PerInstance : QRhiVertexInputBinding::PerVertex;
    layout.setBindings({{sizeof(Vertex), step}, {sizeof(float), step}});
    layout.setAttributes({{0,0,QRhiVertexInputAttribute::Float3,offsetof(Vertex,position)},
                          {0,1,QRhiVertexInputAttribute::Float3,offsetof(Vertex,normal)},
                          {0,2,QRhiVertexInputAttribute::UNormByte4,offsetof(Vertex,color)},
                          {1,3,QRhiVertexInputAttribute::Float,0}});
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
    if (key.lines) pipeline->setPolygonMode(QRhiGraphicsPipeline::Line);
    if (key.behindLines) {
        pipeline->setDepthBias(1);
        pipeline->setSlopeScaledDepthBias(1.f);
    }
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
    slot = {key, std::move(pipeline)};
    return true;
}

bool DrawCore::invisible(const Scene& scene) const
{
    return (scene.indexed() ? m_surfaceOptions.opacity : m_cloudOptions.opacity) == 0.0;
}

bool DrawCore::ensureBuffers(Scene& scene)
{
    const auto ensure = [this](std::unique_ptr<QRhiBuffer>& buffer, QRhiBuffer::UsageFlag usage, std::size_t bytes) {
        if (buffer || bytes == 0) return true;
        if (bytes > (std::numeric_limits<quint32>::max)()) return false;
        std::unique_ptr<QRhiBuffer> created(m_rhi->newBuffer(QRhiBuffer::Immutable, usage, quint32(bytes)));
        if (!created->create()) return false;
        buffer = std::move(created);
        return true;
    };
    return ensure(scene.vertices, QRhiBuffer::VertexBuffer, scene.vertexBytes())
        && ensure(scene.indices, QRhiBuffer::IndexBuffer, scene.geometryBytes() - scene.vertexBytes())
        && ensure(scene.scalarValues, QRhiBuffer::VertexBuffer, scene.bytes() - scene.geometryBytes());
}

void DrawCore::uploadNextPiece(Scene& scene, QRhiResourceUpdateBatch& updates, const std::size_t limit)
{
    struct Part { QRhiBuffer* buffer; const void* data; std::size_t begin, end; };
    const std::array<Part, 3> parts{{
        {scene.vertices.get(), scene.payload->vertices.data(), 0U, scene.vertexBytes()},
        {scene.indices.get(), scene.payload->indices.data(), scene.vertexBytes(), scene.geometryBytes()},
        {scene.scalarValues.get(), scene.scalars ? scene.scalars->values.data() : nullptr,
         scene.geometryBytes(), scene.bytes()}}};
    const auto end = scene.uploadedBytes + std::min(limit, scene.bytes() - scene.uploadedBytes);
    for (const auto& part : parts) {
        if (scene.uploadedBytes >= end) return;
        if (scene.uploadedBytes >= part.end) continue;
        const auto offset = scene.uploadedBytes - part.begin;
        const auto size = std::min(end, part.end) - scene.uploadedBytes;
        updates.uploadStaticBuffer(part.buffer, quint32(offset), quint32(size),
                                   static_cast<const char*>(part.data) + offset);
        scene.uploadedBytes += size;
    }
}

namespace
{
// Color part of the uniforms. The limits are absolute. Scalars are stored as they are; heights relative to originZ.
void setColor(Uniforms& uniforms, ResolvedColorSource source, double minimum, double maximum, double originZ,
              bool heightIsScalar)
{
    std::copy(kInvalidDataColor.begin(), kInvalidDataColor.end(), uniforms.solidColor);
    uniforms.range[3] = maximumScalar;
    if (source == ResolvedColorSource::Rgb || source == ResolvedColorSource::Unavailable) {
        uniforms.style[0] = float(source == ResolvedColorSource::Rgb ? ShaderColor::Vertex : ShaderColor::Solid);
        return;
    }
    const bool height = source == ResolvedColorSource::Height || heightIsScalar;
    uniforms.style[0] = float(height ? ShaderColor::Height : ShaderColor::Scalar);
    // The rule of the 2D view: an empty or reversed range is one unit wide.
    const double extent = maximum > minimum ? maximum - minimum : 1.0;
    const double low = height ? minimum - originZ : minimum;
    // Scale by a power of two, which is exact, so that neither the values nor
    // the inverse leave Float32 for a range of any size.
    const double largest = std::max({std::abs(low), std::abs(low + extent), (std::numeric_limits<double>::min)()});
    const double scale = std::ldexp(1.0, std::clamp(-std::ilogb(largest), -126, 126));
    const double scaledLow = low * scale;
    const float high = static_cast<float>(scaledLow);
    const double inverseExtent = 1.0 / (extent * scale);
    uniforms.range[0] = float(scale);
    uniforms.range[1] = high;
    // Float32 cannot hold the minimum of a narrow range far from zero. The shader
    // subtracts the rounded minimum first, which is exact for a value near it, and
    // then this rest, already divided by the extent.
    uniforms.rangeLow[0] = static_cast<float>((scaledLow - double(high)) * inverseExtent);
    uniforms.range[2] = float(std::min(inverseExtent, double((std::numeric_limits<float>::max)())));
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
    // New scalars for geometry that is already on screen follow at once.
    const bool recolored = m_shown && m_shown->vertices && m_shown->uploadedBytes < m_shown->bytes()
        && m_shown->uploadedBytes >= m_shown->geometryBytes();
    if (m_shown && !recolored && m_shown->uploadedBytes < m_shown->bytes()) {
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
        return std::max(1,qRound(double(qRound(m_cloudOptions.pointSize)) * pixels / logical));
    };
    const QSize pointSize = indexed ? QSize(1,1) : QSize(rasterWidth(size.width(),logicalSize.width()),
                                                        rasterWidth(size.height(),logicalSize.height()));
    // Keep the hardware point fast path for the default single pixel and for
    // small HiDPI squares on devices that support the existing point shader.
    const int width = pointSize.width();
    const bool nativePoint = width == pointSize.height() && (width == 1
        || (width <= 3 && rhi.isFeatureSupported(QRhi::VertexShaderPointSize)));
    const bool roundPoints = !indexed && m_cloudOptions.renderPointsAsSpheres;
    const bool pointSprites = !indexed && (!nativePoint || roundPoints);
    const bool lines = indexed && rhi.isFeatureSupported(QRhi::NonFillPolygonMode);
    const bool wireframe = lines && m_surfaceOptions.wireframe;
    const bool edges = lines && m_surfaceOptions.showEdges && !wireframe;
    const float opacity = float(indexed ? m_surfaceOptions.opacity : m_cloudOptions.opacity);
    PipelineKey key;
    key.renderPass = target.renderPassDescriptor();
    key.samples = target.sampleCount();
    key.indexed = indexed;
    key.pointSprites = pointSprites;
    key.roundPoints = roundPoints;
    key.cullBackfaces = indexed && m_surfaceOptions.backfaceCulling;
    key.reflected = key.cullBackfaces && scene.projection.reflected;
    key.translucent = opacity < 1.f;
    key.lines = wireframe;
    key.behindLines = edges;
    PipelineKey edgeKey = key;
    edgeKey.lines = true;
    edgeKey.behindLines = false;
    if (!scene.camera || (pointSprites && !rhi.isFeatureSupported(QRhi::Instancing))
        || !ensurePipeline(m_mainPipeline, key) || (edges && !ensurePipeline(m_edgePipeline, edgeKey))) return false;
    const auto& camera = *scene.camera;
    const auto& payload = scene.payload;
    const auto origin = renderOrigin(*payload);
    const auto eye = vec3(camera.position) - vec3(origin);
    const auto targetPoint = vec3(camera.focalPoint) - vec3(origin);

    if ((m_upload && !ensureBuffers(*m_upload)) || (recolored && !ensureBuffers(*m_shown))) return false;

    auto* updates = rhi.nextResourceUpdateBatch();
    if (m_upload) uploadNextPiece(*m_upload, *updates);
    if (recolored) uploadNextPiece(*m_shown, *updates, m_shown->bytes());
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
    uniforms.point[2] = pointSprites ? 1.f : float(width);
    uniforms.point[3] = rhi.isYUpInNDC() ? 1.f : -1.f;
    if (pointSprites) {
        uniforms.point[0] = float(pointSize.width()) / size.width();
        uniforms.point[1] = float(pointSize.height()) / size.height();
    }
    const auto color = resolveColor(scene);
    setColor(uniforms, color.source, color.minimum, color.maximum, origin[2],
             color.source == ResolvedColorSource::Scalar && isScalarImage(*payload));
    auto light = ShaderLight::None;
    if (!indexed) light = m_cloudOptions.lighting ? ShaderLight::Point : ShaderLight::None;
    else if (m_surfaceOptions.shadingMode == SurfaceShadingMode::Gouraud) light = ShaderLight::PerVertex;
    // A line has no screen area to take a face normal from.
    else if (m_surfaceOptions.shadingMode == SurfaceShadingMode::Flat && !wireframe) light = ShaderLight::Face;
    else light = ShaderLight::Smooth;
    uniforms.style[1] = float(light);
    uniforms.style[2] = opacity;
    updates->updateDynamicBuffer(m_uniforms.get(),0,sizeof(uniforms),&uniforms);
    const auto edgeOffset = quint32(rhi.ubufAligned(sizeof(Uniforms)));
    if (edges) {
        auto edge = uniforms;
        edge.style[0] = float(ShaderColor::Solid);
        edge.style[1] = float(ShaderLight::None);
        std::copy(m_surfaceOptions.edgeColor.begin(), m_surfaceOptions.edgeColor.end(), edge.solidColor);
        updates->updateDynamicBuffer(m_uniforms.get(),edgeOffset,sizeof(edge),&edge);
    }
    // Without scalars the shader does not read them, but the input needs a
    // buffer with a value per vertex; the vertices are always large enough.
    const auto vertexInputs = [](const Scene& input) {
        return std::array<QRhiCommandBuffer::VertexInput, 2>{{{input.vertices.get(), 0U},
            {input.scalarValues ? input.scalarValues.get() : input.vertices.get(), 0U}}};
    };

    commands.beginPass(&target,clearColor,{1.f,0},updates);
    commands.setGraphicsPipeline(m_mainPipeline.pipeline.get());
    commands.setViewport(QRhiViewport(0,0,float(size.width()),float(size.height())));
    const QRhiCommandBuffer::DynamicOffset mainBlock(0, 0U);
    commands.setShaderResources(nullptr, 1, &mainBlock);
    if (m_upload && !completes) {
        // QRhi on Metal writes a static buffer only when it is bound. Without
        // this, every piece would be written in the frame that first draws it.
        const auto pending = vertexInputs(*m_upload);
        commands.setVertexInput(0,2,pending.data(),m_upload->indices.get(),0,QRhiCommandBuffer::IndexUInt32);
    }
    if (!drawn) {
        commands.endPass();
        m_encoded.reset();
        return true;
    }
    const auto inputs = vertexInputs(scene);
    if (indexed) {
        commands.setVertexInput(0,2,inputs.data(),scene.indices.get(),0,QRhiCommandBuffer::IndexUInt32);
        commands.drawIndexed(quint32(payload->indices.size()));
        if (edges) {
            commands.setGraphicsPipeline(m_edgePipeline.pipeline.get());
            commands.setViewport(QRhiViewport(0,0,float(size.width()),float(size.height())));
            const QRhiCommandBuffer::DynamicOffset edgeBlock(0, edgeOffset);
            commands.setShaderResources(nullptr, 1, &edgeBlock);
            commands.setVertexInput(0,2,inputs.data(),scene.indices.get(),0,QRhiCommandBuffer::IndexUInt32);
            commands.drawIndexed(quint32(payload->indices.size()));
        }
    } else {
        commands.setVertexInput(0,2,inputs.data());
        const auto count = quint32(payload->vertices.size());
        if (pointSprites) commands.draw(4,count);
        else commands.draw(count);
    }
    commands.endPass();
    if (payload->source)
        m_encoded = InspectableDraw{payload, cameraProjection, size, pointSize, roundPoints,
                                  m_surfaceOptions.backfaceCulling, wireframe,
                                  color.source == ResolvedColorSource::Scalar && scene.scalars
                                      ? std::optional<ScalarFieldSource>{scene.scalars->source} : std::nullopt};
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
        // The organized draw packs exactly these original calibrated values
        // relative to the same origin. No inverse row scan or second ID map.
        const GraphicsRangeReader reader(source.range);
        const GraphicsRangePosition position{range->position[0], range->position[1], range->position[2]};
        const auto packed = OrganizedPacking(reader, source.renderOriginSample)(position, range->anchor.column, range->anchor.row);
        local = relative({packed.x, packed.y, packed.z}, organizedPackingOrigin(reader, source.renderOrigin));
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
std::optional<PickedRangeSample> readRangePick(const OrganizedSource& source, const GraphicsRangeReader& reader,
                                               std::size_t sample)
{
    const auto& range = *source.range;
    const int column = static_cast<int>(sample % static_cast<std::size_t>(range.width));
    const int row = static_cast<int>(sample / static_cast<std::size_t>(range.width));
    const auto position = reader.position(column, row);
    if (!position) return std::nullopt;
    PickedRangeSample result{source.revision, sample, position.xyz(), !reader.hasPhysicalXY(), range.lengthUnit,
        *reader.field(RangeFrameChannel::Range).value(column, row), range.z.scale != 1.0 || range.z.offset != 0.0,
        reader.value(RangeFrameChannel::Intensity, column, row, range.lengthUnit),
        reader.value(RangeFrameChannel::Confidence, column, row, range.lengthUnit), std::nullopt,
        {source.inspectionResource, column, row}};
    if (const GraphicsColorBytes color = reader.color() ? reader.color().at(column, row) : GraphicsColorBytes{})
        result.rgb = std::array<std::uint8_t, 3>{color.red, color.green, color.blue};
    return result;
}
}

RangePickUpdate DrawCore::followRangePick(const RangePickAnchor& anchor) const
{
    if (!m_submitted || anchor.resource.isEmpty()) return {};
    const auto* source = std::get_if<OrganizedSource>(&*m_submitted->payload->source);
    if (!source || source->inspectionResource != anchor.resource) return {};
    const GraphicsRangeReader range(source->range);
    if (anchor.column < 0 || anchor.row < 0 || anchor.column >= range.width() || anchor.row >= range.height())
        return {true, std::nullopt};
    const auto sample = static_cast<std::size_t>(anchor.row) * range.width() + anchor.column;
    // This is a source identity lookup, not a second screen-space hit test.
    // Surface sample IDs are sorted; the cloud uses its geometry predicate.
    const auto* surface = std::get_if<OrganizedSource::SurfaceTopology>(&source->identity);
    const bool rendered = surface
        ? std::binary_search((*surface)->validIndices.begin(), (*surface)->validIndices.end(), sample)
        : static_cast<bool>(range.position(anchor.column, anchor.row));
    return {true, rendered ? readRangePick(*source, range, sample) : std::nullopt};
}

bool DrawCore::updatePointScalar(PickedGeometryVertex& pick) const
{
    if (!m_submitted) return false;
    const auto* source = std::get_if<GeometryVertexSource>(&*m_submitted->payload->source);
    if (!source || source->revision != pick.revision || pick.vertex >= source->xyz.size() / 3U) return false;

    QString name;
    std::optional<float> value;
    if (!source->scalar.empty()) value = source->scalar[pick.vertex];
    std::optional<float> legacy;
    if (m_submitted->scalarSource) {
        const auto selected = geometryScalars(*source, *m_submitted->scalarSource);
        if (selected.named) {
            const float original = (*selected.values)[pick.vertex];
            if (!std::isnan(original)) {
                legacy = value; // Keep the independent primary S alongside a named measurement.
                name = QString::fromStdString(selected.named->name);
                value = original;
            }
        }
    }
    // Repeated missing measurements have the same readout even though NaN is
    // not numerically equal to itself. Presence and every actual value remain distinct.
    const auto sameReadoutValue = [](const std::optional<float>& a, const std::optional<float>& b) {
        return a == b || (a && b && std::isnan(*a) && std::isnan(*b));
    };
    if (name == pick.scalarName && sameReadoutValue(value, pick.scalar)
        && sameReadoutValue(legacy, pick.legacyScalar)) return false;
    pick.scalarName = std::move(name);
    pick.scalar = value;
    pick.legacyScalar = legacy;
    return true;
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
        return draw.wireframe
            ? pickWireframeVertex(payload, draw.projection, draw.pixels, x, y, draw.cullBackfaces)
            : pickVisibleSurfaceVertex(payload, draw.projection, draw.pixels, x, y, draw.cullBackfaces);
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
                                 : pickVisiblePoint(payload, draw.projection, draw.pixels, x, y, draw.pointSize, draw.roundPoints);
        if (!vertex) return std::nullopt;
        PickedGeometryVertex result{source->revision, *vertex, {},
            source->coordinateUnit, std::nullopt, std::nullopt, {}, std::nullopt};
        const auto first = 3U * (*vertex);
        for (std::size_t axis = 0; axis < 3U; ++axis)
            result.position[axis] = convertGraphicsLength(source->xyz[first + axis],
                source->coordinateUnit, GraphicsLengthUnit::Millimeter);
        updatePointScalar(result);
        if (!source->rgb.empty()) result.rgb = std::array<std::uint8_t, 3>{
            source->rgb[first], source->rgb[first + 1U], source->rgb[first + 2U]};
        return result;
    }
    const auto& source = std::get<OrganizedSource>(*payload.source);
    const GraphicsRangeReader range(source.range);
    std::optional<std::size_t> sample;
    if (const auto* topology = std::get_if<OrganizedSource::SurfaceTopology>(&source.identity)) {
        const auto vertex = pickSurface();
        if (vertex) sample = (*topology)->validIndices[*vertex];
    } else {
        const auto picked = pickVisiblePoint(payload, draw.projection, draw.pixels, x, y, draw.pointSize, draw.roundPoints);
        if (picked)
            sample = GraphicsRangeGeometry::detail::sourceSampleForPoint(
                range, std::get<OrganizedSource::RowStarts>(source.identity), *picked);
    }
    if (!sample) return std::nullopt;

    return readRangePick(source, range, *sample);
}

} // namespace ge::rhi
