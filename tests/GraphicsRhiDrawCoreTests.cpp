#include "GraphicsImageFixture.h"
#include "GraphicsMeaningFixture.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "data/detail/GraphicsRangePointIdentity.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "engine/GraphicsFrameInternals.h"
#include "GraphicsStandardWideMonoSourceFixture.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/View3DBackend.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/presentation/DerivedBuildPipeline.h"
#include "engine/range/GraphicsViewerPreparedDraw.h"
#include "engine/range/GraphicsViewerPreparedRange.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "graphics/LengthReadout.h"
#include "graphics/StoredValueText.h"
#include "graphics/rhi/RhiDrawCore.h"
#include "graphics/rhi/RhiViewerWidget.h"

#include <QApplication>
#include <QBuffer>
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
#include <tuple>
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
        if (!createTarget(pixels, why)) return false;
        static bool logged = false;
        if (!logged) {
            logged = true;
            const auto driver = rhi->driverInfo();
            qInfo() << "GraphicsRhiDrawCoreTests backend" << rhi->backendName(rhi->backend())
                    << "device" << driver.deviceName << "QPA" << QGuiApplication::platformName();
        }
        return true;
    }

    // Explicitly logical-only: the Null RHI records the real DrawCore command
    // and submission sequence without producing pixels or opening a GPU device.
    // This is a separate normal contract row, never a native-test fallback.
    bool createLogical(const QSize& pixels, QString& why)
    {
        QRhiNullInitParams params;
        rhi.reset(QRhi::create(QRhi::Null, &params));
        if (!rhi || rhi->backend() != QRhi::Null) {
            why = QStringLiteral("The Qt Null RHI is unavailable");
            return false;
        }
        return createTarget(pixels, why);
    }

    bool createTarget(const QSize& pixels, QString& why)
    {
        pixelSize = pixels;
        color.reset(rhi->newTexture(QRhiTexture::RGBA8, pixels, 1,
                                    QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
        depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, pixels, 1));
        if (!color->create() || !depth->create()) {
            why = QStringLiteral("offscreen %1 texture/depth creation failed")
                      .arg(QLatin1String(QRhi::backendName(rhi->backend())));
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
        return true;
    }

    bool recordLogical(ge::rhi::DrawCore& core, const QSize& logical, bool submit)
    {
        if (rhi->backend() != QRhi::Null) return false;
        QRhiCommandBuffer* commands = nullptr;
        if (rhi->beginOffscreenFrame(&commands) != QRhi::FrameOpSuccess || !commands)
            return false;
        const bool drawn = core.draw(*rhi, *target, *commands, logical);
        const bool complete = rhi->endOffscreenFrame() == QRhi::FrameOpSuccess;
        if (drawn && complete && submit)
            core.didSubmit();
        return drawn && complete;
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

PointCloudRenderOptions pointOptions(double size, double opacity = 1.0)
{
    PointCloudRenderOptions options;
    options.pointSize = size;
    options.opacity = opacity;
    return options;
}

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
GraphicsSpan<T> own(GraphicsFrameAssembler& builder, std::vector<T> values)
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
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    for (std::size_t i = 0; i < points.size(); ++i) {
        cloud.xyz.insert(cloud.xyz.end(), points[i].begin(), points[i].end());
        cloud.rgb.insert(cloud.rgb.end(), colors[i].begin(), colors[i].end());
    }
    if (cloud.xyz.empty() || cloud.rgb.empty())
        return std::nullopt;
    return ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
}

// One quad, vertices (-5,-5), (5,-5), (5,5), (-5,5) at z=0. On a 200x200
// logical view with parallelScale 10 the corners land at (50,150), (150,150),
// (150,50) and (50,50); logical (58,58) is inside the v0-v2-v3 triangle and
// nearest to corner v3.
std::optional<ge::rhi::DrawPayload> makeQuadPayload(
    const std::array<std::array<std::uint8_t, 3>, 4>& colors,
    const std::array<float, 4>& scalars, std::uint64_t revision)
{
    SurfaceSamples mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = {-5,-5,0, 5,-5,0, 5,5,0, -5,5,0};
    mesh.triangles = {0, 1, 2, 0, 2, 3};
    for (const auto& color : colors)
        mesh.rgb.insert(mesh.rgb.end(), color.begin(), color.end());
    mesh.scalarFields.push_back(PointFieldSamples{"Height", std::vector<float>(scalars.begin(), scalars.end()), {}});
    if (mesh.xyz.empty() || mesh.triangles.empty() || mesh.rgb.empty() || mesh.scalarFields.empty())
        return std::nullopt;
    return ge::rhi::makeDrawPayload(publishedPoints(mesh), revision);
}

// The square of makeQuadPayload as a dense grid in one color, large enough to
// need several upload pieces. In the surface, one piece holds both vertices
// and indices.
std::optional<ge::rhi::DrawPayload> makeLargePayload(
    bool surface, const std::array<std::uint8_t, 3>& color, std::uint64_t revision)
{
    const std::uint32_t side = surface ? 1250 : 1650;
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
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = std::move(xyz);
        cloud.rgb = std::move(rgb);
        return cloud.xyz.empty() || cloud.rgb.empty()
            ? std::nullopt : ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
    }
    std::vector<std::uint32_t> triangles;
    triangles.reserve(std::size_t{side - 1} * (side - 1) * 6);
    for (std::uint32_t y = 0; y + 1 < side; ++y)
        for (std::uint32_t x = 0; x + 1 < side; ++x) {
            const auto at = y * side + x;
            triangles.insert(triangles.end(), {at, at + 1, at + side + 1, at, at + side + 1, at + side});
        }
    SurfaceSamples mesh;
    mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
    mesh.xyz = std::move(xyz);
    mesh.rgb = std::move(rgb);
    mesh.triangles = std::move(triangles);
    return mesh.xyz.empty() || mesh.rgb.empty() || mesh.triangles.empty()
        ? std::nullopt : ge::rhi::makeDrawPayload(publishedPoints(mesh), revision);
}

std::size_t uploadPieces(const ge::rhi::DrawPayload& payload)
{
    const auto bytes = payload.vertices.size() * sizeof(ge::rhi::Vertex)
        + payload.indices.size() * sizeof(std::uint32_t);
    return (bytes + ge::rhi::DrawCore::uploadPieceBytes - 1) / ge::rhi::DrawCore::uploadPieceBytes;
}

// Kinds: 0 uniform pitch, 1 explicit XY, 2 pixel grid, 3 gaps, 4 RGB,
// 5 explicit XY with gaps and RGB (organized cloud).
RangeSamples workerRangeSamples(int kind)
{
    RangeSamples range;
    range.width = 6;
    range.height = 5;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.z.scale = 2.0;
    range.z.offset = -100.0;
    if (kind != 2) {
        range.xyCoordinateMode = kind == 1 || kind == 5 ? RangeFrameXYCoordinateMode::ExplicitXY
                                                       : RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = 0.5;
        range.yScale = 2.0;
        range.xOffset = 10.0;
        range.yOffset = -20.0;
    }
    const std::size_t count = 30;
    range.zValues.resize(count);
    for (std::size_t i = 0; i < count; ++i) range.zValues[i] = static_cast<float>(i) * 0.25F;
    if (kind == 1 || kind == 5) {
        range.xValues.resize(count);
        range.yValues.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            range.xValues[i] = 100.0F + static_cast<float>(i % 6) * 1.5F + static_cast<float>(i / 6) * 0.25F;
            range.yValues[i] = -50.0F + static_cast<float>(i / 6) * 2.5F - static_cast<float>(i % 6) * 0.5F;
        }
    }
    if (kind == 3 || kind == 5) {
        range.validMask.assign(count, 1);
        for (std::size_t i = 0; i < count; ++i)
            if (i % 7 == 3) range.validMask[i] = 0;
    }
    if (kind == 4 || kind == 5) {
        range.rgb.resize(count * 3);
        for (std::size_t i = 0; i < count; ++i) {
            range.rgb[i * 3] = static_cast<std::uint8_t>(i * 7 % 251);
            range.rgb[i * 3 + 1] = static_cast<std::uint8_t>(i * 11 % 241);
            range.rgb[i * 3 + 2] = static_cast<std::uint8_t>(255 - i * 3 % 256);
        }
    }
    return range;
}

GraphicsFrame workerPayloadRangeFrame(int kind)
{
    GraphicsFrameAssembler builder;
    workerRangeSamples(kind).addTo(builder, "primary");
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
    if (sourceA->range != sourceB->range) return fail("source range identity");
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

// Three columns at x = -5, 0, 5 (logical 50, 100, 150) and two rows. The
// height step is small, so every surface normal faces the camera.
struct ColorCase
{
    ColorMode mode = ColorMode::Rainbow;
    ScalarFieldSource source = ScalarFieldSource::Height;
    bool rgb = false;
    bool fields = true;
    std::optional<RainbowRange> fixed = std::nullopt;
};

std::optional<ge::rhi::DrawPayload> makeColorPayload(int kind, bool withRgb, bool withFields,
                                                           std::uint64_t revision, float heightStep = .001f,
                                                           float intensityOffset = 0.f)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<float> xyz, z, intensity, confidence;
    std::vector<std::uint8_t> rgb;
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 3; ++column) {
            z.push_back(heightStep * column);
            xyz.insert(xyz.end(), {-5.f + 5.f * column, -5.f + 10.f * row, z.back()});
            intensity.push_back(30.f - 10.f * column + intensityOffset);
            confidence.push_back(column == 1 ? nan : 2.f * column);
            rgb.insert(rgb.end(), {std::uint8_t(200), std::uint8_t(100), std::uint8_t(50)});
        }
    if (kind < 2) {
        RangeSamples range;
        range.width = 3;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = 5.0;
        range.yScale = 10.0;
        range.xOffset = range.yOffset = -5.0;
        range.zValues = std::move(z);
        if (withFields) {
            range.intensityValues = std::move(intensity);
            range.confidenceValues = std::move(confidence);
        }
        if (withRgb) range.rgb = std::move(rgb);
        const GraphicsRangeHandle rangeHandle = publishedRange(std::move(range));
        if (kind == 0) {
            const auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(rangeHandle);
            return geometry ? ge::rhi::makeDrawPayload(*geometry, rangeHandle, revision) : std::nullopt;
        }
        const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(rangeHandle, nullptr);
        if (!rows) return std::nullopt;
        return ge::rhi::makeDrawPayload(
            ge::rhi::OrganizedSource{rangeHandle, *rows, revision, {}, {}});
    }
    std::vector<PointFieldSamples> fields;
    if (withFields) {
        fields.push_back(PointFieldSamples{"Intensity", std::move(intensity), {}});
        fields.push_back(PointFieldSamples{"Confidence", std::move(confidence), {}});
    }
    if (kind == 2) {
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = std::move(xyz);
        mesh.triangles = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
        if (withRgb) mesh.rgb = std::move(rgb);
        mesh.scalarFields = std::move(fields);
        return ge::rhi::makeDrawPayload(publishedPoints(mesh), revision);
    }
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = std::move(xyz);
    if (withRgb) cloud.rgb = std::move(rgb);
    cloud.scalarFields = std::move(fields);
    return ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
}


template <typename T>
std::optional<ge::rhi::DrawPayload> makeTypedScalarPayload(
    const int kind, const std::array<T, 3>& columns, const char* const fieldName, const std::uint64_t revision)
{
    std::array<T, 6> values{};
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 3; ++column)
            values[static_cast<std::size_t>(row * 3 + column)] = columns[static_cast<std::size_t>(column)];
    if (kind < 2) {
        GraphicsFrameBuilder builder;
        auto range = builder.addRange("range", 3, 2);
        range->lengthUnit = GraphicsLengthUnit::Millimeter;
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range->xScale = 5.0;
        range->yScale = 10.0;
        range->xOffset = range->yOffset = -5.0;
        const std::array<float, 6> z{};
        range.addZ(z.data());
        range.addScalarField(fieldName, values.data());
        const auto published = builder.publish();
        if (!published) return std::nullopt;
        const GraphicsRangeHandle handle(published.value(), published.value().ranges().front());
        if (kind == 0) {
            const auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
            return geometry ? ge::rhi::makeDrawPayload(*geometry, handle, revision) : std::nullopt;
        }
        const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(handle, nullptr);
        if (!rows) return std::nullopt;
        return ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{handle, *rows, revision, {}, {}});
    }
    std::array<float, 18> xyz{};
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 3; ++column) {
            const std::size_t base = static_cast<std::size_t>((row * 3 + column) * 3);
            xyz[base] = -5.f + 5.f * column;
            xyz[base + 1] = -5.f + 10.f * row;
            xyz[base + 2] = 0.f;
        }
    GraphicsFrameBuilder builder;
    if (kind == 2) {
        auto mesh = builder.addSurface("points", 6, 4);
        mesh->lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.addXyz(xyz.data());
        static constexpr std::array<std::uint32_t, 12> triangles{0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
        mesh.addTriangles(triangles.data());
        mesh.addScalarField(fieldName, values.data());
    } else {
        auto cloud = builder.addPointCloud("points", 6);
        cloud->lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.addXyz(xyz.data());
        cloud.addScalarField(fieldName, values.data());
    }
    const auto published = builder.publish();
    if (!published) return std::nullopt;
    if (kind == 2) return ge::rhi::makeDrawPayload(GraphicsSurfaceHandle(published.value(), published.value().surfaces().front()), revision);
    return ge::rhi::makeDrawPayload(GraphicsPointCloudHandle(published.value(), published.value().pointClouds().front()), revision);
}

std::array<int, 3> expectedRainbowBytes(const double normalized)
{
    const auto rgb = sampleRainbow(normalized);
    return {static_cast<int>(std::lround(rgb[0] * 255.0)), static_cast<int>(std::lround(rgb[1] * 255.0)),
            static_cast<int>(std::lround(rgb[2] * 255.0))};
}

ge::rhi::PickedScalar floatPick(QString name, const double value)
{
    return {std::move(name), {value, graphics::StoredSample{GraphicsNumber(value), GraphicsSampleType::Float, 32U}}};
}

std::optional<double> physicalPick(const std::optional<ge::rhi::PickedValue>& value)
{
    return value ? std::optional(value->physical) : std::nullopt;
}

void applyColors(ge::rhi::DrawCore& core, const ColorMappingSettings& settings)
{
    SurfaceRenderOptions surface;
    static_cast<ColorMappingSettings&>(surface) = settings;
    core.setSurfaceOptions(surface);
    auto cloud = pointOptions(15);
    static_cast<ColorMappingSettings&>(cloud) = settings;
    core.setPointCloudOptions(cloud);
}

// The color at a column. Surfaces are lit: a face towards the camera shows
// 0.808 of its color plus a highlight of 0.022.
bool showsColor(const QImage& image, int column, bool surface, const std::array<int, 3>& color, QString* why)
{
    const auto pixel = image.pixel(50 + 50 * column + (column == 0 ? 2 : column == 2 ? -2 : 0), 52);
    const std::array<int, 3> actual{qRed(pixel), qGreen(pixel), qBlue(pixel)};
    for (int channel = 0; channel < 3; ++channel) {
        const double expected = surface ? .808 * color[channel] + 5.7 : color[channel];
        // A surface blends about 4 % of the next column at the sampled pixel.
        if (std::abs(actual[channel] - expected) <= (surface ? 16 : 3)) continue;
        *why = QStringLiteral("column %1 is %2,%3,%4").arg(column).arg(actual[0]).arg(actual[1]).arg(actual[2]);
        return false;
    }
    return true;
}

QColor expectedRainbowColor(double value, double minimum, double maximum)
{
    const double extent = maximum > minimum ? maximum - minimum : 1.0;
    const double normalized = std::clamp((value - minimum) / extent, 0.0, 1.0);
    const auto rgb = sampleRainbow(normalized);
    return QColor::fromRgbF(float(rgb[0]), float(rgb[1]), float(rgb[2]));
}

bool colorNear(const QColor& actual, const QColor& expected, int tolerance = 2)
{
    return std::abs(actual.red() - expected.red()) <= tolerance
        && std::abs(actual.green() - expected.green()) <= tolerance
        && std::abs(actual.blue() - expected.blue()) <= tolerance;
}

bool sameFloats(const std::vector<float>& actual, const std::vector<float>& expected)
{
    if (actual.size() != expected.size()) return false;
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (std::isnan(actual[i]) && std::isnan(expected[i])) continue;
        if (actual[i] != expected[i]) return false;
    }
    return true;
}

ge::rhi::DrawPayload colorPointPayload(bool scalarField, float value, std::uint64_t revision)
{
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = {0.f, 0.f, scalarField ? 0.f : value};
    if (scalarField) cloud.scalarFields.push_back(PointFieldSamples{"Intensity", {value}, {}});
    auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
    Q_ASSERT(payload.has_value());
    return std::move(*payload);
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
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = std::move(xyz);
        mesh.rgb = std::move(rgb);
        mesh.triangles = std::move(triangles);
        QVERIFY(!mesh.xyz.empty() && !mesh.triangles.empty());
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(mesh), 80);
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
        QVERIFY(vertex->scalars == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Height"), 44.125)}));
        QVERIFY(vertex->rgb.has_value()
                && *vertex->rgb == (std::array<std::uint8_t, 3>{250, 220, 10}));
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());
    }

    void meshVertexPickUsesSubmittedColorField_data()
    {
        QTest::addColumn<bool>("logicalOnly");
        QTest::newRow("logical-null-rhi") << true;
        QTest::newRow("native-framebuffer") << false;
    }

    void meshVertexPickUsesSubmittedColorField()
    {
        QFETCH(bool, logicalOnly);
        OffscreenTarget fixture;
        QString why;
        if (logicalOnly) {
            QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
            QCOMPARE(fixture.rhi->backend(), QRhi::Null);
        } else {
            GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        }
        const auto payloadFor = [](std::uint64_t revision, float offset, bool confidence,
                                   bool legacyScalar, float lastPrimary = 44.125f) {
            SurfaceSamples mesh;
            mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
            mesh.xyz = {-5,-5,0, 5,-5,0, 5,5,0, -5,5,0};
            mesh.triangles = {0,1,2,0,2,3};
            mesh.rgb = {200,10,10, 10,200,10, 10,10,200, 250,220,10};
            if (legacyScalar)
                mesh.scalarFields.push_back(PointFieldSamples{"Height", {11.25f,22.5f,33.75f,lastPrimary}, {}});
            mesh.scalarFields.push_back(PointFieldSamples{"Intensity", {3+offset,4+offset,5+offset,6+offset}, {}});
            if (confidence)
                mesh.scalarFields.push_back(PointFieldSamples{"Confidence", {.75f,.5f,.25f,.125f}, {}});
            return ge::rhi::makeDrawPayload(publishedPoints(mesh), revision);
        };
        ge::rhi::DrawCore core;
        SurfaceRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {3.,6.};
        options.rainbowRanges.at(RainbowRangeKey::Confidence) = {.125,.75};
        core.setSurfaceOptions(options);
        QVERIFY(core.setCamera(makeCamera()));
        auto first = payloadFor(41, 0.f, true, false);
        QVERIFY(first);
        QVERIFY(ge::rhi::selectScalars(*first, options, nullptr));
        QVERIFY(first->scalars);
        QCOMPARE(first->scalars->values, (std::vector<float>{0.f, 1.f / 3.f, 2.f / 3.f, 1.f}));
        core.setPayload(std::move(*first));
        bool ok = false;
        const auto draw = [&](bool submit) -> QImage {
            if (logicalOnly) {
                ok = fixture.recordLogical(core, logicalSize, submit);
                return {};
            }
            return fixture.render(core, logicalSize, submit, ok);
        };
        const QPoint click(58,58); // Hand-derived: in the v0-v2-v3 face, nearest vertex v3.
        const auto sample = [&] { return core.inspect(click, logicalSize); };
        const auto check = [&](std::uint64_t revision, const std::vector<ge::rhi::PickedScalar>& expected) {
            const auto pick = sample();
            QVERIFY(pick);
            const auto* vertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
            QVERIFY(vertex);
            QCOMPARE(vertex->revision, revision);
            QCOMPARE(vertex->vertex, std::size_t(3));
            QCOMPARE(vertex->position, (std::array<double,3>{-5.,5.,0.}));
            QCOMPARE(vertex->rgb, (std::optional<std::array<std::uint8_t,3>>{{250,220,10}}));
            QVERIFY(vertex->scalars == expected);
        };
        const auto intensity = draw(true);
        QVERIFY(ok);
        if (!logicalOnly)
            QVERIFY(intensity.pixelColor(click).red() > intensity.pixelColor(click).blue());
        check(41, {floatPick(QStringLiteral("Intensity"), 6.0)});
        const auto firstUploadCount = core.geometryUploads();
        QCOMPARE(firstUploadCount, std::size_t(1));
        auto previous = sample();
        QVERIFY(previous);

        // A recolor is encoded but the authoritative source value remains that
        // of the last submitted draw until the submission is acknowledged.
        options.scalarSource = ScalarFieldSource::Confidence;
        core.setSurfaceOptions(options);
        const auto confidence = draw(false);
        QVERIFY(ok);
        if (!logicalOnly)
            QVERIFY(confidence.pixelColor(click).blue() > confidence.pixelColor(click).red());
        check(41, {floatPick(QStringLiteral("Intensity"), 6.0)});
        core.didSubmit();
        check(41, {floatPick(QStringLiteral("Intensity"), 6.0), floatPick(QStringLiteral("Confidence"), 0.125)});
        auto* picked = std::get_if<ge::rhi::PickedGeometryVertex>(&*previous);
        QVERIFY(picked && core.updatePointScalar(*picked));
        QVERIFY(picked->scalars == (std::vector<ge::rhi::PickedScalar>{
            floatPick(QStringLiteral("Intensity"), 6.0), floatPick(QStringLiteral("Confidence"), 0.125)}));
        QCOMPARE(core.geometryUploads(), firstUploadCount);

        // A newer source has a primary legacy scalar and a different measured
        // Intensity; it does not have Confidence. No future values before submit.
        auto second = payloadFor(42, 10.f, false, true);
        QVERIFY(second);
        core.setPayload(std::move(*second));
        static_cast<void>(draw(false));
        QVERIFY(ok);
        check(41, {floatPick(QStringLiteral("Intensity"), 6.0), floatPick(QStringLiteral("Confidence"), 0.125)});
        core.didSubmit();
        check(42, {floatPick(QStringLiteral("Height"), 44.125)}); // Existing primary S; absent selected Confidence.
        QVERIFY(!core.updatePointScalar(*picked)); // A direct pick cannot follow a different source revision.
        options.scalarSource = ScalarFieldSource::Intensity;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {13.,16.};
        core.setSurfaceOptions(options);
        static_cast<void>(draw(true));
        QVERIFY(ok);
        check(42, {floatPick(QStringLiteral("Height"), 44.125), floatPick(QStringLiteral("Intensity"), 16.0)});
        auto secondPick = sample();
        QVERIFY(secondPick);

        options.scalarSource = ScalarFieldSource::Scalar;
        options.rainbowRanges.at(RainbowRangeKey::Scalar) = {11.25,44.125};
        core.setSurfaceOptions(options);
        static_cast<void>(draw(true));
        QVERIFY(ok);
        check(42, {floatPick(QStringLiteral("Height"), 44.125)}); // Explicit Scalar selects the legacy primary first.
        auto* secondVertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*secondPick);
        QVERIFY(secondVertex && core.updatePointScalar(*secondVertex));
        QVERIFY(secondVertex->scalars == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Height"), 44.125)}));
        QCOMPARE(secondVertex->vertex, std::size_t(3));

        options.colorMode = ColorMode::Original;
        core.setSurfaceOptions(options);
        static_cast<void>(draw(true));
        QVERIFY(ok);
        check(42, {floatPick(QStringLiteral("Height"), 44.125)}); // Same legacy scalar, no selected named field.

        // A missing primary measurement is represented by NaN on an otherwise
        // valid mesh vertex. Keep that original value and its displayed meaning,
        // but do not report a changed readout on every unchanged submission.
        auto missing = payloadFor(43, 20.f, false, true, std::numeric_limits<float>::quiet_NaN());
        QVERIFY(missing);
        core.setPayload(std::move(*missing));
        static_cast<void>(draw(true));
        QVERIFY(ok);
        auto missingPick = sample();
        QVERIFY(missingPick);
        auto* missingVertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*missingPick);
        QVERIFY(missingVertex);
        QCOMPARE(missingVertex->vertex, std::size_t(3));
        QVERIFY(missingVertex->scalars.empty());
        static_cast<void>(draw(true));
        QVERIFY(ok);
        const bool primaryChanged = core.updatePointScalar(*missingVertex);

        // The same primary NaN can accompany a valid named measurement.
        // Selecting that named field is a real readout change, repeating it is not.
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {23.,26.};
        core.setSurfaceOptions(options);
        static_cast<void>(draw(true));
        QVERIFY(ok);
        QVERIFY(core.updatePointScalar(*missingVertex));
        QVERIFY(missingVertex->scalars == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Intensity"), 26.0)}));
        static_cast<void>(draw(true));
        QVERIFY(ok);
        const bool namedChanged = core.updatePointScalar(*missingVertex);
        QCOMPARE((std::array<bool,2>{primaryChanged, namedChanged}), (std::array<bool,2>{false, false}));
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
        core.setPointCloudOptions(pointOptions(7));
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
        QVERIFY(vertex->scalars.empty());
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());
    }

    void pointCloudPickUsesSubmittedColorField_data()
    {
        QTest::addColumn<bool>("logicalOnly");
        QTest::newRow("logical-null-rhi") << true;
        QTest::newRow("native-framebuffer") << false;
    }

    void pointCloudPickUsesSubmittedColorField()
    {
        QFETCH(bool, logicalOnly);
        OffscreenTarget fixture;
        QString why;
        if (logicalOnly) {
            QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
            QCOMPARE(fixture.rhi->backend(), QRhi::Null);
        } else {
            GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        }
        const auto payloadFor = [](std::uint64_t revision, float offset, bool confidence) {
            CloudSamples cloud;
            cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
            cloud.xyz = {-20,-20,-5, 20,20,0, 3,-2,1, -15,0,0};
            cloud.rgb = {1,2,3, 4,5,6, 12,34,220, 7,8,9};
            cloud.scalarFields.push_back(PointFieldSamples{"Intensity", {4+offset,5+offset,6+offset,7+offset}, {}});
            if (confidence)
                cloud.scalarFields.push_back(PointFieldSamples{"Confidence", {.25f,.5f,.75f,1.f}, {}});
            return ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
        };
        ge::rhi::DrawCore core;
        auto options = pointOptions(7);
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {6.,7.};
        options.rainbowRanges.at(RainbowRangeKey::Confidence) = {.5,.75};
        core.setPointCloudOptions(options);
        QVERIFY(core.setCamera(makeCamera()));
        auto first = payloadFor(42, 0.f, true);
        QVERIFY(first);
        core.setPayload(std::move(*first));
        bool ok = false;
        const auto draw = [&](bool submit) -> QImage {
            if (logicalOnly) {
                ok = fixture.recordLogical(core, logicalSize, submit);
                return {};
            }
            return fixture.render(core, logicalSize, submit, ok);
        };
        const auto click = QPointF(130,120);
        const auto sample = [&] { return core.inspect(click,logicalSize); };
        const auto check = [&](std::uint64_t revision, const std::vector<ge::rhi::PickedScalar>& expected) {
            const auto pick = sample();
            QVERIFY(pick);
            const auto* vertex = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
            QVERIFY(vertex);
            QCOMPARE(vertex->revision, revision);
            QCOMPARE(vertex->vertex, std::size_t{2});
            QCOMPARE(vertex->position, (std::array<double,3>{3.,-2.,1.}));
            QCOMPARE(vertex->rgb, (std::optional<std::array<std::uint8_t,3>>{{12,34,220}}));
            QVERIFY(vertex->scalars == expected);
        };
        auto image = draw(true);
        QVERIFY(ok);
        if (!logicalOnly) QVERIFY(colorNear(image.pixelColor(click.toPoint()), QColor(Qt::blue)));
        check(42, {floatPick(QStringLiteral("Intensity"), 6.0)});
        // Recoloring the same geometry changes the point's quantitative field
        // only when its new draw is actually submitted.
        options.scalarSource = ScalarFieldSource::Confidence;
        core.setPointCloudOptions(options);
        check(42, {floatPick(QStringLiteral("Intensity"), 6.0)});
        image = draw(false);
        QVERIFY(ok);
        if (!logicalOnly) QVERIFY(colorNear(image.pixelColor(click.toPoint()), QColor(Qt::red)));
        check(42, {floatPick(QStringLiteral("Intensity"), 6.0)});
        core.didSubmit();
        check(42, {floatPick(QStringLiteral("Intensity"), 6.0), floatPick(QStringLiteral("Confidence"), 0.75)});

        // An encoded but not submitted new revision is also not the source of a pick.
        options.scalarSource = ScalarFieldSource::Intensity;
        core.setPointCloudOptions(options);
        auto second = payloadFor(43, 10.f, false);
        QVERIFY(second);
        core.setPayload(std::move(*second));
        static_cast<void>(draw(false));
        QVERIFY(ok);
        check(42, {floatPick(QStringLiteral("Intensity"), 6.0), floatPick(QStringLiteral("Confidence"), 0.75)});
        core.didSubmit();
        check(43, {floatPick(QStringLiteral("Intensity"), 16.0)});
        options.scalarSource = ScalarFieldSource::Confidence;
        core.setPointCloudOptions(options);
        check(43, {floatPick(QStringLiteral("Intensity"), 16.0)});
        image = draw(true);
        QVERIFY(ok);
        if (!logicalOnly) QVERIFY(colorNear(image.pixelColor(click.toPoint()), QColor(Qt::black)));
        check(43, {floatPick(QStringLiteral("Intensity"), 16.0)});
    }

    void affineRangeUsesOriginalGridForLogicalDrawAndPick()
    {
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        QCOMPARE(fixture.rhi->backend(), QRhi::Null);
        RangeSamples frame;
        frame.width = 3; frame.height = 2;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
        frame.xOffset = 1.500000125; frame.yOffset = -0.25;
        frame.xScale = 0.; frame.yScale = 0.;
        frame.xRowStep = -1.5; frame.yColumnStep = 0.25;
        frame.zValues = {0,0,0,0,0,0};
        frame.intensityValues = {20,22,24,26,28,30};
        const GraphicsRangeHandle frameHandle = publishedRange(frame);
        QVERIFY(frameHandle.isValid());

        const auto checkPacked = [&](const ge::rhi::DrawPayload& payload) {
            QCOMPARE(payload.vertices.size(), std::size_t(6));
            QCOMPARE(payload.vertices[0].position[0], 0.F);
            QCOMPARE(payload.vertices[0].position[1], 0.F);
            QCOMPARE(payload.vertices[4].position[0], -1.5F);
            QCOMPARE(payload.vertices[4].position[1], 0.25F);
            const auto& source = std::get<ge::rhi::OrganizedSource>(*payload.source);
            QCOMPARE(source.renderOrigin[0], 1.500000125);
            QCOMPARE(source.renderOrigin[1], -0.25);
            QCOMPARE(source.renderOriginSample, std::size_t(0));
        };
        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(frameHandle);
        QVERIFY(prepared);
        const auto surface = ge::rhi::makeDrawPayload(*prepared, frameHandle, 40);
        QVERIFY(surface);
        checkPacked(*surface);

        const auto payloadFor = [](GraphicsRangeHandle source, std::uint64_t revision) {
            auto payload = ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{
                std::move(source), ge::rhi::OrganizedSource::RowStarts{0,3,6}, revision,
                {}, QStringLiteral("affine")});
            return payload;
        };
        auto first = payloadFor(frameHandle, 41);
        QVERIFY(first);
        checkPacked(*first);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*first));
        core.setPointCloudOptions(pointOptions(7));
        QVERIFY(core.setCamera(makeCamera(false, 2.0)));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const QPointF pixel(logicalSize.width() * 0.5, logicalSize.height() * 0.5);
        const auto check = [&](std::uint64_t revision, float intensity) {
            const auto hit = core.inspect(pixel, logicalSize);
            QVERIFY(hit);
            const auto* sample = std::get_if<ge::rhi::PickedRangeSample>(&*hit);
            QVERIFY(sample);
            QCOMPARE(sample->sample, std::size_t(4));
            QCOMPARE(sample->revision, revision);
            QCOMPARE(sample->anchor.column, 1);
            QCOMPARE(sample->anchor.row, 1);
            QCOMPARE(sample->position[0], 1.500000125 - 1.5);
            QCOMPARE(sample->position[1], 0.0);
            QCOMPARE(sample->position[2], 0.0);
            QCOMPARE(physicalPick(sample->intensity), std::optional<float>(intensity));
            const auto marker = core.submittedMarkerPosition(*hit, logicalSize);
            QVERIFY(marker);
            QVERIFY(std::abs(marker->x() - pixel.x()) < 1.e-3);
            QVERIFY(std::abs(marker->y() - pixel.y()) < 1.e-3);
        };
        check(41, 28.F);
        RangeSamples secondFrame = frame;
        secondFrame.intensityValues = {120,122,124,126,128,130};
        auto second = payloadFor(publishedRange(secondFrame), 42);
        QVERIFY(second);
        core.setPayload(std::move(*second));
        check(41, 28.F);
        QVERIFY(fixture.recordLogical(core, logicalSize, false));
        check(41, 28.F);
        core.didSubmit();
        check(42, 128.F);
    }

    void affineRangeConsumersAgreeOnSubmittedOriginalSamples_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::addColumn<bool>("unitless");
        QTest::newRow("micrometres-surface") << true << false;
        QTest::newRow("micrometres-cloud") << false << false;
        QTest::newRow("unitless-surface") << true << true;
        QTest::newRow("unitless-cloud") << false << true;
    }

    void affineRangeConsumersAgreeOnSubmittedOriginalSamples()
    {
        QFETCH(bool, surface);
        QFETCH(bool, unitless);
        // Same ordinary affine grid used by the 2D readout/measurement
        // contract: one missing height, independent auxiliary observations,
        // independent stored sensor codes, and a known or undeclared unit.
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = range.height = 2;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
        range.lengthUnit = unitless ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Micrometer;
        range.xOffset = 100; range.yOffset = -20;
        range.xScale = range.yScale = 0;
        range.xRowStep = -5; range.yColumnStep = 3;
        range.z.scale = 2.5; range.z.offset = -5.;
        range.zValues = {10, 20, 30, 40};
        range.validMask = {1, 0, 1, 1};
        range.intensityValues = {12.5F, 0.F, 20.25F, 33.F};
        range.intensityValidMask = {1, 1, 0, 1};
        range.intensityField.displayName = "Reflectance";
        range.confidenceValues = {0.25F, 0.5F, 0.75F, 1.F};
        range.confidenceValidMask = {0, 1, 1, 1};
        range.confidenceField.displayName = "Quality";
        range.rgb = {1, 11, 21, 2, 12, 22, 3, 13, 23, 4, 14, 24};
        range.addTo(builder, "affine");
        const auto published = std::move(builder).publish();
        QVERIFY(published);
        auto frame = std::make_shared<const GraphicsFrame>(published.value());
        const GraphicsRangeHandle source(*frame, *frame->firstRange());

        // Independent positions and values in the source's declared domain.
        // Only physical lengths with a known unit become canonical mm.
        const std::array<std::array<double, 3>, 4> positions{{
            {100, -20, 20}, {100, -17, 45}, {95, -20, 70}, {95, -17, 95}}};
        const double factor = unitless ? 1. : .001;
        const std::array<std::optional<float>, 4> intensities{12.5F, 0.F, std::nullopt, 33.F};
        const std::array<std::optional<float>, 4> confidences{std::nullopt, 0.5F, 0.75F, 1.F};
        const std::array<bool, 4> depths{true, false, true, true};
        const auto near = [](double actual, double expected) {
            return std::abs(actual - expected) < 1.e-10;
        };

        // Native GFD is naturally part of the Viewer target even without VTK;
        // test the actual ordinary stream roundtrip, not an interchange codec.
        // This needs only one roundtrip for each source unit.
        if (surface) {
            QBuffer buffer;
            QVERIFY(buffer.open(QIODevice::ReadWrite));
            QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(*frame, buffer).success);
            QVERIFY(buffer.seek(0));
            GraphicsFrameContext context = GraphicsFrameContext::local();
            const auto loaded = GraphicsSceneFileIO::readGraphicsFrame(buffer, context);
            QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
            const auto* resource = loaded.frame.firstRange();
            QVERIFY(resource);
            const auto& restored = resource->payload;
            QCOMPARE(restored.lengthUnit, source->lengthUnit);
            QCOMPARE(restored.xyCoordinateMode, source->xyCoordinateMode);
            QCOMPARE(restored.xOffset, 100.); QCOMPARE(restored.yOffset, -20.);
            QCOMPARE(restored.xScale, 0.); QCOMPARE(restored.yScale, 0.);
            QCOMPARE(restored.xRowStep, -5.); QCOMPARE(restored.yColumnStep, 3.);
            QCOMPARE(restored.z.scale, 2.5); QCOMPARE(restored.z.offset, -5.);
            QCOMPARE(restored.intensityField.displayName, std::string("Reflectance"));
            QCOMPARE(restored.confidenceField.displayName, std::string("Quality"));
            const GraphicsRangeHandle restoredHandle(loaded.frame, *resource);
            const GraphicsRangeReader sourceReader(source), restoredReader(restoredHandle);
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 2; ++x)
                    for (const auto channel : {RangeFrameChannel::Range, RangeFrameChannel::Intensity,
                                               RangeFrameChannel::Confidence})
                        QCOMPARE(restoredReader.field(channel).physical(x, y),
                                 sourceReader.field(channel).physical(x, y));
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 2; ++x)
                {
                    const auto expected = sourceReader.color().at(x, y);
                    const auto actual = restoredReader.color().at(x, y);
                    QCOMPARE(actual.valid, expected.valid);
                    QCOMPARE(actual.red, expected.red);
                    QCOMPARE(actual.green, expected.green);
                    QCOMPARE(actual.blue, expected.blue);
                }
        }

        using namespace graphics::presentation;
        DerivedBuildRequest request;
        request.kind = surface ? DerivedBuildKind::Surface : DerivedBuildKind::PointCloud;
        request.source = source;
        const auto built = buildDerivedGeometry(request, nullptr);
        QVERIFY(built.drawPayload && built.drawPayload->payload);
        auto payload = std::move(*built.drawPayload->payload);
        QCOMPARE(payload.vertices.size(), std::size_t(3));
        QCOMPARE(payload.indices.size(), surface ? std::size_t(3) : std::size_t(0));
        auto& organized = std::get<ge::rhi::OrganizedSource>(*payload.source);
        QCOMPARE(organized.range, source);
        organized.inspectionResource = QStringLiteral("affine");
        organized.revision = 73;

        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        QCOMPARE(fixture.rhi->backend(), QRhi::Null);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(payload));
        core.setPointCloudOptions(pointOptions(7));
        auto camera = makeCamera(false, 10. * factor);
        camera.focalPoint = {95. * factor, -17. * factor, 95. * factor};
        camera.position = {95. * factor, -17. * factor, 295. * factor};
        camera.clippingRange = {.1 * factor, 500. * factor};
        QVERIFY(core.setCamera(camera));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const auto calibrated = core.submittedCalibratedRange();
        QCOMPARE(calibrated.has_value(), !unitless);
        if (calibrated) {
            QCOMPARE(calibrated->resource, QStringLiteral("affine"));
            QCOMPARE(calibrated->revision, std::uint64_t(73));
        }

        const auto checkPick = [&](const ge::rhi::PickedRangeSample& pick, std::size_t sample) {
            QCOMPARE(pick.revision, std::uint64_t(73));
            QCOMPARE(pick.sample, sample);
            QCOMPARE(pick.anchor.resource, QStringLiteral("affine"));
            QCOMPARE(pick.anchor.column, int(sample % 2));
            QCOMPARE(pick.anchor.row, int(sample / 2));
            QVERIFY(!pick.pixelGridXY);
            QCOMPARE(pick.lengthUnit, source->lengthUnit);
            for (std::size_t axis = 0; axis < 3; ++axis)
                QVERIFY(near(pick.position[axis], positions[sample][axis] * factor));
            QCOMPARE(pick.depthSample.value.toDouble(), double(float(10 * (sample + 1))));
            QVERIFY(pick.depthIsCalibrated);
            QCOMPARE(physicalPick(pick.intensity), intensities[sample]);
            QCOMPARE(physicalPick(pick.confidence), confidences[sample]);
            const auto n = std::uint8_t(sample + 1);
            QCOMPARE(pick.rgb, (std::optional<std::array<std::uint8_t, 3>>{{n, std::uint8_t(n + 10), std::uint8_t(n + 20)}}));
        };
        // Camera is centred on source sample 3. For the triangular surface,
        // choose a nearby interior pixel on its only valid face; cloud picks
        // that original point itself. Null is logical submission, not pixels.
        const auto hit = core.inspect(surface ? QPointF(102, 104) : QPointF(100, 100), logicalSize);
        QVERIFY(hit);
        const auto* picked = std::get_if<ge::rhi::PickedRangeSample>(&*hit);
        QVERIFY(picked);
        checkPick(*picked, 3);

        for (std::size_t sample = 0; sample < positions.size(); ++sample) {
            const QPoint pixel(int(sample % 2), int(sample / 2));
            const auto followed = core.followRangePick({QStringLiteral("affine"), pixel.x(), pixel.y()});
            QVERIFY(followed.sameResource);
            QCOMPARE(followed.sample.has_value(), depths[sample]);
            if (followed.sample) checkPick(*followed.sample, sample);

            const std::array<std::pair<RangeFrameChannel, std::optional<double>>, 3> expected{{
                {RangeFrameChannel::Range, depths[sample] ? std::optional<double>(positions[sample][2] * factor) : std::nullopt},
                {RangeFrameChannel::Intensity, intensities[sample]},
                {RangeFrameChannel::Confidence, confidences[sample]}}};
            AnalysisRequest measure;
            measure.mode = AnalysisMode::Measure;
            measure.region.shape = AnalysisRegionShape::Rectangle;
            measure.region.center = pixel;
            measure.region.width = measure.region.height = 1.;
            for (const auto& [channel, value] : expected) {
                // CPU numeric hover and the actual Measure entry both consume
                // the same immutable source. A missing Z is not a missing
                // auxiliary observation in 2D.
                const auto hover = ImageHoverSampler::rangeChannelValueAt(source, channel, pixel);
                const auto measured = AnalysisCalculator::fromRangeFrame(source, channel, measure,
                                                                         GraphicsLengthDisplayUnit::Millimeter);
                QCOMPARE(hover.has_value(), value.has_value());
                QCOMPARE(measured.statistics.size(), 1);
                const auto& stats = measured.statistics.front();
                QCOMPARE(stats.total, std::uint64_t(1));
                QCOMPARE(stats.count, value ? std::uint64_t(1) : std::uint64_t(0));
                if (channel == RangeFrameChannel::Range)
                    QCOMPARE(measured.statisticsUnit, std::optional<GraphicsLengthUnit>(
                        unitless ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Millimeter));
                else
                    QVERIFY(!measured.statisticsUnit);
                if (value) {
                    QVERIFY(hover && near(*hover, *value));
                    QVERIFY(near(stats.mean, *value));
                }
            }
        }
    }

    void affineRangePackingIsTranslationInvariant()
    {
        GraphicsFrameAssembler builder;
        constexpr double pitch = 0.0010000001057;
        const auto check = [&](double originX, double originY) {
            RangeSamples frame;
            frame.width = 3; frame.height = 2;
            frame.lengthUnit = GraphicsLengthUnit::Millimeter;
            frame.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
            frame.xOffset = originX; frame.yOffset = originY;
            frame.xScale = 0.; frame.yScale = 0.;
            frame.xRowStep = -0.003; frame.yColumnStep = pitch;
            frame.zValues = {0,0,0,0,0,0};
            const GraphicsRangeHandle handle = publishedRange(frame);
            QVERIFY(handle.isValid());
            const auto cloud = ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{
                handle, ge::rhi::OrganizedSource::RowStarts{0,3,6}, 41, {}, QStringLiteral("affine")});
            const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
            QVERIFY(cloud && prepared);
            const auto surface = ge::rhi::makeDrawPayload(*prepared, handle, 41);
            const auto direct = ge::rhi::makeDrawPayload(
                GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(handle), handle, 41);
            QVERIFY(surface && direct);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*surface, *direct, &why), qPrintable(why));
            for (const auto* payload : {&*cloud, &*surface, &*direct})
            {
                QCOMPARE(payload->vertices.size(), std::size_t(6));
                for (std::size_t i = 0; i < 6U; ++i)
                {
                    QCOMPARE(payload->vertices[i].position[0], static_cast<float>(-0.003 * (i / 3U)));
                    QCOMPARE(payload->vertices[i].position[1], static_cast<float>(pitch * (i % 3U)));
                }
            }
            if (originY != 0.0)
            {
                // For this normal small pitch, rounding the translated
                // absolute difference to Float32 yields the adjacent float.
                const GraphicsRangeReader reader(handle);
                const auto first = reader.physicalXY(0, 0, GraphicsLengthUnit::Millimeter);
                const auto next = reader.physicalXY(1, 0, GraphicsLengthUnit::Millimeter);
                QVERIFY(static_cast<float>(next.y - first.y) != static_cast<float>(pitch));
            }
        };
        check(0.0, 0.0);
        check(1250.0, -750.0);
    }

    void storedReadoutTextKeepsExactValues()
    {
        using graphics::storedValueText;
        const quint64 wide = 9007199254740993ULL; // 2^53 + 1
        QCOMPARE(storedValueText({GraphicsNumber(wide), GraphicsSampleType::Unsigned, 64}),
                 QStringLiteral("9007199254740993"));
        QCOMPARE(storedValueText({GraphicsNumber((std::numeric_limits<quint64>::max)()), GraphicsSampleType::Unsigned, 64}),
                 QStringLiteral("18446744073709551615"));
        QCOMPARE(storedValueText({GraphicsNumber((std::numeric_limits<qint64>::min)()), GraphicsSampleType::Signed, 64}),
                 QStringLiteral("-9223372036854775808"));
        const double sum = 0.1 + 0.2;
        QCOMPARE(storedValueText({GraphicsNumber(sum), GraphicsSampleType::Float, 64}),
                 QStringLiteral("0.30000000000000004"));
        QCOMPARE(storedValueText({GraphicsNumber(0.3), GraphicsSampleType::Float, 64}), QStringLiteral("0.3"));
        QCOMPARE(storedValueText({GraphicsNumber(sum), GraphicsSampleType::Float, 64}, true), QStringLiteral("0.3"));
        const float tenth = 0.1f;
        QCOMPARE(storedValueText({GraphicsNumber(static_cast<double>(tenth)), GraphicsSampleType::Float, 32}),
                 QString::number(static_cast<double>(tenth), 'g', 9));
        QCOMPARE(storedValueText({GraphicsNumber(static_cast<double>(tenth)), GraphicsSampleType::Float, 32}, true),
                 QStringLiteral("0.1"));
    }

    void wideStoredRangeReadoutKeepsExactInteger()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.createLogical(logicalSize, why), why);

        constexpr quint64 raw = 9007199254740993ULL; // 2^53 + 1
        const std::vector<quint64> heights(4U, raw);
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.width = 2;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = 2.0;
        range.yScale = 2.0;
        range.xOffset = -3.0;
        range.yOffset = -2.0;
        range.z.scale = 1.e-16;
        const auto span = builder.copy(heights.data(), heights.size()).value();
        GraphicsResourceSamples(builder, "wide", {}, 2, 2)
            .add(span, GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange("wide", range);
        const auto published = std::move(builder).publish();
        QVERIFY(published);
        const auto frame = std::make_shared<const GraphicsFrame>(published.value());
        const GraphicsRangeHandle source(*frame, *frame->firstRange());
        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(source);
        QVERIFY(prepared);
        auto payload = ge::rhi::makeDrawPayload(*prepared, source, 71);
        QVERIFY(payload);
        std::get<ge::rhi::OrganizedSource>(*payload->source).inspectionResource = QStringLiteral("wide");
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 4.0;
        camera.position = {-2.0, -1.0, 10.9};
        camera.focalPoint = {-2.0, -1.0, raw * 1.e-16};
        camera.viewUp = {0.0, 1.0, 0.0};
        camera.clippingRange = {0.1, 100.0};
        QVERIFY(core.setCamera(camera));
        bool ok = false;
        QVERIFY(!fixture.render(core, logicalSize, true, ok).isNull());
        QVERIFY(ok);

        const auto picked = core.followRangePick({QStringLiteral("wide"), 0, 0});
        QVERIFY(picked.sameResource);
        QVERIFY(picked.sample.has_value());
        QCOMPARE(picked.sample->depthSample.type, GraphicsSampleType::Unsigned);
        QCOMPARE(picked.sample->depthSample.bits, 64U);
        QVERIFY(picked.sample->depthIsCalibrated);
        QCOMPARE(picked.sample->depthSample.value.as<quint64>(), std::optional<quint64>(raw));
        QCOMPARE(graphics::storedValueText(picked.sample->depthSample),
                 QStringLiteral("9007199254740993"));
    }

    void calibratedRangeSurfacePickReturnsOriginalSample()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        // Hand-derived calibration: sample (column,row) is at
        // (-3 + 2*column, -2 + 2*row, 10 + 0.5*z). Sample 1 is (-1,-2,12)
        // and projects to (83.3,133.3) with parallelScale 6 on 200 pixels.
        RangeSamples range;
        range.width = 4;
        range.height = 3;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = 2.0;
        range.yScale = 2.0;
        range.xOffset = -3.0;
        range.yOffset = -2.0;
        range.z.scale = 0.5;
        range.z.offset = 10.0;
        range.zValues.assign(12, 4.f);
        range.validMask.assign(12, 1);
        range.intensityValues.resize(12);
        range.rgb.reserve(36);
        for (int sample = 0; sample < 12; ++sample) {
            range.intensityValues[static_cast<std::size_t>(sample)] = 10.f + float(sample);
            const std::array<std::uint8_t, 3> color =
                sample == 1 ? std::array<std::uint8_t, 3>{10, 250, 10}
                            : std::array<std::uint8_t, 3>{180, 180, 180};
            range.rgb.insert(range.rgb.end(), color.begin(), color.end());
        }
        range.confidenceValues.assign(12, .5f);
        range.confidenceValidMask.assign(12, 1);
        const RangeSamples original = range;
        const GraphicsRangeHandle sharedRange = publishedRange(range);
        QVERIFY(sharedRange.isValid());
        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(sharedRange);
        QVERIFY(prepared.has_value());
        auto payload = ge::rhi::makeDrawPayload(*prepared, sharedRange, 43);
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
        QVERIFY(std::abs(sample->depthSample.value.toDouble() - 4.f) < 1e-6);
        QVERIFY(sample->depthIsCalibrated);
        QVERIFY(sample->intensity.has_value() && std::abs(sample->intensity->physical - 11.f) < 1e-6);
        QVERIFY(sample->confidence && sample->confidence->physical == .5f);
        QVERIFY(sample->rgb.has_value()
                && *sample->rgb == (std::array<std::uint8_t, 3>{10, 250, 10}));
        QCOMPARE(sample->anchor.resource, QStringLiteral("range-resource"));
        QCOMPARE(sample->anchor.column, 1);
        QCOMPARE(sample->anchor.row, 0);
        QVERIFY(sample->lengthUnit != GraphicsLengthUnit::Unspecified && !sample->pixelGridXY);
        QVERIFY(!core.inspect(QPointF(190, 10), logicalSize).has_value());

        const auto anchor = sample->anchor;
        const auto checkConfidence = [&](std::uint64_t revision, std::optional<float> expected) {
            const auto hit = core.inspect(QPointF(90, 125), logicalSize);
            QVERIFY(hit);
            const auto* picked = std::get_if<ge::rhi::PickedRangeSample>(&*hit);
            QVERIFY(picked && picked->revision == revision && picked->sample == 1U);
            QVERIFY(physicalPick(picked->confidence) == expected);
            const auto followed = core.followRangePick(anchor);
            QVERIFY(followed.sameResource && followed.sample && followed.sample->revision == revision);
            QVERIFY(physicalPick(followed.sample->confidence) == expected);
            QCOMPARE(followed.sample->position, sample->position);
        };
        const auto nextPayload = [&](std::uint64_t revision, std::optional<float> confidence, bool valid) {
            RangeSamples next = original;
            next.confidenceValues = {};
            next.confidenceValidMask = {};
            if (confidence) {
                next.confidenceValues.assign(12, *confidence);
                next.confidenceValidMask.assign(12, 1);
                next.confidenceValidMask[1] = static_cast<std::uint8_t>(valid);
            }
            const GraphicsRangeHandle nextHandle = publishedRange(std::move(next));
            auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(nextHandle);
            if (!geometry) return std::optional<ge::rhi::DrawPayload>{};
            auto updated = ge::rhi::makeDrawPayload(*geometry, nextHandle, revision);
            if (updated) std::get<ge::rhi::OrganizedSource>(*updated->source).inspectionResource = anchor.resource;
            return updated;
        };
        const float adjacent = std::nextafter(.5f, 1.f);
        auto second = nextPayload(44, adjacent, true);
        QVERIFY(second);
        core.setPayload(std::move(*second));
        checkConfidence(43, .5f);
        static_cast<void>(fixture.render(core, logicalSize, false, ok));
        QVERIFY(ok);
        checkConfidence(43, .5f);
        core.didSubmit();
        checkConfidence(44, adjacent);
        for (const auto& [revision, value, valid, expected] : std::array{
                 std::tuple{45U, std::optional<float>{.75f}, false, std::optional<float>{}},
                 std::tuple{46U, std::optional<float>{0.f}, true, std::optional<float>{0.f}},
                 std::tuple{47U, std::optional<float>{}, true, std::optional<float>{}}}) {
            auto next = nextPayload(revision, value, valid);
            QVERIFY(next);
            core.setPayload(std::move(*next));
            static_cast<void>(fixture.render(core, logicalSize, true, ok));
            QVERIFY(ok);
            checkConfidence(revision, expected);
        }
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
        const auto image = publishedImage({4, 3, GraphicsPixelFormat::Mono8, bytes, 6});
        QVERIFY(image);
        auto payload = ge::rhi::makeScalarImagePayload(image, 44);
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
        QVERIFY(staged->scalars == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Height"), 44.125)}));

        core.didSubmit();
        pick = core.inspect(QPointF(58, 58), logicalSize);
        QVERIFY(pick.has_value());
        const auto* submitted = std::get_if<ge::rhi::PickedGeometryVertex>(&*pick);
        QVERIFY(submitted);
        QCOMPARE(submitted->revision, 52);
        QVERIFY(submitted->scalars == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Height"), 99.5)}));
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
        core.setPointCloudOptions(pointOptions(8));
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
        core.setPointCloudOptions(pointOptions(15));
        QVERIFY(core.setCamera(makeCamera()));
        bool ok = false;

        const auto opaque = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto opaqueCenter = opaque.pixel(100, 100);
        QVERIFY(qRed(opaqueCenter) > 200);

        // Half opacity over the clear color (22,26,33) blends red 255 to
        // about (139,13,17) in the target.
        core.setPointCloudOptions(pointOptions(15, 0.5));
        const auto blended = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const auto blendedCenter = blended.pixel(100, 100);
        QVERIFY2(qRed(blendedCenter) > 105 && qRed(blendedCenter) < 170
                     && qGreen(blendedCenter) < 45 && qBlue(blendedCenter) < 50
                     && qRed(blendedCenter) < qRed(opaqueCenter) - 60,
                 qPrintable(QStringLiteral("half-opacity center was %1,%2,%3")
                                .arg(qRed(blendedCenter)).arg(qGreen(blendedCenter))
                                .arg(qBlue(blendedCenter))));

        core.setPointCloudOptions(pointOptions(15, 0.0));
        const auto hidden = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(isClearPixel(hidden.pixel(100, 100)));
        QVERIFY(!core.inspect(QPointF(100, 100), logicalSize).has_value());

        core.setPointCloudOptions(pointOptions(15, 0.5));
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
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = {-5,-5,0, 5,-5,0, 5,5,0, -5,5,0};
        mesh.triangles = {0, 2, 1, 0, 3, 2};
        mesh.rgb = {240,30,20, 240,30,20, 240,30,20, 240,30,20};
        QVERIFY(!mesh.xyz.empty() && !mesh.triangles.empty());
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(mesh), 70);
        QVERIFY(payload.has_value());
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        SurfaceRenderOptions options;
        options.backfaceCulling = cullBackfaces;
        core.setSurfaceOptions(options);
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

        SurfaceRenderOptions options;
        options.opacity = 0.0;
        core.setSurfaceOptions(options);
        const auto hidden = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(isClearPixel(hidden.pixel(100, 100)));
        QCOMPARE(countColors(hidden, QRect(0, 0, 199, 199)).nonClear, 0);
        QVERIFY(!core.inspect(QPointF(58, 58), logicalSize).has_value());
        QCOMPARE(core.geometryUploads(), uploads);

        options.opacity = 1.0;
        core.setSurfaceOptions(options);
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
        core.setPointCloudOptions(pointOptions(9));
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
            core.setPointCloudOptions(pointOptions(1, 0.0));
            const auto hidden = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok && !core.uploading());
            QCOMPARE(countColors(hidden, QRect(QPoint(), logicalSize)).nonClear, 0);
            core.setPointCloudOptions(pointOptions(1, 1.0));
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
        const GraphicsRangeHandle range(frame, frame.ranges().front());
        std::atomic<bool> cancelled{false};
        if (surface) {
            auto syncGeometry = GraphicsRangeGeometry::detail::prepareRangeSurface(range);
            QVERIFY(syncGeometry);
            const auto expected = ge::rhi::makeDrawPayload(*syncGeometry, range, 77);
            QVERIFY(expected);

            auto workerGeometry = GraphicsViewerPreparedRange::build(range, {}, &cancelled);
            QVERIFY(workerGeometry);
            const auto holder = packPreparedRangeDrawPayload(workerGeometry->value, range, {}, &cancelled);
            QVERIFY(holder && holder->payload);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            const auto& source = std::get<ge::rhi::OrganizedSource>(*holder->payload->source);
            QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
            QVERIFY(source.inspectionResource.isEmpty());
            QVERIFY(workerGeometry->value.xyz.empty() && workerGeometry->value.rgb.empty()
                    && workerGeometry->value.heights.empty() && workerGeometry->value.intensity.empty()
                    && workerGeometry->value.confidence.empty());
        } else {
            GraphicsFrameContext context = GraphicsFrameContext::local();
            std::vector<std::size_t> syncRows;
            auto built = RangeFrameGeometryBuilder::buildPointCloud(context, range, true, &syncRows, nullptr);
            QVERIFY(built);
            const auto syncCloud = built.value();
            QVERIFY(syncCloud.isValid());
            const auto expected = ge::rhi::makeDrawPayload(
                ge::rhi::OrganizedSource{range, syncRows, 77, {}, {}});
            QVERIFY(expected);

            graphics::presentation::DerivedBuildRequest request;
            request.kind = graphics::presentation::DerivedBuildKind::PointCloud;
            request.source = range;
            const auto worker = graphics::presentation::buildDerivedGeometry(request, &cancelled);
            const auto& holder = worker.drawPayload;
            QVERIFY(holder && holder->payload);
            QCOMPARE(holder->pointCount, syncCloud->pointCount);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            const auto& source = std::get<ge::rhi::OrganizedSource>(*holder->payload->source);
            QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
            QVERIFY(source.inspectionResource.isEmpty());
        }
    }


    void organizedSurfaceWorkerUsesTopologyWithoutIntermediateSamples_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("uniform") << 0;
        QTest::newRow("explicit") << 1;
        QTest::newRow("pixel") << 2;
        QTest::newRow("gaps") << 3;
        QTest::newRow("rgb") << 4;
        QTest::newRow("explicit-gaps-rgb") << 5;
        QTest::newRow("affine-90-degrees") << 6;
        QTest::newRow("translated-affine-small-pitch") << 7;
    }

    void organizedSurfaceWorkerUsesTopologyWithoutIntermediateSamples()
    {
        QFETCH(int, kind);
        using namespace graphics::presentation;
        RangeSamples frame = workerRangeSamples(kind < 6 ? kind : 4);
        GraphicsFrameAssembler builder;
        if (kind >= 6) {
            frame.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
            frame.xScale = frame.yScale = 0.0;
            frame.xOffset = kind == 6 ? 17.0 : 1250.0;
            frame.yOffset = kind == 6 ? -6.25 : -750.0;
            frame.xRowStep = kind == 6 ? -1.5 : -0.003;
            frame.yColumnStep = kind == 6 ? 0.25 : 0.0010000001057;
        }

        const auto count = frame.zValues.size();
        frame.intensityValues.resize(count);
        frame.confidenceValues.resize(count);
        frame.intensityValidMask.assign(count, 1U);
        frame.confidenceValidMask.assign(count, 1U);
        for (std::size_t i = 0; i < count; ++i) {
            frame.intensityValues[i] = float(i) * 0.75F;
            frame.confidenceValues[i] = float(i) * 0.125F;
        }
        frame.intensityValidMask[2] = 0;
        frame.confidenceValidMask[4] = 0;
        frame.addTo(builder, "primary");
        const auto published = std::move(builder).publish();
        QVERIFY(published);
        const GraphicsRangeHandle source(published.value(), published.value().ranges().front());

        // The legacy materialized helper is still useful as an independent
        // reference for render vertices, scalar fields and topology.
        const auto materialized = GraphicsRangeGeometry::detail::prepareRangeSurface(source);
        QVERIFY(materialized);
        const auto valid = materialized->topology->validIndices.size();
        QCOMPARE(materialized->xyz.size(), valid * 3U);
        QCOMPARE(materialized->heights.size(), valid);
        QCOMPARE(materialized->intensity.size(), valid);
        QCOMPARE(materialized->confidence.size(), valid);
        QCOMPARE(materialized->rgb.size(), frame.rgb.empty() ? 0U : valid * 3U);
        const GraphicsRangeReader sourceReader(source);
        for (std::size_t point = 0; point < valid; ++point) {
            const auto sample = materialized->topology->validIndices[point];
            const int x = int(sample % frame.width), y = int(sample / frame.width);
            const auto position = sourceReader.position(x, y);
            QCOMPARE(materialized->xyz[point * 3U], static_cast<float>(position.x));
            QCOMPARE(materialized->xyz[point * 3U + 1U], static_cast<float>(position.y));
            QCOMPARE(materialized->xyz[point * 3U + 2U], static_cast<float>(position.height));
            QCOMPARE(materialized->heights[point], static_cast<float>(position.height));
            const auto intensity = sourceReader.field(RangeFrameChannel::Intensity).physical(x, y);
            if (intensity)
                QCOMPARE(materialized->intensity[point], static_cast<float>(*intensity));
            else QVERIFY(std::isnan(materialized->intensity[point]));
            const auto confidence = sourceReader.field(RangeFrameChannel::Confidence).physical(x, y);
            if (confidence)
                QCOMPARE(materialized->confidence[point], static_cast<float>(*confidence));
            else QVERIFY(std::isnan(materialized->confidence[point]));
            if (!frame.rgb.empty())
                for (std::size_t channel = 0; channel < 3U; ++channel)
                    QCOMPARE(materialized->rgb[point * 3U + channel], frame.rgb[sample * 3U + channel]);
        }

        auto topology = std::make_shared<GraphicsViewerRangeTopology>(
            GraphicsViewerRangeTopology{materialized->topology});
        const auto prepared = GraphicsViewerPreparedRange::build(source, topology, nullptr);
        QVERIFY(prepared && !prepared->isEmpty());
        QCOMPARE(prepared->topology().value.get(), topology->value.get());

        for (const auto channel : {ScalarFieldSource::Intensity, ScalarFieldSource::Confidence}) {
            DerivedBuildRequest request;
            request.kind = DerivedBuildKind::Surface;
            request.source = source;
            request.topology = topology;
            request.colors.settings.colorMode = ColorMode::Rainbow;
            request.colors.settings.scalarSource = channel;
            auto expected = ge::rhi::makeDrawPayload(*materialized, source, 77);
            QVERIFY(expected && ge::rhi::selectScalars(*expected, request.colors, nullptr));
            const auto actual = buildDerivedGeometry(request, nullptr);
            QVERIFY(actual.surface && actual.drawPayload && actual.drawPayload->payload);
            const auto& payload = *actual.drawPayload->payload;
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, payload, &why), qPrintable(why));
            QVERIFY(payload.scalars && expected->scalars);
            QCOMPARE(payload.scalars->values, expected->scalars->values);
            QCOMPARE(payload.scalars->originalRange.minimum, expected->scalars->originalRange.minimum);
            QCOMPARE(payload.scalars->originalRange.maximum, expected->scalars->originalRange.maximum);
            QCOMPARE(payload.hasRgb, expected->hasRgb);
            const auto& original = std::get<ge::rhi::OrganizedSource>(*payload.source);
            QCOMPARE(original.range, source);
            QCOMPARE(original.revision, kGraphicsViewerDeferredDrawRevision);
            QCOMPARE(original.renderOriginSample,
                     materialized->topology->validIndices.front());
            QCOMPARE(actual.surface->topology().value.get(), topology->value.get());
        }

        // The worker's preparation needs topology only; it must never
        // retain compact sample arrays for later packing from the original.
        QVERIFY(prepared->value.xyz.capacity() == 0
                && prepared->value.heights.capacity() == 0
                && prepared->value.intensity.capacity() == 0
                && prepared->value.confidence.capacity() == 0
                && prepared->value.rgb.capacity() == 0);
    }

    // Compare the old materialized-cloud route against the actual worker with a
    // small ordinary image-sized Range, including holes and two measured fields.
    // Measure scratch allocations at the former frame allocator, not total RSS.
    void organizedWorkerPacksOriginalRangeWithoutIntermediateCloud()
    {
        class AllocationCounter final : public GraphicsFrameAllocator
        {
        public:
            GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t bytes, std::size_t alignment) noexcept override
            {
                ++calls;
                requestedBytes += bytes;
                return GraphicsFrameContext::local().allocate(bytes, alignment);
            }
            std::size_t calls = 0;
            std::size_t requestedBytes = 0;
        };
        using namespace graphics::presentation;
        constexpr int width = 320, height = 240;
        constexpr std::size_t samples = width * height;
        RangeSamples range;
        range.width = width;
        range.height = height;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = range.yScale = 0.025;
        range.xOffset = 100000.0;
        range.yOffset = -200000.0;
        range.zValues.resize(samples);
        range.intensityValues.resize(samples);
        range.confidenceValues.resize(samples);
        range.rgb.resize(samples * 3U);
        range.validMask.assign(samples, 1U);
        std::size_t valid = 0;
        for (std::size_t i = 0; i < samples; ++i)
        {
            range.zValues[i] = float(i % 100U) * 0.125F;
            range.intensityValues[i] = float(i % 251U);
            range.confidenceValues[i] = float(i % 101U) * 0.01F;
            range.rgb[i * 3U] = std::uint8_t(i % 251U);
            range.rgb[i * 3U + 1U] = std::uint8_t(i % 127U);
            range.rgb[i * 3U + 2U] = 111U;
            range.validMask[i] = i % 13U != 5U;
            valid += range.validMask[i];
        }
        GraphicsFrameAssembler sourceBuilder;
        range.addTo(sourceBuilder, "range");
        auto frame = std::move(sourceBuilder).publish();
        QVERIFY(frame);
        DerivedBuildRequest request;
        request.kind = DerivedBuildKind::PointCloud;
        request.source = GraphicsRangeHandle(frame.value(), frame.value().ranges().front());
        request.colors.settings.colorMode = ColorMode::Rainbow;
        request.colors.settings.scalarSource = ScalarFieldSource::Intensity;
        std::atomic<bool> stop{false};
        using Clock = std::chrono::steady_clock;
        std::array<double, 3> oldTimes{}, newTimes{};
        for (std::size_t iteration = 0; iteration < oldTimes.size(); ++iteration)
        {
            auto counter = std::make_shared<AllocationCounter>();
            auto context = GraphicsFrameContext(counter);
            const auto oldStart = Clock::now();
            std::vector<std::size_t> rows;
            auto built = RangeFrameGeometryBuilder::buildPointCloud(context, request.source, true, &rows);
            QVERIFY(built);
            QVERIFY(built.value().isValid());
            auto expected = ge::rhi::makeDrawPayload(
                ge::rhi::OrganizedSource{request.source, std::move(rows), 1, {}, {}});
            QVERIFY(expected);
            QVERIFY(ge::rhi::selectScalars(*expected, request.colors, &stop));
            oldTimes[iteration] = std::chrono::duration<double, std::milli>(Clock::now() - oldStart).count();
            QCOMPARE(counter->calls, std::size_t{4});
            QCOMPARE(counter->requestedBytes, valid * (3U * sizeof(double) + 2U * sizeof(float) + 3U));
            const auto newStart = Clock::now();
            const auto result = buildDerivedGeometry(request, &stop);
            newTimes[iteration] = std::chrono::duration<double, std::milli>(Clock::now() - newStart).count();
            QVERIFY(result.drawPayload && result.drawPayload->payload);
            QCOMPARE(result.drawPayload->pointCount, valid);
            const auto& actual = *result.drawPayload->payload;
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, actual, &why), qPrintable(why));
            QVERIFY(expected->scalars && actual.scalars);
            QCOMPARE(actual.scalars->values, expected->scalars->values);
            QCOMPARE(actual.scalars->originalRange.minimum, expected->scalars->originalRange.minimum);
            QCOMPARE(actual.scalars->originalRange.maximum, expected->scalars->originalRange.maximum);
            QCOMPARE(std::get<ge::rhi::OrganizedSource>(*actual.source).range, request.source);
        }
        std::sort(oldTimes.begin(), oldTimes.end());
        std::sort(newTimes.begin(), newTimes.end());
        qInfo() << "organized Range 320x240, valid samples" << valid
                << "former temporary frame sample bytes" << valid * (5U * sizeof(float) + 3U)
                << "old/new median CPU preparation ms" << oldTimes[1] << newTimes[1];
    }

    // Valid geometry that cannot be packed says why; a cancelled or empty one has no such reason.
    void failedPackingReportsItsReason()
    {
        const auto failureOf = [](const std::size_t vertices, const std::size_t indices, auto&& pack) {
            GraphicsViewerPreparedDrawPayload holder;
            packDrawPayload(holder, vertices, indices, {}, nullptr, pack);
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
    void acceptedEmptyDirectDraw_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("zero-cloud") << 0;
        QTest::newRow("zero-surface") << 1;
        QTest::newRow("surface-without-triangles") << 2;
    }

    void acceptedEmptyDirectDraw()
    {
        QFETCH(int, kind);
        GraphicsFrameBuilder builder;
        auto cloud = builder.addPointCloud("cloud", 0U);
        cloud->lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.addXyz(static_cast<const float*>(nullptr));
        auto mesh = builder.addSurface("mesh", kind == 2 ? 3U : 0U, 0U);
        mesh->lengthUnit = GraphicsLengthUnit::Millimeter;
        const std::array<float, 9> xyz{0,0,1, 1,0,2, 0,1,3};
        mesh.addXyz(kind == 2 ? xyz.data() : static_cast<const float*>(nullptr));
        mesh.addTriangles(nullptr);
        const auto frame = builder.publish();
        QVERIFY(frame);
        const GraphicsPointCloudHandle cloudHandle(frame.value(), *frame.value().firstPointCloud());
        const GraphicsSurfaceHandle meshHandle(frame.value(), *frame.value().firstSurface());
        QVERIFY(cloudHandle.isValid() && meshHandle.isValid());
        auto empty = kind == 0 ? packDirectDraw(cloudHandle, {}, nullptr) : packDirectDraw(meshHandle, {}, nullptr);
        QVERIFY(empty && empty->isAcceptedEmpty());
        QVERIFY(!empty->isDrawable());
        QVERIFY(empty->payload->vertices.empty());
        QVERIFY(empty->payload->indices.empty());
        QCOMPARE(empty->payload->emptyMode, ge::rhi::DrawPayload::EmptyMode::ResetView);
        QCOMPARE(empty->pointCount, kind == 2 ? std::size_t(3) : std::size_t(0));
        QCOMPARE(empty->triangleCount, std::size_t(0));
        QCOMPARE(empty->failure, GraphicsViewerDrawFailure::None);
        const std::atomic<bool> cancelled{true};
        const auto stopped = kind == 0 ? packDirectDraw(cloudHandle, {}, &cancelled)
                                       : packDirectDraw(meshHandle, {}, &cancelled);
        QVERIFY(stopped && !stopped->isDrawable() && !stopped->isAcceptedEmpty());

        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Height;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);
        CloudSamples populatedCloud;
        populatedCloud.xyz = {-1,-1,1, 1,-1,2, 0,1,3};
        SurfaceSamples populatedMesh;
        populatedMesh.xyz = populatedCloud.xyz;
        populatedMesh.triangles = {0,1,2};
        auto populated = kind == 0 ? ge::rhi::makeDrawPayload(publishedPoints(populatedCloud), 77)
                                   : ge::rhi::makeDrawPayload(publishedPoints(populatedMesh), 77);
        QVERIFY(populated && !populated->vertices.empty());
        core.setPayload(std::move(*populated));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const auto pins = core.pinnedScalarRanges(kind != 0).size();
        QVERIFY(pins > 0);
        QCOMPARE(core.submittedInspectionRevision(), std::uint64_t(77));
        // The Viewer has matched the resource: an empty draw is successful,
        // contains no geometry or inspection source, and is not a view clear.
        empty->payload->emptyMode = ge::rhi::DrawPayload::EmptyMode::PreserveView;
        core.setPayload(std::move(*empty->payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        int retained = 0;
        core.visitRetained([&](const ge::rhi::DrawPayload&, const ge::rhi::ScalarChannel*) { ++retained; });
        QCOMPARE(retained, 0);
        QCOMPARE(core.submittedInspectionRevision(), std::uint64_t(0));
        QVERIFY(!core.inspect(QPointF(100,100), logicalSize));
        QCOMPARE(core.pinnedScalarRanges(kind != 0).size(), pins);
        core.setPayload({});
        QCOMPARE(core.pinnedScalarRanges(kind != 0).size(), std::size_t(0));

        // Actual blank installation follows the existing hidden-target terminal
        // path, rather than discarding the successful conversion as stale.
        View3DBackend backend;
        const auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const auto slot = counters->ensureSlot("source");
        backend.setPaintCounters(counters);
        backend.reserveContributionSlots(counters->slotCount());
        const auto revision = backend.allocateConversionRevision();
        backend.submitConversion(revision, slot);
        using State = graphics::SourceContributionTracker::TargetState;
        const auto receipt = std::make_shared<std::vector<State>>();
        backend.observeTarget(revision, [receipt](State state) { receipt->push_back(state); });
        auto blank = kind == 0 ? packDirectDraw(cloudHandle, {}, nullptr) : packDirectDraw(meshHandle, {}, nullptr);
        if (kind == 0) backend.setPointCloudPayload(std::move(blank), revision);
        else backend.setSurfaceMeshPayload(std::move(blank), revision);
        QTRY_COMPARE(receipt->size(), std::size_t(1));
        QCOMPARE(receipt->front(), State::SkippedHidden);
    }

    void directWorkerPackingMatchesSynchronousPayloadAndCancels()
    {
        GraphicsFrameAssembler builder;
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Micrometer;
        mesh.xyz = {-5,-5,1, 5,-5,2, 5,5,3, -5,5,4};
        mesh.triangles = {0, 1, 2, 0, 2, 3};
        mesh.scalarFields.push_back(PointFieldSamples{"Height", {7,8,9,10}, {}});
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = mesh.xyz;
        cloud.rgb = {1,2,3, 4,5,6, 7,8,9, 10,11,12};
        const auto meshHandle = publishedPoints(mesh);
        const auto cloudHandle = publishedPoints(cloud);
        const auto image = publishedImage({3, 3, GraphicsPixelFormat::Mono8, {1,2,3, 4,5,6, 7,8,9}});
        QVERIFY(meshHandle.isValid() && cloudHandle.isValid() && image->isValid());

        const auto check = [](const auto& geometry, const std::optional<ge::rhi::DrawPayload>& expected,
                              const std::size_t points, const std::size_t triangles) {
            std::atomic<bool> stop{false};
            const auto holder = packDirectDraw(geometry, {}, &stop);
            QVERIFY(expected && holder && holder->isDrawable());
            QCOMPARE(holder->pointCount, points);
            QCOMPARE(holder->triangleCount, triangles);
            QString why;
            QVERIFY2(drawPayloadsEquivalent(*expected, *holder->payload, &why), qPrintable(why));
            stop = true;
            const auto cancelled = packDirectDraw(geometry, {}, &stop);
            QVERIFY(cancelled && !cancelled->isDrawable());
            QCOMPARE(cancelled->pointCount, std::size_t(0));
        };
        check(meshHandle, ge::rhi::makeDrawPayload(meshHandle, 77), 4, 2);
        check(cloudHandle, ge::rhi::makeDrawPayload(cloudHandle, 77), 4, 0);
        check(image, ge::rhi::makeScalarImagePayload(image, 77), 0, 0);
        const auto packed = packDirectDraw(meshHandle, {}, nullptr);
        const auto& source = std::get<ge::rhi::GeometryVertexSource>(*packed->payload->source);
        QVERIFY(std::holds_alternative<GraphicsSurfaceHandle>(source.geometry));
        const auto& packedMesh = std::get<GraphicsSurfaceHandle>(source.geometry);
        QCOMPARE(packedMesh, meshHandle);
        QCOMPARE(samplesOf(packedMesh.frame(), packedMesh->x.samples).data(),
                 samplesOf(meshHandle.frame(), meshHandle->x.samples).data());
        QCOMPARE(samplesOf(packedMesh.frame(), packedMesh->scalarFields.front().values.samples).data(),
                 samplesOf(meshHandle.frame(), meshHandle->scalarFields.front().values.samples).data());
        QCOMPARE(source.revision, kGraphicsViewerDeferredDrawRevision);
    }

    void workerPackingObservesCancellation()
    {
        std::atomic<bool> cancelled{true};
        {
            const GraphicsFrame frame = workerPayloadRangeFrame(0);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            const GraphicsRangeHandle range(frame, frame.ranges().front());
            const auto geometry = GraphicsViewerPreparedRange::build(range, {}, nullptr);
            QVERIFY(geometry);
            const auto holder = packPreparedRangeDrawPayload(geometry->value, range, {}, &cancelled);
            QVERIFY(holder && !holder->payload);
        }
        {
            const GraphicsFrame frame = workerPayloadRangeFrame(5);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            graphics::presentation::DerivedBuildRequest request;
            request.kind = graphics::presentation::DerivedBuildKind::PointCloud;
            request.source = GraphicsRangeHandle(frame, frame.ranges().front());
            const auto result = graphics::presentation::buildDerivedGeometry(request, &cancelled);
            QVERIFY(!result.drawPayload || !result.drawPayload->payload);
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
        GraphicsFrameAssembler builder;
        RangeSamples large;
        large.width = 2000;
        large.height = 1500;
        large.lengthUnit = GraphicsLengthUnit::Millimeter;
        large.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        large.xScale = large.yScale = 0.1;
        auto region = builder.reserve<float>(2000U * 1500U).value();
        for (std::size_t i = 0; i < 2000U * 1500U; ++i)
            region.data()[i] = static_cast<float>(i % 97U) * 0.01F;
        GraphicsResourceSamples(builder, "primary", {}, large.width, large.height)
            .add(builder.seal(std::move(region)), GraphicsChannelRole::CoordinateC, large.z.samples);
        builder.addRange("primary", large);
        auto published = std::move(builder).publish();
        QVERIFY(published);
        const GraphicsRangeHandle range(published.value(), published.value().ranges().front());

        const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        };
        double baselineMs = 0;
        {
            std::vector<double> samples;
            for (int i = 0; i < 5; ++i) {
                auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(range);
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
            auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(range);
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
            const auto image = publishedImage({4, 3, GraphicsPixelFormat::Mono8, bytes, 6});
            QVERIFY(image);
            payload = ge::rhi::makeScalarImagePayload(image, 7);
        } else {
            const GraphicsFrame frame = workerPayloadRangeFrame(kind == 3 ? 0 : 5);
            QVERIFY(frame.isValid() && frame.ranges().size() == 1);
            const GraphicsRangeHandle range(frame, frame.ranges().front());
            if (kind == 3) {
                auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(range);
                QVERIFY(geometry);
                payload = ge::rhi::makeDrawPayload(*geometry, range, 8);
            } else {
                const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(range, nullptr);
                QVERIFY(rows);
                payload = ge::rhi::makeDrawPayload(
                    ge::rhi::OrganizedSource{range, *rows, 9, {}, {}});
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
            RangeSamples range;
            range.width = range.height = side;
            range.lengthUnit = unit;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.xScale = range.yScale = range.z.scale = pitch;
            range.xOffset = range.yOffset = -4. * pitch;
            std::vector<float> heights;
            for (int row = 0; row < side; ++row)
                for (int column = 0; column < side; ++column) heights.push_back(float(4 - std::abs(column - 4)));
            range.zValues = std::move(heights);
            range.rgb.assign(side * side * 3, 200);
            const GraphicsRangeHandle handle = publishedRange(std::move(range));
            const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
            if (!prepared) return std::nullopt;
            auto payload = ge::rhi::makeDrawPayload(*prepared, handle, 51);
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

    void colorsFollowTheSettings_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("setting");
        const std::array<const char*, 4> kinds{"range surface", "organized cloud", "mesh", "cloud"};
        const std::array<const char*, 12> settings{"original rgb", "original without rgb", "automatic rgb",
            "automatic without field", "height", "intensity", "confidence with a gap", "missing field",
            "height fixed", "intensity fixed reversed", "scalar", "automatic numeric"};
        for (int kind = 0; kind < int(kinds.size()); ++kind)
            for (int setting = 0; setting < int(settings.size()); ++setting)
                QTest::addRow("%s: %s", kinds[kind], settings[setting]) << kind << setting;
    }

    void colorsFollowTheSettings()
    {
        QFETCH(int, kind);
        QFETCH(int, setting);
        using Mode = ColorMode;
        using Source = ScalarFieldSource;
        const std::array<ColorCase, 12> cases{{
            {Mode::Original, Source::Height, true}, {Mode::Original, Source::Height, false},
            {Mode::Automatic, Source::Intensity, true}, {Mode::Automatic, Source::Intensity, false, false},
            {Mode::Rainbow, Source::Height, true}, {Mode::Rainbow, Source::Intensity, true},
            {Mode::Rainbow, Source::Confidence}, {Mode::Rainbow, Source::Intensity, true, false},
            {Mode::Rainbow, Source::Height, false, true, RainbowRange{0.0, .004}},
            {Mode::Rainbow, Source::Intensity, false, true, RainbowRange{30.0, 20.0}},
            {Mode::Rainbow, Source::Scalar}, {Mode::Automatic, Source::Intensity}}};
        using Colors = std::array<std::array<int, 3>, 3>;
        constexpr std::array<int, 3> black{0, 0, 0}, blue{0, 0, 255}, cyan{0, 255, 255}, green{0, 255, 0}, red{255, 0, 0},
            source{200, 100, 50};
        const std::array<Colors, 12> expected{{
            {source, source, source}, {black, black, black}, {source, source, source}, {blue, green, red},
            {blue, green, red}, {red, green, blue}, {blue, black, red}, {black, black, black},
            // 0, 1/4 and 1/2 of the fixed range.
            {blue, cyan, green},
            // A reversed range starts at its minimum and is one unit wide: 30 and less are blue.
            {blue, blue, blue},
            // The first field; a range surface has no active field.
            kind == 0 ? Colors{black, black, black} : Colors{red, green, blue}, {red, green, blue}}};

        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        const auto& test = cases[setting];
        ColorMappingSettings settings;
        settings.colorMode = test.mode;
        settings.scalarSource = test.source;
        if (test.fixed) {
            settings.scalarRangeMode = ScalarRangeMode::Fixed;
            settings.rainbowRanges.at(rainbowRangeKeyFor(test.source)) = *test.fixed;
        }
        const bool surface = kind == 0 || kind == 2;
        // The scalars come from the worker, from the core, or from a later change of the settings.
        for (const char* packing : {"worker", "install", "change"}) {
            auto payload = makeColorPayload(kind, test.rgb, test.fields, 81);
            QVERIFY(payload);
            ge::rhi::DrawCore core;
            QVERIFY(core.setCamera(makeCamera()));
            bool ok = false;
            if (packing == QLatin1String("worker")) {
                QVERIFY(ge::rhi::selectScalars(*payload, settings));
                const float* packed = payload->scalars ? payload->scalars->values.data() : nullptr;
                QVERIFY(ge::rhi::selectScalars(*payload, settings));
                QVERIFY(packed == (payload->scalars ? payload->scalars->values.data() : nullptr));
            }
            if (packing == QLatin1String("change")) {
                applyColors(core, {});
                core.setPayload(std::move(*payload));
                static_cast<void>(fixture.render(core, logicalSize, true, ok));
                QVERIFY(ok);
                applyColors(core, settings);
            } else {
                applyColors(core, settings);
                core.setPayload(std::move(*payload));
            }
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            for (int column = 0; column < 3; ++column)
                QVERIFY2(showsColor(image, column, surface, expected[setting][column], &why),
                         qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(packing), why)));
            // New colors never upload the geometry again.
            QCOMPARE(core.geometryUploads(), std::size_t{1});
        }
    }

    void workerBuildPacksTheShownField()
    {
        using namespace graphics::presentation;
        const std::atomic<bool> stop{false};
        for (const auto kind : {DerivedBuildKind::Surface, DerivedBuildKind::PointCloud, DerivedBuildKind::DirectPointCloud}) {
            DerivedBuildRequest request;
            request.kind = kind;
            if (kind == DerivedBuildKind::DirectPointCloud) {
                CloudSamples cloud;
                cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
                cloud.xyz = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
                cloud.scalarFields.push_back(PointFieldSamples{"Intensity", {4, 5, 6, 7}, {}});
                request.direct.value = publishedPoints(cloud);
            } else {
                RangeSamples range;
                range.width = range.height = 2;
                range.lengthUnit = GraphicsLengthUnit::Millimeter;
                range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
                range.zValues = {0, 0, 0, 0};
                range.intensityValues = {4, 5, 6, 7};
                request.source = publishedRange(range);
                request.topology = std::make_shared<GraphicsViewerRangeTopology>();
            }
            auto built = buildDerivedGeometry(request, &stop);
            QVERIFY(built.drawPayload && built.drawPayload->payload);
            QVERIFY(!built.drawPayload->payload->scalars); // Height needs no field.
            request.colors.settings.colorMode = ColorMode::Rainbow;
            request.colors.settings.scalarSource = ScalarFieldSource::Intensity;
            built = buildDerivedGeometry(request, &stop);
            QVERIFY(built.drawPayload && built.drawPayload->payload && built.drawPayload->payload->scalars);
            const auto& scalars = *built.drawPayload->payload->scalars;
            QCOMPARE(scalars.values, (std::vector<float>{0.f, 1.f / 3.f, 2.f / 3.f, 1.f}));
            const auto& range = scalars.originalRange;
            QVERIFY(range.hasRange && range.minimum == 4.0 && range.maximum == 7.0);
        }
    }

    // The worker also packs the colors of a Fixed or pinned range, so a new frame costs the GUI thread nothing.
    void coreKeepsTheColorsOfTheWorker()
    {
        for (const auto mode : {ScalarRangeMode::FrameAuto, ScalarRangeMode::FirstFrame, ScalarRangeMode::Fixed}) {
            ColorMappingSettings settings;
            settings.colorMode = ColorMode::Rainbow;
            settings.scalarSource = ScalarFieldSource::Intensity;
            settings.scalarRangeMode = mode;
            settings.rainbowRanges.at(RainbowRangeKey::Intensity) = {2.0, 10.0};
            for (const bool surface : {true, false}) {
                ge::rhi::DrawCore core;
                applyColors(core, settings);
                QCOMPARE(core.pinnedScalarRanges(surface).size(), std::size_t{0});
                ScalarRange shown;
                const auto install = [&](std::vector<float> intensities) {
                    CloudSamples cloud;
                    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
                    cloud.xyz = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
                    cloud.scalarFields.push_back(PointFieldSamples{"Intensity", std::move(intensities), {}});
                    auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 1);
                    if (surface) payload->indices = {0, 1, 2};
                    if (!ge::rhi::selectScalars(*payload, {settings, core.pinnedScalarRanges(surface)})) return false;
                    const float* const packed = payload->scalars->values.data();
                    core.setPayload(std::move(*payload));
                    bool kept = false;
                    core.visitRetained([&](const ge::rhi::DrawPayload&, const ge::rhi::ScalarChannel* scalars) {
                        kept = kept || (scalars && scalars->values.data() == packed);
                        if (scalars) shown = scalars->displayRange;
                    });
                    return kept;
                };
                QVERIFY(install({4, 5, 6, 8}));
                const bool first = mode == ScalarRangeMode::FirstFrame;
                QCOMPARE(core.pinnedScalarRanges(surface).size(), std::size_t(first));
                QVERIFY(install({0, 5, 6, 90}));
                QCOMPARE(core.pinnedScalarRanges(surface).size(), std::size_t(first));
                QCOMPARE(shown.minimum, first ? 4.0 : mode == ScalarRangeMode::Fixed ? 2.0 : 0.0);
                QCOMPARE(shown.maximum, first ? 8.0 : mode == ScalarRangeMode::Fixed ? 10.0 : 90.0);
            }
        }
    }

    // Settings without a name show the first field of each frame. The worker packs it with the range of that field.
    void workerPinsTheFieldThatTheFrameShows()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        ge::rhi::DrawCore core;
        applyColors(core, settings);
        const auto install = [&](const char* const name, std::vector<float> values, const double minimum, const double maximum) {
            CloudSamples cloud;
            cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
            cloud.xyz = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
            cloud.scalarFields.push_back(PointFieldSamples{name, std::move(values), {}});
            auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 1);
            if (!ge::rhi::selectScalars(*payload, {settings, core.pinnedScalarRanges(false)})) return false;
            const float* const packed = payload->scalars->values.data();
            core.setPayload(std::move(*payload));
            bool kept = false;
            core.visitRetained([&](const ge::rhi::DrawPayload&, const ge::rhi::ScalarChannel* scalars) {
                kept = kept || (scalars && scalars->values.data() == packed && scalars->displayRange.minimum == minimum
                                && scalars->displayRange.maximum == maximum);
            });
            return kept;
        };
        QVERIFY(install("Width", {4, 5, 6, 8}, 4.0, 8.0));
        QVERIFY(install("Echo", {100, 200, 300, 400}, 100.0, 400.0));
        QVERIFY(install("Width", {0, 5, 6, 90}, 4.0, 8.0));
        QVERIFY(install("Echo", {0, 1, 2, 3}, 100.0, 400.0));
        QVERIFY(install("Intensity", {1, 2, 3, 4}, 1.0, 4.0));
        QCOMPARE(core.pinnedScalarRanges(false).size(), std::size_t{3});
    }

    // The same name with another unit or other codes is another quantity, for the worker and for the core.
    void aFirstRangeBelongsToTheMeaningOfTheNumbers()
    {
        for (const RangeFrameChannel& channel : {RangeFrameChannel::scalar("Width"), RangeFrameChannel(RangeFrameChannel::Intensity)}) {
            ColorMappingSettings settings;
            settings.colorMode = ColorMode::Rainbow;
            settings.scalarSource = channel.kind() == RangeFrameChannel::Scalar ? ScalarFieldSource::Scalar : ScalarFieldSource::Intensity;
            settings.scalarField = channel.name();
            settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
            // A surface of a Range, its samples as points, and points of their own.
            for (int kind = 0; kind < 3; ++kind) {
                ge::rhi::DrawCore core;
                applyColors(core, settings);
                for (const auto& step : GraphicsMeaningFixture::steps(channel)) {
                    std::optional<ge::rhi::DrawPayload> payload;
                    if (kind == 0) {
                        const auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(step.range);
                        if (geometry) payload = ge::rhi::makeDrawPayload(*geometry, step.range, 1);
                    } else if (kind == 1) {
                        const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(step.range, nullptr);
                        if (rows) payload = ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{step.range, *rows, 1, {}, {}});
                    } else {
                        auto context = GraphicsFrameContext::local();
                        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(context, step.range);
                        if (cloud) payload = ge::rhi::makeDrawPayload(cloud.value(), 1);
                    }
                    QVERIFY2(payload, step.what);
                    QVERIFY(ge::rhi::selectScalars(*payload, {settings, core.pinnedScalarRanges(kind == 0)}));
                    const float* const packed = payload->scalars->values.data();
                    core.setPayload(std::move(*payload));
                    bool shown = false;
                    core.visitRetained([&](const ge::rhi::DrawPayload&, const ge::rhi::ScalarChannel* scalars) {
                        shown = shown || (scalars && scalars->values.data() == packed
                                          && scalars->displayRange.minimum == step.minimum
                                          && scalars->displayRange.maximum == step.maximum);
                    });
                    QVERIFY2(shown, step.what);
                }
            }
        }
    }

    // The height of an image is the value of its pixels, so 8-bit and 16-bit images have a range each.
    void aFirstRangeOfAnImageBelongsToItsCodes()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        GraphicsCameraState camera = makeCamera(false, 2.5);
        camera.position = {1.0, .5, 1000.0};
        camera.focalPoint = {1.0, .5, 100.0};
        camera.clippingRange = {1.0, 2000.0};
        QVERIFY(core.setCamera(camera));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);
        // Red minus blue in the first column.
        const auto firstColumn = [&](const GraphicsImageHandle& image) {
            auto payload = ge::rhi::makeScalarImagePayload(image, 83);
            if (!payload) return 0;
            core.setPayload(std::move(*payload));
            bool ok = false;
            const auto shot = fixture.render(core, logicalSize, true, ok);
            return ok ? qRed(shot.pixel(62, 100)) - qBlue(shot.pixel(62, 100)) : 0;
        };
        const auto image8 = [](const std::uint8_t first) {
            return publishedImage({3, 2, GraphicsPixelFormat::Mono8, {first, 101, 102, first, 101, 102}});
        };
        // 500, 501 and 502 in both rows.
        const auto image16 = publishedImage({3, 2, GraphicsPixelFormat::Mono16,
                                             {0xF4, 1, 0xF5, 1, 0xF6, 1, 0xF4, 1, 0xF5, 1, 0xF6, 1}});
        QVERIFY(firstColumn(image8(100)) < -60);
        QVERIFY(firstColumn(image16) < -60);
        QVERIFY(firstColumn(image8(102)) > 60); // Still from 100 to 102.
    }

    void scalarPackingObservesCancellation()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Intensity;
        const std::atomic<bool> stop{true};
        for (int kind = 0; kind < 4; ++kind) {
            auto payload = makeColorPayload(kind, false, true, 82);
            QVERIFY(payload);
            QVERIFY(!ge::rhi::selectScalars(*payload, settings, &stop));
            QVERIFY(!payload->scalars);
        }
    }

    void scalarImageKeepsSelectedField_data()
    {
        QTest::addColumn<bool>("confidence");
        QTest::addColumn<bool>("automatic");
        QTest::addColumn<bool>("fixed");
        for (const bool confidence : {false, true})
            for (const bool automatic : {false, true})
                for (const bool fixed : {false, true})
                    QTest::newRow(qPrintable(QString("%1-%2-%3").arg(confidence ? "confidence" : "width",
                        automatic ? "automatic" : "rainbow", fixed ? "fixed" : "first")))
                        << confidence << automatic << fixed;
    }

    void scalarImageKeepsSelectedField()
    {
        QFETCH(bool, confidence);
        QFETCH(bool, automatic);
        QFETCH(bool, fixed);
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        ColorMappingSettings settings;
        settings.colorMode = automatic ? ColorMode::Automatic : ColorMode::Rainbow;
        settings.scalarSource = confidence ? ScalarFieldSource::Confidence : ScalarFieldSource::Scalar;
        settings.scalarField = confidence ? "" : "Width";
        settings.scalarRangeMode = fixed ? ScalarRangeMode::Fixed : ScalarRangeMode::FirstFrame;
        settings.rainbowRanges.height = {0., 4.};
        settings.rainbowRanges.scalar = {20., 40.};
        settings.rainbowRanges.confidence = {50., 80.};
        applyColors(core, settings);
        const auto showRange = [&](float last, std::uint64_t revision) {
            RangeSamples range(3, 2, {0, 0, 0, 0, 0, 0});
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            if (confidence) range.confidenceValues = {1, 2, last, 1, 2, last};
            else range.scalarValues = {{"Width", {1, 2, last, 1, 2, last}, {}}};
            const auto handle = publishedRange(range);
            const auto topology = GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(handle);
            auto payload = ge::rhi::makeDrawPayload(topology, handle, revision);
            if (!payload) return false;
            core.setPayload(std::move(*payload));
            return fixture.recordLogical(core, logicalSize, true);
        };
        QVERIFY(showRange(3, 100));
        const auto first = core.resolveColor(*core.m_shown);
        QCOMPARE(first.source, ResolvedColorSource::Scalar);
        QCOMPARE(first.minimum, fixed ? (confidence ? 50. : 20.) : 1.);
        QCOMPARE(first.maximum, fixed ? (confidence ? 80. : 40.) : 3.);
        const auto pinCount = core.pinnedScalarRanges(true).size();

        const auto image = publishedImage({3, 2, GraphicsPixelFormat::Mono8, {10, 11, 12, 10, 11, 12}});
        auto payload = ge::rhi::makeScalarImagePayload(image, 101);
        QVERIFY(payload);
        core.setPayload(std::move(*payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const auto mono = core.resolveColor(*core.m_shown);
        QCOMPARE(mono.source, automatic ? ResolvedColorSource::Scalar : ResolvedColorSource::Unavailable);
        QCOMPARE(mono.hasRange, automatic);
        if (automatic)
        {
            QCOMPARE(mono.key, RainbowRangeKey::Scalar);
            QCOMPARE(mono.minimum, fixed ? 20. : 10.);
            QCOMPARE(mono.maximum, fixed ? 40. : 12.);
        }
        QCOMPARE(core.pinnedScalarRanges(true).size(), pinCount + (!fixed && automatic ? 1U : 0U));
        QVERIFY(showRange(8, 102));
        const auto returned = core.resolveColor(*core.m_shown);
        QCOMPARE(returned.source, ResolvedColorSource::Scalar);
        QCOMPARE(returned.minimum, first.minimum);
        QCOMPARE(returned.maximum, first.maximum);
        QCOMPARE(core.colorSettings(*core.m_shown).scalarSource, settings.scalarSource);
        QCOMPARE(core.colorSettings(*core.m_shown).scalarField, settings.scalarField);
    }

    void scalarImageSemanticChoices_data()
    {
        QTest::addColumn<int>("source");
        QTest::addColumn<int>("content"); // plain, reported Confidence, declared Confidence role.
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("available");
        QTest::newRow("height") << int(ScalarFieldSource::Height) << 0 << QString() << true;
        QTest::newRow("unnamed-scalar") << int(ScalarFieldSource::Scalar) << 0 << QString() << true;
        QTest::newRow("legacy-intensity") << int(ScalarFieldSource::Intensity) << 0 << QString() << true;
        QTest::newRow("missing-confidence") << int(ScalarFieldSource::Confidence) << 0 << QString() << false;
        QTest::newRow("reported-confidence") << int(ScalarFieldSource::Confidence) << 1 << QString() << true;
        QTest::newRow("declared-confidence") << int(ScalarFieldSource::Confidence) << 2 << QString() << true;
        QTest::newRow("named-width") << int(ScalarFieldSource::Scalar) << 1 << QString("Width") << false;
    }

    void scalarImageSemanticChoices()
    {
        QFETCH(int, source);
        QFETCH(int, content);
        QFETCH(QString, name);
        QFETCH(bool, available);
        GraphicsFrameAssembler builder;
        ImageSamples image{3, 2, GraphicsPixelFormat::Mono8, {10, 11, 12, 10, 11, 12}};
        if (content == 2) image.arrangement = SampleArrangement{{GraphicsChannelRole::Confidence}, 8U};
        image.addTo(builder);
        if (content == 1) builder.content().images.back().descriptor.capture.content = GraphicsContentKind::Confidence;
        const auto frame = builder.publish();
        QVERIFY(frame);
        auto payload = ge::rhi::makeScalarImagePayload(imageHandle(frame.value()), 6);
        QVERIFY(payload);
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = static_cast<ScalarFieldSource>(source);
        settings.scalarField = name.toStdString();
        settings.scalarRangeMode = ScalarRangeMode::Fixed;
        settings.rainbowRanges.height = {0., 50.};
        settings.rainbowRanges.scalar = {100., 150.};
        settings.rainbowRanges.intensity = {200., 250.};
        settings.rainbowRanges.confidence = {300., 350.};
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const auto resolved = core.resolveColor(*core.m_shown);
        const bool height = settings.scalarSource == ScalarFieldSource::Height;
        QCOMPARE(resolved.source, !available ? ResolvedColorSource::Unavailable
                                             : height ? ResolvedColorSource::Height : ResolvedColorSource::Scalar);
        QCOMPARE(resolved.hasRange, available);
        if (available)
        {
            QCOMPARE(resolved.key, height ? RainbowRangeKey::Height : RainbowRangeKey::Scalar);
            QCOMPARE(resolved.minimum, height ? 0. : 100.);
            QCOMPARE(resolved.maximum, height ? 50. : 150.);
        }
    }

    void scalarImageIntensitySemanticRoles_data()
    {
        using Content = GraphicsContentKind;
        using Role = GraphicsChannelRole;
        QTest::addColumn<int>("role");
        QTest::addColumn<int>("imageContent");
        QTest::addColumn<int>("componentContent");
        QTest::addColumn<bool>("multipleChannels");
        QTest::addColumn<bool>("genericLayout");
        QTest::addColumn<int>("expectedKey"); // -1: unavailable
        const int legacy = int(RainbowRangeKey::Scalar);
        const int measured = int(RainbowRangeKey::Intensity);
        const auto row = [&](const char* name, Role role, Content image, Content component, bool multiple, int key,
                             bool generic = false) {
            QTest::newRow(name) << int(role) << int(image) << int(component) << multiple << generic << key;
        };
        const auto none = Content::Unspecified;
        row("unreported-mono", Role::Mono, none, none, false, legacy);
        row("unreported-grayscale", Role::Unknown, none, none, false, legacy);
        row("unreported-generic-mono", Role::Mono, none, none, false, legacy, true);
        row("unknown-generic-numeric", Role::Unknown, none, none, false, -1, true);
        row("image-reported-intensity", Role::Mono, Content::Intensity, none, false, measured);
        row("source-reported-intensity", Role::Mono, none, Content::Intensity, false, measured);
        row("canonical-intensity", Role::Intensity, none, none, false, measured);
        row("compound-range-intensity-channel", Role::Intensity, none, Content::Range, true, measured);
        row("ambiguous-component-intensity", Role::Mono, none, Content::Intensity, true, legacy);
        row("image-confidence", Role::Mono, Content::Confidence, none, false, -1);
        row("source-confidence", Role::Mono, none, Content::Confidence, false, -1);
        row("source-range", Role::Mono, none, Content::Range, false, -1);
        row("source-disparity", Role::Mono, none, Content::Disparity, false, -1);
        row("source-disparity-error", Role::Mono, none, Content::DisparityError, false, -1);
        row("source-reflectance", Role::Mono, none, Content::Reflectance, false, -1);
        row("canonical-confidence", Role::Confidence, none, none, false, -1);
        row("canonical-coordinate", Role::CoordinateC, none, none, false, -1);
        row("canonical-luma", Role::Luma, none, none, false, -1);
        row("canonical-alpha", Role::Alpha, none, none, false, -1);
        row("conflicting-channel-report", Role::Confidence, Content::Intensity, none, false, -1);
        row("conflicting-source-report", Role::Mono, Content::Intensity, Content::Confidence, false, -1);
    }

    void scalarImageIntensitySemanticRoles()
    {
        QFETCH(int, role);
        QFETCH(int, imageContent);
        QFETCH(int, componentContent);
        QFETCH(bool, multipleChannels);
        QFETCH(bool, genericLayout);
        QFETCH(int, expectedKey);
        using Role = GraphicsChannelRole;
        using Content = GraphicsContentKind;
        const auto codeRole = static_cast<Role>(role);
        const std::vector<double> codes{10, 11, 12, 10, 11, 12};
        GraphicsFrameAssembler builder;
        // The unrelated first source must never supply the selected image's semantics.
        ImageSamples{3, 2, GraphicsPixelFormat::Mono8, {9, 9, 9, 9, 9, 9}}.addTo(builder, "other");
        builder.content().sourceComponents.back().descriptor.capture.content = Content::Intensity;
        ImageSamples image{3, 2, GraphicsPixelFormat::Mono8, {10, 11, 12, 10, 11, 12}};
        if (multipleChannels)
        {
            image.bytes = {1,10, 2,11, 3,12, 1,10, 2,11, 3,12};
            image.arrangement = SampleArrangement{{Role::CoordinateC, codeRole}, 8U};
        }
        else if (codeRole != Role::Mono || genericLayout)
            image.arrangement = SampleArrangement{{codeRole == Role::Unknown ? Role::Mono : codeRole}, 8U};
        image.addTo(builder, "selected");
        auto& component = builder.content().sourceComponents.back();
        auto& selected = builder.content().images.back();
        if (codeRole == Role::Unknown) component.payload.layout.channels.front().role = Role::Unknown;
        if (genericLayout)
            component.payload.layout.channels.front().position->bitOrder = GraphicsSampleBitOrder::MostSignificantFirst;
        if (multipleChannels)
        {
            const auto intensity = selected.payload.channels[1];
            selected.payload.channels = {intensity, {}, {}, {}};
        }
        component.descriptor.capture.content = static_cast<Content>(componentContent);
        selected.descriptor.capture.content = static_cast<Content>(imageContent);
        const auto frame = builder.publish();
        QVERIFY(frame);
        const auto handle = imageHandle(frame.value(), 1);
        QCOMPARE(frame.value().read(handle->channels[0]).channel().role, codeRole);
        if (genericLayout) QCOMPARE(GraphicsImageReader(handle).info.family, GraphicsImagePixelFamily::Channels);
        QCOMPARE(imageCodes(handle), codes);
        auto payload = ge::rhi::makeScalarImagePayload(handle, 107);
        QVERIFY(payload);
        QCOMPARE(std::get<ge::rhi::ScalarImageSource>(*payload->source).image, handle);
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Intensity;
        settings.scalarRangeMode = ScalarRangeMode::Fixed;
        settings.rainbowRanges.scalar = {100., 150.};
        settings.rainbowRanges.intensity = {200., 250.};
        settings.rainbowRanges.confidence = {300., 350.};
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        const auto result = core.resolveColor(*core.m_shown);
        QCOMPARE(result.source, expectedKey < 0 ? ResolvedColorSource::Unavailable : ResolvedColorSource::Scalar);
        QCOMPARE(result.hasRange, expectedKey >= 0);
        if (expectedKey >= 0)
        {
            const auto key = static_cast<RainbowRangeKey>(expectedKey);
            QCOMPARE(result.key, key);
            QCOMPARE(result.minimum, settings.rainbowRanges.at(key).minimum);
            QCOMPARE(result.maximum, settings.rainbowRanges.at(key).maximum);
        }
        QCOMPARE(imageCodes(handle), codes);
    }

    void scalarImageIntensityTransitions_data()
    {
        QTest::addColumn<bool>("automatic");
        QTest::addColumn<bool>("fixed");
        QTest::addColumn<bool>("sameStoredType");
        for (const bool automatic : {false, true})
            for (const bool fixed : {false, true})
                for (const bool same : {false, true})
                    QTest::newRow(qPrintable(QString("%1-%2-%3").arg(automatic ? "automatic" : "rainbow",
                        fixed ? "fixed" : "first", same ? "same-float" : "different-integer")))
                        << automatic << fixed << same;
    }

    void scalarImageIntensityTransitions()
    {
        QFETCH(bool, automatic);
        QFETCH(bool, fixed);
        QFETCH(bool, sameStoredType);
        using Content = GraphicsContentKind;
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        ColorMappingSettings settings;
        settings.colorMode = automatic ? ColorMode::Automatic : ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Intensity;
        settings.scalarRangeMode = fixed ? ScalarRangeMode::Fixed : ScalarRangeMode::FirstFrame;
        settings.rainbowRanges.scalar = {20., 40.};
        settings.rainbowRanges.intensity = {50., 80.};
        applyColors(core, settings);
        const auto showRange = [&](float last, std::uint64_t revision) {
            RangeSamples range(3, 2, {0, 0, 0, 0, 0, 0});
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.intensityValues = {1, 2, last, 1, 2, last};
            const auto handle = publishedRange(range);
            const auto topology = GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(handle);
            auto payload = ge::rhi::makeDrawPayload(topology, handle, revision);
            if (!payload) return false;
            core.setPayload(std::move(*payload));
            return fixture.recordLogical(core, logicalSize, true);
        };
        const auto showImage = [&](std::uint8_t value, Content content, std::uint64_t revision) {
            const auto next = static_cast<std::uint8_t>(value + 1);
            const auto last = static_cast<std::uint8_t>(value + 2);
            GraphicsFrameAssembler builder;
            if (sameStoredType)
            {
                ImageSamples floatImage{3, 2, GraphicsPixelFormat::Unknown,
                    bytesOf<float>({float(value), float(next), float(last), float(value), float(next), float(last)})};
                floatImage.arrangement = SampleArrangement{{GraphicsChannelRole::Mono}, 32U, 0U, false, GraphicsSampleType::Float};
                floatImage.addTo(builder);
            }
            else
                ImageSamples{3, 2, GraphicsPixelFormat::Mono8, {value, next, last, value, next, last}}.addTo(builder);
            builder.content().sourceComponents.back().descriptor.capture.content = content;
            const auto frame = builder.publish();
            if (!frame) return false;
            auto payload = ge::rhi::makeScalarImagePayload(imageHandle(frame.value()), revision);
            if (!payload) return false;
            core.setPayload(std::move(*payload));
            return fixture.recordLogical(core, logicalSize, true);
        };
        QVERIFY(showRange(3, 110));
        const auto range = core.resolveColor(*core.m_shown);
        QCOMPARE(range.source, ResolvedColorSource::Scalar);
        QCOMPARE(range.minimum, fixed ? 50. : 1.);
        QCOMPARE(range.maximum, fixed ? 80. : 3.);
        const auto pins = core.pinnedScalarRanges(true).size();

        QVERIFY(showImage(10, Content::Unspecified, 111));
        const auto legacy = core.resolveColor(*core.m_shown);
        QCOMPARE(legacy.source, ResolvedColorSource::Scalar);
        QCOMPARE(legacy.key, RainbowRangeKey::Scalar);
        QCOMPARE(legacy.minimum, fixed ? 20. : 10.);
        QCOMPARE(legacy.maximum, fixed ? 40. : 12.);
        QCOMPARE(core.pinnedScalarRanges(true).size(), pins + (!fixed ? 1U : 0U));
        QVERIFY(showImage(100, Content::Intensity, 112));
        const auto measured = core.resolveColor(*core.m_shown);
        QCOMPARE(measured.source, ResolvedColorSource::Scalar);
        QCOMPARE(measured.key, automatic ? RainbowRangeKey::Scalar : RainbowRangeKey::Intensity);
        // Genuine Intensity with the same native numeric scale finds the
        // Range's existing pin; a different code scale gets its own.
        QCOMPARE(measured.minimum, fixed ? (automatic ? 20. : 50.)
                                         : (automatic ? 10. : sameStoredType ? 1. : 100.));
        QCOMPARE(measured.maximum, fixed ? (automatic ? 40. : 80.)
                                         : (automatic ? 12. : sameStoredType ? 3. : 102.));
        const auto measuredPins = pins + (!fixed ? (automatic || sameStoredType ? 1U : 2U) : 0U);
        QCOMPARE(core.pinnedScalarRanges(true).size(), measuredPins);
        QVERIFY(showImage(40, Content::DisparityError, 113));
        const auto other = core.resolveColor(*core.m_shown);
        QCOMPARE(other.source, automatic ? ResolvedColorSource::Scalar : ResolvedColorSource::Unavailable);
        QCOMPARE(other.hasRange, automatic);
        if (automatic)
        {
            QCOMPARE(other.minimum, legacy.minimum);
            QCOMPARE(other.maximum, legacy.maximum);
        }
        QCOMPARE(core.pinnedScalarRanges(true).size(), measuredPins);
        QVERIFY(showImage(110, Content::Intensity, 114));
        const auto measuredAgain = core.resolveColor(*core.m_shown);
        QCOMPARE(measuredAgain.key, measured.key);
        QCOMPARE(measuredAgain.minimum, measured.minimum);
        QCOMPARE(measuredAgain.maximum, measured.maximum);
        QVERIFY(showImage(70, Content::Unspecified, 115));
        const auto legacyAgain = core.resolveColor(*core.m_shown);
        QCOMPARE(legacyAgain.key, legacy.key);
        QCOMPARE(legacyAgain.minimum, legacy.minimum);
        QCOMPARE(legacyAgain.maximum, legacy.maximum);
        QVERIFY(showRange(8, 116));
        const auto returned = core.resolveColor(*core.m_shown);
        QCOMPARE(returned.source, ResolvedColorSource::Scalar);
        QCOMPARE(returned.minimum, range.minimum);
        QCOMPARE(returned.maximum, range.maximum);
        QCOMPARE(core.colorSettings(*core.m_shown).scalarSource, ScalarFieldSource::Intensity);
    }

    void rangeSurfacePickFollowsOnlyTriangleVertices()
    {
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        core.setPointCloudOptions(pointOptions(9));
        RangeSamples range(4, 2, std::vector<float>(8, 0.f));
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xOffset = -3.0;
        range.yOffset = -1.0;
        range.xScale = range.yScale = 2.0;
        const auto show = [&](std::uint64_t revision, bool surface) {
            const auto handle = publishedRange(range);
            std::optional<ge::rhi::DrawPayload> payload;
            if (surface) {
                const auto topology = GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(handle);
                payload = ge::rhi::makeDrawPayload(topology, handle, revision);
            } else {
                const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(handle, nullptr);
                if (rows) payload = ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{handle, *rows, revision, {}, {}});
            }
            if (!payload) return false;
            std::get<ge::rhi::OrganizedSource>(*payload->source).inspectionResource = QStringLiteral("same-range");
            core.setPayload(std::move(*payload));
            return fixture.recordLogical(core, logicalSize, true);
        };
        QVERIFY(show(1, true));
        // Sample (0,0) is at screen (40,120); click just inside its quad.
        const auto original = core.inspect(QPointF(43, 117), logicalSize);
        QVERIFY(original);
        const auto* picked = std::get_if<ge::rhi::PickedRangeSample>(&*original);
        QVERIFY(picked);
        QCOMPARE(picked->sample, std::size_t(0));
        const auto anchor = picked->anchor;
        QVERIFY(core.submittedMarkerPosition(*original, logicalSize));

        // The original sample is still finite. Only the far-right quad has triangles.
        range.validMask = {1, 0, 1, 1, 0, 0, 1, 1};
        QVERIFY(show(2, true));
        const auto isolated = core.followRangePick(anchor);
        QVERIFY(isolated.sameResource);
        QVERIFY(!isolated.sample);
        QVERIFY(core.followRangePick({anchor.resource, 2, 0}).sample);
        QVERIFY(show(3, false));
        const auto point = core.followRangePick(anchor);
        QVERIFY(point.sameResource && point.sample);
        QCOMPARE(point.sample->sample, std::size_t(0));
        QVERIFY(core.inspect(QPointF(40, 120), logicalSize));
        QVERIFY(core.submittedMarkerPosition(*point.sample, logicalSize));

        range.validMask.clear();
        QVERIFY(show(4, true));
        const auto restored = core.followRangePick(anchor);
        QVERIFY(restored.sameResource && restored.sample);
        QCOMPARE(restored.sample->sample, std::size_t(0));
        QVERIFY(core.submittedMarkerPosition(*restored.sample, logicalSize));
    }

    void rangeAuxiliaryReadoutKeepsOriginalDigits_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("uint32-intensity") << 0;
        QTest::newRow("float64-confidence") << 1;
        QTest::newRow("uint64-named") << 2;
        QTest::newRow("calibrated-and-missing") << 3;
        QTest::newRow("int64-named") << 4;
    }

    void rangeAuxiliaryReadoutKeepsOriginalDigits()
    {
        QFETCH(int, kind);
        const std::array<float, 4> z{0, 0, 0, 0};
        const std::array<std::uint32_t, 4> intensity{4294967294U, 4294967295U, 17U, 0U};
        const std::array<double, 4> confidence{.3, std::nextafter(.3, 1.), .5, 0.};
        const std::array<std::uint64_t, 4> counts{9007199254740992ULL, 9007199254740993ULL, 17U, 0U};
        const std::array<std::int64_t, 4> signedCounts{-9007199254740992LL, -9007199254740993LL, -17, 0};
        const std::array<std::uint16_t, 4> calibrated{20, 21, 22, 23};
        const std::array<std::uint8_t, 4> valid{1, 1, 0, 1};
        GraphicsFrameBuilder builder;
        const auto range = builder.addRange("range", 2, 2);
        range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range->lengthUnit = GraphicsLengthUnit::Millimeter;
        range.addZ(z.data());
        range.addIntensity(intensity.data());
        range->intensity.invalidValue = 17U;
        range.addConfidence(confidence.data());
        range.addValidity(range->confidence, valid.data());
        range.addScalarField("Count", counts.data());
        range->scalarFields.back().values.invalidValue = 17U;
        range.addScalarField("SignedCount", signedCounts.data());
        range->scalarFields.back().values.invalidValue = -17;
        range.addScalarField("Calibrated", calibrated.data());
        range->scalarFields.back().values.scale = .125;
        range->scalarFields.back().values.offset = .5;
        const auto frame = builder.publish();
        QVERIFY(frame);
        const GraphicsRangeHandle handle(frame.value(), *frame.value().firstRange());
        const auto topology = GraphicsRangeGeometry::detail::prepareRangeSurfaceTopology(handle);
        auto payload = ge::rhi::makeDrawPayload(topology, handle, 20);
        QVERIFY(payload);
        std::get<ge::rhi::OrganizedSource>(*payload->source).inspectionResource = QStringLiteral("range");
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera(false, 5.0)));
        core.setPayload(std::move(*payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        ge::rhi::RhiViewerWidget widget; // Format actual submitted samples; no widget show or native render.
        const auto text = [&](int x, int y) {
            const auto pick = core.followRangePick({QStringLiteral("range"), x, y});
            return pick.sample ? widget.inspectionText(*pick.sample) : QString();
        };
        const auto first = text(0, 0), second = text(1, 0);
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        if (kind == 0) {
            QVERIFY2(first.contains(QStringLiteral("Intensity 4294967294  ")), qPrintable(first));
            QVERIFY2(second.contains(QStringLiteral("Intensity 4294967295  ")), qPrintable(second));
        } else if (kind == 1) {
            QVERIFY2(first.contains(QStringLiteral("Confidence 0.3  ")), qPrintable(first));
            QVERIFY2(second.contains(QStringLiteral("Confidence 0.30000000000000004  ")), qPrintable(second));
        } else if (kind == 2) {
            QVERIFY2(first.contains(QStringLiteral("Count 9007199254740992  ")), qPrintable(first));
            QVERIFY2(second.contains(QStringLiteral("Count 9007199254740993  ")), qPrintable(second));
        } else if (kind == 4) {
            QVERIFY2(first.contains(QStringLiteral("SignedCount -9007199254740992  ")), qPrintable(first));
            QVERIFY2(second.contains(QStringLiteral("SignedCount -9007199254740993  ")), qPrintable(second));
        } else {
            QVERIFY(first.endsWith(QStringLiteral("Calibrated 3")));
            QVERIFY(second.endsWith(QStringLiteral("Calibrated 3.125")));
            const auto missing = text(0, 1);
            QVERIFY(!missing.isEmpty());
            QVERIFY(!missing.contains("Intensity") && !missing.contains("Confidence") && !missing.contains("Count"));
            QVERIFY(missing.endsWith(QStringLiteral("Calibrated 3.25")));
            const auto zero = text(1, 1);
            QVERIFY(zero.contains("Intensity 0  Confidence 0  Count 0  SignedCount 0  Calibrated 3.375"));
        }
    }

    void directAuxiliaryReadoutKeepsOriginalDigits_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::addColumn<int>("kind");
        for (const bool surface : {false, true})
            for (const int kind : {0, 1, 2, 3, 4})
                QTest::newRow(qPrintable(QString("%1-%2").arg(surface ? "surface" : "cloud").arg(kind)))
                    << surface << kind;
    }

    void directAuxiliaryReadoutKeepsOriginalDigits()
    {
        QFETCH(bool, surface);
        QFETCH(int, kind);
        const std::array<float, 12> xyz{-5,-5,0, 5,-5,0, 5,5,0, -5,5,0};
        const std::array<std::uint32_t, 6> triangles{0,1,2,0,2,3};
        const std::array<std::uint32_t, 4> intensity{4294967294U, 4294967295U, 17U, 0U};
        const std::array<double, 4> confidence{.3, std::nextafter(.3, 1.), .5, 0.};
        const std::array<std::uint64_t, 4> counts{9007199254740992ULL, 9007199254740993ULL, 17U, 0U};
        const std::array<std::int64_t, 4> signedCounts{-9007199254740992LL, -9007199254740993LL, -17, 0};
        const std::array<std::uint16_t, 4> calibrated{20, 21, 22, 23};
        const std::array<std::uint8_t, 4> valid{1, 1, 0, 1};
        GraphicsFrameBuilder builder;
        const auto populate = [&](const auto& geometry) {
            geometry->lengthUnit = GraphicsLengthUnit::Millimeter;
            geometry.addXyz(xyz.data());
            geometry.addScalarField("Intensity", intensity.data());
            geometry->scalarFields.back().values.invalidValue = 17U;
            geometry.addScalarField("Confidence", confidence.data());
            geometry.addValidity(geometry->scalarFields.back().values, valid.data());
            geometry.addScalarField("Count", counts.data());
            geometry->scalarFields.back().values.invalidValue = 17U;
            geometry.addScalarField("SignedCount", signedCounts.data());
            geometry->scalarFields.back().values.invalidValue = -17;
            geometry.addScalarField("Calibrated", calibrated.data());
            geometry->scalarFields.back().values.scale = .125;
            geometry->scalarFields.back().values.offset = .5;
        };
        if (surface) {
            const auto mesh = builder.addSurface("mesh", 4, 2);
            populate(mesh);
            mesh.addTriangles(triangles.data());
        } else populate(builder.addPointCloud("cloud", 4));
        const auto frame = builder.publish();
        QVERIFY(frame);
        auto payload = surface
            ? ge::rhi::makeDrawPayload(GraphicsSurfaceHandle(frame.value(), *frame.value().firstSurface()), 22)
            : ge::rhi::makeDrawPayload(GraphicsPointCloudHandle(frame.value(), *frame.value().firstPointCloud()), 22);
        QVERIFY(payload);
        OffscreenTarget fixture;
        QString why;
        QVERIFY2(fixture.createLogical(logicalSize, why), qPrintable(why));
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarField = kind == 0 ? "Intensity" : kind == 1 ? "Confidence" : kind == 2 ? "Count"
            : kind == 3 ? "Calibrated" : "SignedCount";
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        QVERIFY(fixture.recordLogical(core, logicalSize, true));
        ge::rhi::RhiViewerWidget widget;
        const auto read = [&](int vertex) {
            const std::array<QPointF, 4> meshClicks{QPointF(58,142),QPointF(142,142),QPointF(142,58),QPointF(58,58)};
            const std::array<QPointF, 4> pointClicks{QPointF(50,150),QPointF(150,150),QPointF(150,50),QPointF(50,50)};
            const auto pick = core.inspect((surface ? meshClicks : pointClicks)[vertex], logicalSize);
            if (!pick) return QString();
            const auto& hit = std::get<ge::rhi::PickedGeometryVertex>(*pick);
            if (hit.vertex != std::size_t(vertex)) return QString();
            return widget.inspectionText(*pick);
        };
        const auto first = read(0), second = read(1);
        QVERIFY2(!first.isEmpty() && !second.isEmpty(), "The ordinary geometry picks must identify their known vertices.");
        if (kind == 0) {
            QVERIFY2(first.endsWith(QStringLiteral("Intensity 4294967294")), qPrintable(first));
            QVERIFY2(second.endsWith(QStringLiteral("Intensity 4294967295")), qPrintable(second));
        } else if (kind == 1) {
            QVERIFY2(first.endsWith(QStringLiteral("Confidence 0.3")), qPrintable(first));
            QVERIFY2(second.endsWith(QStringLiteral("Confidence 0.30000000000000004")), qPrintable(second));
            QVERIFY(!read(2).contains("Confidence"));
            QVERIFY(read(3).endsWith("Confidence 0"));
        } else if (kind == 2) {
            QVERIFY2(first.endsWith(QStringLiteral("Count 9007199254740992")), qPrintable(first));
            QVERIFY2(second.endsWith(QStringLiteral("Count 9007199254740993")), qPrintable(second));
            QVERIFY(!read(2).contains("Count"));
            QVERIFY(read(3).endsWith("Count 0"));
        } else if (kind == 4) {
            QVERIFY2(first.endsWith(QStringLiteral("SignedCount -9007199254740992")), qPrintable(first));
            QVERIFY2(second.endsWith(QStringLiteral("SignedCount -9007199254740993")), qPrintable(second));
            QVERIFY(!read(2).contains("SignedCount"));
            QVERIFY(read(3).endsWith("SignedCount 0"));
        } else {
            QVERIFY(first.endsWith(QStringLiteral("Calibrated 3")));
            QVERIFY(second.endsWith(QStringLiteral("Calibrated 3.125")));
            QVERIFY(read(2).endsWith("Calibrated 3.25"));
            QVERIFY(read(3).endsWith("Calibrated 3.375"));
        }
    }

    void scalarImageShowsItsValues()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        const auto image = publishedImage({3, 2, GraphicsPixelFormat::Mono8, {100, 101, 102, 100, 101, 102}});
        ge::rhi::DrawCore core;
        // Value 100 at the origin, seen from above, 40 px per pixel.
        GraphicsCameraState camera = makeCamera(false, 2.5);
        camera.position = {1.0, .5, 1000.0};
        camera.focalPoint = {1.0, .5, 100.0};
        camera.clippingRange = {1.0, 2000.0};
        QVERIFY(core.setCamera(camera));
        auto payload = ge::rhi::makeScalarImagePayload(image, 83);
        QVERIFY(payload);
        core.setPayload(std::move(*payload));
        const auto redMinusBlue = [&](const ColorMappingSettings& settings, int x) {
            applyColors(core, settings);
            bool ok = false;
            const auto shot = fixture.render(core, logicalSize, true, ok);
            return ok ? qRed(shot.pixel(x, 100)) - qBlue(shot.pixel(x, 100)) : 0;
        };
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        for (const auto source : {ScalarFieldSource::Height, ScalarFieldSource::Scalar, ScalarFieldSource::Intensity}) {
            settings.scalarSource = source;
            settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
            QVERIFY(redMinusBlue(settings, 62) < -60);
            QVERIFY(redMinusBlue(settings, 138) > 60);
            // Limits are image values. Height and the other sources have their own.
            settings.scalarRangeMode = ScalarRangeMode::Fixed;
            settings.rainbowRanges = {};
            settings.rainbowRanges.height = settings.rainbowRanges.scalar = {200.0, 300.0};
            settings.rainbowRanges.at(source == ScalarFieldSource::Height ? RainbowRangeKey::Height
                                                                         : RainbowRangeKey::Scalar) = {0.0, 50.0};
            QVERIFY(redMinusBlue(settings, 62) > 60);
        }
        settings.colorMode = ColorMode::Original;
        QCOMPARE(redMinusBlue(settings, 138), 0);
    }

    void scalarImageCoverageExcludesUnavailableAndUnknownCells()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ImageSamples covered;
        covered.width = 4;
        covered.height = 2;
        covered.format = GraphicsPixelFormat::Mono8;
        covered.bytes = {1, 2, 3, 4, 0, 6, 7, 8};
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        covered.addTo(builder);
        builder.content().images.back().descriptor.rasterCoverage = GraphicsRasterCoverageReport{
            std::nullopt,
            GraphicsRasterCoverage{std::vector<GraphicsRasterCoverageRegion>{
                {0, 0, 1, 2, GraphicsRasterSampleCoverage::Measured},
                {1, 0, 1, 1, GraphicsRasterSampleCoverage::Unavailable},
                {1, 1, 1, 1, GraphicsRasterSampleCoverage::Measured},
                {2, 0, 1, 1, GraphicsRasterSampleCoverage::Measured},
                {2, 1, 1, 1, GraphicsRasterSampleCoverage::Unknown},
                {3, 0, 1, 2, GraphicsRasterSampleCoverage::Measured}}}};
        const auto published = builder.publish();
        QVERIFY(published);
        const GraphicsImageHandle image(published.value(), published.value().images().front());
        auto payload = ge::rhi::makeScalarImagePayload(image, 208);
        QVERIFY(payload);
        QCOMPARE(payload->vertices.size(), std::size_t{6});
        QCOMPARE(payload->indices.size(), std::size_t{6});

        ge::rhi::DrawCore core;
        GraphicsCameraState camera = makeCamera(false, 2.5);
        camera.position = {1.0, .5, 1000.0};
        camera.focalPoint = {1.0, .5, 100.0};
        camera.clippingRange = {1.0, 2000.0};
        QVERIFY(core.setCamera(camera));
        core.setPayload(std::move(*payload));
        bool ok = false;
        static_cast<void>(fixture.render(core, logicalSize, true, ok));
        QVERIFY(ok);
        // Column 1 row 0 is Unavailable and column 2 row 1 is Unknown.
        QVERIFY(!core.inspect(QPointF(100, 120), logicalSize).has_value());
        QVERIFY(!core.inspect(QPointF(140, 80), logicalSize).has_value());
        // Measured zero at column 0 row 1 is still a pickable vertex.
        const auto zero = core.inspect(QPointF(60, 80), logicalSize);
        QVERIFY(zero.has_value());
        const auto* pixel = std::get_if<ge::rhi::PickedScalarImagePixel>(&*zero);
        QVERIFY(pixel);
        QCOMPARE(pixel->pixel.x, 0);
        QCOMPARE(pixel->pixel.y, 1);
        QCOMPARE(pixel->pixel.value, 0.0);
    }

    void firstFrameRangeStaysUntilClearedOrChanged()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);
        const auto middle = [&](float step, bool install = true) {
            if (install) {
                auto payload = makeColorPayload(3, false, true, 84, step);
                if (!payload) return QColor();
                core.setPayload(std::move(*payload));
            }
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            return ok ? QColor(image.pixel(100, 52)) : QColor();
        };
        // The middle column has half of the frame's height.
        QCOMPARE(middle(1.f), QColor(0, 255, 0));
        QCOMPARE(middle(2.f), QColor(255, 0, 0)); // The end of the first frame's range.
        settings.scalarSource = ScalarFieldSource::Intensity;
        applyColors(core, settings);
        settings.scalarSource = ScalarFieldSource::Height;
        applyColors(core, settings);
        QCOMPARE(middle(0.f, false), QColor(0, 255, 0)); // Pinned again, to the frame on screen.
        core.setPayload({});
        QCOMPARE(middle(1.f), QColor(0, 255, 0));
        settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
        applyColors(core, settings);
        QCOMPARE(middle(3.f), QColor(0, 255, 0));
    }

    void unnamedScalarFirstFrameFollowsTheResolvedField_data()
    {
        QTest::addColumn<bool>("direct");
        QTest::newRow("range cloud") << false;
        QTest::newRow("direct cloud") << true;
    }

    void unnamedScalarFirstFrameFollowsTheResolvedField()
    {
        QFETCH(bool, direct);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        const std::vector<PointFieldSamples> widthThenReflectance{
            {"Width", {0, 1, 2, 0, 1, 2}, {}}, {"Reflectance", {9, 5, 1, 9, 5, 1}, {}}};
        const std::vector<PointFieldSamples> reflectanceThenWidth{
            {"Reflectance", {9, 5, 1, 9, 5, 1}, {}}, {"Width", {0, 2, 4, 0, 2, 4}, {}}};
        const std::vector<PointFieldSamples> widthChanged{
            {"Width", {0, 2, 4, 0, 2, 4}, {}}, {"Reflectance", {9, 5, 1, 9, 5, 1}, {}}};
        const std::vector<PointFieldSamples> reflectanceOnly{
            {"Reflectance", {9, 5, 1, 9, 5, 1}, {}}};
        const auto show = [&](const std::vector<PointFieldSamples>& fields, const std::uint64_t revision) {
            if (direct) {
                CloudSamples cloud;
                cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
                cloud.xyz = {-5, -5, 0, 0, -5, 0, 5, -5, 0, -5, 5, 0, 0, 5, 0, 5, 5, 0};
                cloud.scalarFields = fields;
                const auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), revision);
                if (payload) core.setPayload(*payload);
            } else {
                RangeSamples range(3, 2, std::vector<float>(6U, 0.F));
                range.lengthUnit = GraphicsLengthUnit::Millimeter;
                range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
                range.xScale = 5.0;
                range.yScale = 10.0;
                range.xOffset = range.yOffset = -5.0;
                range.scalarValues = fields;
                const auto handle = publishedRange(range);
                const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(handle, nullptr);
                core.setPayload(*ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{handle, *rows, revision, {}, {}}));
            }
        };
        const auto shows = [&](const int column, const std::array<int, 3>& color) {
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            return ok && showsColor(image, column, false, color, &why);
        };
        constexpr std::array<int, 3> blue{0, 0, 255}, green{0, 255, 0}, red{255, 0, 0}, black{0, 0, 0};
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);

        // Unnamed Scalar shows the first field; its own range is pinned.
        show(widthThenReflectance, 210);
        QVERIFY2(shows(0, blue) && shows(1, green) && shows(2, red), qPrintable(why));

        // Reordering the fields must not give the new first field the old field's pinned range.
        show(reflectanceThenWidth, 211);
        QVERIFY2(shows(0, red) && shows(1, green) && shows(2, blue), qPrintable(why));

        // Returning to the former first field restores its own pinned range [0, 2].
        show(widthChanged, 212);
        QVERIFY2(shows(0, blue) && shows(1, red) && shows(2, red), qPrintable(why));

        // A frame without the field is black; the former field keeps its own range when it returns.
        show({}, 213);
        QVERIFY2(shows(0, black) && shows(2, black), qPrintable(why));
        show(widthChanged, 214);
        QVERIFY2(shows(0, blue) && shows(1, red) && shows(2, red), qPrintable(why));

        // A frame with only another named field gets that field's own range.
        show(reflectanceOnly, 215);
        QVERIFY2(shows(0, red) && shows(1, green) && shows(2, blue), qPrintable(why));
    }

    void namedFieldsHaveTheirOwnColorsAndFirstRange_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::newRow("surface") << true;
        QTest::newRow("cloud") << false;
    }

    void namedFieldsHaveTheirOwnColorsAndFirstRange()
    {
        QFETCH(bool, surface);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        // Three columns; "Width" grows and "Reflectance" falls, or neither is there.
        const auto show = [&](const float widthStep, const bool withFields = true) {
            RangeSamples range(3, 2, std::vector<float>(6U, 0.F));
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.xScale = 5.0;
            range.yScale = 10.0;
            range.xOffset = range.yOffset = -5.0;
            if (withFields)
                range.scalarValues = {{"Width", {0, widthStep, 2 * widthStep, 0, widthStep, 2 * widthStep}, {}},
                                      {"Reflectance", {9, 5, 1, 9, 5, 1}, {}}};
            const auto handle = publishedRange(range);
            if (surface) {
                const auto geometry = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
                core.setPayload(*ge::rhi::makeDrawPayload(*geometry, handle, 91));
            } else {
                const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(handle, nullptr);
                core.setPayload(*ge::rhi::makeDrawPayload(ge::rhi::OrganizedSource{handle, *rows, 91, {}, {}}));
            }
        };
        const auto shows = [&](const int column, const std::array<int, 3>& color) {
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            return ok && showsColor(image, column, surface, color, &why);
        };
        constexpr std::array<int, 3> blue{0, 0, 255}, green{0, 255, 0}, red{255, 0, 0}, black{0, 0, 0};
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        settings.scalarField = "Width";
        applyColors(core, settings);
        show(1.F);
        QVERIFY2(shows(0, blue) && shows(1, green) && shows(2, red), qPrintable(why));
        show(2.F); // The first frame ends at 2.
        QVERIFY2(shows(1, red), qPrintable(why));
        settings.scalarField = "Reflectance";
        applyColors(core, settings);
        QVERIFY2(shows(0, red) && shows(1, green) && shows(2, blue), qPrintable(why));

        // Without the field the points are black, as without any other chosen field, and it comes back with its range.
        show(2.F, false);
        QVERIFY2(shows(0, black) && shows(2, black), qPrintable(why));
        show(2.F);
        QVERIFY2(shows(0, red) && shows(2, blue), qPrintable(why));
    }

    void firstFrameRangeSurvivesAMissingChannel_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("rgbFallback");
        QTest::newRow("surface, height instead") << 0 << false;
        QTest::newRow("surface, RGB instead") << 0 << true;
        QTest::newRow("cloud, height instead") << 1 << false;
        QTest::newRow("cloud, RGB instead") << 1 << true;
    }

    void firstFrameRangeSurvivesAMissingChannel()
    {
        QFETCH(int, kind);
        QFETCH(bool, rgbFallback);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Automatic;
        settings.scalarSource = ScalarFieldSource::Intensity;
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);
        // The color of the middle column, unlit.
        const auto middle = [&](bool rgb, bool fields, float heightStep, float intensityOffset) {
            auto payload = makeColorPayload(kind, rgb, fields, 89, heightStep, intensityOffset);
            if (!payload) return QColor();
            core.setPayload(std::move(*payload));
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            if (!ok) return QColor();
            const QColor color(image.pixel(100, 52));
            if (kind == 1) return color;
            const auto unlit = [](int value) { return std::clamp(qRound((value - 5.7) / .808), 0, 255); };
            return QColor(unlit(color.red()), unlit(color.green()), unlit(color.blue()));
        };
        const auto shows = [](const QColor& actual, const QColor& expected) { return colorNear(actual, expected, 8); };
        const QColor green(0, 255, 0), red(255, 0, 0), blue(0, 0, 255);

        // Intensity 10 to 30 pins the range; the middle column is 20.
        QVERIFY(shows(middle(false, true, .001f, 0.f), green));
        // Without the channel, Height pins its own range, or RGB needs none.
        const auto fallback = middle(rgbFallback, false, .001f, 0.f);
        QVERIFY2(shows(fallback, rgbFallback ? QColor(200, 100, 50) : green), qPrintable(fallback.name()));
        // The channel is back with 20 to 40: 30 is still the end of the first range.
        const auto returned = middle(false, true, .001f, 10.f);
        QVERIFY2(shows(returned, red), qPrintable(returned.name()));
        if (!rgbFallback) {
            // The range of Height is kept in the same way: 0.002 ends it.
            const auto height = middle(false, false, .002f, 0.f);
            QVERIFY2(shows(height, red), qPrintable(height.name()));
            QVERIFY(shows(middle(false, true, .001f, -10.f), blue));
        }

        // A clear and a change of the settings still start again.
        core.setPayload({});
        QVERIFY(shows(middle(false, true, .001f, 10.f), green));
        settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
        applyColors(core, settings);
        settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
        applyColors(core, settings);
        QVERIFY(shows(middle(false, true, .001f, 0.f), blue));
        core.setPayload({});
        QVERIFY(shows(middle(false, true, .001f, 0.f), green));
    }

    void rainbowKeepsExtremeRanges_data()
    {
        QTest::addColumn<float>("low");
        QTest::addColumn<float>("middle");
        QTest::addColumn<float>("high");
        QTest::newRow("whole Float32") << -3.e38f << 0.f << 3.e38f;
        QTest::newRow("tiny") << 0.f << 1.e-37f << 2.e-37f;
        QTest::newRow("large offset") << 1.e9f << 1.0000001e9f + 64.f << 1.0000001e9f * 1.0000001f + 128.f;
        QTest::newRow("infinite") << -std::numeric_limits<float>::infinity() << .5f << 1.f;
    }

    void rainbowKeepsExtremeRanges()
    {
        QFETCH(float, low);
        QFETCH(float, middle);
        QFETCH(float, high);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {-5, 0, 0, 0, 0, 0, 5, 0, 0};
        cloud.scalarFields.push_back(PointFieldSamples{"Intensity", {low, middle, high}, {}});
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 85);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Intensity;
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        // A non-finite stored sample is invalid and takes the invalid colour.
        QCOMPARE(QColor(image.pixel(50, 100)), std::isinf(low) ? QColor(0, 0, 0) : QColor(0, 0, 255));
        QCOMPARE(QColor(image.pixel(150, 100)), QColor(255, 0, 0));
        // Infinite values are invalid and do not widen the range of 0.5 to 1.
        const bool infinite = std::isinf(low);
        const double position = infinite ? 0.0 : (double(middle) - low) / (double(high) - low);
        const auto expected = sampleRainbow(position);
        const QColor actual(image.pixel(100, 100));
        QVERIFY2(std::abs(actual.redF() - expected[0]) < .02 && std::abs(actual.greenF() - expected[1]) < .02
                     && std::abs(actual.blueF() - expected[2]) < .02, qPrintable(actual.name()));
    }

    void samplesWithoutAPositionAreSkipped()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
        for (const bool surface : {false, true}) {
            // The quad of makeQuadPayload behind two samples that have no position.
            const std::vector<float> xyz{nan, 0, 0, 0, inf, 0, -5, -5, 0, 5, -5, 0, 5, 5, 0, -5, 5, 0};
            const std::vector<std::uint8_t> rgb{0, 0, 255, 0, 0, 255, 240, 30, 20,
                                                240, 30, 20, 240, 30, 20, 240, 30, 20};
            std::optional<ge::rhi::DrawPayload> payload;
            if (surface) {
                SurfaceSamples mesh;
                mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
                mesh.xyz = xyz;
                mesh.rgb = rgb;
                mesh.triangles = {0, 2, 3, 2, 3, 4, 2, 4, 5, 3, 1, 4};
                payload = ge::rhi::makeDrawPayload(publishedPoints(mesh), 86);
                QVERIFY(payload);
                QCOMPARE(payload->indices, (std::vector<std::uint32_t>{2, 3, 4, 2, 4, 5}));
            } else {
                CloudSamples cloud;
                cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
                cloud.xyz = xyz;
                cloud.rgb = rgb;
                payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 86);
                QVERIFY(payload);
            }
            QCOMPARE(payload->vertices.size(), std::size_t{6});
            QVERIFY(payload->boundsMaximum[0] - payload->boundsMinimum[0] == 10.0);
            ge::rhi::DrawCore core;
            core.setPointCloudOptions(pointOptions(15));
            QVERIFY(core.setCamera(makeCamera()));
            core.setPayload(std::move(*payload));
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            const auto counts = countColors(image, image.rect());
            QCOMPARE(counts.blue, 0);
            QCOMPARE(counts.red, counts.nonClear);
            QVERIFY(surface ? counts.red > 9000 : counts.red == 4 * 15 * 15);
            const auto pick = core.inspect(QPointF(52, 52), logicalSize);
            QVERIFY(pick);
            QCOMPARE(std::get<ge::rhi::PickedGeometryVertex>(*pick).vertex, std::size_t{5});
        }
        // Nothing can be drawn without one valid position.
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {nan, 0, 0, 0, nan, 0};
        QVERIFY(!ge::rhi::makeDrawPayload(publishedPoints(cloud), 87));
    }

    void surfaceAppearance()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 4.f}, 88);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        const auto shoot = [&](const SurfaceRenderOptions& options) {
            core.setSurfaceOptions(options);
            bool ok = false;
            return fixture.render(core, logicalSize, true, ok);
        };
        SurfaceRenderOptions options;
        const auto plain = shoot(options);
        QVERIFY(!plain.isNull());
        const QColor opaque(plain.pixel(120, 100));
        QVERIFY(opaque.red() > 180);

        // Half of the lit color and half of the clear color.
        options.opacity = .5;
        const QColor half(shoot(options).pixel(120, 100));
        QVERIFY2(std::abs(half.red() - (opaque.red() + ge::rhi::clearColor.red()) / 2) <= 2
                     && std::abs(half.blue() - (opaque.blue() + ge::rhi::clearColor.blue()) / 2) <= 2,
                 qPrintable(half.name()));

        // The shared edge runs from the lower left to the upper right corner.
        options.opacity = 1.0;
        options.showEdges = true;
        options.edgeColor = {0.0, 1.0, 0.0};
        auto image = shoot(options);
        if (!fixture.rhi->isFeatureSupported(QRhi::NonFillPolygonMode)) QSKIP("The device has no line polygons.");
        auto counts = countColors(image, QRect(60, 60, 80, 80));
        QVERIFY2(counts.green >= 78 && counts.green <= 162, qPrintable(QString::number(counts.green)));
        QCOMPARE(counts.green + counts.red, 80 * 80);
        QCOMPARE(QColor(image.pixel(120, 100)), opaque);

        // Wireframe has the mapped color, replaces the edges, and stays pickable.
        options.wireframe = true;
        image = shoot(options);
        counts = countColors(image, QRect(60, 60, 80, 80));
        QCOMPARE(counts.green, 0);
        QVERIFY2(counts.red >= 78 && counts.red <= 162, qPrintable(QString::number(counts.red)));
        QVERIFY(isClearPixel(image.pixel(120, 100)));
        QVERIFY(core.inspect(QPointF(51, 51), logicalSize));

        options = {};
        QCOMPARE(shoot(options), plain);
        QCOMPARE(core.geometryUploads(), std::size_t{1});
    }

    void wireframePicksOnlyNearDrawnVertices_data()
    {
        QTest::addColumn<int>("scale");
        QTest::newRow("1x") << 1;
        QTest::newRow("2x") << 2;
    }

    void wireframePicksOnlyNearDrawnVertices()
    {
        QFETCH(int, scale);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize * scale, why), why);
        if (!fixture.rhi->isFeatureSupported(QRhi::NonFillPolygonMode)) QSKIP("The device has no line polygons.");
        // Corners at (50,150), (150,150), (150,50) and (50,50); the shared edge joins the first and the third.
        auto payload = makeQuadPayload({{{240, 30, 20}, {240, 30, 20}, {240, 30, 20}, {240, 30, 20}}},
                                       {1.f, 2.f, 3.f, 4.f}, 90);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        const auto vertexAt = [&](double x, double y) {
            const auto pick = core.inspect(QPointF(x, y), logicalSize);
            return pick ? int(std::get<ge::rhi::PickedGeometryVertex>(*pick).vertex) : -1;
        };
        const auto submit = [&](bool wireframe, bool acknowledge = true) {
            SurfaceRenderOptions options;
            options.wireframe = wireframe;
            core.setSurfaceOptions(options);
            bool ok = false;
            static_cast<void>(fixture.render(core, logicalSize, acknowledge, ok));
            return ok;
        };
        QVERIFY(submit(false));
        QCOMPARE(vertexAt(120, 90), 2);

        // The frame on the screen decides, not the requested mode.
        QVERIFY(submit(true, false));
        QCOMPARE(vertexAt(120, 90), 2);
        core.didSubmit();
        QCOMPARE(vertexAt(120, 90), -1); // Inside a face.
        QCOMPARE(vertexAt(100, 100), -1); // On the shared edge.
        QCOMPARE(vertexAt(100, 50), -1);  // On an outer edge.
        QCOMPARE(vertexAt(51, 148.5), 0);
        QCOMPARE(vertexAt(148.5, 148.5), 1);
        QCOMPARE(vertexAt(148.5, 51), 2);
        QCOMPARE(vertexAt(51, 51), 3);
        QCOMPARE(vertexAt(49, 49), 3); // Beside the corner, as close.
        QCOMPARE(vertexAt(56, 56), -1);
        const auto pick = core.inspect(QPointF(51, 51), logicalSize);
        QVERIFY(std::get<ge::rhi::PickedGeometryVertex>(*pick).scalars
                == (std::vector<ge::rhi::PickedScalar>{floatPick(QStringLiteral("Height"), 4.0)}));

        core.setSurfaceOptions({});
        QCOMPARE(vertexAt(120, 90), -1);
        QVERIFY(submit(false));
        QCOMPARE(vertexAt(120, 90), 2);
    }

    void wireframePicksTheVisibleVertex_data()
    {
        QTest::addColumn<bool>("perspective");
        QTest::addColumn<bool>("reflected");
        QTest::newRow("parallel") << false << false;
        QTest::newRow("parallel reflected") << false << true;
        QTest::newRow("perspective") << true << false;
        QTest::newRow("perspective reflected") << true << true;
    }

    void wireframePicksTheVisibleVertex()
    {
        QFETCH(bool, perspective);
        QFETCH(bool, reflected);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        if (!fixture.rhi->isFeatureSupported(QRhi::NonFillPolygonMode)) QSKIP("The device has no line polygons.");
        // Three triangles with a corner on the view axis: 0 lies at the back and faces
        // the camera, 3 lies in front and faces away, 6 lies between them and faces the
        // camera. Vertex 9 lies in front of all, but no triangle uses it.
        const std::vector<float> xyz{0,0,0, 4,0,0, 0,4,0,  0,0,4, 4,0,4, 0,4,4,
                                     0,0,2, 4,0,2, 0,4,2,  0,0,6};
        const std::vector<std::uint32_t> triangles{0, 1, 2, 3, 5, 4, 6, 7, 8};
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = xyz;
        mesh.triangles = triangles;
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(mesh), 91);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        core.setScreenProjection({0.0, reflected});
        QVERIFY(core.setCamera(makeCamera(perspective)));
        const auto vertexAtCenter = [&](bool cullBackfaces) {
            SurfaceRenderOptions options;
            options.wireframe = true;
            options.backfaceCulling = cullBackfaces;
            core.setSurfaceOptions(options);
            bool ok = false;
            static_cast<void>(fixture.render(core, logicalSize, true, ok));
            const auto pick = ok ? core.inspect(QPointF(100, 100), logicalSize) : std::nullopt;
            return pick ? int(std::get<ge::rhi::PickedGeometryVertex>(*pick).vertex) : -1;
        };
        QCOMPARE(vertexAtCenter(false), 3);
        QCOMPARE(vertexAtCenter(true), 6);
    }

    void shadingModesDiffer_data()
    {
        QTest::addColumn<double>("scale");
        QTest::newRow("millimetres") << 1.0;
        QTest::newRow("nanometres") << 1.e-6;
    }

    void shadingModesDiffer()
    {
        QFETCH(double, scale);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        // A roof whose ridge is x = 0: the shared ridge normals face up, the outer ones sideways.
        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        std::vector<float> xyz{-5, -5, -5, 0, -5, 0, 5, -5, -5, -5, 5, -5, 0, 5, 0, 5, 5, -5};
        for (float& value : xyz) value = float(value * scale);
        mesh.xyz = std::move(xyz);
        mesh.triangles = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
        mesh.rgb = std::vector<std::uint8_t>(18, 200);
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(mesh), 89);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        auto camera = makeCamera(false, 10. * scale);
        camera.position = {0, 0, 30. * scale};
        camera.clippingRange = {scale, 200. * scale};
        QVERIFY(core.setCamera(camera));
        const auto shoot = [&](SurfaceShadingMode mode) {
            SurfaceRenderOptions options;
            options.shadingMode = mode;
            core.setSurfaceOptions(options);
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            std::vector<int> row;
            for (int x = 55; ok && x < 146; ++x) row.push_back(qRed(image.pixel(x, 100)));
            return row;
        };
        const auto flat = shoot(SurfaceShadingMode::Flat), gouraud = shoot(SurfaceShadingMode::Gouraud),
                   phong = shoot(SurfaceShadingMode::Phong);
        QCOMPARE(flat.size(), std::size_t{91});
        // One brightness per half: normals (-1,0,1) and (1,0,1) of length sqrt(2).
        // Key light 0.285 and 0.783, fill light 0.920 and 0.131 of full.
        const auto shade = [](double key, double fill, double highlight) { return 200 * (.24 + .62 * key + .18 * fill) + 255 * highlight; };
        for (std::size_t i = 0; i < 40; ++i) QVERIFY2(std::abs(flat[i] - shade(.285, .920, 0)) <= 3, qPrintable(QString::number(flat[i])));
        for (std::size_t i = 50; i < 91; ++i) QVERIFY2(std::abs(flat[i] - shade(.783, .131, .002)) <= 3, qPrintable(QString::number(flat[i])));
        const auto spread = [](const std::vector<int>& row) {
            const auto [low, high] = std::minmax_element(row.begin(), row.begin() + 40);
            return *high - *low;
        };
        QVERIFY(spread(flat) <= 1);
        QVERIFY(spread(gouraud) > 20);
        QVERIFY(spread(phong) > 20);
        // Between vertices only lighting per fragment finds the highlight.
        const auto peak = [](const std::vector<int>& row) { return *std::max_element(row.begin(), row.end()); };
        QVERIFY2(peak(phong) >= peak(gouraud) + 8, qPrintable(QStringLiteral("%1 %2").arg(peak(phong)).arg(peak(gouraud))));
    }

    void roundPointsAndPointLighting()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        auto payload = makePointPayload({{{0, 0, 0}}}, {{{200, 200, 200}}}, 90);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        QVERIFY(core.setCamera(makeCamera()));
        const auto shoot = [&](bool round, bool lighting) {
            auto options = pointOptions(40);
            options.renderPointsAsSpheres = round;
            options.lighting = lighting;
            core.setPointCloudOptions(options);
            bool ok = false;
            return fixture.render(core, logicalSize, true, ok);
        };
        auto image = shoot(false, false);
        QCOMPARE(countColors(image, image.rect()).nonClear, 1600);
        image = shoot(true, false);
        const int disc = countColors(image, image.rect()).nonClear;
        QVERIFY2(std::abs(disc - 1257) <= 20, qPrintable(QString::number(disc))); // pi * 20^2
        QCOMPARE(QColor(image.pixel(100, 100)), QColor(200, 200, 200));
        QVERIFY(isClearPixel(image.pixel(82, 82)));
        QVERIFY(core.inspect(QPointF(100, 82), logicalSize));
        QVERIFY(!core.inspect(QPointF(82, 82), logicalSize)); // Outside the disc.

        // A flat lit point faces the camera: 0.808 of 200 plus the highlight.
        image = shoot(false, true);
        QVERIFY(std::abs(qRed(image.pixel(100, 100)) - 167) <= 2);
        QCOMPARE(image.pixel(110, 90), image.pixel(100, 100));
        // On a sphere the key light comes from the upper right.
        image = shoot(true, true);
        QVERIFY(qRed(image.pixel(110, 88)) > qRed(image.pixel(110, 112)) + 40);
        QVERIFY(qRed(image.pixel(110, 88)) > qRed(image.pixel(90, 88)) + 20);
    }

    void newColorsDuringAnUploadKeepTheUpload()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        // About 1.7 million points, more than one piece, with an intensity that grows to the right.
        constexpr int side = 1300;
        std::vector<float> xyz, intensity;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {
                xyz.insert(xyz.end(), {-5.f + 10.f * x / (side - 1), -5.f + 10.f * y / (side - 1), 0.f});
                intensity.push_back(float(x));
            }
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = std::move(xyz);
        cloud.scalarFields.push_back(PointFieldSamples{"Intensity", std::move(intensity), {}});
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 91);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        QVERIFY(core.setCamera(makeCamera()));
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        bool ok = false;
        static_cast<void>(fixture.render(core, logicalSize, true, ok));
        QVERIFY(ok && core.uploading());
        settings.scalarSource = ScalarFieldSource::Intensity;
        applyColors(core, settings);
        QImage image;
        for (int frame = 0; frame < 4 && core.uploading(); ++frame) image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && !core.uploading());
        QCOMPARE(core.geometryUploads(), std::size_t{1});
        QVERIFY(qBlue(image.pixel(55, 100)) > 200 && qRed(image.pixel(55, 100)) < 20);
        QVERIFY(qRed(image.pixel(145, 100)) > 200 && qBlue(image.pixel(145, 100)) < 20);
        // The device is new: everything uploads again, the scalars too.
        core.resetGraphics();
        for (int frame = 0; frame < 4; ++frame) image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok && !core.uploading());
        QVERIFY(qRed(image.pixel(145, 100)) > 200 && qBlue(image.pixel(145, 100)) < 20);
    }

    void auxiliaryDoubleScalarsKeepNearbyValues()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        const std::array<double, 3> base{1000000.0, 1000000.0005, 1000000.001};
        const std::array<double, 3> shifted{1000000.00025, 1000000.0005, 1000000.00075};
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarField = "Signal";
        for (int kind = 0; kind < 4; ++kind) {
            const bool surface = kind == 0 || kind == 2;
            const auto show = [&](const ge::rhi::DrawCore&, const QImage& image, const std::array<double, 3>& normalized) {
                for (int column = 0; column < 3; ++column) {
                    QString detail;
                    const bool ok = showsColor(image, column, surface,
                        expectedRainbowBytes(normalized[static_cast<std::size_t>(column)]), &detail);
                    if (!ok) return detail;
                }
                return QString();
            };
            // Automatic range.
            {
                auto payload = makeTypedScalarPayload<double>(kind, base, "Signal", 201);
                QVERIFY(payload);
                ge::rhi::DrawCore core;
                QVERIFY(core.setCamera(makeCamera()));
                settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
                applyColors(core, settings);
                core.setPayload(std::move(*payload));
                bool ok = false;
                const QImage image = fixture.render(core, logicalSize, true, ok);
                QVERIFY(ok);
                const QString failure = show(core, image, {0.0, 0.5, 1.0});
                QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("kind %1 auto: %2").arg(kind).arg(failure)));
            }
            // Fixed range.
            {
                auto payload = makeTypedScalarPayload<double>(kind, base, "Signal", 202);
                QVERIFY(payload);
                ge::rhi::DrawCore core;
                QVERIFY(core.setCamera(makeCamera()));
                settings.scalarRangeMode = ScalarRangeMode::Fixed;
                settings.rainbowRanges.at(RainbowRangeKey::Scalar) = {1000000.0, 1000000.001};
                applyColors(core, settings);
                core.setPayload(std::move(*payload));
                bool ok = false;
                const QImage image = fixture.render(core, logicalSize, true, ok);
                QVERIFY(ok);
                const QString failure = show(core, image, {0.0, 0.5, 1.0});
                QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("kind %1 fixed: %2").arg(kind).arg(failure)));
            }
            // FirstFrame pins the first range and applies it to the next frame.
            {
                auto first = makeTypedScalarPayload<double>(kind, base, "Signal", 203);
                auto second = makeTypedScalarPayload<double>(kind, shifted, "Signal", 204);
                QVERIFY(first && second);
                ge::rhi::DrawCore core;
                QVERIFY(core.setCamera(makeCamera()));
                settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
                applyColors(core, settings);
                core.setPayload(std::move(*first));
                bool ok = false;
                static_cast<void>(fixture.render(core, logicalSize, true, ok));
                QVERIFY(ok);
                core.setPayload(std::move(*second));
                const QImage image = fixture.render(core, logicalSize, true, ok);
                QVERIFY(ok);
                const QString failure = show(core, image, {0.25, 0.5, 0.75});
                QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("kind %1 first: %2").arg(kind).arg(failure)));
            }
        }
    }

    void exactWideIntegerScalarsKeepDistinctColors()
    {
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        constexpr std::uint64_t largest = (std::numeric_limits<std::uint64_t>::max)();
        const std::array<std::uint64_t, 3> base{largest - 2U, largest - 1U, largest};
        const std::array<std::uint64_t, 3> shifted{largest - 3U, largest - 2U, largest - 1U};
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Scalar;
        settings.scalarField = "Counts";
        for (int kind = 0; kind < 4; ++kind) {
            const bool surface = kind == 0 || kind == 2;
            auto payload = makeTypedScalarPayload<std::uint64_t>(kind, base, "Counts", 205);
            QVERIFY(payload);
            ge::rhi::DrawCore core;
            QVERIFY(core.setCamera(makeCamera()));
            settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
            applyColors(core, settings);
            core.setPayload(std::move(*payload));
            bool ok = false;
            const QImage image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            const std::array<double, 3> normalized{0.0, 0.5, 1.0};
            for (int column = 0; column < 3; ++column) {
                QString detail;
                QVERIFY2(showsColor(image, column, surface,
                    expectedRainbowBytes(normalized[static_cast<std::size_t>(column)]), &detail),
                    qPrintable(QStringLiteral("kind %1 auto column %2: %3").arg(kind).arg(column).arg(detail)));
            }
        }
        // FirstFrame also keeps the exact integer limits of the pinned range.
        for (const int kind : {0, 1}) {
            auto first = makeTypedScalarPayload<std::uint64_t>(kind, base, "Counts", 206);
            auto second = makeTypedScalarPayload<std::uint64_t>(kind, shifted, "Counts", 207);
            QVERIFY(first && second);
            ge::rhi::DrawCore core;
            QVERIFY(core.setCamera(makeCamera()));
            settings.scalarRangeMode = ScalarRangeMode::FirstFrame;
            applyColors(core, settings);
            core.setPayload(std::move(*first));
            bool ok = false;
            static_cast<void>(fixture.render(core, logicalSize, true, ok));
            QVERIFY(ok);
            core.setPayload(std::move(*second));
            const QImage image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            // largest-3 is below the pinned minimum, largest-2 is its
            // minimum, and largest-1 is halfway to largest.
            const std::array<double, 3> normalized{0.0, 0.0, 0.5};
            for (int column = 0; column < 3; ++column) {
                QString detail;
                QVERIFY2(showsColor(image, column, kind == 0,
                    expectedRainbowBytes(normalized[static_cast<std::size_t>(column)]), &detail),
                    qPrintable(QStringLiteral("kind %1 first column %2: %3").arg(kind).arg(column).arg(detail)));
            }
        }
    }

    void fixedAndPinnedLargeRangesKeepDoublePrecision_data()
    {
        QTest::addColumn<bool>("scalarField");
        QTest::addColumn<int>("rangeMode"); // 0 Fixed, 1 FirstFrame
        QTest::addColumn<double>("minimum");
        QTest::addColumn<double>("maximum");
        QTest::addColumn<double>("firstValue");
        QTest::addColumn<double>("secondValue");
        for (const bool scalar : {false, true}) {
            const QByteArray kind = scalar ? QByteArray("intensity") : QByteArray("height");
            QTest::newRow(qPrintable(kind + " fixed close"))
                << scalar << 0 << 999.99998 << 1000.00002 << 1000.0 << 1000.0;
            QTest::newRow(qPrintable(kind + " fixed exact"))
                << scalar << 0 << 1000.0 << 1001.0 << 1000.625 << 1000.625;
            QTest::newRow(qPrintable(kind + " fixed shifted"))
                << scalar << 0 << 1000.00001 << 1001.00001 << 1000.625 << 1000.625;
            QTest::newRow(qPrintable(kind + " fixed large offset"))
                << scalar << 0 << 20000001.0 << 20000021.0 << 20000002.0 << 20000002.0;
            QTest::newRow(qPrintable(kind + " first frame large offset"))
                << scalar << 1 << 20000000.0 << 20000001.0 << 20000000.0 << 20000002.0;
            QTest::newRow(qPrintable(kind + " fixed zero span"))
                << scalar << 0 << 2.0 << 2.0 << 2.5 << 2.5;
        }
    }

    void fixedAndPinnedLargeRangesKeepDoublePrecision()
    {
        QFETCH(bool, scalarField);
        QFETCH(int, rangeMode);
        QFETCH(double, minimum);
        QFETCH(double, maximum);
        QFETCH(double, firstValue);
        QFETCH(double, secondValue);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = scalarField ? ScalarFieldSource::Intensity : ScalarFieldSource::Height;
        settings.scalarRangeMode = rangeMode == 0 ? ScalarRangeMode::Fixed : ScalarRangeMode::FirstFrame;
        const auto key = scalarField ? RainbowRangeKey::Intensity : RainbowRangeKey::Height;
        settings.rainbowRanges.at(key) = RainbowRange{minimum, maximum};

        ge::rhi::DrawCore core;
        applyColors(core, settings);
        const auto shoot = [&](float value, const QColor& expectedColor) {
            core.setPayload(colorPointPayload(scalarField, value, 101));
            GraphicsCameraState camera = makeCamera(false, 5.0);
            if (!scalarField) {
                camera.position = {0.0, 0.0, double(value) + 30.0};
                camera.focalPoint = {0.0, 0.0, double(value)};
            }
            camera.clippingRange = {.1, 200.0};
            QVERIFY(core.setCamera(camera));
            bool ok = false;
            const auto image = fixture.render(core, logicalSize, true, ok);
            QVERIFY(ok);
            const QColor actual(image.pixel(100, 100));
            const QColor expected(expectedColor);
            QVERIFY2(colorNear(actual, expected),
                     qPrintable(QStringLiteral("value %1 in [%2,%3] gave %4 expected %5")
                                    .arg(double(value)).arg(minimum).arg(maximum)
                                    .arg(actual.name(), expected.name())));
        };

        if (rangeMode == 0) {
            shoot(float(firstValue), expectedRainbowColor(firstValue, minimum, maximum));
            // The same value inside a zero-span range is one unit wide at its minimum.
            if (maximum > minimum || firstValue == minimum)
                shoot(float(secondValue), expectedRainbowColor(secondValue, minimum, maximum));
        } else {
            shoot(float(firstValue), expectedRainbowColor(firstValue, firstValue, firstValue));
            const double pinnedExtent = 1.0;
            const double normalized = std::clamp((secondValue - firstValue) / pinnedExtent, 0.0, 1.0);
            const auto rgb = sampleRainbow(normalized);
            shoot(float(secondValue), QColor::fromRgbF(float(rgb[0]), float(rgb[1]), float(rgb[2])));
        }
    }

    void fixedHeightRangeIgnoresUnrelatedRenderOrigin_data()
    {
        QTest::addColumn<double>("minimum");
        QTest::addColumn<double>("maximum");
        QTest::addColumn<double>("value");
        QTest::newRow("close") << 999.99998 << 1000.00002 << 1000.0;
        QTest::newRow("shifted") << 1000.00001 << 1001.00001 << 1000.625;
        QTest::newRow("large offset") << 20000001.0 << 20000021.0 << 20000002.0;
    }

    void fixedHeightRangeIgnoresUnrelatedRenderOrigin()
    {
        QFETCH(double, minimum);
        QFETCH(double, maximum);
        QFETCH(double, value);
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);
        CloudSamples cloud;
        cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = {-3.f, 0.f, 0.f, 0.f, 0.f, float(value)};
        auto payload = ge::rhi::makeDrawPayload(publishedPoints(cloud), 105);
        QVERIFY(payload);
        ge::rhi::DrawCore core;
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Height;
        settings.scalarRangeMode = ScalarRangeMode::Fixed;
        settings.rainbowRanges.height = RainbowRange{minimum, maximum};
        applyColors(core, settings);
        core.setPayload(std::move(*payload));
        GraphicsCameraState camera = makeCamera(false, 5.0);
        camera.position = {0.0, 0.0, value + 30.0};
        camera.focalPoint = {0.0, 0.0, value};
        camera.clippingRange = {.1, 200.0};
        QVERIFY(core.setCamera(camera));
        bool ok = false;
        const auto image = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        const QColor actual(image.pixel(100, 100));
        const QColor expected = expectedRainbowColor(value, minimum, maximum);
        QVERIFY2(colorNear(actual, expected),
                 qPrintable(QStringLiteral("value %1 in [%2,%3] with origin 0 gave %4 expected %5")
                                .arg(value).arg(minimum).arg(maximum).arg(actual.name(), expected.name())));
    }

    void maskedAuxiliarySamplesDoNotWidenColorRange_data()
    {
        QTest::addColumn<bool>("surface");
        QTest::addColumn<bool>("confidence");
        QTest::newRow("surface intensity mask") << true << false;
        QTest::newRow("surface confidence mask") << true << true;
        QTest::newRow("cloud intensity mask") << false << false;
        QTest::newRow("cloud confidence mask") << false << true;
    }

    void maskedAuxiliarySamplesDoNotWidenColorRange()
    {
        QFETCH(bool, surface);
        QFETCH(bool, confidence);
        RangeSamples range;
        range.width = range.height = 3;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = range.yScale = 1.0;
        range.xOffset = range.yOffset = -1.0;
        range.zValues.assign(9, 1.0f);
        range.validMask.assign(9, 1U);
        range.intensityValues.assign(9, 10.0f);
        range.confidenceValues.assign(9, 0.5f);
        range.intensityValues[4] = 1000.0f;
        range.confidenceValues[2] = 99.0f;
        range.intensityValidMask.assign(9, 1U);
        range.confidenceValidMask.assign(9, 1U);
        range.intensityValidMask[4] = 0U;
        range.confidenceValidMask[2] = 0U;
        const GraphicsRangeHandle handle = publishedRange(range);
        QVERIFY(handle.isValid());

        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarRangeMode = ScalarRangeMode::FrameAuto;
        settings.scalarSource = confidence ? ScalarFieldSource::Confidence : ScalarFieldSource::Intensity;
        std::optional<ge::rhi::DrawPayload> payload;
        if (surface) {
            const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
            QVERIFY(prepared);
            payload = ge::rhi::makeDrawPayload(*prepared, handle, 102);
        } else {
            const auto rows = GraphicsRangeGeometry::detail::buildPointRowStarts(handle, nullptr);
            QVERIFY(rows);
            payload = ge::rhi::makeDrawPayload(
                ge::rhi::OrganizedSource{handle, *rows, 102, {}, {}});
        }
        QVERIFY(payload);
        QCOMPARE(payload->vertices.size(), std::size_t{9});
        QVERIFY(ge::rhi::selectScalars(*payload, settings));
        QVERIFY(payload->scalars && payload->scalars->originalRange.hasRange);
        const double expected = confidence ? 0.5 : 10.0;
        QCOMPARE(payload->scalars->originalRange.minimum, expected);
        QCOMPARE(payload->scalars->originalRange.maximum, expected);
        const std::size_t maskedPoint = confidence ? 2 : 4;
        QVERIFY(payload->scalars->values[maskedPoint] > 3.0e38f);
        QVERIFY(std::all_of(payload->vertices.begin(), payload->vertices.end(),
                            [](const ge::rhi::Vertex& vertex) { return vertex.color[3] != 0; }));
        // The masked sample keeps its valid geometry and the source remains untouched.
        QCOMPARE(range.intensityValues[4], 1000.0f);
        QCOMPARE(range.confidenceValues[2], 99.0f);
    }

    void scalarImageExactValuesThroughDrawAndPick_data()
    {
        QTest::addColumn<quint32>("formatIndex");
        QTest::addColumn<bool>("fromOriginal");
        QTest::newRow("Mono16") << quint32(GraphicsPixelFormat::Mono16) << false;
        QTest::newRow("Mono32 unsigned") << quint32(GraphicsPixelFormat::Mono32) << false;
        QTest::newRow("Mono32 signed") << quint32(GraphicsPixelFormat::Data32s) << false;
        QTest::newRow("Mono32 float") << quint32(GraphicsPixelFormat::Mono32f) << false;
        QTest::newRow("PFNC-Mono32-unsigned-original") << quint32(GraphicsPixelFormat::Mono32) << true;
        QTest::newRow("PFNC-Mono32f-original") << quint32(GraphicsPixelFormat::Mono32f) << true;
        QTest::newRow("Data64 float") << quint32(GraphicsPixelFormat::Data64f) << false;
    }

    void scalarImageExactValuesThroughDrawAndPick()
    {
        QFETCH(quint32, formatIndex);
        QFETCH(bool, fromOriginal);
        const auto format = static_cast<GraphicsPixelFormat>(formatIndex);
        constexpr int width = 4, height = 3;
        std::vector<double> expected;
        expected.reserve(width * height);
        if (format == GraphicsPixelFormat::Mono16) {
            for (int i = 0; i < width * height; ++i) expected.push_back(65535.0 - i);
        } else if (format == GraphicsPixelFormat::Mono32) {
            for (int i = 0; i < width * height; ++i) expected.push_back(4294967295.0 - i);
        } else if (format == GraphicsPixelFormat::Data32s) {
            for (int i = 0; i < width * height; ++i) expected.push_back(-2147483648.0 + i);
        } else if (format == GraphicsPixelFormat::Data64f) {
            // Every other number is the same as float.
            for (int i = 0; i < width * height; ++i) expected.push_back(16777216.0 + i);
        } else if (fromOriginal) {
            // Ordinary finite Float32 neighbors differ by one representable
            // code near 1.0, although both compact labels may read as 1.
            expected = {1.0, 1.0 + 1.0 / 8388608.0, 2.0, 3.0,
                        3.5, 4.0, 5.0, 6.0,
                        -7.0, 8.0, 9.0, 10.0};
        } else {
            expected = {-2.5, 1.0, 2.0, std::numeric_limits<double>::quiet_NaN(),
                        3.5, 4.0, 5.0, 6.0,
                        -7.0, 8.0, 9.0, std::numeric_limits<double>::infinity()};
        }
        OffscreenTarget fixture;
        QString why;
        GE_REQUIRE_OFFSCREEN_DEVICE(fixture.create(logicalSize, why), why);

        const int bytes = format == GraphicsPixelFormat::Mono16 ? 2 : format == GraphicsPixelFormat::Data64f ? 8 : 4;
        const int stride = width * bytes + 4;
        std::vector<std::uint8_t> storage(std::size_t(stride) * height, 0xEE);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const double value = expected[std::size_t(y) * width + x];
                auto* target = storage.data() + std::size_t(y) * stride + std::size_t(x) * bytes;
                const int index = y * width + x;
                if (format == GraphicsPixelFormat::Mono16) {
                    const auto bits = static_cast<std::uint16_t>(value);
                    std::memcpy(target, &bits, sizeof(bits));
                } else if (format == GraphicsPixelFormat::Mono32) {
                    const auto bits = static_cast<std::uint32_t>(value);
                    std::memcpy(target, &bits, sizeof(bits));
                } else if (format == GraphicsPixelFormat::Data32s) {
                    const auto bits = static_cast<std::int32_t>(value);
                    std::memcpy(target, &bits, sizeof(bits));
                } else if (format == GraphicsPixelFormat::Data64f) {
                    std::memcpy(target, &value, sizeof(value));
                } else {
                    const auto bits = static_cast<float>(format == GraphicsPixelFormat::Mono32f
                        && std::isnan(value) ? std::numeric_limits<double>::quiet_NaN() : value);
                    if (!fromOriginal && index == 11) {
                        const float infinity = std::numeric_limits<float>::infinity();
                        std::memcpy(target, &infinity, sizeof(infinity));
                    } else {
                        std::memcpy(target, &bits, sizeof(bits));
                    }
                }
            }
        GraphicsImageHandle image;
        if (fromOriginal) {
            // Use the public Builder path of a producer whose device describes the original samples.
            GraphicsFrameBuilder originalBuilder;
            auto* reserved = originalBuilder.reserve(storage.size());
            QVERIFY(reserved);
            std::memcpy(reserved, storage.data(), storage.size());
            const auto code = format == GraphicsPixelFormat::Mono32 ? 0x01200111U : 0x0120012FU;
            const auto layout = GraphicsStandardWideMonoSourceFixture::layout(code, width, height, stride);
            originalBuilder.addImage("view", originalBuilder.addSourceComponent("original", layout, {{reserved, storage.size()}}));
            const auto published = originalBuilder.publish();
            QVERIFY(published);
            image = imageHandle(published.value());
            QCOMPARE(imageBytes(image).data(), static_cast<const std::uint8_t*>(reserved));
            QCOMPARE(imageFormat(image), format);
        } else {
            image = publishedImage({width, height, format, std::move(storage), stride});
        }
        QVERIFY(image);
        auto payload = ge::rhi::makeScalarImagePayload(image, 103);
        QVERIFY(payload);

        ge::rhi::DrawCore core;
        core.setPayload(std::move(*payload));
        SurfaceRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        core.setSurfaceOptions(options);
        const double originZ = expected.front();
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 3.0;
        camera.position = {1.5, 1.0, originZ + 30.0};
        camera.focalPoint = {1.5, 1.0, originZ};
        camera.viewUp = {0, 1, 0};
        camera.clippingRange = {.1, 200.0};
        QVERIFY(core.setCamera(camera));
        bool ok = false;
        const auto rendered = fixture.render(core, logicalSize, true, ok);
        QVERIFY(ok);
        QVERIFY(countColors(rendered, QRect(40, 55, 120, 90)).nonClear > 2000);
        const auto leftPixel = QColor(rendered.pixel(50, 100));
        const auto rightPixel = QColor(rendered.pixel(150, 100));
        QVERIFY2(leftPixel != rightPixel,
                 qPrintable(QStringLiteral("left %1 right %2").arg(leftPixel.name(), rightPixel.name())));

        // Screen x = 100 + (worldX - 1.5) * 100 / 3, y = 100 - (worldY - 1) * 100 / 3.
        const auto inspectWorld = [&](double worldX, double worldY) {
            const QPointF point(100.0 + (worldX - 1.5) * 100.0 / 3.0,
                                100.0 - (worldY - 1.0) * 100.0 / 3.0);
            return core.inspect(point, logicalSize);
        };
        for (const auto& [column, row] : std::array<std::pair<int, int>, 6>{
                 {{0, 1}, {1, 0}, {0, 0}, {1, 2}}}) {
            const double value = expected[std::size_t(row) * width + column];
            if (!std::isfinite(value)) continue;
            const double towardX = column + 1 < width ? 0.08 : -0.08;
            const double towardY = row + 1 < height ? 0.08 : -0.08;
            const auto pick = inspectWorld(column + towardX, row + towardY);
            QVERIFY2(pick.has_value(), qPrintable(QStringLiteral("no pick at %1,%2").arg(column).arg(row)));
            const auto* pixel = std::get_if<ge::rhi::PickedScalarImagePixel>(&*pick);
            QVERIFY(pixel);
            QCOMPARE(pixel->pixel.x, column);
            QCOMPARE(pixel->pixel.y, row);
            QCOMPARE(pixel->pixel.value, value);
            const bool isFloat = format == GraphicsPixelFormat::Mono32f || format == GraphicsPixelFormat::Data64f;
            QCOMPARE(graphics::storedValueText(pixel->sample), !isFloat ? QString::number(qint64(value))
                : QString::number(value, 'g', format == GraphicsPixelFormat::Data64f ? QLocale::FloatingPointShortest : 9));
        }
        // A non-finite sample is a hole, not a rounded scalar.
        if (format == GraphicsPixelFormat::Mono32f && !fromOriginal) {
            QVERIFY(!inspectWorld(3.0, 0.0).has_value());
            QVERIFY(!inspectWorld(3.0, 2.0).has_value());
        }
    }

    void imageWithoutScalarSurfaceIsRefusedWithItsStatus()
    {
        struct Case {
            GraphicsPixelFormat format;
            int width, height, stride;
            std::size_t bytes;
            bool published, scalarGrid;
        };
        // A stride shorter than a row, only one row with samples, and no scalar.
        const std::array<Case, 4> cases{{
            {GraphicsPixelFormat::Mono16, 3, 2, 4, 8, false, false},
            {GraphicsPixelFormat::Mono32, 2, 2, 8, 8, true, true},
            {GraphicsPixelFormat::Data32s, 2, 2, 8, 8, true, true},
            {GraphicsPixelFormat::RGB8, 2, 2, 6, 12, true, false},
        }};
        for (const auto& item : cases) {
            const auto image = publishedImage(
                {item.width, item.height, item.format, std::vector<std::uint8_t>(item.bytes, 17), item.stride});
            QCOMPARE(image.isValid(), item.published);
            QCOMPARE(graphicsImageCanFormSurface(image), item.scalarGrid);
            QVERIFY(!ge::rhi::makeScalarImagePayload(image, 104));
            const auto holder = packDirectDraw(image, {}, nullptr);
            QVERIFY(holder && !holder->isDrawable());
            View3DBackend backend;
            backend.setScalarImagePayload(QSize(item.width, item.height), holder, 1);
            QCOMPARE(backend.statusSummary(), QStringLiteral("No 3D frame"));
        }
        // The rows that arrived still form a surface.
        const auto shortened = ge::rhi::makeScalarImagePayload(
            publishedImage({2, 3, GraphicsPixelFormat::Mono32, std::vector<std::uint8_t>(16, 17), 8}), 104);
        QVERIFY(shortened);
        QCOMPARE(shortened->vertices.size(), std::size_t(4));
        QCOMPARE(shortened->indices.size(), std::size_t(6));
    }

    void rangeSurfaceTopologyMatchesSerialOracle_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<bool>("withMask");
        QTest::addColumn<bool>("explicitXY");
        QTest::newRow("below parallel threshold") << 255 << 255 << true << false;
        QTest::newRow("at parallel threshold") << 256 << 256 << true << false;
        QTest::newRow("above parallel threshold") << 257 << 256 << true << false;
        QTest::newRow("above finite holes") << 257 << 256 << false << false;
        QTest::newRow("above explicit holes") << 257 << 256 << true << true;
    }

    void rangeSurfaceTopologyMatchesSerialOracle()
    {
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(bool, withMask);
        QFETCH(bool, explicitXY);
        const std::size_t count = std::size_t(width) * std::size_t(height);
        RangeSamples frame;
        frame.width = width;
        frame.height = height;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = explicitXY ? RangeFrameXYCoordinateMode::ExplicitXY
                                            : RangeFrameXYCoordinateMode::UniformPhysical;
        frame.xScale = 0.5;
        frame.yScale = 0.75;
        frame.xOffset = -20.0;
        frame.yOffset = 12.0;
        frame.z.scale = 2.0;
        frame.z.offset = -500.0;
        std::vector<float> zValues(count);
        for (std::size_t index = 0; index < count; ++index)
            zValues[index] = float(index % 97U) * 0.25f;
        if (withMask) {
            std::vector<std::uint8_t> mask(count, 1U);
            for (std::size_t index = 0; index < count; ++index) {
                if ((index * 2654435761U) % 17U == 0U || (index * 40503U) % 29U == 0U)
                    zValues[index] = std::numeric_limits<float>::quiet_NaN();
                if ((index * 2246822519U) % 19U == 0U) mask[index] = 0U;
            }
            frame.validMask = std::move(mask);
        } else {
            for (std::size_t index = 0; index < count; ++index)
                if ((index * 2654435761U) % 13U == 0U)
                    zValues[index] = std::numeric_limits<float>::quiet_NaN();
        }
        if (explicitXY) {
            std::vector<float> x(count), y(count);
            for (std::size_t index = 0; index < count; ++index) {
                const int column = int(index % std::size_t(width));
                const int row = int(index / std::size_t(width));
                x[index] = float(frame.xOffset + column * frame.xScale + row * 0.125);
                y[index] = float(frame.yOffset + row * frame.yScale - column * 0.0625);
                if ((index * 3266489917U) % 23U == 0U) y[index] = std::numeric_limits<float>::quiet_NaN();
            }
            frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            frame.xValues = std::move(x);
            frame.yValues = std::move(y);
        }
        frame.zValues = std::move(zValues);
        std::vector<float> intensity(count), confidence(count);
        std::vector<std::uint8_t> intensityMask(count, 1U), confidenceMask(count, 1U);
        for (std::size_t index = 0; index < count; ++index) {
            intensity[index] = float(index % 31U) * 2.5f;
            confidence[index] = float(index % 11U) * 0.125f;
            if ((index * 668265263U) % 31U == 0U) intensityMask[index] = 0U;
            if ((index * 374761393U) % 37U == 0U) confidenceMask[index] = 0U;
        }
        frame.intensityValues = std::move(intensity);
        frame.confidenceValues = std::move(confidence);
        frame.intensityValidMask = std::move(intensityMask);
        frame.confidenceValidMask = std::move(confidenceMask);
        const auto handle = publishedRange(frame);
        QVERIFY(handle.isValid());

        using Surface = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
        const auto oracle = [](const RangeSamples& source, const GraphicsRangeHandle& sourceHandle, Surface& output) {
            const GraphicsRangeReader reader(sourceHandle);
            const auto samples = std::size_t(source.width) * std::size_t(source.height);
            std::vector<std::int64_t> ids(samples, -1);
            std::vector<std::size_t> validIndices;
            std::vector<float> xyz, heights, intensities, confidences;
            for (int y = 0; y < source.height; ++y)
                for (int x = 0; x < source.width; ++x) {
                    const auto index = std::size_t(y) * source.width + x;
                    const auto position = reader.position(x, y);
                    if (!position) continue;
                    ids[index] = static_cast<std::int64_t>(validIndices.size());
                    validIndices.push_back(index);
                    const float height = static_cast<float>(position.height);
                    xyz.insert(xyz.end(), {static_cast<float>(position.x), static_cast<float>(position.y), height});
                    heights.push_back(height);
                    const auto intensityValue = reader.field(RangeFrameChannel::Intensity).physical(x, y);
                    intensities.push_back(intensityValue ? static_cast<float>(*intensityValue)
                                                         : std::numeric_limits<float>::quiet_NaN());
                    const auto confidenceValue = reader.field(RangeFrameChannel::Confidence).physical(x, y);
                    confidences.push_back(confidenceValue ? static_cast<float>(*confidenceValue)
                                                           : std::numeric_limits<float>::quiet_NaN());
                }
            std::vector<std::int32_t> connectivity;
            for (int y = 0; y + 1 < source.height; ++y)
                for (int x = 0; x + 1 < source.width; ++x) {
                    const auto index = std::size_t(y) * source.width + x;
                    const auto a = ids[index], b = ids[index + 1], c = ids[index + source.width],
                               d = ids[index + source.width + 1];
                    if (a >= 0 && b >= 0 && d >= 0)
                        connectivity.insert(connectivity.end(), {std::int32_t(a), std::int32_t(b), std::int32_t(d)});
                    if (a >= 0 && d >= 0 && c >= 0)
                        connectivity.insert(connectivity.end(), {std::int32_t(a), std::int32_t(d), std::int32_t(c)});
                }
            std::vector<std::int32_t> offsets;
            offsets.reserve(connectivity.size() / 3U + 1U);
            for (std::size_t triangle = 0; triangle < connectivity.size() / 3U; ++triangle)
                offsets.push_back(std::int32_t(triangle * 3U));
            offsets.push_back(std::int32_t(connectivity.size()));
            QCOMPARE(output.topology->width, source.width);
            QCOMPARE(output.topology->height, source.height);
            QCOMPARE(output.topology->explicitCoordinates, !source.xValues.empty());
            QCOMPARE(output.topology->validIndices, validIndices);
            QCOMPARE(output.topology->pointIds, ids);
            QCOMPARE(output.xyz, xyz);
            QCOMPARE(output.heights, heights);
            QVERIFY(sameFloats(output.intensity, intensities));
            QVERIFY(sameFloats(output.confidence, confidences));
            const auto* cells = std::get_if<Surface::Topology::Cells<Surface::Topology::Narrow>>(
                &output.topology->cells);
            QVERIFY(cells);
            QCOMPARE(cells->offsets, offsets);
            QCOMPARE(cells->connectivity, connectivity);
            const auto rangeOf = [](const std::vector<float>& values) {
                double low = std::numeric_limits<double>::infinity(), high = -low;
                bool found = false;
                for (const float value : values) {
                    if (!std::isfinite(value)) continue;
                    low = found ? std::min(low, double(value)) : double(value);
                    high = found ? std::max(high, double(value)) : double(value);
                    found = true;
                }
                return std::array<double, 2>{low, high};
            };
            const auto expectedHeight = rangeOf(heights);
            QCOMPARE(output.heightRange.minimum, expectedHeight[0]);
            QCOMPARE(output.heightRange.maximum, expectedHeight[1]);
            const auto expectedIntensity = rangeOf(intensities);
            QCOMPARE(output.intensityRange.minimum, expectedIntensity[0]);
            QCOMPARE(output.intensityRange.maximum, expectedIntensity[1]);
            const auto expectedConfidence = rangeOf(confidences);
            QCOMPARE(output.confidenceRange.minimum, expectedConfidence[0]);
            QCOMPARE(output.confidenceRange.maximum, expectedConfidence[1]);
        };

        auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handle);
        QVERIFY(prepared && prepared->topology);
        oracle(frame, handle, *prepared);

        // Changing finite heights reuses the topology while coordinates match the oracle.
        std::vector<float> changedZ(frame.zValues.begin(), frame.zValues.end());
        for (float& value : changedZ) {
            if (std::isfinite(value)) value += 3.5f;
        }
        frame.zValues = std::move(changedZ);
        const auto changedHandle = publishedRange(frame);
        const auto previousTopology = prepared->topology;
        auto updated = GraphicsRangeGeometry::detail::prepareRangeSurface(changedHandle, previousTopology);
        QVERIFY(updated && updated->topology == previousTopology);
        oracle(frame, changedHandle, *updated);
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
        // Two neighboring Float32 values stay distinct down to the sixth decimal.
        QCOMPARE(text(100. + std::ldexp(1., -16), Unit::Millimeter), QStringLiteral("100.000015"));
    }

};

int main(int argc, char** argv)
{
    qputenv("QT_RHI_LEAK_CHECK", "1");
#if defined(GE_OFFSCREEN_VULKAN)
    // The offscreen platform of Qt cannot create a Vulkan instance. Use the X11 display when there is
    // one. The test opens no window on it.
    if (qgetenv("QT_QPA_PLATFORM") == "offscreen" && !qEnvironmentVariableIsEmpty("DISPLAY"))
        qputenv("QT_QPA_PLATFORM", "xcb");
#endif
    QApplication app(argc, argv);
    GraphicsRhiDrawCoreTests test;
    return QTest::qExec(&test, argc, argv);
}
#include "GraphicsRhiDrawCoreTests.moc"
