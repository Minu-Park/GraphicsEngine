#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/backends/View3DBackend.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "graphics/LengthReadout.h"
#include "graphics/rhi/RhiDrawCore.h"

#include <QApplication>
#include <QImage>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QtTest/QtTest>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN) && QT_CONFIG(vulkan)
#define GE_OFFSCREEN_VULKAN
#include <QVulkanInstance>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <array>
#include <cmath>
#include <memory>
#include <type_traits>
#include <vector>

// Offscreen contract tests for the production RHI DrawCore. Every expected
// screen position, footprint, color relationship and picked source value in
// this file is derived by hand from the fixture geometry below, never from
// the production projection or picking formulas.
namespace
{

constexpr QSize logicalSize{200, 200};

#if defined(Q_OS_MACOS)
constexpr auto requestedBackend = QRhi::Metal;
using BackendInitParams = QRhiMetalInitParams;
#elif defined(Q_OS_WIN)
constexpr auto requestedBackend = QRhi::D3D11;
using BackendInitParams = QRhiD3D11InitParams;
#else
// Without Vulkan support in Qt this test has no backend: create() reports it.
constexpr auto requestedBackend = QRhi::Vulkan;
#if defined(GE_OFFSCREEN_VULKAN)
using BackendInitParams = QRhiVulkanInitParams;
#else
using BackendInitParams = QRhiInitParams;
#endif
#endif

// Reuses the repository gate convention: GRAPHICSENGINE_TEST_REQUIRE_NATIVE
// must be exactly "1" (or unset), and "1" turns a missing device into a
// failure. GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE is the device-specific
// spelling of the same gate for this offscreen test.
int deviceRequirement(QString& invalidReason)
{
    for (const auto* variable : {"GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE",
                                 "GRAPHICSENGINE_TEST_REQUIRE_NATIVE"}) {
        if (!qEnvironmentVariableIsSet(variable) || qEnvironmentVariable(variable).isEmpty())
            continue;
        if (qEnvironmentVariable(variable) != QLatin1String("1")) {
            invalidReason = QStringLiteral("%1 must be exactly \"1\" (or unset); got \"%2\"")
                                .arg(QLatin1String(variable), qEnvironmentVariable(variable));
            return 2;
        }
        return 1;
    }
    return 0;
}

#define GE_REQUIRE_OFFSCREEN_DEVICE(fixture, why)                                      \
    do {                                                                               \
        if (!(fixture)) {                                                              \
            QString invalidReason;                                                     \
            const int requirement = deviceRequirement(invalidReason);                  \
            if (requirement == 2)                                                      \
                QFAIL(qPrintable(invalidReason));                                      \
            else if (requirement == 1)                                                 \
                QFAIL(qPrintable(QStringLiteral("Required RHI device unavailable: %1") \
                                     .arg(why)));                                      \
            else                                                                       \
                QSKIP(qPrintable(why));                                                  \
        }                                                                              \
    } while (false)

// One offscreen QRhi device and render target. The color format, depth type
// and sample count match the product QRhiWidget defaults (RGBA8, a
// DepthStencil buffer, one sample; RhiViewerWidget sets none of them).
// Member order destroys the target objects before the device.
struct OffscreenTarget
{
#if defined(GE_OFFSCREEN_VULKAN)
    QVulkanInstance instance;
#endif
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QRhiTexture> color;
    std::unique_ptr<QRhiRenderBuffer> depth;
    std::unique_ptr<QRhiTextureRenderTarget> target;
    std::unique_ptr<QRhiRenderPassDescriptor> pass;
    QSize pixelSize;

    bool create(const QSize& pixels, QString& why)
    {
        // Without the backend's own parameter type QRhi::create() would read
        // past a plain QRhiInitParams, so never reach it in that case.
        if constexpr (std::is_same_v<BackendInitParams, QRhiInitParams>) {
            why = QStringLiteral("Qt was built without Vulkan support");
            return false;
        }
        BackendInitParams params;
#if defined(GE_OFFSCREEN_VULKAN)
        instance.setExtensions(QRhiVulkanInitParams::preferredInstanceExtensions());
        if (!instance.create()) {
            why = QStringLiteral("QVulkanInstance creation failed (VkResult %1, QPA %2)")
                      .arg(instance.errorCode()).arg(QGuiApplication::platformName());
            return false;
        }
        params.inst = &instance;
#endif
        QRhi::Flags flags;
        // Same variable the Windows RHI lane sets; on D3D11 the
        // PreferSoftwareRenderer flag selects the WARP adapter.
        if (qEnvironmentVariable("QSG_RHI_PREFER_SOFTWARE_RENDERER") == QLatin1String("1"))
            flags |= QRhi::PreferSoftwareRenderer;
        rhi.reset(QRhi::create(requestedBackend, &params, flags));
        if (!rhi) {
            why = QStringLiteral("QRhi::create(%1) failed (QPA %2)")
                      .arg(QLatin1String(QRhi::backendName(requestedBackend)),
                           QGuiApplication::platformName());
            return false;
        }
        if (rhi->backend() != requestedBackend) {
            why = QStringLiteral("QRhi backend %1 does not match requested %2")
                      .arg(QLatin1String(rhi->backendName(rhi->backend())),
                           QLatin1String(QRhi::backendName(requestedBackend)));
            return false;
        }
        pixelSize = pixels;
        color.reset(rhi->newTexture(QRhiTexture::RGBA8, pixels, 1,
                                    QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
        depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, pixels, 1));
        if (!color->create() || !depth->create()) {
            why = QStringLiteral("offscreen %1 texture/depth creation failed")
                      .arg(QLatin1String(QRhi::backendName(requestedBackend)));
            return false;
        }
        target.reset(rhi->newTextureRenderTarget(
            {QRhiColorAttachment(color.get()), depth.get()}));
        pass.reset(target->newCompatibleRenderPassDescriptor());
        target->setRenderPassDescriptor(pass.get());
        if (!target->create()) {
            why = QStringLiteral("offscreen render target creation failed");
            return false;
        }
        static bool logged = false;
        if (!logged) {
            logged = true;
            const auto driver = rhi->driverInfo();
            qInfo() << "GraphicsRhiDrawCoreTests backend" << rhi->backendName(rhi->backend())
                    << "device" << driver.deviceName << "QPA" << QGuiApplication::platformName();
        }
        return true;
    }

    // Draws through the production core and reads the color texture back.
    // With submit=false the frame stays encoded-only, exactly as a host that
    // has not yet acknowledged submission.
    QImage render(ge::rhi::DrawCore& core, const QSize& logical, bool submit, bool& ok)
    {
        ok = false;
        QRhiCommandBuffer* commands = nullptr;
        if (rhi->beginOffscreenFrame(&commands) != QRhi::FrameOpSuccess || !commands) {
            qWarning() << "beginOffscreenFrame failed for" << rhi->backendName(rhi->backend());
            return {};
        }
        const bool drawn = core.draw(*rhi, *target, *commands, logical);
        QRhiReadbackResult result;
        if (drawn) {
            auto* updates = rhi->nextResourceUpdateBatch();
            updates->readBackTexture({color.get()}, &result);
            commands->resourceUpdate(updates);
        }
        rhi->endOffscreenFrame();
        if (!drawn)
            return {};
        if (submit)
            core.didSubmit();
        if (result.pixelSize != pixelSize || result.format != QRhiTexture::RGBA8) {
            qWarning() << "unexpected readback" << result.pixelSize << result.format;
            return {};
        }
        const int rowBytes = pixelSize.width() * 4;
        qsizetype stride = rowBytes;
        if (result.data.size() != qsizetype(pixelSize.height()) * rowBytes) {
            if (pixelSize.height() <= 0 || result.data.size() % pixelSize.height() != 0)
                return {};
            stride = result.data.size() / pixelSize.height();
            if (stride < rowBytes)
                return {};
        }
        ok = true;
        return QImage(reinterpret_cast<const uchar*>(result.data.constData()), pixelSize.width(),
                      pixelSize.height(), stride, QImage::Format_RGBA8888).copy();
    }
};

GraphicsCameraState makeCamera(bool perspective = false, double scale = 10.0)
{
    GraphicsCameraState camera;
    camera.parallelProjection = !perspective;
    camera.parallelScale = scale;
    camera.viewAngle = 30.0;
    camera.position = {0, 0, 30};
    camera.focalPoint = {0, 0, 0};
    camera.viewUp = {0, 1, 0};
    camera.clippingRange = {.1, 200};
    return camera;
}

template<class T>
GraphicsSpan<T> own(GraphicsFrameBuilder& builder, std::vector<T> values)
{
    auto adopted = builder.adopt(std::move(values));
    return adopted ? std::move(adopted).value() : GraphicsSpan<T>{};
}

bool isClearPixel(QRgb pixel, int tolerance = 3)
{
    const auto clear = ge::rhi::clearColor.rgb();
    return std::abs(int(qRed(pixel)) - int(qRed(clear))) <= tolerance
        && std::abs(int(qGreen(pixel)) - int(qGreen(clear))) <= tolerance
        && std::abs(int(qBlue(pixel)) - int(qBlue(clear))) <= tolerance;
}

struct ColorCounts
{
    int red = 0, green = 0, blue = 0, nonClear = 0;
};

ColorCounts countColors(const QImage& image, const QRect& region)
{
    ColorCounts counts;
    for (int y = region.top(); y <= region.bottom(); ++y) {
        for (int x = region.left(); x <= region.right(); ++x) {
            const auto pixel = image.pixel(x, y);
            if (!isClearPixel(pixel, 6))
                ++counts.nonClear;
            if (qRed(pixel) > qBlue(pixel) + 30 && qRed(pixel) > qGreen(pixel) + 30)
                ++counts.red;
            else if (qBlue(pixel) > qRed(pixel) + 30 && qBlue(pixel) > qGreen(pixel) + 30)
                ++counts.blue;
            else if (qGreen(pixel) > qRed(pixel) + 30 && qGreen(pixel) > qBlue(pixel) + 30)
                ++counts.green;
        }
    }
    return counts;
}

QPointF nonClearCentroid(const QImage& image)
{
    double sumX = 0, sumY = 0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (!isClearPixel(image.pixel(x, y), 6)) {
                sumX += x;
                sumY += y;
                ++count;
            }
    if (!count)
        return {-1, -1};
    return {sumX / count, sumY / count};
}

std::optional<ge::rhi::DrawPayload> makePointPayload(
    const std::vector<std::array<float, 3>>& points,
    const std::vector<std::array<std::uint8_t, 3>>& colors, std::uint64_t revision)
{
    GraphicsFrameBuilder builder;
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
    for (std::size_t i = 0; i < points.size(); ++i) {
        xyz.insert(xyz.end(), points[i].begin(), points[i].end());
        rgb.insert(rgb.end(), colors[i].begin(), colors[i].end());
    }
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = own<float>(builder, std::move(xyz));
    cloud.rgb = own<std::uint8_t>(builder, std::move(rgb));
    if (cloud.xyz.empty() || cloud.rgb.empty())
        return std::nullopt;
    return ge::rhi::makeDrawPayload(cloud, revision);
}

// One quad, vertices (-5,-5), (5,-5), (5,5), (-5,5) at z=0. On a 200x200
// logical view with parallelScale 10 the corners land at (50,150), (150,150),
// (150,50) and (50,50); logical (58,58) is inside the v0-v2-v3 triangle and
// nearest to corner v3.
std::optional<ge::rhi::DrawPayload> makeQuadPayload(
    const std::array<std::array<std::uint8_t, 3>, 4>& colors,
    const std::array<float, 4>& scalars, std::uint64_t revision)
{
    GraphicsFrameBuilder builder;
    SurfaceMeshData mesh;
    mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = own<float>(builder, {-5,-5,0, 5,-5,0, 5,5,0, -5,5,0});
    mesh.triangles = own<std::uint32_t>(builder, {0, 1, 2, 0, 2, 3});
    std::vector<std::uint8_t> rgb;
    for (const auto& color : colors)
        rgb.insert(rgb.end(), color.begin(), color.end());
    mesh.rgb = own<std::uint8_t>(builder, std::move(rgb));
    mesh.scalars = own<float>(builder, std::vector<float>(scalars.begin(), scalars.end()));
    if (mesh.xyz.empty() || mesh.triangles.empty() || mesh.rgb.empty() || mesh.scalars.empty())
        return std::nullopt;
    return ge::rhi::makeDrawPayload(mesh, revision);
}

// The square of makeQuadPayload as a dense grid in one color, large enough to
// need several upload pieces. In the surface, one piece holds both vertices
// and indices.
std::optional<ge::rhi::DrawPayload> makeLargePayload(
    bool surface, const std::array<std::uint8_t, 3>& color, std::uint64_t revision)
{
    const std::uint32_t side = surface ? 1100 : 1300;
    GraphicsFrameBuilder builder;
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
    xyz.reserve(std::size_t{side} * side * 3);
    rgb.reserve(std::size_t{side} * side * 3);
    for (std::uint32_t y = 0; y < side; ++y)
        for (std::uint32_t x = 0; x < side; ++x) {
            xyz.insert(xyz.end(), {-5.f + 10.f * x / (side - 1), -5.f + 10.f * y / (side - 1), 0.f});
            rgb.insert(rgb.end(), color.begin(), color.end());
        }
    if (!surface) {
        PointCloudData cloud;
        cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = own<float>(builder, std::move(xyz));
        cloud.rgb = own<std::uint8_t>(builder, std::move(rgb));
        return cloud.xyz.empty() || cloud.rgb.empty() ? std::nullopt : ge::rhi::makeDrawPayload(cloud, revision);
    }
    std::vector<std::uint32_t> triangles;
    triangles.reserve(std::size_t{side - 1} * (side - 1) * 6);
    for (std::uint32_t y = 0; y + 1 < side; ++y)
        for (std::uint32_t x = 0; x + 1 < side; ++x) {
            const auto at = y * side + x;
            triangles.insert(triangles.end(), {at, at + 1, at + side + 1, at, at + side + 1, at + side});
        }
    SurfaceMeshData mesh;
    mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = own<float>(builder, std::move(xyz));
    mesh.rgb = own<std::uint8_t>(builder, std::move(rgb));
    mesh.triangles = own<std::uint32_t>(builder, std::move(triangles));
    return mesh.xyz.empty() || mesh.rgb.empty() || mesh.triangles.empty()
        ? std::nullopt : ge::rhi::makeDrawPayload(mesh, revision);
}

std::size_t uploadPieces(const ge::rhi::DrawPayload& payload)
{
    const auto bytes = payload.vertices.size() * sizeof(ge::rhi::Vertex)
        + payload.indices.size() * sizeof(std::uint32_t);
    return (bytes + ge::rhi::DrawCore::uploadPieceBytes - 1) / ge::rhi::DrawCore::uploadPieceBytes;
}

// Kinds: 0 uniform pitch, 1 explicit XY, 2 pixel grid, 3 gaps, 4 RGB,
// 5 explicit XY with gaps and RGB (organized cloud).
GraphicsFrame workerPayloadRangeFrame(int kind)
{
    GraphicsFrameBuilder builder;
    RangeFrame range;
    range.width = 6;
    range.height = 5;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xScale = 0.5;
    range.yScale = 2.0;
    range.xOffset = 10.0;
    range.yOffset = -20.0;
    range.zScale = 2.0;
    range.zOffset = -100.0;
    if (kind == 1 || kind == 5) range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    if (kind == 2) range.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    const std::size_t count = 30;
    std::vector<float> z(count);
    for (std::size_t i = 0; i < count; ++i) z[i] = static_cast<float>(i) * 0.25F;
    auto values = builder.adopt(std::move(z));
    if (!values) return {};
    range.zValues = std::move(values).value();
    if (kind == 1 || kind == 5) {
        std::vector<float> x(count), y(count);
        for (std::size_t i = 0; i < count; ++i) {
            x[i] = 100.0F + static_cast<float>(i % 6) * 1.5F + static_cast<float>(i / 6) * 0.25F;
            y[i] = -50.0F + static_cast<float>(i / 6) * 2.5F - static_cast<float>(i % 6) * 0.5F;
        }
        auto xs = builder.adopt(std::move(x));
        auto ys = builder.adopt(std::move(y));
        if (!xs || !ys) return {};
        range.xValues = std::move(xs).value();
        range.yValues = std::move(ys).value();
    }
    if (kind == 3 || kind == 5) {
        std::vector<std::uint8_t> mask(count, 1);
        for (std::size_t i = 0; i < count; ++i)
            if (i % 7 == 3) mask[i] = 0;
        auto valid = builder.adopt(std::move(mask));
        if (!valid) return {};
        range.validMask = std::move(valid).value();
    }
    if (kind == 4 || kind == 5) {
        std::vector<std::uint8_t> rgb(count * 3);
        for (std::size_t i = 0; i < count; ++i) {
            rgb[i * 3] = static_cast<std::uint8_t>(i * 7 % 251);
            rgb[i * 3 + 1] = static_cast<std::uint8_t>(i * 11 % 241);
            rgb[i * 3 + 2] = static_cast<std::uint8_t>(255 - i * 3 % 256);
        }
        auto colors = builder.adopt(std::move(rgb));
        if (!colors) return {};
        range.rgb = std::move(colors).value();
    }
    builder.addRange("primary", std::move(range));
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

// The worker payload carries a deferred revision that the widget stamps on
// install, so equivalence ignores revision and inspection resource only.
bool drawPayloadsEquivalent(const ge::rhi::DrawPayload& a, const ge::rhi::DrawPayload& b, QString* why)
{
    const auto fail = [why](const char* what) { *why = QString::fromLatin1(what); return false; };
    if (a.vertices.size() != b.vertices.size()) return fail("vertex count");
    for (std::size_t i = 0; i < a.vertices.size(); ++i) {
        if (std::memcmp(a.vertices[i].position, b.vertices[i].position, sizeof(a.vertices[i].position)) != 0
            || std::memcmp(a.vertices[i].normal, b.vertices[i].normal, sizeof(a.vertices[i].normal)) != 0
            || std::memcmp(a.vertices[i].color, b.vertices[i].color, sizeof(a.vertices[i].color)) != 0)
            return fail("vertex data");
    }
    if (a.indices != b.indices) return fail("indices");
    if (a.boundsMinimum != b.boundsMinimum || a.boundsMaximum != b.boundsMaximum) return fail("bounds");
    if (!a.source || !b.source) return fail("source presence");
    const auto* sourceA = std::get_if<ge::rhi::OrganizedSource>(&*a.source);
    const auto* sourceB = std::get_if<ge::rhi::OrganizedSource>(&*b.source);
    if (a.source->index() != b.source->index()) return fail("source kind");
    if (!sourceA) {
        const auto origin = [](const auto& source) { return source.renderOrigin; };
        return std::visit(origin, *a.source) == std::visit(origin, *b.source) || fail("render origin");
    }
    if (sourceA->range.get() != sourceB->range.get()) return fail("source range identity");
    if (sourceA->renderOrigin != sourceB->renderOrigin) return fail("render origin");
    if (std::holds_alternative<ge::rhi::OrganizedSource::RowStarts>(sourceA->identity)
        != std::holds_alternative<ge::rhi::OrganizedSource::RowStarts>(sourceB->identity))
        return fail("source identity kind");
    if (const auto* rowsA = std::get_if<ge::rhi::OrganizedSource::RowStarts>(&sourceA->identity)) {
        if (*rowsA != std::get<ge::rhi::OrganizedSource::RowStarts>(sourceB->identity))
            return fail("row starts");
    } else {
        const auto& topologyA = std::get<ge::rhi::OrganizedSource::SurfaceTopology>(sourceA->identity);
        const auto& topologyB = std::get<ge::rhi::OrganizedSource::SurfaceTopology>(sourceB->identity);
        if (!topologyA || !topologyB || topologyA->width != topologyB->width
            || topologyA->height != topologyB->height
            || topologyA->validIndices != topologyB->validIndices
            || topologyA->pointIds != topologyB->pointIds)
            return fail("surface topology");
        const bool cellsEqual = std::visit([&](const auto& cellsA) {
            const auto* cellsB = std::get_if<std::decay_t<decltype(cellsA)>>(&topologyB->cells);
            return cellsB && cellsA.offsets == cellsB->offsets && cellsA.connectivity == cellsB->connectivity;
        }, topologyA->cells);
        if (!cellsEqual) return fail("surface cells");
    }
    return true;
}

} // namespace

class GraphicsRhiDrawCoreTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QString invalidReason;
        if (deviceRequirement(invalidReason) == 2)
            QFAIL(qPrintable(invalidReason));
    }

    void init()
    {
        // main() enables QT_RHI_LEAK_CHECK: a DrawCore that outlives its
        // device without resetGraphics() fails the test that did it.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("QRhi .* going down with")));
    }

    void occlusionNearSurfaceWins_data()
    {
        QTest::addColumn<bool>("perspective");
        QTest::addColumn<bool>("farFirst");
        QTest::newRow("parallel near-first") << false << false;
        QTest::newRow("parallel far-first") << false << true;
        QTest::newRow("perspective near-first") << true << false;
        QTest::newRow("perspective far-first") << true << true;
    }

    void occlusionNearSurfaceWins()
    {
        QFETCH(bool, perspective);
        QFETCH(bool, farFirst);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        // Two parallel +-8 quads: near (z=2) submitted in the requested
        // order against far (z=0). Depth, not submission order, must win.
        struct Quad { float z; std::array<std::uint8_t, 3> rgb; };
        const Quad nearQuad{2.f, {240, 30, 20}};
        const Quad farQuad{0.f, {30, 60, 240}};
        const std::array<Quad, 2> order = farFirst
            ? std::array<Quad, 2>{farQuad, nearQuad}
            : std::array<Quad, 2>{nearQuad, farQuad};
        std::vector<float> xyz;
        std::vector<std::uint8_t> rgb;
        std::vector<std::uint32_t> triangles;
        for (const auto& quad : order) {
            const auto base = static_cast<std::uint32_t>(xyz.size() / 3);
            for (const auto& corner : std::array<std::array<float, 2>, 4>{
                     {{-8, -8}, {8, -8}, {8, 8}, {-8, 8}}}) {
                xyz.insert(xyz.end(), {corner[0], corner[1], quad.z});
                rgb.insert(rgb.end(), quad.rgb.begin(), quad.rgb.end());
            }
            triangles.insert(triangles.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        GraphicsFrameBuilder builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = own<float>(builder, std::move(xyz));
        mesh.rgb = own<std::uint8_t>(builder, std::move(rgb));
        mesh.triangles = own<std::uint32_t>(builder, std::move(triangles));
        QVERIFY(!mesh.xyz.empty() && !mesh.triangles.empty());
        auto payload = ge::rhi::makeDrawPayload(mesh, 80);
        QVERIFY(payload.has_value());

        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera(perspective, 10.0)));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto counts = countColors(image, QRect(80, 80, 40, 40));
        QVERIFY2(counts.red > 1000 && counts.blue < 50,
                 qPrintable(QStringLiteral("near red quad must occlude far blue quad: red=%1 blue=%2")
                                .arg(counts.red).arg(counts.blue)));
    }

    void meshVertexPickReturnsOriginalSample()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makeQuadPayload({{{200, 10, 10}, {10, 200, 10}, {10, 10, 200}, {250, 220, 10}}},
                                       {11.25f, 22.5f, 33.75f, 44.125f}, 41);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto counts = countColors(image, QRect(80, 80, 40, 40));
        QVERIFY(counts.nonClear > 1000);

        const auto pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        const auto* vertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(vertex);
        QCOMPARE(vertex->revision, 41);
        QCOMPARE(vertex->vertex, std::size_t{3});
        QVERIFY(std::abs(vertex->position[0] + 5.0) < 1e-9
                && std::abs(vertex->position[1] - 5.0) < 1e-9
                && std::abs(vertex->position[2]) < 1e-9);
        QVERIFY(vertex->scalar.has_value() && std::abs(*vertex->scalar - 44.125f) < 1e-6);
        QVERIFY(vertex->rgb.has_value()
                && *vertex->rgb == (std::array<std::uint8_t, 3>{250, 220, 10}));
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());
    }

    void pointCloudPickReturnsOriginalSample()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        // Point 2 at (3,-2,1): parallelScale 10 on 200 logical pixels puts
        // it at (130,120). The other points project outside the viewport.
        auto payload = makePointPayload({{{-20, -20, -5}, {20, 20, 0}, {3, -2, 1}, {-15, 0, 0}}},
                                        {{{1, 2, 3}, {4, 5, 6}, {12, 34, 220}, {7, 8, 9}}}, 42);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setPointCloudSize(7);
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto counts = countColors(image, QRect(122, 112, 16, 16));
        QVERIFY(counts.blue > 20);

        const auto pick = core.inspect(QPointF(130, 120), logicalSize);
        QVERIFY(pick.has_value());
        const auto* vertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(vertex);
        QCOMPARE(vertex->revision, 42);
        QCOMPARE(vertex->vertex, std::size_t{2});
        QVERIFY(std::abs(vertex->position[0] - 3.0) < 1e-9
                && std::abs(vertex->position[1] + 2.0) < 1e-9
                && std::abs(vertex->position[2] - 1.0) < 1e-9);
        QVERIFY(vertex->rgb.has_value()
                && *vertex->rgb == (std::array<std::uint8_t, 3>{12, 34, 220}));
        QVERIFY(!vertex->scalar.has_value());
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());
    }

    void calibratedRangeSurfacePickReturnsOriginalSample()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        // Hand-derived calibration: sample (column,row) is at
        // (-3 + 2*column, -2 + 2*row, 10 + 0.5*z). Sample 1 is (-1,-2,12)
        // and projects to (83.3,133.3) with parallelScale 6 on 200 pixels.
        GraphicsFrameBuilder builder;
        auto range = std::make_shared<RangeFrame>();
        range->width = 4;
        range->height = 3;
        range->lengthUnit = GraphicsLengthUnit::Millimeter;
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range->xScale = 2.0;
        range->yScale = 2.0;
        range->xOffset = -3.0;
        range->yOffset = -2.0;
        range->zScale = 0.5;
        range->zOffset = 10.0;
        range->zValues = own<float>(builder, std::vector<float>(12, 4.f));
        range->validMask = own<std::uint8_t>(builder, std::vector<std::uint8_t>(12, 1));
        std::vector<float> intensity;
        std::vector<std::uint16_t> raw;
        std::vector<std::uint8_t> rgb;
        for (int sample = 0; sample < 12; ++sample) {
            intensity.push_back(10.f + float(sample));
            raw.push_back(static_cast<std::uint16_t>(101 + sample));
            const std::array<std::uint8_t, 3> color =
                sample == 1 ? std::array<std::uint8_t, 3>{10, 250, 10}
                            : std::array<std::uint8_t, 3>{180, 180, 180};
            rgb.insert(rgb.end(), color.begin(), color.end());
        }
        range->intensity = own<float>(builder, std::move(intensity));
        range->rangeRaw = own<std::uint16_t>(builder, std::move(raw));
        range->rgb = own<std::uint8_t>(builder, std::move(rgb));
        QVERIFY(range->isValid());
        auto sharedRange = std::shared_ptr<const RangeFrame>(std::move(range));
        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(*sharedRange);
        QVERIFY(prepared.has_value());
        auto payload = ge::rhi::makeDrawPayload(*prepared, std::move(sharedRange), 43);
        QVERIFY(payload.has_value());
        std::get<ge::rhi::OrganizedSource>(*payload->source).inspectionResource =
            QStringLiteral("range-resource");

        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera(false, 6.0)));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto counts = countColors(image, QRect(76, 126, 16, 16));
        QVERIFY(counts.green > 20);

        // Sample 1 itself projects to (83.3,133.3); pick just inside its
        // quad, where sample 1 is the nearest corner of the hit face.
        const auto pick = core.inspect(QPointF(90, 125), logicalSize);
        QVERIFY(pick.has_value());
        const auto* sample = std::get_if<ge::rhi::PickedRangeSample>(&*pick);
        QVERIFY(sample);
        QCOMPARE(sample->revision, 43);
        QCOMPARE(sample->sample, std::size_t{1});
        QVERIFY(std::abs(sample->position[0] + 1.0) < 1e-9
                && std::abs(sample->position[1] + 2.0) < 1e-9
                && std::abs(sample->position[2] - 12.0) < 1e-9);
        QVERIFY(std::abs(sample->depthSample - 4.f) < 1e-6);
        QVERIFY(sample->rawSensorDepth.has_value() && *sample->rawSensorDepth == 102);
        QVERIFY(sample->intensity.has_value() && std::abs(*sample->intensity - 11.f) < 1e-6);
        QVERIFY(sample->rgb.has_value()
                && *sample->rgb == (std::array<std::uint8_t, 3>{10, 250, 10}));
        QCOMPARE(sample->anchor.resource, QStringLiteral("range-resource"));
        QCOMPARE(sample->anchor.column, 1);
        QCOMPARE(sample->anchor.row, 0);
        QVERIFY(sample->lengthUnit != GraphicsLengthUnit::Unspecified && !sample->pixelGridXY);
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());
    }

    void scalarImagePickReturnsOriginalPixel()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        // 4x3 Mono8, stride 6 with 0xEE padding. Value = 100 + 2*x + 3*y, so
        // pixel (2,1) is exactly 107. Pixel (2,1) has surface position
        // (2,1,7) relative to the (0,0,100) origin; with the camera below
        // and parallelScale 3 it projects to (116.7,100).
        std::vector<std::uint8_t> bytes(3 * 6, 0xEE);
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x)
                bytes[y * 6 + x] = static_cast<std::uint8_t>(100 + 2 * x + 3 * y);
        GraphicsFrameBuilder builder;
        GraphicsImage image;
        image.width = 4;
        image.height = 3;
        image.stride = 6;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        image.pixels = own<std::uint8_t>(builder, std::move(bytes));
        QVERIFY(image.isValid());
        auto payload = ge::rhi::makeScalarImagePayload(std::move(image), 44);
        QVERIFY(payload.has_value());

        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 3;
        camera.position = {1.5, 1, 130};
        camera.focalPoint = {1.5, 1, 100};
        camera.viewUp = {0, 1, 0};
        camera.clippingRange = {.1, 200};
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(camera));
        bool ok = false;
        const auto rendered = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(rendered, QRect(109, 93, 16, 16)).nonClear > 50);

        const auto pick = core.inspect(QPointF(117, 100), logicalSize);
        QVERIFY(pick.has_value());
        const auto* pixel = std::get_if<ge::rhi::PickedScalarImagePixel>(&*pick);
        QVERIFY(pixel);
        QCOMPARE(pixel->revision, 44);
        QCOMPARE(pixel->pixel.x, 2);
        QCOMPARE(pixel->pixel.y, 1);
        QVERIFY(std::abs(pixel->pixel.value - 107.0) < 1e-9);
        QVERIFY(!core.inspect(QPointF(10, 10), logicalSize).has_value());
    }

    void stagedFrameIsNotPickableUntilSubmitted()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payloadA = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                        {11.25f, 22.5f, 33.75f, 44.125f}, 51);
        auto payloadB = makeQuadPayload({{{30, 220, 30}, {30, 220, 30}, {30, 220, 30}, {30, 220, 30}}},
                                        {1.f, 2.f, 3.f, 99.5f}, 52);
        QVERIFY(payloadA.has_value() && payloadB.has_value());
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;

        core.setPayload(std::move(*payloadA));
        QVERIFY(fixture.render(core, logicalSize, false, ok).width() > 0);
        QVERIFY(ok);
        QVERIFY2(!core.inspect(QPointF(58, 58), logicalSize).has_value(),
                 "An encoded but unsubmitted frame must not be pickable.");
        core.didSubmit();
        auto pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        QCOMPARE(std::get<ge::rhi::PickedGeometryVertex>(*pick).revision, 51);

        core.setPayload(std::move(*payloadB));
        const auto imageB = fixture.render(core, logicalSize, false, ok);
        QVERIFY(ok);
        QVERIFY(countColors(imageB, QRect(80, 80, 40, 40)).green > 1000);
        pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        const auto* staged = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(staged);
        QCOMPARE(staged->revision, 51);
        QVERIFY(staged->scalar.has_value() && std::abs(*staged->scalar - 44.125f) < 1e-6);

        core.didSubmit();
        pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        const auto* submitted = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(submitted);
        QCOMPARE(submitted->revision, 52);
        QVERIFY(submitted->scalar.has_value() && std::abs(*submitted->scalar - 99.5f) < 1e-6);
    }

    void pointFootprintScalesWithDevicePixelRatio_data()
    {
        QTest::addColumn<int>("devicePixelRatio");
        QTest::newRow("dpr 1") << 1;
        QTest::newRow("dpr 2") << 2;
    }

    void pointFootprintScalesWithDevicePixelRatio()
    {
        QFETCH(int, devicePixelRatio);
        const QSize pixelSize{logicalSize.width() * devicePixelRatio,
                              logicalSize.height() * devicePixelRatio};
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(pixelSize, why), why);
        auto payload = makePointPayload({{{0, 0, 0}}}, {{{255, 0, 0}}}, 60);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setPointCloudSize(8);
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);

        QRect footprint;
        const int center = 100 * devicePixelRatio;
        const int radius = 30 * devicePixelRatio;
        for (int y = center - radius; y <= center + radius; ++y)
            for (int x = center - radius; x <= center + radius; ++x) {
                const auto pixel = image.pixel(x, y);
                if (qRed(pixel) > qGreen(pixel) + 40 && qRed(pixel) > qBlue(pixel) + 40)
                    footprint |= QRect(x, y, 1, 1);
            }
        const int expected = 8 * devicePixelRatio;
        QVERIFY2(std::abs(footprint.width() - expected) <= 2
                     && std::abs(footprint.height() - expected) <= 2,
                 qPrintable(QStringLiteral("8 logical px at DPR %1 must rasterize to ~%2 px, got %3x%4")
                                .arg(devicePixelRatio).arg(expected)
                                .arg(footprint.width()).arg(footprint.height())));

        // The submitted picking footprint is the same 8 logical pixels:
        // 3 logical px from the point picks, 5 logical px does not.
        QVERIFY(core.inspect(QPointF(103, 100), logicalSize).has_value());
        QVERIFY(!core.inspect(QPointF(105, 100), logicalSize).has_value());
    }

    void pointCloudOpacityBlendsAndZeroHides()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makePointPayload({{{0, 0, 0}}}, {{{255, 0, 0}}}, 61);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setPointCloudSize(15);
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;

        const auto opaque = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto opaqueCenter = opaque.pixel(100, 100);
        QVERIFY(qRed(opaqueCenter) > 200);

        // Half opacity over the clear color (22,26,33) blends red 255 to
        // about (139,13,17) in the target.
        core.setPointCloudOpacity(0.5f);
        const auto blended = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto blendedCenter = blended.pixel(100, 100);
        QVERIFY2(qRed(blendedCenter) > 105 && qRed(blendedCenter) < 170
                     && qGreen(blendedCenter) < 45 && qBlue(blendedCenter) < 50
                     && qRed(blendedCenter) < qRed(opaqueCenter) - 60,
                 qPrintable(QStringLiteral("half-opacity center was %1,%2,%3")
                                .arg(qRed(blendedCenter)).arg(qGreen(blendedCenter))
                                .arg(qBlue(blendedCenter))));

        core.setPointCloudOpacity(0.f);
        const auto hidden = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(isClearPixel(hidden.pixel(100, 100)));
        QVERIFY(!core.inspect(QPointF(100, 100), logicalSize).has_value());

        core.setPointCloudOpacity(0.5f);
        const auto restored = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(qRed(restored.pixel(100, 100)) > 105 && qRed(restored.pixel(100, 100)) < 170);
    }

    void backfaceCullingControlsDrawAndPick_data()
    {
        QTest::addColumn<bool>("cullBackfaces");
        QTest::newRow("culling off") << false;
        QTest::newRow("culling on") << true;
    }

    void backfaceCullingControlsDrawAndPick()
    {
        QFETCH(bool, cullBackfaces);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        // The standard quad with reversed winding: its normal faces away
        // from the camera, so culling must remove it entirely.
        GraphicsFrameBuilder builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = own<float>(builder, {-5,-5,0, 5,-5,0, 5,5,0, -5,5,0});
        mesh.triangles = own<std::uint32_t>(builder, {0, 2, 1, 0, 3, 2});
        mesh.rgb = own<std::uint8_t>(builder, {240,30,20, 240,30,20, 240,30,20, 240,30,20});
        QVERIFY(!mesh.xyz.empty() && !mesh.triangles.empty());
        auto payload = ge::rhi::makeDrawPayload(mesh, 70);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setBackfaceCulling(cullBackfaces);
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto counts = countColors(image, QRect(80, 80, 40, 40));
        const auto pick = core.inspect(QPointF(58, 58), logicalSize);
        if (cullBackfaces) {
            QVERIFY2(counts.red == 0 && isClearPixel(image.pixel(100, 100)),
                     "A culled back face must not draw.");
            QVERIFY2(!pick.has_value(), "A culled back face must not pick.");
        } else {
            QVERIFY2(counts.red > 1000, "An unculled back face must draw red.");
            QVERIFY(pick.has_value());
        }
    }

    void hiddenSurfaceDrawsOnlyClearAndCannotBePicked()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 4.f}, 71);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto visible = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(visible, QRect(80, 80, 40, 40)).red > 1000);
        QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());
        const auto uploads = core.geometryUploads();
        QCOMPARE(uploads, std::size_t{1});

        core.setSurfaceHidden(true);
        const auto hidden = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(isClearPixel(hidden.pixel(100, 100)));
        QCOMPARE(countColors(hidden, QRect(0, 0, 199, 199)).nonClear, 0);
        QVERIFY(!core.inspect(QPointF(58, 58), logicalSize).has_value());
        QCOMPARE(core.geometryUploads(), uploads);

        core.setSurfaceHidden(false);
        const auto restored = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(restored, QRect(80, 80, 40, 40)).red > 1000);
        QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());
        QCOMPARE(core.geometryUploads(), uploads);
    }

    void screenProjectionMovesMarkAndPick_data()
    {
        QTest::addColumn<double>("rotationDegrees");
        QTest::addColumn<bool>("reflected");
        QTest::addColumn<int>("expectedX");
        QTest::addColumn<int>("expectedY");
        // The sole point is at world (4,2) -> logical (140,80), an offset of
        // (+40,-20) px from the centre. Rotation and reflection below are
        // that pixel offset rotated/reflected about the centre by hand.
        QTest::newRow("identity") << 0.0 << false << 140 << 80;
        QTest::newRow("rotation 90") << 90.0 << false << 80 << 60;
        QTest::newRow("reflection") << 0.0 << true << 140 << 120;
        QTest::newRow("rotation 90 reflected") << 90.0 << true << 80 << 140;
    }

    void screenProjectionMovesMarkAndPick()
    {
        QFETCH(double, rotationDegrees);
        QFETCH(bool, reflected);
        QFETCH(int, expectedX);
        QFETCH(int, expectedY);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makePointPayload({{{4, 2, 0}}}, {{{255, 0, 0}}}, 62);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setPointCloudSize(9);
        core.setScreenProjection({rotationDegrees, reflected});
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto centroid = nonClearCentroid(image);
        QVERIFY2(std::abs(centroid.x() - expectedX) <= 6
                     && std::abs(centroid.y() - expectedY) <= 6,
                 qPrintable(QStringLiteral("mark centroid (%1,%2), expected (%3,%4)")
                                .arg(centroid.x()).arg(centroid.y())
                                .arg(expectedX).arg(expectedY)));

        const auto pick = core.inspect(QPointF(expectedX, expectedY), logicalSize);
        QVERIFY(pick.has_value());
        const auto* vertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(vertex);
        QCOMPARE(vertex->vertex, std::size_t{0});
        QVERIFY(std::abs(vertex->position[0] - 4.0) < 1e-9
                && std::abs(vertex->position[1] - 2.0) < 1e-9
                && std::abs(vertex->position[2]) < 1e-9);
        if (expectedX != 140 || expectedY != 80)
            QVERIFY(!core.inspect(QPointF(140, 80), logicalSize).has_value());
    }

    void resetGraphicsOnNewDeviceRedrawsWithoutResubmitting()
    {
        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 44.125f}, 90);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));

        QImage first;
        {
            OffscreenTarget fixture;
            QString why;
            GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
            // Host contract: reset before the QRhi device dies, on every exit.
            const auto release = qScopeGuard([&core] { core.resetGraphics(); });
            bool ok = false;
            first = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            QVERIFY(countColors(first, QRect(80, 80, 40, 40)).red > 1000);
            QCOMPARE(core.geometryUploads(), std::size_t{1});
            // An unchanged payload redraws without another upload.
            QVERIFY(fixture.render(core, logicalSize, true, ok).width() > 0);
            QVERIFY(ok);
            QCOMPARE(core.geometryUploads(), std::size_t{1});
            QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());
        }

        QImage second;
        {
            OffscreenTarget fixture;
            QString why;
            GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
            // Host contract: reset before the QRhi device dies, on every exit.
            const auto release = qScopeGuard([&core] { core.resetGraphics(); });
            bool ok = false;
            // No setPayload here: the retained CPU payload must redraw.
            second = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            QCOMPARE(core.geometryUploads(), std::size_t{2});
            QVERIFY(fixture.render(core, logicalSize, true, ok).width() > 0);
            QVERIFY(ok);
            QCOMPARE(core.geometryUploads(), std::size_t{2});
            QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());
        }
        const auto firstCounts = countColors(first, QRect(80, 80, 40, 40));
        const auto secondCounts = countColors(second, QRect(80, 80, 40, 40));
        QVERIFY(std::abs(firstCounts.red - secondCounts.red) <= 40);
        const auto firstCenter = first.pixel(100, 100);
        const auto secondCenter = second.pixel(100, 100);
        QVERIFY(std::abs(int(qRed(firstCenter)) - int(qRed(secondCenter))) <= 3
                && std::abs(int(qGreen(firstCenter)) - int(qGreen(secondCenter))) <= 3
                && std::abs(int(qBlue(firstCenter)) - int(qBlue(secondCenter))) <= 3);
    }

    void largeGeometryReplacesThePreviousOneOnlyWhenUploaded_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::newRow("surface") << true;
        QTest::newRow("points") << false;
    }

    void largeGeometryReplacesThePreviousOneOnlyWhenUploaded()
    {
        QFETCH(bool, surface);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto small = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                     {1.f, 2.f, 3.f, 4.f}, 101);
        auto large = makeLargePayload(surface, {20, 30, 240}, 102);
        QVERIFY(small && large);
        const auto pieces = uploadPieces(*large);
        QVERIFY(pieces >= 3);
        ge::rhi::DrawCore core;
        const auto release = qScopeGuard([&core] { core.resetGraphics(); });
        core.setPayload(std::move(*small));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto before = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && !core.uploading());
        QCOMPARE(countColors(before, QRect(QPoint(), logicalSize)).nonClear, 100 * 100);

        // The new camera shows the square at half the size and belongs to the new geometry.
        core.setPayload(std::move(*large));
        QVERIFY(core.setCamera(makeCamera(false, 20.0)));
        for (std::size_t piece = 1; piece < pieces; ++piece) {
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && core.uploading());
            QCOMPARE(image, before);
            QCOMPARE(core.submittedInspectionRevision(), std::uint64_t{101});
            const auto pick = core.inspect(QPointF(58, 58), logicalSize);
            QVERIFY(pick && ge::rhi::inspectionRevision(*pick) == 101);
        }
        QCOMPARE(core.geometryUploads(), std::size_t{1});
        const auto after = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && !core.uploading());
        QCOMPARE(core.geometryUploads(), std::size_t{2});
        QCOMPARE(core.submittedInspectionRevision(), std::uint64_t{102});
        // Every piece arrived: the square has no hole and only the new color.
        const auto counts = countColors(after, QRect(QPoint(), logicalSize));
        QVERIFY2(std::abs(counts.nonClear - 50 * 50) <= 101, qPrintable(QString::number(counts.nonClear)));
        QCOMPARE(counts.blue, counts.nonClear);
        QCOMPARE(countColors(after, QRect(77, 77, 46, 46)).blue, 46 * 46);
    }

    void retainedGeometryFollowsAGestureDuringTheUpload()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto small = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                     {1.f, 2.f, 3.f, 4.f}, 111);
        auto large = makeLargePayload(false, {20, 30, 240}, 112);
        QVERIFY(small && large);
        ge::rhi::DrawCore core;
        const auto release = qScopeGuard([&core] { core.resetGraphics(); });
        core.setPayload(std::move(*small));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        (void)fixture.render(core, logicalSize, true, ok);
        core.setPayload(std::move(*large));
        QVERIFY(core.setCamera(makeCamera(false, 20.0)));
        int moved = 0;
        core.moveRetainedCameras([&](GraphicsCameraState camera, const ge::rhi::DrawPayload& payload) {
            ++moved;
            if (payload.vertices.size() == 4 && camera.parallelScale == 10.0) camera.parallelScale = 12.5;
            return camera;
        });
        QCOMPARE(moved, 1); // Not the newest geometry; setCamera() owns that one.
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && core.uploading());
        const auto counts = countColors(image, QRect(QPoint(), logicalSize));
        QCOMPARE(counts.red, counts.nonClear);
        QCOMPARE(counts.nonClear, 80 * 80);
        // A camera that setCamera() refuses changes nothing.
        core.moveRetainedCameras([](GraphicsCameraState camera, const ge::rhi::DrawPayload&) {
            camera.parallelScale = 0;
            return camera;
        });
        QCOMPARE(fixture.render(core, logicalSize, true, ok), image);
        QVERIFY(ok);
    }

    void newerGeometryWaitsForTheRunningUpload()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto first = makeLargePayload(false, {240, 30, 20}, 121);
        auto skipped = makeLargePayload(false, {30, 240, 20}, 122);
        auto last = makeLargePayload(false, {20, 30, 240}, 123);
        QVERIFY(first && skipped && last);
        const auto pieces = uploadPieces(*first);
        ge::rhi::DrawCore core;
        const auto release = qScopeGuard([&core] { core.resetGraphics(); });
        QVERIFY(core.setCamera(makeCamera()));
        core.setPayload(std::move(*first));
        bool ok = false;
        std::vector<std::uint64_t> shown;
        for (std::size_t draw = 0; draw < 2 * pieces; ++draw) {
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            const auto revision = core.submittedInspectionRevision();
            if (shown.empty() || shown.back() != revision) shown.push_back(revision);
            if (!revision) QCOMPARE(countColors(image, QRect(QPoint(), logicalSize)).nonClear, 0);
            QCOMPARE(core.uploading(), draw + 1 < 2 * pieces);
            if (draw == 0) {
                core.setPayload(std::move(*skipped));
                core.setPayload(std::move(*last));
            }
        }
        QCOMPARE(shown, (std::vector<std::uint64_t>{0, 121, 123}));
        QCOMPARE(core.geometryUploads(), std::size_t{2});
    }

    void interruptedUploadRecovers_data()
    {
        QTest::addColumn<int>("interruption");
        QTest::newRow("hidden and shown again") << 0;
        QTest::newRow("new device resources") << 1;
        QTest::newRow("cleared") << 2;
        QTest::newRow("replaced by triangles") << 3;
    }

    void interruptedUploadRecovers()
    {
        QFETCH(int, interruption);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto large = makeLargePayload(false, {20, 30, 240}, 132);
        QVERIFY(large);
        const auto pieces = uploadPieces(*large);
        ge::rhi::DrawCore core;
        const auto release = qScopeGuard([&core] { core.resetGraphics(); });
        QVERIFY(core.setCamera(makeCamera()));
        core.setPayload(std::move(*large));
        bool ok = false;
        (void)fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && core.uploading());
        std::size_t remaining = pieces - 1;
        if (interruption == 0) {
            core.setPointCloudOpacity(0.f);
            const auto hidden = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && !core.uploading());
            QCOMPARE(countColors(hidden, QRect(QPoint(), logicalSize)).nonClear, 0);
            core.setPointCloudOpacity(1.f);
        } else if (interruption == 1) {
            core.resetGraphics();
            remaining = pieces;
        } else if (interruption == 2) {
            core.setPayload({});
            const auto cleared = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && !core.uploading());
            QCOMPARE(countColors(cleared, QRect(QPoint(), logicalSize)).nonClear, 0);
            return;
        } else {
            auto quad = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                        {1.f, 2.f, 3.f, 4.f}, 133);
            QVERIFY(quad);
            core.setPayload(std::move(*quad));
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && !core.uploading());
            QCOMPARE(countColors(image, QRect(QPoint(), logicalSize)).red, 100 * 100);
            return;
        }
        for (; remaining > 1; --remaining) {
            (void)fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && core.uploading());
        }
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && !core.uploading());
        QCOMPARE(countColors(image, QRect(52, 52, 96, 96)).blue, 96 * 96);
        QCOMPARE(core.submittedInspectionRevision(), std::uint64_t{132});
    }

    void refusedCameraLeavesPreviousCameraIntact()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 44.125f}, 91);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        QVERIFY(fixture.render(core, logicalSize, true, ok).width() > 0);
        QVERIFY(ok);
        QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());

        auto horizontal = makeCamera();
        horizontal.useHorizontalViewAngle = true;
        QVERIFY(!core.setCamera(horizontal));
        auto windowCentered = makeCamera();
        windowCentered.windowCenter = {1.0, 0.0};
        QVERIFY(!core.setCamera(windowCentered));
        auto degenerate = makeCamera();
        degenerate.position = degenerate.focalPoint;
        QVERIFY(!core.setCamera(degenerate));

        // The last accepted camera still draws and picks the same sample.
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(image, QRect(80, 80, 40, 40)).red > 1000);
        const auto pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        QCOMPARE(std::get<ge::rhi::PickedGeometryVertex>(*pick).revision, 91);

        // A core that never accepted a camera cannot draw.
        ge::rhi::DrawCore fresh;
        auto freshPayload = makeQuadPayload(
            {{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
            {1.f, 2.f, 3.f, 4.f}, 92);
        QVERIFY(freshPayload.has_value());
        fresh.setPayload(std::move(*freshPayload));
        QVERIFY(!fresh.setCamera(horizontal));
        (void)fixture.render(fresh, logicalSize, true, ok);
        QVERIFY(!ok);
        QVERIFY(!fresh.inspect(QPointF(58, 58), logicalSize).has_value());
    }

    void emptyPayloadDrawsOnlyClearColor()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;
        const auto empty = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QCOMPARE(countColors(empty, QRect(0, 0, 199, 199)).nonClear, 0);
        QVERIFY(isClearPixel(empty.pixel(100, 100)));
        QVERIFY(!core.inspect(QPointF(100, 100), logicalSize).has_value());

        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 4.f}, 93);
        QVERIFY(payload.has_value());
        core.setPayload(std::move(*payload));
        const auto drawn = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(drawn, QRect(80, 80, 40, 40)).red > 1000);
        QVERIFY(core.inspect(QPointF(58, 58), logicalSize).has_value());

        core.setPayload(ge::rhi::DrawPayload{});
        const auto cleared = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QCOMPARE(countColors(cleared, QRect(0, 0, 199, 199)).nonClear, 0);
        QVERIFY(!core.inspect(QPointF(58, 58), logicalSize).has_value());
    }
    void workerPackedPayloadMatchesSynchronousPayload_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("surface");
        QTest::newRow("uniform-surface") << 0 << true;
        QTest::newRow("explicit-surface") << 1 << true;
        QTest::newRow("pixel-surface") << 2 << true;
        QTest::newRow("gaps-surface") << 3 << true;
        QTest::newRow("rgb-surface") << 4 << true;
        QTest::newRow("uniform-cloud") << 0 << false;
        QTest::newRow("explicit-gaps-rgb-cloud") << 5 << false;
    }

    void workerPackedPayloadMatchesSynchronousPayload()
    {
        QFETCH(int, kind);
        QFETCH(bool, surface);
        const GraphicsFrame frame = workerPayloadRangeFrame(kind);
        QVERIFY(frame.isValid() && frame.ranges().size() == 1);
        const auto range = std::make_shared<const RangeFrame>(frame.ranges().front().payload);
        std::atomic<bool> cancelled{false};
        if (surface) {
            auto syncGeometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
            QVERIFY(syncGeometry);
            const auto expected = ge::rhi::makeDrawPayload(*syncGeometry, range, 77);
            QVERIFY(expected);

            auto workerGeometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
            QVERIFY(workerGeometry);
            const auto holder = packPreparedRangeDrawPayload(*workerGeometry, range, &cancelled);
            QVERIFY(holder && holder->payload);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            const auto& source = std::get<ge::rhi::OrganizedSource>(*holder->payload->source);
            QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
            QVERIFY(source.inspectionResource.isEmpty());
            QVERIFY(workerGeometry->xyz.empty() && workerGeometry->rgb.empty()
                    && workerGeometry->heights.empty() && workerGeometry->intensity.empty()
                    && workerGeometry->confidence.empty());
        } else {
            const auto buildCloud = [&]() {
                GraphicsFrameBuilder builder;
                std::vector<std::size_t> rows;
                auto built = RangeFrameGeometryBuilder::buildPointCloud(builder, *range, true, &rows, nullptr);
                if (!built) return std::pair<PointCloudData, std::vector<std::size_t>>{};
                builder.addPointCloud("derived", std::move(built).value(), "Derived Point Cloud");
                auto published = std::move(builder).publish();
                if (!published) return std::pair<PointCloudData, std::vector<std::size_t>>{};
                return std::pair{published.value().pointClouds().front().payload, rows};
            };
            const auto [syncCloud, syncRows] = buildCloud();
            QVERIFY(syncCloud.isValid());
            const auto expected = ge::rhi::makeDrawPayload(syncCloud,
                ge::rhi::OrganizedSource{range, syncRows, 77, {}, {}});
            QVERIFY(expected);

            const auto [workerCloud, workerRows] = buildCloud();
            QVERIFY(workerCloud.isValid());
            PointCloudData released = workerCloud;
            const auto holder = packPreparedPointCloudDraw(released, range,
                std::vector<std::size_t>(workerRows), &cancelled);
            QVERIFY(holder && holder->payload);
            QVERIFY(released.xyz.empty() && released.rgb.empty());
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            const auto& source = std::get<ge::rhi::OrganizedSource>(*holder->payload->source);
            QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
            QVERIFY(source.inspectionResource.isEmpty());
        }
    }


    // Valid geometry that cannot be packed says why; a cancelled or empty one has no such reason.
    void failedPackingReportsItsReason()
    {
        const auto failureOf = [](const std::size_t vertices, const std::size_t indices, auto&& pack) {
            GraphicsViewerPreparedDrawPayload holder;
            packDrawPayload(holder, vertices, indices, pack);
            return holder.failure;
        };
        const auto refuse = [] { return std::optional<ge::rhi::DrawPayload>{}; };
        using Failure = GraphicsViewerDrawFailure;
        QCOMPARE(failureOf(ge::rhi::kMaximumDrawVertices, ge::rhi::kMaximumDrawIndices, refuse), Failure::None);
        QCOMPARE(failureOf(ge::rhi::kMaximumDrawVertices + 1U, 0U, refuse), Failure::TooLarge);
        QCOMPARE(failureOf(1U, ge::rhi::kMaximumDrawIndices + 1U, refuse), Failure::TooLarge);
        QCOMPARE(failureOf(1U, 0U, []() -> std::optional<ge::rhi::DrawPayload> { throw std::bad_alloc(); }),
                 Failure::NotEnoughMemory);
        QCOMPARE(failureOf(1U, 0U, [] { return std::optional<ge::rhi::DrawPayload>(std::in_place); }), Failure::None);

        View3DBackend backend;
        const auto failed = [](const Failure reason) {
            auto holder = std::make_shared<GraphicsViewerPreparedDrawPayload>();
            holder->pointCount = 5;
            holder->failure = reason;
            return holder;
        };
        const QString tooLarge = QStringLiteral("Too many points for the 3D view");
        const QString noMemory = QStringLiteral("Not enough memory for the 3D view");
        backend.setPointCloudPayload(failed(Failure::TooLarge));
        QCOMPARE(backend.statusSummary(), tooLarge);
        backend.setSurfaceMeshPayload(failed(Failure::NotEnoughMemory));
        QCOMPARE(backend.statusSummary(), noMemory);
        backend.setScalarImagePayload(QSize(3, 3), failed(Failure::TooLarge));
        QCOMPARE(backend.statusSummary(), tooLarge);
        QVERIFY(!backend.setPreparedRangePayload({3, 3}, failed(Failure::NotEnoughMemory)));
        QCOMPARE(backend.statusSummary(), noMemory);
        backend.setPreparedRangePayload({3, 3}, failed(Failure::None));
        QCOMPARE(backend.statusSummary(), QStringLiteral("No 3D frame"));
        backend.clearData(Failure::Failed);
        QCOMPARE(backend.statusSummary(), QStringLiteral("The 3D view could not be built"));
        backend.clearData();
        QCOMPARE(backend.statusSummary(), QStringLiteral("No 3D frame"));
    }

    // Directly supplied geometry: the worker payload equals the synchronous one, shares the
    // frame's samples for picking, and an earlier cancellation leaves nothing to install.
    void directWorkerPackingMatchesSynchronousPayloadAndCancels()
    {
        GraphicsFrameBuilder builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Micrometer;
        mesh.xyz = own<float>(builder, {-5,-5,1, 5,-5,2, 5,5,3, -5,5,4});
        mesh.triangles = own<std::uint32_t>(builder, {0, 1, 2, 0, 2, 3});
        mesh.scalars = own<float>(builder, {7,8,9,10});
        PointCloudData cloud;
        cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = mesh.xyz;
        cloud.rgb = own<std::uint8_t>(builder, {1,2,3, 4,5,6, 7,8,9, 10,11,12});
        GraphicsImage image;
        image.pixels = own<std::uint8_t>(builder, {1,2,3, 4,5,6, 7,8,9});
        image.width = image.height = image.stride = 3;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        QVERIFY(mesh.isValid() && cloud.isValid() && image.isValid());

        const auto check = [](const auto& geometry, const std::optional<ge::rhi::DrawPayload>& expected,
                              const std::size_t points, const std::size_t triangles) {
            std::atomic<bool> stop{false};
            const auto holder = packDirectDraw(geometry, &stop);
            QVERIFY(expected && holder && holder->isDrawable());
            QCOMPARE(holder->pointCount, points);
            QCOMPARE(holder->triangleCount, triangles);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            stop = true;
            const auto cancelled = packDirectDraw(geometry, &stop);
            QVERIFY(cancelled && !cancelled->isDrawable());
            QCOMPARE(cancelled->pointCount, std::size_t(0));
        };
        check(mesh, ge::rhi::makeDrawPayload(mesh, 77), 4, 2);
        check(cloud, ge::rhi::makeDrawPayload(cloud, 77), 4, 0);
        check(image, ge::rhi::makeScalarImagePayload(image, 77), 0, 0);
        const auto packed = packDirectDraw(mesh, nullptr);
        const auto& source = std::get<ge::rhi::GeometryVertexSource>(*packed->payload->source);
        QCOMPARE(source.xyz.data(), mesh.xyz.data());
        QCOMPARE(source.scalar.data(), mesh.scalars.data());
        QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
    }

    void workerPackingObservesCancellation()
    {
        std::atomic<bool> cancelled{true};
        {
            const GraphicsFrame frame = workerPayloadRangeFrame(0);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            const auto range = std::make_shared<const RangeFrame>(frame.ranges().front().payload);
            auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
            QVERIFY(geometry);
            const auto holder = packPreparedRangeDrawPayload(*geometry, range, &cancelled);
            QVERIFY(holder && !holder->payload);
        }
        {
            const GraphicsFrame frame = workerPayloadRangeFrame(5);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            const auto range = std::make_shared<const RangeFrame>(frame.ranges().front().payload);
            GraphicsFrameBuilder builder;
            std::vector<std::size_t> rows;
            auto built = RangeFrameGeometryBuilder::buildPointCloud(builder, *range, true, &rows, nullptr);
            QVERIFY(built);
            builder.addPointCloud("derived", std::move(built).value(), "Derived Point Cloud");
            auto published = std::move(builder).publish();
            QVERIFY(published);
            PointCloudData cloud = published.value().pointClouds().front().payload;
            const auto holder = packPreparedPointCloudDraw(cloud, range, std::move(rows), &cancelled);
            QVERIFY(holder && !holder->payload);
        }
    }



    void workerPackingStopsWhenCancelledDuringPacking()
    {
        // A pack that never starts (flag already set) exits at its first
        // coarse check; measure that baseline here. A pack stopped midway
        // must return no payload, overlap the canceller setting the flag
        // while the pack call was still running, and take well over the
        // never-started baseline -- the first coarse boundary is 65536
        // samples of real work past the entry check, so the elapsed ratio
        // separates "stopped during packing" from "never started" without
        // any production hook or sleep. The attempts call makeDrawPayload
        // directly (the loops the worker helper drives) so the helper's
        // intermediate releases stay out of the elapsed time; the helper's
        // own cancellation path is covered by the pre-cancelled test above.
        // One attempt is not enough on a loaded machine (the canceller may
        // not be scheduled before a 3M-sample pack ends), so a bounded
        // number of attempts runs and at least one must stop midway.
        GraphicsFrameBuilder builder;
        RangeFrame large;
        large.width = 2000;
        large.height = 1500;
        large.xScale = large.yScale = 0.1;
        auto region = builder.reserve<float>(2000U * 1500U).value();
        for (std::size_t i = 0; i < 2000U * 1500U; ++i)
            region.data()[i] = static_cast<float>(i % 97U) * 0.01F;
        large.zValues = builder.seal(std::move(region));
        builder.addRange("primary", std::move(large));
        auto published = std::move(builder).publish();
        QVERIFY(published);
        const auto range = std::make_shared<const RangeFrame>(published.value().ranges().front().payload);

        const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        };
        double baselineMs = 0;
        {
            std::vector<double> samples;
            for (int i = 0; i < 5; ++i) {
                auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
                QVERIFY(geometry);
                std::atomic<bool> alreadyCancelled{true};
                const auto start = std::chrono::steady_clock::now();
                const auto packed = ge::rhi::makeDrawPayload(
                    *geometry, range, kGraphicsViewerDeferredDrawRevision, &alreadyCancelled);
                samples.push_back(elapsedMs(start));
                QVERIFY(!packed);
            }
            std::sort(samples.begin(), samples.end());
            baselineMs = samples[samples.size() / 2];
        }
        const double midwayThresholdMs = baselineMs * 10.0;
        int midwayStops = 0;
        constexpr int attempts = 16;
        for (int attempt = 0; attempt < attempts; ++attempt) {
            auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
            if (!geometry) break;
            std::atomic<bool> cancelled{false};
            std::atomic<bool> packingStarted{false};
            std::atomic<bool> packReturned{false};
            bool cancellerSawRunning = false;
            std::thread canceller([&] {
                while (!packingStarted.load(std::memory_order_acquire))
                    std::this_thread::yield();
                cancelled.store(true, std::memory_order_relaxed);
                cancellerSawRunning = !packReturned.load(std::memory_order_acquire);
            });
            const auto start = std::chrono::steady_clock::now();
            packingStarted.store(true, std::memory_order_release);
            const auto packed = ge::rhi::makeDrawPayload(
                *geometry, range, kGraphicsViewerDeferredDrawRevision, &cancelled);
            const double elapsed = elapsedMs(start);
            packReturned.store(true, std::memory_order_release);
            canceller.join();
            const bool stoppedMidway = !packed && cancellerSawRunning
                && elapsed >= midwayThresholdMs;
            qInfo() << "cancel-during-packing attempt" << attempt
                    << "elapsedMs" << elapsed << "thresholdMs" << midwayThresholdMs
                    << "overlapped" << cancellerSawRunning
                    << "payload" << packed.has_value();
            if (stoppedMidway) ++midwayStops;
        }
        QVERIFY2(midwayStops >= 1, "no attempt stopped midway during packing");
    }

    void carriedBoundsMatchPackedVertices_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("direct-cloud") << 0;
        QTest::newRow("mesh") << 1;
        QTest::newRow("scalar-image") << 2;
        QTest::newRow("organized-surface") << 3;
        QTest::newRow("organized-cloud") << 4;
    }

    // present() trusts the carried bounds for every payload kind, so each
    // producer path must carry bounds equal to a scan of its own vertices.
    void carriedBoundsMatchPackedVertices()
    {
        QFETCH(int, kind);
        std::optional<ge::rhi::DrawPayload> payload;
        if (kind == 0) {
            payload = makePointPayload({{-3.f, 2.f, 10.f}, {5.f, -7.f, -1.f}, {0.f, 0.f, 4.f}},
                                       {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}}, 5);
        } else if (kind == 1) {
            payload = makeQuadPayload({{{240, 30, 20}, {20, 240, 30}, {30, 20, 240}, {200, 200, 20}}},
                                      {1.f, 2.f, 3.f, 4.f}, 6);
        } else if (kind == 2) {
            std::vector<std::uint8_t> bytes(3 * 6, 0xEE);
            for (int y = 0; y < 3; ++y)
                for (int x = 0; x < 4; ++x)
                    bytes[y * 6 + x] = static_cast<std::uint8_t>(100 + 2 * x + 3 * y);
            GraphicsFrameBuilder builder;
            GraphicsImage image;
            image.width = 4;
            image.height = 3;
            image.stride = 6;
            image.pixelFormat = GraphicsImagePixelFormat::Mono8;
            image.pixels = own<std::uint8_t>(builder, std::move(bytes));
            QVERIFY(image.isValid());
            payload = ge::rhi::makeScalarImagePayload(std::move(image), 7);
        } else {
            const GraphicsFrame frame = workerPayloadRangeFrame(kind == 3 ? 0 : 5);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            const auto range = std::make_shared<const RangeFrame>(frame.ranges().front().payload);
            if (kind == 3) {
                auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
                QVERIFY(geometry);
                payload = ge::rhi::makeDrawPayload(*geometry, range, 8);
            } else {
                GraphicsFrameBuilder builder;
                std::vector<std::size_t> rows;
                auto built = RangeFrameGeometryBuilder::buildPointCloud(builder, *range, true, &rows, nullptr);
                QVERIFY(built);
                builder.addPointCloud("derived", std::move(built).value(), "Derived Point Cloud");
                auto publishedFrame = std::move(builder).publish();
                QVERIFY(publishedFrame);
                const auto cloud = publishedFrame.value().pointClouds().front().payload;
                payload = ge::rhi::makeDrawPayload(cloud,
                    ge::rhi::OrganizedSource{range, std::move(rows), 9, {}, {}});
            }
        }
        QVERIFY(payload && !payload->vertices.empty());
        std::array<double, 3> minimum = {payload->vertices.front().position[0],
                                         payload->vertices.front().position[1],
                                         payload->vertices.front().position[2]};
        std::array<double, 3> maximum = minimum;
        for (const auto& vertex : payload->vertices) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                minimum[axis] = std::min(minimum[axis], double(vertex.position[axis]));
                maximum[axis] = std::max(maximum[axis], double(vertex.position[axis]));
            }
        }
        QVERIFY(payload->boundsMinimum == minimum);
        QVERIFY(payload->boundsMaximum == maximum);
    }

    void nanometreGridDrawsLikeMillimetreGrid_data()
    {
        QTest::addColumn<double>("pitchNm");
        QTest::addColumn<bool>("perspective");
        QTest::addColumn<bool>("nanometreSource");
        for (const double pitch : {1., 2., 5., 10.})
            for (const bool perspective : {false, true})
                for (const bool nanometres : {true, false})
                    QTest::newRow(qPrintable(QStringLiteral("%1 nm %2 %3 source").arg(pitch)
                        .arg(perspective ? QStringLiteral("perspective") : QStringLiteral("parallel"),
                             nanometres ? QStringLiteral("nm") : QStringLiteral("mm"))))
                        << pitch << perspective << nanometres;
    }

    void nanometreGridDrawsLikeMillimetreGrid()
    {
        QFETCH(double, pitchNm);
        QFETCH(bool, perspective);
        QFETCH(bool, nanometreSource);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        // A roof: the two halves face different ways, so shading separates
        // them although every sample has the same color. Only the pitch
        // changes between the pictures, therefore they must match.
        constexpr int side = 9;
        struct Shot { QImage image; std::vector<std::array<float, 3>> normals; ge::rhi::PickedRangeSample pick; };
        const auto shoot = [&](double pitchMm, GraphicsLengthUnit unit, double zoom) -> std::optional<Shot> {
            const double pitch = convertGraphicsLength(pitchMm, GraphicsLengthUnit::Millimeter, unit);
            GraphicsFrameBuilder builder;
            auto range = std::make_shared<RangeFrame>();
            range->width = range->height = side;
            range->lengthUnit = unit;
            range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range->xScale = range->yScale = range->zScale = pitch;
            range->xOffset = range->yOffset = -4. * pitch;
            std::vector<float> heights;
            for (int row = 0; row < side; ++row)
                for (int column = 0; column < side; ++column) heights.push_back(float(4 - std::abs(column - 4)));
            range->zValues = own<float>(builder, std::move(heights));
            range->rgb = own<std::uint8_t>(builder, std::vector<std::uint8_t>(side * side * 3, 200));
            const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(*range);
            if (!prepared) return std::nullopt;
            auto payload = ge::rhi::makeDrawPayload(*prepared, range, 51);
            if (!payload) return std::nullopt;
            Shot shot;
            for (const auto& vertex : payload->vertices)
                shot.normals.push_back({vertex.normal[0], vertex.normal[1], vertex.normal[2]});

            // A tilted eye, so a view matrix that ignores the direction fails.
            GraphicsCameraState camera;
            camera.parallelProjection = !perspective;
            camera.parallelScale = 6. * pitchMm / zoom;
            const double distance = (perspective ? 24. / zoom : 24.) * pitchMm;
            camera.position = {distance * .6, -distance * .3, distance * .74};
            camera.viewUp = {0, 1, 0};
            camera.clippingRange = {distance * .3, distance * 2.};
            ge::rhi::DrawCore core;
            core.setPayload(std::move(*payload));
            if (!core.setCamera(camera)) return std::nullopt;
            bool ok = false;
            shot.image = fixture.render(core, logicalSize, true, ok);
            const auto pick = core.inspect(QPointF(103, 97), logicalSize);
            if (!ok || !pick) return std::nullopt;
            shot.pick = std::get<ge::rhi::PickedRangeSample>(*pick);
            return shot;
        };
        const auto unit = nanometreSource ? GraphicsLengthUnit::Nanometer : GraphicsLengthUnit::Millimeter;
        for (const double zoom : {1., 2.}) {
            const auto expected = shoot(1., GraphicsLengthUnit::Millimeter, zoom);
            const auto actual = shoot(pitchNm * 1.e-6, unit, zoom);
            QVERIFY(expected && actual);

            // The oracle itself shows two shades.
            QSet<int> shades;
            for (int x = 0; x < logicalSize.width(); ++x)
                if (const auto pixel = expected->image.pixel(x, 100); !isClearPixel(pixel, 6)) shades.insert(qRed(pixel) / 16);
            QVERIFY(shades.size() >= 2);

            QCOMPARE(actual->normals.size(), expected->normals.size());
            for (std::size_t i = 0; i < expected->normals.size(); ++i) {
                double cosine = 0;
                for (int axis = 0; axis < 3; ++axis) cosine += double(actual->normals[i][axis]) * expected->normals[i][axis];
                QVERIFY2(cosine > .9999, qPrintable(QStringLiteral("normal %1 cosine %2").arg(i).arg(cosine)));
            }
            int different = 0;
            for (int y = 0; y < logicalSize.height(); ++y)
                for (int x = 0; x < logicalSize.width(); ++x) {
                    const auto a = actual->image.pixel(x, y), b = expected->image.pixel(x, y);
                    if (std::abs(qRed(a) - qRed(b)) > 4) ++different;
                }
            // Float32 rounding may move single edge pixels.
            QVERIFY2(different < 100, qPrintable(QStringLiteral("zoom %1: %2 pixels differ").arg(zoom).arg(different)));

            QCOMPARE(actual->pick.sample, expected->pick.sample);
            for (int axis = 0; axis < 3; ++axis)
                QVERIFY(std::abs(actual->pick.position[axis] / (pitchNm * 1.e-6) - expected->pick.position[axis]) < 1.e-6);
        }
    }

    void lengthReadoutShowsOneNanometreInEveryUnit()
    {
        using Unit = GraphicsLengthUnit;
        const auto text = graphics::lengthReadoutNumber;
        for (const int pitch : {1, 2, 5, 10}) {
            const double millimetres = pitch * 1.e-6;
            QCOMPARE(text(millimetres, Unit::Nanometer), QStringLiteral("%1.000").arg(pitch));
            QCOMPARE(text(millimetres, Unit::Micrometer), QStringLiteral("0.%1").arg(pitch, 3, 10, QLatin1Char('0')));
        }
        QCOMPARE(text(1.e-6, Unit::Millimeter), QStringLiteral("0.000001"));
        QCOMPARE(text(-1.25e-5, Unit::Micrometer), QStringLiteral("-0.013"));
        QCOMPARE(text(1.e-5, Unit::Millimeter), QStringLiteral("0.00001"));
        // A double keeps 1 nm at a large offset.
        QCOMPARE(text(100.000001, Unit::Millimeter), QStringLiteral("100.000001"));
        // Trailing zeros stop at three decimals, and a Float32 value shows no rounding error.
        QCOMPARE(text(4., Unit::Millimeter), QStringLiteral("4.000"));
        QCOMPARE(text(double(-.3f), Unit::Millimeter), QStringLiteral("-0.300"));
        QCOMPARE(text(double(100.1f), Unit::Millimeter), QStringLiteral("100.100"));
        QCOMPARE(text(double(1000.1f), Unit::Unspecified), QStringLiteral("1000.100"));
    }

};

int main(int argc, char** argv)
{
    qputenv("QT_RHI_LEAK_CHECK", "1");
    QApplication app(argc, argv);
    GraphicsRhiDrawCoreTests test;
    return QTest::qExec(&test, argc, argv);
}
#include "GraphicsRhiDrawCoreTests.moc"
