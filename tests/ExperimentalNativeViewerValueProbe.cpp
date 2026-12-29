#include "QtTestHangLimit.h"
#include "data/GraphicsResourceHandle.h"
#include "data/GraphicsRangeReader.h"
#include "GraphicsRangeFixture.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsFileDialog.h"
#include "graphics/rhi/RhiViewerWidget.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "engine/GraphicsDiagnosticBuffers.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/io/GraphicsSceneFileLoader.h"
#include "engine/GraphicsImageWriter.h"
#include "engine/GraphicsViewer.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineF>
#include <QImageReader>
#include <QMenu>
#include <QTabBar>
#include <QTemporaryDir>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <QUuid>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QRhiWidget>
#include <QtTest/QtTest>
#include <QScopeGuard>

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <tuple>
#include <vector>

#ifdef Q_OS_WIN
void saveStacksOnStall(); // tests/StallStacks.cpp
#endif

namespace
{
// The test log uses the local 8-bit encoding; a byte array prints a micro sign as ASCII escapes.
QByteArray logged(const QString& text) { return text.toUtf8(); }

std::string nextRangeSourceId(GraphicsFrameAssembler& builder)
{
    return "graphics.test.range." + std::to_string(builder.content().sourceComponents.size());
}

double loadedRangeValue(const GraphicsFrame& frame, const RangeFrame& range, const int column, const int row)
{
    const GraphicsRangeHandle handle(frame, frame.ranges().front());
    (void)range;
    return GraphicsRangeReader(handle).value(RangeFrameChannel::Range, column, row, handle->lengthUnit).value_or(0.0);
}

QObject* viewer3DBackend(const GraphicsViewer& viewer)
{
    for (auto* child : viewer.findChildren<QObject*>())
        if (child->inherits("View3DBackend")) return child;
    return nullptr;
}

int paintedSamples(const QImage& image)
{
    if (image.isNull()) return 0;
    const auto background = image.pixel(1,1);
    int count = 0;
    for (int y = 3; y + 3 < image.height(); y += 4)
        for (int x = 3; x + 3 < image.width(); x += 4)
            count += image.pixel(x,y) != background;
    return count;
}

// The selected-point core is magenta, not an intensity colormap value in
// these fixtures. Measure its actual rendered pixels, not a visibility flag.
std::optional<QPointF> markerCenter(const QImage& image, QSize logicalSize)
{
    if (image.isNull()) return std::nullopt;
    QRect bounds;
    for (int y=0; y<image.height(); ++y)
        for (int x=0; x<image.width(); ++x) {
            const auto pixel=image.pixel(x,y);
            if (qRed(pixel)>220 && qGreen(pixel)<55 && qBlue(pixel)>150)
                bounds |= QRect(x,y,1,1);
        }
    if (bounds.width()<3 || bounds.height()<3 || bounds.width()>24 || bounds.height()>24)
        return std::nullopt;
    return QPointF((bounds.x()+bounds.width()*.5)*logicalSize.width()/image.width(),
                   (bounds.y()+bounds.height()*.5)*logicalSize.height()/image.height());
}

/** Projects one world point with the widget's public camera and screen projection. */
std::array<double, 2> projectedDisplayPoint(const ge::rhi::RhiViewerWidget& view,
                                            const double x, const double y, const double z)
{
    const auto camera = view.cameraState();
    if (!camera || view.width() <= 0 || view.height() <= 0) return {qQNaN(), qQNaN()};
    std::array<double, 3> direction{};
    for (int axis = 0; axis < 3; ++axis) direction[axis] = camera->focalPoint[axis] - camera->position[axis];
    const auto basis = GraphicsScreenProjection::cameraBasis(direction, camera->viewUp);
    if (!basis.valid) return {qQNaN(), qQNaN()};
    const std::array<double, 3> offset{x - camera->position[0], y - camera->position[1], z - camera->position[2]};
    const auto dot = [](const std::array<double, 3>& left, const std::array<double, 3>& right) {
        return left[0] * right[0] + left[1] * right[1] + left[2] * right[2];
    };
    const double aspect = double(view.width()) / double(view.height());
    double ndcX = 0.0, ndcY = 0.0;
    if (camera->parallelProjection) {
        ndcX = dot(offset, basis.right) / (camera->parallelScale * aspect);
        ndcY = dot(offset, basis.up) / camera->parallelScale;
    } else {
        const double length = std::sqrt(dot(direction, direction));
        if (!(length > 0.0)) return {qQNaN(), qQNaN()};
        std::array<double, 3> unit{};
        for (int axis = 0; axis < 3; ++axis) unit[axis] = direction[axis] / length;
        const double depth = dot(offset, unit);
        if (!(depth > 0.0)) return {qQNaN(), qQNaN()};
        const double halfAngleTan = std::tan(camera->viewAngle * 0.008726646259971648);
        ndcX = dot(offset, basis.right) / (depth * halfAngleTan * aspect);
        ndcY = dot(offset, basis.up) / (depth * halfAngleTan);
    }
    const auto matrix = GraphicsScreenProjection::normalizedDeviceMatrix(
        view.screenProjection(), view.width(), view.height());
    const double screenX = matrix[0] * ndcX + matrix[1] * ndcY;
    const double screenY = matrix[4] * ndcX + matrix[5] * ndcY;
    return {(screenX + 1.0) * view.width() * 0.5, (screenY + 1.0) * view.height() * 0.5};
}

double cameraDistance(const GraphicsCameraState& camera)
{
    return std::hypot(camera.position[0] - camera.focalPoint[0],
                      camera.position[1] - camera.focalPoint[1],
                      camera.position[2] - camera.focalPoint[2]);
}

std::array<double, 3> cameraDirection(const GraphicsCameraState& camera)
{
    std::array<double, 3> direction{};
    for (int axis = 0; axis < 3; ++axis) direction[axis] = camera.focalPoint[axis] - camera.position[axis];
    const double length = std::hypot(direction[0], direction[1], direction[2]);
    for (double& value : direction) value = length > 0.0 ? value / length : 0.0;
    return direction;
}

GraphicsFrame explicitRangeFrame(std::vector<float> xs, std::vector<float> ys, std::vector<float> zs)
{
    GraphicsFrameAssembler builder;
    RangeFrame range;
    range.width = 2;
    range.height = static_cast<int>(zs.size() / 2U);
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    auto x = builder.adopt(std::move(xs));
    auto y = builder.adopt(std::move(ys));
    auto z = builder.adopt(std::move(zs));
    if (!x || !y || !z) return {};
    GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 2, range.height);
    samples.add(x.value(), GraphicsChannelRole::CoordinateA, range.x.samples);
    samples.add(y.value(), GraphicsChannelRole::CoordinateB, range.y.samples);
    samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
    builder.addRange("primary", std::move(range));
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

GraphicsFrame scalarFrame(std::uint32_t first)
{
    // Keep real padding at the end of each row. Two adjacent source values
    // distinguish the binding even though absolute Float32 would merge them.
    const std::array<std::uint32_t,6> data{first, first-1, 0, first-2, first-3, 0};
    GraphicsImageWriterSource input;
    input.data = reinterpret_cast<const std::uint8_t*>(data.data());
    input.size = sizeof(data);
    input.width = input.height = 2;
    input.stride = 3 * sizeof(data[0]);
    input.pixelFormat = GraphicsImagePixelFormat::Mono32;
    GraphicsFrameAssembler builder;
    auto image = writeGraphicsImage(builder,input);
    if (!image.isValid()) return {};
    builder.addImage("primary",std::move(image));
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

GraphicsFrame rangeFrame(float depth, std::uint16_t raw, float intensity)
{
    (void)raw;
    GraphicsFrameAssembler builder;
    RangeFrame range;
    range.width = range.height = 3;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.z.scale = 2.0;
    range.z.offset = -1000.0;
    auto x = builder.adopt(std::vector<float>{-1000,0,1000,-1000,0,1000,-1000,0,1000});
    auto y = builder.adopt(std::vector<float>{-1000,-1000,-1000,0,0,0,1000,1000,1000});
    auto z = builder.adopt(std::vector<float>(9, depth));
    auto signal = builder.adopt(std::vector<float>{intensity,2,3,4,5,6,7,8,9});
    auto mask = builder.adopt(std::vector<std::uint8_t>{1,1,1,1,1,0,1,0,0});
    if (!x || !y || !z || !signal || !mask) return {};
    GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 3, 3);
    samples.add(x.value(), GraphicsChannelRole::CoordinateA, range.x.samples);
    samples.add(y.value(), GraphicsChannelRole::CoordinateB, range.y.samples);
    samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
    samples.add(signal.value(), GraphicsChannelRole::Intensity, range.intensity.samples);
    samples.add(mask.value(), GraphicsChannelRole::Validity, range.z.validity);
    builder.addRange("primary", std::move(range));
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

// A flat 3 x 3 grid, 2 mm wide, with one invalid corner sample (0, 2, 6 or 8).
// The position of the missing corner tells which frame the pixels show. The
// second Range is complete, so its tab never matches; it is there because the
// last attached tab cannot be detached.
GraphicsFrame cornerlessRangeFrame(std::size_t corner)
{
    GraphicsFrameAssembler builder;
    const auto addGrid = [&builder](const char* id, std::vector<std::uint8_t> valid) {
        RangeFrame range;
        range.width = range.height = 3;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        auto x = builder.adopt(std::vector<float>{-1,0,1,-1,0,1,-1,0,1});
        auto y = builder.adopt(std::vector<float>{-1,-1,-1,0,0,0,1,1,1});
        auto z = builder.adopt(std::vector<float>(9, 0.f));
        auto mask = builder.adopt(std::move(valid));
        if (!x || !y || !z || !mask) return false;
        GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 3, 3);
        samples.add(x.value(), GraphicsChannelRole::CoordinateA, range.x.samples);
        samples.add(y.value(), GraphicsChannelRole::CoordinateB, range.y.samples);
        samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
        samples.add(mask.value(), GraphicsChannelRole::Validity, range.z.validity);
        builder.addRange(id, std::move(range));
        return true;
    };
    std::vector<std::uint8_t> cornerless(9, 1);
    cornerless.at(corner) = 0;
    if (!addGrid("primary", std::move(cornerless)) || !addGrid("companion", std::vector<std::uint8_t>(9, 1)))
        return {};
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

enum class MeshFixture { Default, BackFacingFront, ReflectedGrid };

GraphicsFrame overlappingGeometry(bool mesh, bool second, MeshFixture fixture = MeshFixture::Default)
{
    GraphicsFrameAssembler builder;
    constexpr float x = 1000000.f, y = -2000000.f;
    const float front = second ? 5000.f : 4000.f;
    const std::array<std::uint8_t, 3> color = second ? std::array<std::uint8_t, 3>{35,56,187}
                                                     : std::array<std::uint8_t, 3>{201,30,10};
    if (mesh) {
        SurfaceMeshData surface;
        surface.coordinateUnit = GraphicsLengthUnit::Micrometer;
        auto xyz = builder.adopt(std::vector<float>{x,y,-1000,x+1000,y,-1000,x,y+1000,-1000,
                                                    x,y,front,x+1000,y,front,x,y+1000,front});
        const bool twoFrontFaces = fixture == MeshFixture::Default;
        auto triangles = builder.adopt(twoFrontFaces ? std::vector<std::uint32_t>{0,1,2,3,4,5}
                                                    : std::vector<std::uint32_t>{0,1,2,3,5,4});
        const std::uint8_t rearBlue = twoFrontFaces ? 6 : 203;
        auto rgb = builder.adopt(std::vector<std::uint8_t>{4,5,rearBlue,4,5,rearBlue,4,5,rearBlue,
            color[0],color[1],color[2],color[0],color[1],color[2],color[0],color[1],color[2]});
        auto scalar = builder.adopt(std::vector<float>{1,2,3,second ? 23.75f : 11.25f,5,6});
        if (!xyz || !triangles || !rgb || !scalar) return {};
        surface.xyz = std::move(xyz).value();
        surface.triangles = std::move(triangles).value();
        surface.rgb = std::move(rgb).value();
        surface.scalars = std::move(scalar).value();
        builder.addSurface("primary", std::move(surface));
        if (fixture == MeshFixture::ReflectedGrid) {
            RangeFrame grid;
            grid.width = grid.height = 2;
            grid.lengthUnit = GraphicsLengthUnit::Micrometer;
            grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            grid.xOffset = x;
            grid.yOffset = y;
            grid.xScale = grid.yScale = 1000;
            auto depth = builder.adopt(std::vector<float>(4, -1000.f));
            if (!depth) return {};
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 2, 2);
            samples.add(depth.value(), GraphicsChannelRole::CoordinateC, grid.z.samples);
            builder.content().surfaces.back().descriptor.groupId = "file-grid";
            builder.content().surfaces.back().descriptor.sourceGridResourceId = "grid";
            InitialView3D hint;
            hint.lookDirection = {0,0,-1};
            hint.viewUp = {0,1,0};
            hint.parallelProjection = true;
            builder.content().surfaces.back().initialView = hint;
            builder.addRange("grid", std::move(grid), "Grid", "file-grid");
            builder.content().fileOrigin.loaded = true;
            builder.content().fileOrigin.component = GraphicsFrameComponent::Surface;
        }
    } else {
        PointCloudData cloud;
        cloud.coordinateUnit = GraphicsLengthUnit::Micrometer;
        auto xyz = builder.adopt(std::vector<float>{x,y,-1000,x,y,front,x+1000,y+1000,0});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{4,5,6,color[0],color[1],color[2],89,90,91});
        if (!xyz || !rgb) return {};
        cloud.xyz = std::move(xyz).value();
        cloud.rgb = std::move(rgb).value();
        builder.addPointCloud("primary", std::move(cloud));
    }
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

GraphicsFrame liveMonoFrame(std::uint64_t index, std::uint8_t value)
{
    GraphicsFrameAssembler builder;
    constexpr int extent = 64;
    const std::vector<std::uint8_t> samples(extent * extent, value);
    GraphicsImageWriterSource input;
    input.data = samples.data();
    input.size = samples.size();
    input.width = input.height = extent;
    input.stride = extent;
    input.pixelFormat = GraphicsImagePixelFormat::Mono8;
    auto image = writeGraphicsImage(builder, input);
    if (!image.isValid()) return {};
    builder.addImage("primary", std::move(image));
    builder.content().metadata.frameIndex = index;
    auto frame = std::move(builder).publish();
    return frame ? std::move(frame).value() : GraphicsFrame{};
}

#if defined(Q_OS_MACOS)
// Shows `cover` fully over `host` and reports whether the platform stably
// reports the host window as unexposed. Some sessions only start reporting
// occlusion after a first cover cycle, so the first call warms up once; a
// transient unexposed reading is not enough (rechecked after 300 ms).
bool showCoverWindow(QWidget& host, QWidget& cover)
{
    static bool warmedUp = false;
    cover.setWindowFlags(Qt::WindowStaysOnTopHint);
    cover.setAttribute(Qt::WA_ShowWithoutActivating);
    cover.setGeometry(host.geometry().adjusted(-60, -60, 60, 60));
    if (!warmedUp)
    {
        warmedUp = true;
        cover.show();
        QTest::qWait(800);
        cover.hide();
        QTest::qWait(200);
    }
    cover.show();
    cover.activateWindow();
    host.lower();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2500)
    {
        if (host.windowHandle() && !host.windowHandle()->isExposed())
        {
            QTest::qWait(300);
            return host.windowHandle() && !host.windowHandle()->isExposed();
        }
        QTest::qWait(50);
    }
    return false;
}
#endif

// Selects an API the widget does not accept on this platform, so every draw fails.
void useUnusableBackend(QRhiWidget& widget)
{
#if defined(Q_OS_MACOS)
    widget.setApi(QRhiWidget::Api::Vulkan);
#elif defined(Q_OS_WIN)
    widget.setApi(QRhiWidget::Api::Metal);
#else
    widget.setApi(QRhiWidget::Api::Direct3D11);
#endif
}

// Direct RHI widget content for the presentation-completion contract tests.
PointCloudData directPointCloud(float halfExtent, int extent = 11)
{
    GraphicsFrameAssembler builder;
    std::vector<float> xyz;
    std::vector<std::uint8_t> rgb;
    for (int y = 0; y < extent; ++y)
        for (int x = 0; x < extent; ++x)
        {
            xyz.push_back(-halfExtent + 2.f * halfExtent * float(x) / float(extent - 1));
            xyz.push_back(-halfExtent + 2.f * halfExtent * float(y) / float(extent - 1));
            xyz.push_back(0.f);
            rgb.insert(rgb.end(), {201, 30, 10});
        }
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
    auto adoptedXyz = builder.adopt(std::move(xyz));
    auto adoptedRgb = builder.adopt(std::move(rgb));
    if (adoptedXyz && adoptedRgb)
    {
        cloud.xyz = std::move(adoptedXyz).value();
        cloud.rgb = std::move(adoptedRgb).value();
    }
    return cloud;
}

}

// The Windows Viewer library does not export the internal widget's static
// meta-object, so these tests connect its signals by name.
class RenderFinishedRelay final : public QObject
{
    Q_OBJECT
public:
    explicit RenderFinishedRelay(std::function<void()> callback) : m_callback(std::move(callback)) {}
public slots:
    void run() { m_callback(); }
private:
    std::function<void()> m_callback;
};

class ExperimentalNativeViewerValueProbe final : public QObject
{
    Q_OBJECT
public:
#ifdef Q_OS_WIN
    // QTEST_MAIN calls this before it creates the application.
    static void initMain() { saveStacksOnStall(); }
#endif
private slots:
    void initTestCase()
    {
        const auto platform = QGuiApplication::platformName();
#if defined(Q_OS_MACOS)
        const bool native = platform == QStringLiteral("cocoa");
#elif defined(Q_OS_WIN)
        const bool native = platform == QStringLiteral("windows");
#else
        const bool native = platform == QStringLiteral("xcb") || platform.startsWith(QStringLiteral("wayland"));
#endif
        QVERIFY2(native, qPrintable(QStringLiteral("The native display probe cannot use QPA %1").arg(platform)));
    }

    void appearanceContractsRejectBeforeMutation()
    {
        ge::rhi::RhiViewerWidget widget;
        SurfaceRenderOptions surface;
        surface.opacity = 0;
        surface.edgeColor = {0, 1, 0.5};
        widget.setSurfaceRenderOptions(surface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        auto invalidSurface = surface;
        invalidSurface.edgeColor[0] = 1.01;
        widget.setSurfaceRenderOptions(invalidSurface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        invalidSurface = surface;
        invalidSurface.opacity = std::numeric_limits<double>::quiet_NaN();
        widget.setSurfaceRenderOptions(invalidSurface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        PointCloudRenderOptions points;
        points.pointSize = 100;
        widget.setPointCloudRenderOptions(points);
        QVERIFY(widget.pointCloudRenderOptions() == points);
        for (const double size : {0.999, 100.001, std::numeric_limits<double>::quiet_NaN()}) {
            auto invalidPoints = points;
            invalidPoints.pointSize = size;
            widget.setPointCloudRenderOptions(invalidPoints);
            QVERIFY(widget.pointCloudRenderOptions() == points);
        }
    }

    void cameraAdjustmentLimitsRejectBeforeMutation()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        InitialView3D hint;
        hint.parallelProjection = false;
        widget.setInitialViewHint(hint);
        widget.setPointCloud(directPointCloud(5.f), 1);
        const auto initial = widget.cameraState();
        QVERIFY(initial);
        for (const double invalid : {-361.0, 361.0, std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::infinity()}) {
            widget.rotateCamera(invalid, 0);
            QCOMPARE(widget.cameraState()->position, initial->position);
            widget.rotateCamera(0, invalid);
            QCOMPARE(widget.cameraState()->position, initial->position);
            QCOMPARE(widget.cameraState()->viewUp, initial->viewUp);
        }
        for (const double invalid : {0.009, 100.001, std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::infinity()}) {
            widget.zoomCamera(invalid);
            QCOMPARE(widget.cameraState()->position, initial->position);
            QCOMPARE(widget.cameraState()->parallelScale, initial->parallelScale);
        }
        for (const double factor : {0.01, 100.0}) {
            QVERIFY(widget.setCameraState(*initial));
            widget.zoomCamera(factor);
            const auto after = widget.cameraState();
            QVERIFY(after);
            QVERIFY(graphicsCameraStateIsValid(*after));
            QVERIFY(after->position != initial->position);
        }
    }

    void diagnosticsFollowRetainedPayloads()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        const auto samples = [&widget]() {
            return widget.diagnosticRenderTiming().value(QStringLiteral("samples")).toString().toULongLong();
        };
        widget.setDiagnosticsEnabled(true);
        auto revision = widget.allocateConversionRevision();
        widget.setPointCloud(directPointCloud(5.f), revision);
        QTRY_VERIFY_WITH_TIMEOUT(paintedSamples(widget.grabFramebuffer()) > 0, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(samples() > 0, graphics_test::hangLimitMs);
        const auto recorded = samples();
        GraphicsDiagnosticBuffers buffers;
        widget.appendDiagnosticBuffers(buffers);
        const auto totals = buffers.totals();
        QVERIFY(totals.sourceBytes > 0);
        QVERIFY(totals.derivedExclusiveBytes > 0);
        QVERIFY(totals.reservedVectorCapacityBytes >= totals.derivedExclusiveBytes);

        widget.setDiagnosticsEnabled(false);
        revision = widget.allocateConversionRevision();
        widget.setPointCloud(directPointCloud(4.f), revision);
        QTRY_VERIFY_WITH_TIMEOUT(paintedSamples(widget.grabFramebuffer()) > 0, graphics_test::hangLimitMs);
        QCoreApplication::processEvents();
        QCOMPARE(samples(), recorded);
        widget.setDiagnosticsEnabled(true);
        QCOMPARE(samples(), std::uint64_t(0U));

        widget.clearData();
        GraphicsDiagnosticBuffers cleared;
        widget.appendDiagnosticBuffers(cleared);
        QCOMPARE(cleared.totals().totalBytes, std::uint64_t(0U));
    }

    void resetPreservesInitialHintDistance()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        InitialView3D hint;
        hint.distanceScale = 1.15;
        widget.setInitialViewHint(hint);
        widget.setPreserveCameraOnHintChange(true);
        widget.setPointCloud(directPointCloud(5.f), 1);
        const auto initial = widget.cameraState();
        QVERIFY(initial);
        const double initialDistance = cameraDistance(*initial);
        widget.rotateCamera(25, 12);
        widget.zoomCamera(2);
        widget.resetCamera();
        const auto reset = widget.cameraState();
        QVERIFY(reset);
        QVERIFY(std::abs(cameraDistance(*reset) - initialDistance) < 1e-8);
    }

    void unusableHintDistanceKeepsTheFittedDistance_data()
    {
        QTest::addColumn<double>("scale");
        QTest::addColumn<double>("expectedScale");
        QTest::newRow("valid") << 2.5 << 2.5;
        QTest::newRow("large but usable") << 1.0e9 << 1.0e9;
        QTest::newRow("beyond the camera range") << 1.0e20 << 1.0;
        QTest::newRow("overflows when multiplied") << (std::numeric_limits<double>::max)() << 1.0;
        QTest::newRow("infinite") << std::numeric_limits<double>::infinity() << 1.0;
        QTest::newRow("not a number") << std::numeric_limits<double>::quiet_NaN() << 1.0;
    }

    void unusableHintDistanceKeepsTheFittedDistance()
    {
        QFETCH(double, scale);
        QFETCH(double, expectedScale);
        const auto distanceFor = [](const double distanceScale) {
            ge::rhi::RhiViewerWidget widget;
            widget.resize(640, 480);
            InitialView3D hint;
            hint.distanceScale = distanceScale;
            widget.setInitialViewHint(hint);
            widget.setPointCloud(directPointCloud(5.f), 1);
            const auto camera = widget.cameraState();
            return camera ? cameraDistance(*camera) : 0.0;
        };
        const double fitted = distanceFor(1.0);
        QVERIFY(fitted > 0.0);
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        InitialView3D hint;
        hint.distanceScale = scale;
        widget.setInitialViewHint(hint);
        widget.setPointCloud(directPointCloud(5.f), 1);
        const auto camera = widget.cameraState();
        QVERIFY(camera);
        const double distance = cameraDistance(*camera);
        QVERIFY2(std::abs(distance / fitted - expectedScale) < 1.0e-6 * expectedScale,
                 qPrintable(QStringLiteral("distance %1, fitted %2").arg(distance).arg(fitted)));
        widget.resetCamera();
        const auto afterReset = widget.cameraState();
        QVERIFY(afterReset);
        QVERIFY2(std::abs(cameraDistance(*afterReset) / fitted - expectedScale) < 1.0e-6 * expectedScale,
                 qPrintable(QStringLiteral("distance after reset %1").arg(cameraDistance(*afterReset))));
    }

    void resetRestoresCapturedCameraState()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        widget.setPointCloud(directPointCloud(5.f), 1);
        const auto initial = widget.cameraState();
        QVERIFY(initial);
        widget.rotateCamera(37, 23);
        widget.zoomCamera(1.4);
        widget.resetCamera();
        const auto restored = widget.cameraState();
        QVERIFY(restored);
        QCOMPARE(restored->position, initial->position);
        QCOMPARE(restored->focalPoint, initial->focalPoint);
        QCOMPARE(restored->viewUp, initial->viewUp);
        QCOMPARE(restored->viewAngle, initial->viewAngle);
        QCOMPARE(restored->parallelScale, initial->parallelScale);
        QCOMPARE(restored->parallelProjection, initial->parallelProjection);
        QCOMPARE(restored->clippingRange, initial->clippingRange);
        QCOMPARE(restored->windowCenter, (std::array<double, 2>{0.0, 0.0}));
        QCOMPARE(restored->viewShear, (std::array<double, 3>{0.0, 0.0, 0.0}));
    }

    void resetFitsChangedGeometry_data()
    {
        QTest::addColumn<bool>("pointCloud");
        QTest::newRow("surface") << false;
        QTest::newRow("point cloud") << true;
    }

    void resetFitsChangedGeometry()
    {
        QFETCH(bool, pointCloud);
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        std::uint64_t revision = 0;
        const auto present = [&](const GraphicsFrame& frame) {
            const auto range = frame.ranges().front().payload;
            const GraphicsRangeHandle rangeHandle(frame, frame.ranges().front());
            if (pointCloud) {
                GraphicsFrameAssembler builder(GraphicsFrameContext::local());
                std::vector<std::size_t> rows;
                auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, rangeHandle, true, &rows);
                QVERIFY(cloud);
                widget.setPointCloud(std::move(cloud).value(), rangeHandle,
                                     std::move(rows), ++revision);
            } else {
                widget.setRangeFrame(RangeFrame(range), ++revision);
            }
        };
        const GraphicsFrame first = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3});
        const GraphicsFrame second = explicitRangeFrame({8, 8.5, 8, 8.5}, {-5, -5, -4.5, -4.5}, {0, 1, 2, 3});
        QVERIFY(first.isValid() && second.isValid());
        present(first);
        const auto initial = widget.cameraState();
        QVERIFY(initial);
        const auto direction = cameraDirection(*initial);
        present(second);
        widget.rotateCamera(37, 23);
        widget.zoomCamera(2);
        widget.resetCamera();
        const auto fitted = widget.cameraState();
        QVERIFY(fitted);
        const std::array<double, 3> center{8.25, -4.75, 1.5};
        QCOMPARE(fitted->focalPoint, center);
        const auto resetDirection = cameraDirection(*fitted);
        for (int axis = 0; axis < 3; ++axis)
            QVERIFY2(std::abs(resetDirection[axis] - direction[axis]) < 1e-9,
                     qPrintable(QStringLiteral("direction axis %1").arg(axis)));
        const auto position = fitted->position;
        widget.resetCamera();
        QCOMPARE(widget.cameraState()->position, position);
    }

    void screenProjectionChangeKeepsCameraUntilReset()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        widget.setRangeFrame(RangeFrame(explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3}).ranges().front().payload), 1);
        widget.rotateCamera(37, 23);
        widget.zoomCamera(1.4);
        const auto tilted = widget.cameraState();
        QVERIFY(tilted);
        widget.setScreenProjection({90.0, true});
        const auto afterProjection = widget.cameraState();
        QVERIFY(afterProjection);
        QCOMPARE(afterProjection->position, tilted->position);
        QCOMPARE(afterProjection->focalPoint, tilted->focalPoint);
        QCOMPARE(afterProjection->viewUp, tilted->viewUp);
        QCOMPARE(afterProjection->parallelScale, tilted->parallelScale);
        widget.resetCamera();
        const auto reset = widget.cameraState();
        QVERIFY(reset);
        QVERIFY(reset->position != tilted->position);
        widget.setScreenProjection({});
        widget.resetCamera();
        const auto resetUntransformed = widget.cameraState();
        QVERIFY(resetUntransformed);
        QCOMPARE(resetUntransformed->position, reset->position);
        QCOMPARE(resetUntransformed->viewUp, reset->viewUp);
    }

    void cameraStateRoundTripKeepsDisplayedOrientation_data()
    {
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("reflected");
        QTest::newRow("plain") << 0.0 << false;
        QTest::newRow("reflected") << 0.0 << true;
        QTest::newRow("rotated reflected") << 90.0 << true;
    }

    void cameraStateRoundTripKeepsDisplayedOrientation()
    {
        QFETCH(double, rotation);
        QFETCH(bool, reflected);
        const GraphicsScreenProjection::Transform projection{rotation, reflected};
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3});
        const auto present = [&](ge::rhi::RhiViewerWidget& widget) {
            widget.resize(640, 480);
            widget.setScreenProjection(projection);
            widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
        };
        const std::array<std::array<double, 3>, 2> samples{{{0.0, 0.0, 0.0}, {0.5, 0.4, 0.0}}};
        ge::rhi::RhiViewerWidget source;
        present(source);
        source.rotateCamera(28, 14);
        source.zoomCamera(1.6);
        const auto captured = source.cameraState();
        QVERIFY(captured);
        const auto expected = std::array{projectedDisplayPoint(source, samples[0][0], samples[0][1], samples[0][2]),
                                         projectedDisplayPoint(source, samples[1][0], samples[1][1], samples[1][2])};
        if (reflected) {
            ge::rhi::RhiViewerWidget unprojected;
            unprojected.resize(640, 480);
            unprojected.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
            QVERIFY(unprojected.setCameraState(*captured));
            const auto plain = projectedDisplayPoint(unprojected, samples[1][0], samples[1][1], samples[1][2]);
            QVERIFY2(std::abs(plain[1] - expected[1][1]) > 1.0,
                     "a reflected view must not coincide with the unprojected view");
        }
        ge::rhi::RhiViewerWidget restored;
        present(restored);
        QVERIFY(restored.setCameraState(*captured));
        QCOMPARE(restored.cameraState()->position, captured->position);
        QCOMPARE(restored.cameraState()->viewUp, captured->viewUp);
        QCOMPARE(restored.screenProjection().rotationDegrees, rotation);
        QCOMPARE(restored.screenProjection().reflected, reflected);
        const auto actual = std::array{projectedDisplayPoint(restored, samples[0][0], samples[0][1], samples[0][2]),
                                       projectedDisplayPoint(restored, samples[1][0], samples[1][1], samples[1][2])};
        for (std::size_t index = 0; index < expected.size(); ++index)
            QVERIFY2(std::abs(actual[index][0] - expected[index][0]) < 1e-6
                         && std::abs(actual[index][1] - expected[index][1]) < 1e-6,
                     qPrintable(QStringLiteral("rotation=%1 reflected=%2 sample=%3")
                                    .arg(rotation).arg(reflected).arg(index)));
    }

    void screenRotationIsIsometricOnAnyViewport_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("reflected");
        for (const auto& size : {std::pair{640, 480}, std::pair{1280, 800},
                                 std::pair{1920, 480}, std::pair{300, 900},
                                 std::pair{480, 480}}) {
            const QByteArray label = QByteArray::number(size.first) + 'x' + QByteArray::number(size.second);
            QTest::newRow(qPrintable(label + " rot0")) << size.first << size.second << 0.0 << false;
            QTest::newRow(qPrintable(label + " rot30")) << size.first << size.second << 30.0 << false;
            QTest::newRow(qPrintable(label + " rot90")) << size.first << size.second << 90.0 << false;
            QTest::newRow(qPrintable(label + " rot-25 refl")) << size.first << size.second << -25.0 << true;
            QTest::newRow(qPrintable(label + " rot30 refl")) << size.first << size.second << 30.0 << true;
        }
    }

    void screenRotationIsIsometricOnAnyViewport()
    {
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(double, rotation);
        QFETCH(bool, reflected);
        ge::rhi::RhiViewerWidget widget;
        widget.resize(width, height);
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 0, 0, 0});
        widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
        widget.setScreenProjection({rotation, reflected});
        const auto project = [&widget](const double x, const double y) {
            return projectedDisplayPoint(widget, x, y, 0.0);
        };
        const auto origin = project(0.0, 0.0);
        const auto column = project(1.0, 0.0);
        const auto row = project(0.0, 1.0);
        const double columnX = column[0] - origin[0], columnY = column[1] - origin[1];
        const double rowX = row[0] - origin[0], rowY = row[1] - origin[1];
        const double columnLength = std::hypot(columnX, columnY);
        const double rowLength = std::hypot(rowX, rowY);
        QVERIFY(columnLength > 0.0 && rowLength > 0.0);
        const double cosine = std::clamp((columnX * rowX + columnY * rowY) / (columnLength * rowLength),
                                         -1.0, 1.0);
        const double orthogonality = std::acos(cosine) * 180.0 / 3.14159265358979323846;
        QVERIFY2(std::abs(orthogonality - 90.0) < 1e-6,
                 qPrintable(QStringLiteral("%1x%2 rotation=%3 reflected=%4 orthogonality=%5")
                                .arg(width).arg(height).arg(rotation).arg(reflected).arg(orthogonality)));
        QVERIFY2(std::abs(columnLength / rowLength - 1.0) < 1e-6,
                 qPrintable(QStringLiteral("%1x%2 rotation=%3 reflected=%4 length ratio=%5")
                                .arg(width).arg(height).arg(rotation).arg(reflected)
                                .arg(columnLength / rowLength)));
    }

    void clearDataDropsProjection()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        widget.setScreenProjection({0.0, true});
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3});
        widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
        QCOMPARE(widget.screenProjection().reflected, true);
        QVERIFY(widget.cameraState());
        widget.clearData();
        QCOMPARE(widget.screenProjection().reflected, false);
        QCOMPARE(widget.screenProjection().rotationDegrees, 0.0);
        QVERIFY(!widget.cameraState());
        QVERIFY(!widget.hasTriangles());
        QCOMPARE(widget.stagedInspectionRevision(), std::uint64_t(0U));
        widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 2);
        ge::rhi::RhiViewerWidget reference;
        reference.resize(640, 480);
        reference.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
        QCOMPARE(widget.cameraState()->focalPoint, reference.cameraState()->focalPoint);
        for (const auto& point : {std::array{0.0, 0.0, 0.0}, std::array{1.0, 1.0, 3.0}}) {
            const auto actual = projectedDisplayPoint(widget, point[0], point[1], point[2]);
            const auto expected = projectedDisplayPoint(reference, point[0], point[1], point[2]);
            QVERIFY(std::abs(actual[0] - expected[0]) < 1e-6
                    && std::abs(actual[1] - expected[1]) < 1e-6);
        }
    }

    void screenProjectionRebuildsForResize()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 0, 0, 0});
        widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
        widget.setScreenProjection({30.0, false});
        const auto orthogonality = [&widget] {
            const auto origin = projectedDisplayPoint(widget, 0.0, 0.0, 0.0);
            const auto column = projectedDisplayPoint(widget, 1.0, 0.0, 0.0);
            const auto row = projectedDisplayPoint(widget, 0.0, 1.0, 0.0);
            const double columnX = column[0] - origin[0], columnY = column[1] - origin[1];
            const double rowX = row[0] - origin[0], rowY = row[1] - origin[1];
            const double lengths = std::hypot(columnX, columnY) * std::hypot(rowX, rowY);
            if (lengths <= 0.0) return 180.0;
            return std::acos(std::clamp((columnX * rowX + columnY * rowY) / lengths, -1.0, 1.0))
                * 180.0 / 3.14159265358979323846;
        };
        QVERIFY(std::abs(orthogonality() - 90.0) < 1e-6);
        widget.resize(1920, 480);
        QVERIFY2(std::abs(orthogonality() - 90.0) < 1e-6,
                 qPrintable(QStringLiteral("orthogonality after resize = %1").arg(orthogonality())));
        widget.setScreenProjection({30.0, false});
        QVERIFY2(std::abs(orthogonality() - 90.0) < 1e-6,
                 qPrintable(QStringLiteral("orthogonality after re-apply = %1").arg(orthogonality())));
    }

    void surfaceAndPointCloudShareProjectionAndCamera()
    {
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3});
        for (const bool reflected : {false, true}) {
            ge::rhi::RhiViewerWidget widget;
            widget.resize(640, 480);
            widget.setScreenProjection({0.0, reflected});
            widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 1);
            const auto surfaceCamera = widget.cameraState();
            QVERIFY(surfaceCamera);
            const auto sample = projectedDisplayPoint(widget, 1.0, 1.0, 3.0);
            const GraphicsRangeHandle range(frame, frame.ranges().front());
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            std::vector<std::size_t> rows;
            auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, range, true, &rows);
            QVERIFY(cloud);
            widget.setPointCloud(std::move(cloud).value(), range, std::move(rows), 2);
            QCOMPARE(widget.screenProjection().reflected, reflected);
            const auto cloudCamera = widget.cameraState();
            QVERIFY(cloudCamera);
            QCOMPARE(cloudCamera->position, surfaceCamera->position);
            QCOMPARE(cloudCamera->viewUp, surfaceCamera->viewUp);
            const auto cloudDisplay = projectedDisplayPoint(widget, 1.0, 1.0, 3.0);
            QVERIFY(std::abs(cloudDisplay[0] - sample[0]) < 1e-6
                    && std::abs(cloudDisplay[1] - sample[1]) < 1e-6);
            widget.setRangeFrame(RangeFrame(frame.ranges().front().payload), 3);
            QCOMPARE(widget.screenProjection().reflected, reflected);
            QCOMPARE(widget.cameraState()->position, surfaceCamera->position);
        }
    }

    void actorSwitchKeepsHintProjection()
    {
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        InitialView3D hint;
        hint.parallelProjection = true;
        widget.setInitialViewHint(hint);
        widget.setRangeFrame(RangeFrame(explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3}).ranges().front().payload), 1);
        QVERIFY(widget.cameraState()->parallelProjection);
        widget.setPointCloud(directPointCloud(0.5f, 2), 2);
        QVERIFY(widget.cameraState()->parallelProjection);
    }

    void fileHintSurvivesModeSwitchUntilClear()
    {
        const auto frame = explicitRangeFrame({0, 1, 0, 1}, {0, 0, 1, 1}, {0, 1, 2, 3});
        QVERIFY(frame.isValid());
        const auto grid = frame.ranges().front().payload;
        ge::rhi::RhiViewerWidget widget;
        widget.resize(640, 480);
        widget.setPreserveCameraOnHintChange(true);
        InitialView3D first;
        first.lookDirection = {0, 0, -1};
        first.viewUp = {0, 1, 0};
        first.parallelProjection = true;
        InitialView3D second;
        second.lookDirection = {0, 0, 1};
        second.viewUp = {0, -1, 0};
        second.parallelProjection = false;
        widget.setInitialViewHint(first);
        widget.setRangeFrame(RangeFrame(grid), 1);
        const auto initial = widget.cameraState();
        QVERIFY(initial && initial->parallelProjection);
        const auto direction = cameraDirection(*initial);
        QVERIFY(direction[2] < -0.99);
        widget.setInitialViewHint(second);
        widget.setRangeFrame(RangeFrame(grid), 2);
        const auto switched = widget.cameraState();
        QVERIFY(switched && switched->parallelProjection);
        QCOMPARE(switched->position, initial->position);
        QCOMPARE(switched->viewUp, initial->viewUp);
        widget.resetCamera();
        const auto reset = widget.cameraState();
        QVERIFY(reset && reset->parallelProjection);
        const auto resetDirection = cameraDirection(*reset);
        for (int axis = 0; axis < 3; ++axis)
            QVERIFY(std::abs(resetDirection[axis] - direction[axis]) < 1e-9);
        widget.clearData();
        widget.setInitialViewHint(second);
        widget.setRangeFrame(RangeFrame(grid), 3);
        const auto afterClear = widget.cameraState();
        QVERIFY(afterClear && !afterClear->parallelProjection);
        const auto clearDirection = cameraDirection(*afterClear);
        QVERIFY(clearDirection[2] > 0.99);
    }

    void nativeDragMovesNearFaceAlongPointer_data()
    {
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("reflected");
        QTest::addColumn<double>("dx");
        QTest::addColumn<double>("dy");
        QTest::newRow("plain down") << 0.0 << false << 0.0 << -40.0;
        QTest::newRow("plain up") << 0.0 << false << 0.0 << 40.0;
        QTest::newRow("plain right") << 0.0 << false << 40.0 << 0.0;
        QTest::newRow("plain left") << 0.0 << false << -40.0 << 0.0;
        QTest::newRow("reflected down") << 0.0 << true << 0.0 << -40.0;
        QTest::newRow("reflected up") << 0.0 << true << 0.0 << 40.0;
        QTest::newRow("reflected right") << 0.0 << true << 40.0 << 0.0;
        QTest::newRow("reflected left") << 0.0 << true << -40.0 << 0.0;
        QTest::newRow("180 reflected down") << 180.0 << true << 0.0 << -40.0;
        QTest::newRow("180 reflected right") << 180.0 << true << 40.0 << 0.0;
        QTest::newRow("rotated 35 down") << 35.0 << false << 0.0 << -40.0;
        QTest::newRow("rotated 35 right") << 35.0 << false << 40.0 << 0.0;
        QTest::newRow("rotated -25 reflected down") << -25.0 << true << 0.0 << -40.0;
    }

    void nativeDragMovesNearFaceAlongPointer()
    {
        QFETCH(double, rotation);
        QFETCH(bool, reflected);
        QFETCH(double, dx);
        QFETCH(double, dy);
        const int width = 640, height = 480;
        GraphicsFrameAssembler builder;
        std::vector<float> xyz;
        for (const float z : {0.6F, -0.6F})
            for (const float x : {-0.5F, 0.5F})
                for (const float y : {-0.5F, 0.5F})
                    xyz.insert(xyz.end(), {x, y, z});
        auto xyzSpan = builder.adopt(std::move(xyz));
        QVERIFY(xyzSpan);
        PointCloudData cloud;
        cloud.xyz = std::move(xyzSpan).value();
        const auto drag = [&](ge::rhi::RhiViewerWidget& widget, const double displayX, const double displayY) {
            const QPointF start(width / 2.0, height / 2.0);
            const QPointF end = start + QPointF(displayX, -displayY);
            const QPointF global = widget.mapToGlobal(start.toPoint());
            QMouseEvent press(QEvent::MouseButtonPress, start, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, end, widget.mapToGlobal(end.toPoint()),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, end, widget.mapToGlobal(end.toPoint()),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(&widget, &press);
            QCoreApplication::sendEvent(&widget, &move);
            QCoreApplication::sendEvent(&widget, &release);
        };
        const auto samplePoints = [](const PointCloudData& source) {
            std::array<std::array<double, 3>, 8> points{};
            for (std::size_t index = 0; index < points.size(); ++index)
                for (int axis = 0; axis < 3; ++axis)
                    points[index][axis] = source.xyz[index * 3U + std::size_t(axis)];
            return points;
        };
        const auto points = samplePoints(cloud);

        ge::rhi::RhiViewerWidget widget;
        widget.resize(width, height);
        widget.setScreenProjection({rotation, reflected});
        widget.setPointCloud(PointCloudData(cloud), 1);
        QVERIFY(widget.cameraState());
        std::array<std::array<double, 2>, 8> before{};
        for (std::size_t index = 0; index < points.size(); ++index)
            before[index] = projectedDisplayPoint(widget, points[index][0], points[index][1], points[index][2]);
        drag(widget, dx, dy);
        std::array<std::array<double, 2>, 8> after{};
        for (std::size_t index = 0; index < points.size(); ++index)
            after[index] = projectedDisplayPoint(widget, points[index][0], points[index][1], points[index][2]);
        const auto worstDeviation = [](const std::array<std::array<double, 2>, 8>& start,
                                       const std::array<std::array<double, 2>, 8>& end,
                                       const std::array<double, 2>& dragVector) {
            double worst = 0.0;
            for (std::size_t index = 0; index < 4; ++index) {
                const double movedX = end[index][0] - start[index][0];
                const double movedY = end[index][1] - start[index][1];
                const double movedLength = std::hypot(movedX, movedY);
                const double dragLength = std::hypot(dragVector[0], dragVector[1]);
                Q_ASSERT(movedLength > 1.0e-9);
                const double cosine = std::clamp((movedX * dragVector[0] + movedY * dragVector[1])
                                                / (movedLength * dragLength), -1.0, 1.0);
                worst = std::max(worst, std::acos(cosine) * 180.0 / 3.14159265358979323846);
            }
            return worst;
        };
        int following = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            if ((after[index][0] - before[index][0]) * dx + (after[index][1] - before[index][1]) * dy > 0.0)
                ++following;
        }
        QVERIFY2(following == 4,
                 qPrintable(QStringLiteral("rotation=%1 reflected=%2 drag=(%3,%4) near-face corners following=%5/4")
                     .arg(rotation).arg(reflected).arg(dx).arg(dy).arg(following)));
        const double applied = worstDeviation(before, after, {dx, dy});
        const auto untransformed = GraphicsScreenProjection::displayedDeltaToUntransformed({rotation, reflected}, dx, dy);

        ge::rhi::RhiViewerWidget plain;
        plain.resize(width, height);
        plain.setScreenProjection({});
        plain.setPointCloud(PointCloudData(cloud), 1);
        QVERIFY(plain.cameraState());
        std::array<std::array<double, 2>, 8> plainBefore{};
        for (std::size_t index = 0; index < points.size(); ++index)
            plainBefore[index] = projectedDisplayPoint(plain, points[index][0], points[index][1], points[index][2]);
        drag(plain, untransformed.x, untransformed.y);
        std::array<std::array<double, 2>, 8> plainAfter{};
        for (std::size_t index = 0; index < points.size(); ++index)
            plainAfter[index] = projectedDisplayPoint(plain, points[index][0], points[index][1], points[index][2]);
        const double reference = worstDeviation(plainBefore, plainAfter, {untransformed.x, untransformed.y});
        QVERIFY2(std::abs(applied - reference) < 0.5,
                 qPrintable(QStringLiteral("rotation=%1 reflected=%2 deviation=%3 reference=%4")
                     .arg(rotation).arg(reflected).arg(applied).arg(reference)));
    }

    void nativeSpinFollowsPointerWhenReflected_data()
    {
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("reflected");
        QTest::addColumn<bool>("nanometres");
        QTest::newRow("plain") << 0.0 << false << false;
        QTest::newRow("reflected") << 0.0 << true << false;
        QTest::newRow("rotated reflected") << 30.0 << true << false;
        QTest::newRow("plain nanometres") << 0.0 << false << true;
        QTest::newRow("reflected nanometres") << 0.0 << true << true;
    }

    void nativeSpinFollowsPointerWhenReflected()
    {
        QFETCH(double, rotation);
        QFETCH(bool, reflected);
        QFETCH(bool, nanometres);
        constexpr int width = 640, height = 480;
        const double unitScale = nanometres ? 1.0e-6 : 1.0;

        GraphicsFrameAssembler builder;
        std::vector<float> xyz;
        for (int index = 0; index < 64; ++index) {
            const double angle = index * 2.0 * 3.14159265358979323846 / 64.0;
            xyz.insert(xyz.end(), {float(0.5 * std::cos(angle)),
                                   float(0.5 * std::sin(angle)), 0.0F});
        }
        auto xyzSpan = builder.adopt(std::move(xyz));
        QVERIFY(xyzSpan);
        PointCloudData cloud;
        cloud.coordinateUnit = nanometres ? GraphicsLengthUnit::Nanometer
                                          : GraphicsLengthUnit::Millimeter;
        cloud.xyz = std::move(xyzSpan).value();

        ge::rhi::RhiViewerWidget widget;
        widget.resize(width, height);
        widget.setScreenProjection({rotation, reflected});
        widget.setPointCloud(PointCloudData(cloud), 1);
        const auto beforeCamera = widget.cameraState();
        QVERIFY(beforeCamera);
        QVERIFY(widget.pointCloudRenderOptions().pointSize > 0.0);
        const auto displayAngle = [&](const std::array<double, 2>& point) {
            return std::atan2(height / 2.0 - point[1], point[0] - width / 2.0)
                * 180.0 / 3.14159265358979323846;
        };
        const double before = displayAngle(projectedDisplayPoint(
            widget, 0.5 * unitScale, 0.0, 0.0));
        const QPointF center(width / 2.0, height / 2.0);
        const QPointF start = center + QPointF(100.0, 0.0);
        const QPointF end = center + QPointF(50.0, -86.60254037844386);
        QMouseEvent press(QEvent::MouseButtonPress, start, widget.mapToGlobal(start.toPoint()),
                          Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
        QMouseEvent move(QEvent::MouseMove, end, widget.mapToGlobal(end.toPoint()),
                         Qt::NoButton, Qt::LeftButton, Qt::ControlModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, end, widget.mapToGlobal(end.toPoint()),
                            Qt::LeftButton, Qt::NoButton, Qt::ControlModifier);
        QCoreApplication::sendEvent(&widget, &press);
        QCoreApplication::sendEvent(&widget, &move);
        QCoreApplication::sendEvent(&widget, &release);

        const auto afterCamera = widget.cameraState();
        QVERIFY(afterCamera);
        QCOMPARE(afterCamera->position, beforeCamera->position);
        QCOMPARE(afterCamera->focalPoint, beforeCamera->focalPoint);
        QCOMPARE(afterCamera->clippingRange, beforeCamera->clippingRange);
        QCOMPARE(afterCamera->parallelScale, beforeCamera->parallelScale);
        QCOMPARE(afterCamera->parallelProjection, beforeCamera->parallelProjection);
        QVERIFY(afterCamera->viewUp != beforeCamera->viewUp);
        const double after = displayAngle(projectedDisplayPoint(
            widget, 0.5 * unitScale, 0.0, 0.0));
        const double sweep = std::remainder(after - before, 360.0);
        QVERIFY2(sweep > 30.0 && sweep < 90.0,
                 qPrintable(QStringLiteral("rotation=%1 reflected=%2 nanometres=%3 landmark swept %4 degrees")
                                .arg(rotation).arg(reflected).arg(nanometres).arg(sweep)));
    }

    void resourceInitialProjectionControlsDepthAndWheel_data()
    {
        QTest::addColumn<bool>("parallel");
        QTest::addColumn<bool>("narrow");
        QTest::newRow("perspective hint") << false << false;
        QTest::newRow("perspective hint, narrow viewport") << false << true;
        QTest::newRow("parallel hint") << true << false;
    }

    void resourceInitialProjectionControlsDepthAndWheel()
    {
        QFETCH(bool,parallel);
        QFETCH(bool,narrow);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(narrow ? QSize(350,660) : QSize(740,520));
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QWidget* canvas = native;
        QVERIFY(canvas);
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{
            -1.2f,-.4f,2, -.4f,-.4f,2, -1.2f,.4f,2, -.4f,.4f,2,
             .4f,-.4f,0, 1.2f,-.4f,0, .4f,.4f,0, 1.2f,.4f,0});
        auto faces = builder.adopt(std::vector<std::uint32_t>{0,1,2,1,3,2,4,5,6,5,7,6});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{
            244,20,35,244,20,35,244,20,35,244,20,35,25,40,230,25,40,230,25,40,230,25,40,230});
        QVERIFY(xyz && faces && rgb);
        mesh.xyz = std::move(xyz).value();
        mesh.triangles = std::move(faces).value();
        mesh.rgb = std::move(rgb).value();
        builder.addSurface("primary",std::move(mesh));
        builder.content().surfaces.back().initialView = InitialView3D{{0,0,-1},{0,1,0},1.0,parallel};
        auto frame = std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->isVisible() && viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        const auto capture = [&]() {
            return native->grabFramebuffer();
        };
        const auto squares = [&](bool* touchesEdge = nullptr) {
            const auto image = capture();
            std::array<int,2> area{};
            for (int y=0; y<image.height(); y+=2)
                for (int x=0; x<image.width(); x+=2) {
                    const auto p=image.pixel(x,y);
                    const bool nearRed = qRed(p)>qBlue(p)+30 && qRed(p)>qGreen(p)+30;
                    const bool farBlue = qBlue(p)>qRed(p)+30 && qBlue(p)>qGreen(p)+30;
                    if (nearRed) ++area[0];
                    if (farBlue) ++area[1];
                    if (touchesEdge && (nearRed || farBlue) &&
                        (x<4 || x>=image.width()-4 || y<4 || y>=image.height()-4))
                        *touchesEdge = true;
                }
            return area;
        };
        QTRY_VERIFY_WITH_TIMEOUT((squares()[0] > 100 && squares()[1] > 100),graphics_test::hangLimitMs);
        const auto before = *viewer.viewState().camera3D;
        bool touchesEdge = false;
        const auto area = squares(&touchesEdge);
        if (narrow) QVERIFY2(!touchesEdge,"The perspective fit must keep both squares inside a narrow canvas.");
        const auto ratio = double(area[0]) / area[1];
        qInfo() << "Initial resource projection:" << "RHI"
                << "parallel requested/actual" << parallel << before.parallelProjection
                << "near/far square pixel ratio" << ratio;
        QVERIFY2(parallel ? std::abs(ratio-1.) < .10 : ratio > 1.20,
                 "The same-size projected squares must show depth magnification only in perspective.");
        QCOMPARE(before.parallelProjection,parallel);

        const QPointF center = canvas->rect().center();
        QWheelEvent wheel(center,canvas->mapToGlobal(center),{},QPoint(0,120),Qt::NoButton,
                          Qt::NoModifier,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(canvas,&wheel);
        const auto after = viewer.viewState().camera3D;
        QVERIFY(after);
        if (parallel) {
            QCOMPARE(after->position,before.position);
            QVERIFY(after->parallelScale < before.parallelScale);
        } else {
            QVERIFY(after->position[2] < before.position[2]);
            QCOMPARE(after->parallelScale,before.parallelScale);
        }
        QCOMPARE(after->focalPoint,before.focalPoint);
        auto explicitCamera = *after;
        explicitCamera.parallelProjection = !parallel;
        QVERIFY(viewer.set3DCamera(explicitCamera));
        QCOMPARE(viewer.viewState().camera3D->parallelProjection,!parallel);
        viewer.resetView();
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D &&
                                 viewer.viewState().camera3D->parallelProjection==parallel,graphics_test::hangLimitMs);
    }

    void startupSelectorPinsOneProductBackend()
    {
        auto context = GraphicsFrameContext::local();
        GraphicsViewer viewer(context);
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        QCOMPARE(viewer.setFrame(rangeFrame(350.f,101,11.f)).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        // A later environment change in this disposable process is not a renderer switch.
        const QByteArray original = qgetenv("GRAPHICSENGINE_VIEWER_BACKEND");
        const auto restore = qScopeGuard([&] {
            if (original.isNull()) qunsetenv("GRAPHICSENGINE_VIEWER_BACKEND");
            else qputenv("GRAPHICSENGINE_VIEWER_BACKEND", original);
        });
        qputenv("GRAPHICSENGINE_VIEWER_BACKEND", "vtk");
        GraphicsViewer second(context);
        QVERIFY(second.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView")) != nullptr);
        qInfo() << "One actual Viewer backend for this process:" << "RHI";
    }

    void fileCapabilityControlsTheActualViewerOpenAndSave()
    {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto geometryPath = temporary.filePath(QStringLiteral("fixture.ply"));
        const auto imagePath = temporary.filePath(QStringLiteral("saved.png"));
        const auto gfdPath = temporary.filePath(QStringLiteral("scene.gfd"));
        const auto tiffPath = temporary.filePath(QStringLiteral("native.tif"));
        const auto xyzPath = temporary.filePath(QStringLiteral("fixture.xyz"));
        const auto depthPath = temporary.filePath(QStringLiteral("fixture.pgm"));
        const auto write = [](const QString& path, const QByteArray& data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(write(xyzPath, "1 4 10\n2 4 12\n1 6 14\n2 6 16\n"));
        QVERIFY(write(depthPath, "P2\n2 2\n1023\n100 202 303 515\n"));
        QFile geometry(geometryPath);
        QVERIFY(geometry.open(QIODevice::WriteOnly));
        const QByteArray ply = "ply\nformat ascii 1.0\nelement vertex 3\n"
            "property float x\nproperty float y\nproperty float z\n"
            "element face 1\nproperty list uchar int vertex_indices\nend_header\n"
            "0 0 1\n1 0 2\n0 1 3\n3 0 1 2\n";
        QCOMPARE(geometry.write(ply),qint64(ply.size()));
        geometry.close();

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        const std::array<std::uint8_t, 4> samples{15,50,91,134};
        GraphicsImageWriterSource input;
        input.data = samples.data();
        input.size = samples.size();
        input.width = input.height = input.stride = 2;
        input.pixelFormat = GraphicsImagePixelFormat::Mono8;
        GraphicsFrameAssembler builder;
        auto image = writeGraphicsImage(builder,input);
        QVERIFY(image.isValid());
        builder.addImage("primary",std::move(image));
        auto frame = std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        int saveErrors = 0;
        auto previousMessagePresenter = GraphicsEngineMessageBox::setPresenter({
            {},
            [&](QWidget*,const QString&,const QString&,const QString&) { ++saveErrors; }
        });
        const auto restore = qScopeGuard([&] {
            GraphicsEngineFileDialog::setPresenter({});
            GraphicsEngineMessageBox::setPresenter(std::move(previousMessagePresenter));
        });
        int openDialogs = 0, saveDialogs = 0;
        QString openFilters, saveFilters;
        QString openPath = imagePath;
        QString savePath = imagePath;
        GraphicsEngineFileDialog::setPresenter({
            [&](QWidget*,const QString&,const QString&,const QString& filters) {
                ++openDialogs; openFilters = filters; return openPath;
            },
            [&](QWidget*,const QString&,const QString&,const QString& filters,QString*) {
                ++saveDialogs; saveFilters = filters; return savePath;
            }
        });
        auto* toolbar = viewer.findChild<QToolBar*>(QStringLiteral("EngineToolBar"));
        QVERIFY(toolbar);
        const auto action = [toolbar](const QString& text) -> QAction* {
            for (auto* item : toolbar->actions()) if (item->text() == text) return item;
            return nullptr;
        };
        auto* open = action(QStringLiteral("Open"));
        auto* save = action(QStringLiteral("Save"));
        QSignalSpy saveStarted(&viewer,&GraphicsViewer::saveStarted);
        QSignalSpy saveFinished(&viewer,&GraphicsViewer::saveFinished);
        QSignalSpy loadStarted(&viewer,&GraphicsViewer::longTaskStarted);
        int loaded = 0;
        connect(&viewer,&GraphicsViewer::fileFrameDisplayed,&viewer,[&](const auto&) { ++loaded; });
        QVERIFY(open && open->isVisible() && save && save->isVisible());
        viewer.saveCurrentImage();
        QTRY_COMPARE_WITH_TIMEOUT(saveFinished.size(),1,graphics_test::hangLimitMs);
        QCOMPARE(saveStarted.size(),1);
        QCOMPARE(saveDialogs,1);
        QVERIFY(saveFinished.first().at(2).toBool());
        const QImage saved(imagePath);
        QVERIFY(!saved.isNull());
        QCOMPARE(saved.size(),QSize(2,2));
        QCOMPARE(qGray(saved.pixel(1,1)),134);
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded,1,graphics_test::hangLimitMs);
        QCOMPARE(openDialogs,1);
        QVERIFY(openFilters.contains(QStringLiteral("*.png")));
        QVERIFY(openFilters.contains(QStringLiteral("*.xyz")));
        QVERIFY(openFilters.contains(QStringLiteral("*.pgm")));
        QVERIFY(openFilters.contains(QStringLiteral("*.gfd")));
        const auto qtReaders = QImageReader::supportedImageFormats();
        QCOMPARE(openFilters.contains(QStringLiteral("*.webp")), qtReaders.contains("webp"));
        QCOMPARE(openFilters.contains(QStringLiteral("*.jpeg")), qtReaders.contains("jpeg"));

        auto restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && restored->root->images().size() == 1);
        QCOMPARE(restored->root->images().front().payload.data()[
                     restored->root->images().front().payload.stride + 1], std::uint8_t{134});

        savePath = tiffPath;
        viewer.saveCurrentImage();
        QTRY_COMPARE_WITH_TIMEOUT(saveFinished.size(),2,graphics_test::hangLimitMs);
        QVERIFY(saveFinished.last().at(2).toBool());
        openPath = tiffPath;
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded,2,graphics_test::hangLimitMs);
        restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && restored->root->images().size() == 1);
        QCOMPARE(restored->root->images().front().payload.data()[
                     restored->root->images().front().payload.stride + 1], std::uint8_t{134});
        QVERIFY(openFilters.contains(QStringLiteral("*.tif")));

        openPath = xyzPath;
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded,3,graphics_test::hangLimitMs);
        restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && restored->root->pointClouds().size() == 1);
        QCOMPARE(restored->root->pointClouds().front().payload.xyz[11],16.f);

        openPath = depthPath;
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded,4,graphics_test::hangLimitMs);
        restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && restored->root->ranges().size() == 1);
        QCOMPARE(loadedRangeValue(*restored->root, restored->root->ranges().front().payload, 1, 1), 515.0);

        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        savePath = gfdPath;
        save->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(saveFinished.size(),3,graphics_test::hangLimitMs);
        QCOMPARE(saveDialogs,3);
        QVERIFY(saveFinished.last().at(2).toBool());
        QVERIFY(saveFilters.startsWith(QStringLiteral("GraphicsFrame (*.gfd)")));
        QFile gfd(gfdPath);
        QVERIFY(gfd.open(QIODevice::ReadOnly));
        QByteArray expectedHeader("GFR2\0",5);
        for (const unsigned component : {unsigned(GRAPHICSENGINE_FILE_VERSION_MAJOR),
                                         unsigned(GRAPHICSENGINE_FILE_VERSION_MINOR),
                                         unsigned(GRAPHICSENGINE_FILE_VERSION_PATCH)})
        {
            expectedHeader.append(static_cast<char>(component & 0xffu));
            expectedHeader.append(static_cast<char>((component >> 8) & 0xffu));
        }
        QCOMPARE(gfd.read(expectedHeader.size()),expectedHeader);
        gfd.close();

        openPath = gfdPath;
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(loaded,5,graphics_test::hangLimitMs);
        restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && restored->root->ranges().size() == 1);
        QCOMPARE(loadedRangeValue(*restored->root, restored->root->ranges().front().payload, 1, 1), 515.0);

#ifdef GRAPHICSENGINE_TEST_VTK_FILE_ADDON
        QVERIFY(GraphicsSceneFileLoader::supportsFile(imagePath)); // explicit depth PNG
        for (const auto* pattern : {"*.ply", "*.stl", "*.obj", "*.vtp", "*.vti", "*.vts"})
            QVERIFY(openFilters.contains(QLatin1String(pattern)));
        QVERIFY(saveFilters.contains(QStringLiteral("*.ply")));
        viewer.loadFile(geometryPath);
        QTRY_COMPARE_WITH_TIMEOUT(loaded,6,graphics_test::hangLimitMs);
        restored = viewer.activeSourceSnapshot();
        QVERIFY(restored && restored->root && !restored->root->surfaces().empty());
        QCOMPARE(restored->root->surfaces().front().payload.xyz[8],3.f);
#else
        QVERIFY(!GraphicsSceneFileLoader::supportsFile(imagePath)); // image Open worked above
        for (const auto* pattern : {"*.ply", "*.stl", "*.obj", "*.vtp", "*.vti", "*.vts"})
            QVERIFY(!openFilters.contains(QLatin1String(pattern)));
        QVERIFY(!saveFilters.contains(QStringLiteral("*.ply")));
        auto noVtkContext = GraphicsFrameContext::local();
        const auto refused = GraphicsSceneFileLoader::load(geometryPath, noVtkContext);
        QCOMPARE(refused.error,GraphicsSceneFileError::UnsupportedExtension);
        QVERIFY(refused.diagnostic.contains(QStringLiteral("VTK file I/O add-on")));
        const auto count = loadStarted.size();
        viewer.loadFile(geometryPath);
        QCOMPARE(loaded,5);
        QCOMPARE(loadStarted.size(),count);
        QVERIFY(viewer.activeSourceSnapshot()->root == restored->root);

        // An explicit suffix cannot bypass the Save dialog's capability list.
        savePath = temporary.filePath(QStringLiteral("not-written.vts"));
        save->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(saveFinished.size(),4,graphics_test::hangLimitMs);
        QVERIFY(!saveFinished.last().at(2).toBool());
        QVERIFY(!QFileInfo::exists(savePath));
        QCOMPARE(saveErrors,1);
#endif
    }

    void scalarImageReadsTheActuallySubmittedFrame_data()
    {
        QTest::addColumn<bool>("perspective");
        QTest::newRow("parallel") << false;
        QTest::newRow("perspective") << true;
    }

    void scalarImageReadsTheActuallySubmittedFrame()
    {
        QFETCH(bool,perspective);
        auto context = GraphicsFrameContext::local();
        GraphicsViewer viewer(context);
        viewer.setWindowTitle(QStringLiteral("GE native Viewer value verification"));
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));

        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend = viewer3DBackend(viewer);
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        QVERIFY(native && backend && readout);
        QCOMPARE(viewer.setFrame(scalarFrame(4294967295U)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        GraphicsCameraState camera;
        camera.parallelProjection = !perspective;
        camera.viewAngle = 5.725;
        camera.parallelScale = 2;
        camera.focalPoint = {.5,.5,4294967295.0};
        camera.position = {.5,.5,4294967335.0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,200};
        QVERIFY(viewer.set3DCamera(camera));
        QSignalSpy completed(backend,SIGNAL(renderFinished()));
        QVERIFY(completed.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(!completed.isEmpty(),graphics_test::hangLimitMs);

        const QPoint pick{native->width() / 2 - native->height() / 8 + 3,
                          native->height() / 2 + native->height() / 8 - 3};
        const auto picture = native->grabFramebuffer();
        QVERIFY(!picture.isNull());
        const auto x = pick.x() * picture.width() / native->width();
        const auto y = pick.y() * picture.height() / native->height();
        QVERIFY(picture.pixel(x,y) != picture.pixel(1,1));

        const auto a = native->property("submittedInspectionRevision").toULongLong();
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        const QString valueA = QStringLiteral("Pixel [0, 0]  Value 4294967295");
        const QString valueB = QStringLiteral("Pixel [0, 0]  Value 4294967294");

        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,pick);
        QVERIFY(!values.isEmpty());
        QCOMPARE(values.last().at(0).toString(),valueA);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),valueA,graphics_test::hangLimitMs);
        const auto marker = [&] { return markerCenter(native->grab().toImage(),native->size()); };
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),pick).length()<8.,graphics_test::hangLimitMs);

        // A real GraphicsViewer ingress transaction stages B, but the QWidget
        // cannot submit it until the test releases updates.
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(scalarFrame(4294967294U)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong() > a,graphics_test::hangLimitMs);
        const auto b = native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),a);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,pick);
        QCOMPARE(values.last().at(0).toString(),valueA);
        native->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),b,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(!marker() && readout->text().isEmpty(),graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,pick);
        QCOMPARE(values.last().at(0).toString(),valueB);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),valueB,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),pick).length()<8.,graphics_test::hangLimitMs);
        qInfo() << "Actual GraphicsViewer submitted readout changed only once B painted:" << valueA << valueB;

        viewer.setDisplayMode(GraphicsDisplayMode::Image2D);
        QTRY_VERIFY_WITH_TIMEOUT(!native->isVisible(),graphics_test::hangLimitMs);
    }

    void derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole_data()
    {
        QTest::addColumn<bool>("perspective");
        QTest::newRow("parallel") << false;
        QTest::newRow("perspective") << true;
    }

    void derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole()
    {
        QFETCH(bool, perspective);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setWindowTitle(QStringLiteral("GE native Viewer Range verification"));
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(native && readout && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());

        QCOMPARE(viewer.setFrame(rangeFrame(350.f, 101, 11.f)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        GraphicsCameraState camera;
        camera.parallelProjection = !perspective;
        camera.viewAngle = 11.25;
        camera.parallelScale = 2;
        camera.position = {0,0,20};
        camera.focalPoint = {0,0,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,200};
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);

        const QPoint hit{native->width() / 2 - native->height() / 4 + 5,
                         native->height() / 2 + native->height() / 4 - 5};
        const QPoint hole{native->width() / 2 + native->height() / 4 - 8,
                          native->height() / 2 - native->height() / 4 + 8};
        const auto picture = native->grabFramebuffer();
        QVERIFY(!picture.isNull());
        const auto drawPixel = [&](QPoint point) {
            return picture.pixel(point.x() * picture.width() / native->width(),
                                 point.y() * picture.height() / native->height());
        };
        QVERIFY(drawPixel(hit) != picture.pixel(1,1));
        QCOMPARE(drawPixel(hole),picture.pixel(1,1));
        const QString valueA = QStringLiteral("Sample 0  X -1000.000  Y -1000.000 (\u00B5m)  Z -300.000 \u00B5m  Intensity 11");
        const QString valueB = QStringLiteral("Sample 0  X -1000.000  Y -1000.000 (\u00B5m)  Z -100.000 \u00B5m  Intensity 29");
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),valueA,graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hole);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);

        const auto a = native->property("submittedInspectionRevision").toULongLong();
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(rangeFrame(450.f, 202, 29.f)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong() > a,graphics_test::hangLimitMs);
        const auto b = native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),a);
        const auto emitted = values.size();
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        // A busy label can legitimately obscure pointer text until B submits.
        QVERIFY(values.size() > emitted);
        QCOMPARE(values.last().at(0).toString(),valueA);

        native->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),b,graphics_test::hangLimitMs);
        // Existing organized-view contract: the current pick follows the same
        // original sample on the submitted frame without a second mouse click.
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),valueB,graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),valueB,graphics_test::hangLimitMs);
        qInfo() << "Real derived Range click, only after submit:" << logged(valueA) << logged(valueB);
    }

    void detachedRangeDrawsAfterDetachNewFrameAndAttachBack()
    {
        struct Canvas { QRhiWidget* rhi = nullptr; QWidget* widget = nullptr; std::function<QImage()> capture; };
        const auto canvasOf = [](GraphicsViewer& viewer) {
            Canvas canvas;
            canvas.rhi = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
            canvas.widget = canvas.rhi;
            canvas.capture = [rhi = canvas.rhi] { return rhi->grabFramebuffer(); };
            return canvas;
        };
        // Exactly the corner missing from the expected frame shows the background.
        const auto shows = [](const Canvas& canvas, std::size_t missingCorner) {
            const auto image = canvas.capture();
            if (image.isNull()) return false;
            const double millimeter = image.height() / 4.;  // parallelScale 2
            const auto background = image.pixel(1,1);
            for (const std::size_t corner : {0U,2U,6U,8U}) {
                const double x = corner % 3 == 0 ? -.9 : .9;
                const double y = corner / 3 == 0 ? -.9 : .9;
                const QPoint at(qRound(image.width() / 2. + x * millimeter),
                                qRound(image.height() / 2. - y * millimeter));
                if ((image.pixel(at) == background) != (corner == missingCorner)) return false;
            }
            return true;
        };
        const auto prepare = [](GraphicsViewer& viewer) {
            viewer.setAttribute(Qt::WA_ShowWithoutActivating);
            viewer.resize(740,520);
            viewer.show();
            return QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs);
        };

        GraphicsViewer origin(GraphicsFrameContext::local());
        std::unique_ptr<GraphicsViewer> detached;
        origin.setDetachedViewPlacement([&](GraphicsViewer* view, const QString&) {
            detached.reset(view);
            return true;
        });
        QVERIFY(prepare(origin));
        QCOMPARE(origin.setFrame(cornerlessRangeFrame(0)).status, GraphicsSubmitStatus::Accepted);
        origin.setDisplayMode(GraphicsDisplayMode::Surface3D);
        const auto originCanvas = canvasOf(origin);
        QVERIFY(originCanvas.widget);
        QTRY_VERIFY_WITH_TIMEOUT(origin.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 2;
        camera.position = {0,0,20};
        camera.focalPoint = {0,0,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,200};
        QVERIFY(origin.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(origin.presentationStats().rendered > 0,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(shows(originCanvas,0),graphics_test::hangLimitMs);

        // The Range is the first tab. Each step waits for a presented render
        // before the first capture, because a capture also draws.
        auto* strip = origin.findChild<QTabBar*>(QStringLiteral("GraphicsSourceTabBar"));
        QVERIFY(strip && strip->count() == 2 && strip->currentIndex() == 0);
        auto* buttons = strip->tabButton(0,QTabBar::RightSide);
        auto* detach = buttons ? buttons->findChild<QToolButton*>(QStringLiteral("GraphicsSourceTabDetachButton")) : nullptr;
        QVERIFY(detach);
        detach->click();
        QTRY_VERIFY_WITH_TIMEOUT(detached != nullptr,graphics_test::hangLimitMs);
        QVERIFY(prepare(*detached));
        const auto detachedCanvas = canvasOf(*detached);
        QVERIFY(detachedCanvas.widget);
        QCOMPARE(detachedCanvas.rhi != nullptr,originCanvas.rhi != nullptr);
        QCOMPARE(detached->displayMode(),GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(detached->presentationStats().rendered > 0,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(shows(detachedCanvas,0),graphics_test::hangLimitMs);

        const auto detachedRendered = detached->presentationStats().rendered;
        QCOMPARE(origin.setFrame(cornerlessRangeFrame(2)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(detached->presentationStats().rendered > detachedRendered,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(shows(detachedCanvas,2),graphics_test::hangLimitMs);

        // Attach Back alone must draw the frame received while detached.
        auto originRendered = origin.presentationStats().rendered;
        QVERIFY(detached->attachBack());
        QTRY_VERIFY_WITH_TIMEOUT(originCanvas.widget->isVisible(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(origin.presentationStats().rendered > originRendered,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(shows(originCanvas,2),graphics_test::hangLimitMs);

        originRendered = origin.presentationStats().rendered;
        QCOMPARE(origin.setFrame(cornerlessRangeFrame(8)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(origin.presentationStats().rendered > originRendered,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(shows(originCanvas,8),graphics_test::hangLimitMs);
        qInfo() << "Detach, new frame and Attach Back drawn by" << "RHI";
    }

    void cameraGesturesMatchTrackballDirection_data()
    {
        QTest::addColumn<int>("gesture");
        QTest::addColumn<int>("direction");
        QTest::addColumn<bool>("reflected");
        const std::array modes{"horizontal-orbit","vertical-orbit","middle-pan","shift-pan","wheel","vertical-command"};
        for (const bool mirror : {false,true}) {
            for (int mode = 0; mode < int(modes.size()); ++mode) {
                for (const int sign : {1,-1}) {
                    const auto id = QByteArray(modes[mode]) + (mirror ? "-reflected" : "-direct")
                        + (sign > 0 ? "-positive" : "-negative");
                    QTest::newRow(id.constData()) << mode << sign << mirror;
                }
            }
        }
    }

    void cameraGesturesMatchTrackballDirection()
    {
        QFETCH(int,gesture);
        QFETCH(int,direction);
        QFETCH(bool,reflected);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QWidget* canvas = native;
        QVERIFY(canvas);
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{-1,-1,0, 1,-1,.2f, -1,1,0, 1,1,.2f});
        auto indices = builder.adopt(std::vector<std::uint32_t>{0,1,2,1,3,2});
        QVERIFY(xyz && indices);
        mesh.xyz = std::move(xyz).value();
        mesh.triangles = std::move(indices).value();
        builder.addSurface("primary",std::move(mesh));
        if (reflected) {
            RangeFrame grid;
            grid.width = grid.height = 2;
            grid.lengthUnit = GraphicsLengthUnit::Micrometer;
            grid.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            grid.xOffset = grid.yOffset = -1000.;
            grid.xScale = grid.yScale = 2000.;
            auto depth = builder.adopt(std::vector<float>(4,0.f));
            QVERIFY(depth);
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 2, 2);
            samples.add(depth.value(), GraphicsChannelRole::CoordinateC, grid.z.samples);
            auto& source = builder.content().surfaces.back();
            source.descriptor.groupId = "file-grid";
            source.descriptor.sourceGridResourceId = "grid";
            InitialView3D hint;
            hint.lookDirection = {0,0,-1};
            hint.viewUp = {0,1,0};
            hint.parallelProjection = true;
            source.initialView = hint;
            builder.addRange("grid",std::move(grid),"Grid","file-grid");
            builder.content().fileOrigin.loaded = true;
            builder.content().fileOrigin.component = GraphicsFrameComponent::Surface;
        }
        auto frame = std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->isVisible() && viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        const auto capture = [&]() -> QImage {
            return native->grabFramebuffer();
        };
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection = gesture != 4;
        camera.parallelScale = 1.5;
        camera.viewAngle = 25.;
        camera.position = {0,0,12.1};
        camera.focalPoint = {0,0,.1};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,35.};
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(paintedSamples(capture()) > 100,graphics_test::hangLimitMs);
        const auto before = viewer.viewState().camera3D;
        QVERIFY(before);
        const QPointF start = canvas->rect().center();
        if (gesture == 5) {
            QVERIFY(viewer.adjust3DCamera(0.,12.*direction,1.));
        } else if (gesture == 4) {
            QWheelEvent wheel(start,canvas->mapToGlobal(start),{},QPoint(0,120*direction),
                Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
            QCoreApplication::sendEvent(canvas,&wheel);
        } else {
            const bool horizontal = gesture == 0 || gesture == 2;
            const auto end = start + (horizontal ? QPointF(30*direction,0) : QPointF(0,30*direction));
            const auto button = gesture == 2 ? Qt::MiddleButton : Qt::LeftButton;
            const auto mods = gesture == 3 ? Qt::ShiftModifier : Qt::NoModifier;
            QMouseEvent press(QEvent::MouseButtonPress,start,canvas->mapToGlobal(start),button,button,mods);
            QMouseEvent move(QEvent::MouseMove,end,canvas->mapToGlobal(end),Qt::NoButton,button,mods);
            QMouseEvent release(QEvent::MouseButtonRelease,end,canvas->mapToGlobal(end),button,Qt::NoButton,mods);
            QCoreApplication::sendEvent(canvas,&press);
            QCoreApplication::sendEvent(canvas,&move);
            QCoreApplication::sendEvent(canvas,&release);
        }
        const auto after = viewer.viewState().camera3D;
        QVERIFY(after);
        const auto subtract = [](const auto& a,const auto& b) {
            return std::array<double,3>{a[0]-b[0],a[1]-b[1],a[2]-b[2]};
        };
        const auto eye = subtract(after->position,before->position);
        const auto focus = subtract(after->focalPoint,before->focalPoint);
        const auto distance = [&subtract](const auto& state) {
            const auto look = subtract(state.position,state.focalPoint);
            return std::hypot(look[0],look[1],look[2]);
        };
        const bool horizontal = gesture == 0 || gesture == 2;
        // Programmatic elevation is already expressed in camera space.
        const double expectedSign = horizontal || (reflected && gesture != 5) ? -direction : direction;
        qInfo() << "CAMERA_TRACKBALL" << "RHI"
                << QTest::currentDataTag() << "eye" << eye[0] << eye[1] << eye[2]
                << "focus" << focus[0] << focus[1] << focus[2];
        if (gesture <= 1 || gesture == 5) {
            QCOMPARE(after->focalPoint,before->focalPoint);
            QVERIFY(std::abs(distance(*after)-distance(*before)) < 1.e-4);
            QVERIFY(std::abs(eye[horizontal ? 1 : 0]) < 1.e-4);
            QVERIFY2(eye[horizontal ? 0 : 1]*expectedSign > .1,
                     "The eye must orbit in the same direction as the legacy trackball.");
        } else if (gesture <= 3) {
            QVERIFY(std::abs(distance(*after)-distance(*before)) < 1.e-4);
            for (int i = 0; i < 3; ++i) QVERIFY(std::abs(eye[i]-focus[i]) < 1.e-4);
            QVERIFY(focus[horizontal ? 0 : 1]*expectedSign > .01);
        } else {
            QCOMPARE(after->focalPoint,before->focalPoint);
            QVERIFY((distance(*after)-distance(*before))*direction < -.1);
        }
        QVERIFY(!capture().isNull());
    }

    void refitsClipDepthWithoutChangingTheCurrentPose()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        QVERIFY(native && readout);
        QCOMPARE(viewer.setFrame(rangeFrame(350,101,11)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 2;
        camera.position = {0,0,20};
        camera.focalPoint = {0,0,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,30};
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        QCOMPARE(viewer.viewState().camera3D->clippingRange, camera.clippingRange);
        const QPoint hit{native->width() / 2 - native->height() / 4 + 5,
                         native->height() / 2 + native->height() / 4 - 5};
        for (const auto& frame : std::array{
                 std::tuple{350.f, std::uint16_t{101}, "-300.000", true},
                 std::tuple{-99500.f, std::uint16_t{202}, "-200000.000", true},
                 std::tuple{15500.f, std::uint16_t{303}, "30000.000", false},
                 std::tuple{10495.f, std::uint16_t{404}, "19990.000", true}}) {
            const auto [depth, raw, expectedZ, visible] = frame;
            if (raw != 101) {
                const auto previous = native->property("submittedInspectionRevision").toULongLong();
                QCOMPARE(viewer.setFrame(rangeFrame(depth,raw,11)).status, GraphicsSubmitStatus::Accepted);
                QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > previous,graphics_test::hangLimitMs);
            }
            QVERIFY(viewer.viewState().camera3D.has_value());
            const auto actual = *viewer.viewState().camera3D;
            QCOMPARE(actual.position, camera.position);
            QCOMPARE(actual.focalPoint, camera.focalPoint);
            QCOMPARE(actual.viewUp, camera.viewUp);
            QCOMPARE(actual.parallelScale, camera.parallelScale);
            QCOMPARE(actual.parallelProjection, camera.parallelProjection);
            const auto picture = native->grabFramebuffer();
            QVERIFY(!picture.isNull());
            const auto painted = picture.pixel(hit.x() * picture.width() / native->width(),
                                                hit.y() * picture.height() / native->height());
            QVERIFY2((painted != picture.pixel(1,1)) == visible,
                qPrintable(QStringLiteral("Expected actual framebuffer visibility=%1 for Range sample %2").arg(visible).arg(raw)));
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
            const QString expected = visible ? QStringLiteral("Sample 0  X -1000.000  Y -1000.000 (\u00B5m)  Z %1 \u00B5m  Intensity 11")
                                                    .arg(QString::fromLatin1(expectedZ)) : QString{};
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),expected,graphics_test::hangLimitMs);
        }
    }

    void largeRangeOffsetsPreserveLocalGeometryAndExactSamples_data()
    {
        QTest::addColumn<bool>("pointCloud");
        QTest::newRow("surface") << false;
        QTest::newRow("point-cloud") << true;
    }

    void largeRangeOffsetsPreserveLocalGeometryAndExactSamples()
    {
        QFETCH(bool, pointCloud);
        using Rgb = std::array<std::uint8_t, 3>;
        constexpr Rgb rgbA{201,30,10}, rgbB{35,56,187};
        const auto makeFrame = [](float depth, std::uint16_t raw, std::optional<Rgb> firstColor,
                                  std::optional<float> confidence, bool confidenceValid = true) {
            RangeFrame range;
            range.width = range.height = 2;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.xOffset = 1000000.007;
            range.yOffset = -999999.994;
            range.z.offset = 1000000.011;
            range.xScale = range.yScale = .020;
            range.z.scale = .009;
            (void)raw;
            GraphicsFrameAssembler builder;
            auto z = builder.adopt(std::vector<float>(4,depth));
            if (!z) return GraphicsFrame{};
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 2, 2);
            samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
            if (firstColor) {
                auto rgb = builder.adopt(std::vector<std::uint8_t>{
                    (*firstColor)[0],(*firstColor)[1],(*firstColor)[2],50,62,170,
                    70,210,30,100,41,210});
                if (!rgb) return GraphicsFrame{};
                samples.add(rgb.value(), {{GraphicsChannelRole::Red, &range.color.red},
                                          {GraphicsChannelRole::Green, &range.color.green},
                                          {GraphicsChannelRole::Blue, &range.color.blue}});
            }
            if (confidence) {
                auto values = builder.adopt(std::vector<float>{*confidence, .25f, .75f, 1.f});
                auto valid = builder.adopt(std::vector<std::uint8_t>{
                    static_cast<std::uint8_t>(confidenceValid),1,1,1});
                if (!values || !valid) return GraphicsFrame{};
                samples.add(values.value(), GraphicsChannelRole::Confidence, range.confidence.samples);
                samples.add(valid.value(), GraphicsChannelRole::Validity, range.confidence.validity);
            }
            builder.addRange("primary",std::move(range));
            auto frame = std::move(builder).publish();
            return frame ? std::move(frame).value() : GraphicsFrame{};
        };
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(native && readout && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        QCOMPARE(viewer.setFrame(makeFrame(1,101,rgbA,.5f)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(pointCloud ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        const auto pixels = native->grabFramebuffer().size();
        QVERIFY(!pixels.isEmpty());
        const QPoint hit{native->width()/2,native->height()/2};
        const int px = hit.x()*pixels.width()/native->width();
        const int py = hit.y()*pixels.height()/native->height();
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = .035;
        camera.focalPoint = {1000000.007,-999999.994,1000000.020};
        if (!pointCloud) {
            // A true interior hit, strictly closer to original sample zero.
            camera.focalPoint[0] += .003;
            camera.focalPoint[1] += .003;
        } else {
            const double x = 2.0 * (px + .5) / pixels.width() - 1.0;
            const double y = 1.0 - 2.0 * (py + .5) / pixels.height();
            camera.focalPoint[0] -= x * camera.parallelScale * double(pixels.width())/pixels.height();
            camera.focalPoint[1] -= y * camera.parallelScale;
        }
        camera.position = camera.focalPoint;
        camera.position[2] += .8;
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.05,2};
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);

        const QString prefix = QStringLiteral("Sample 0  X 1000000.007  Y -999999.994 (mm)  Z ");
        const QString textA = prefix + QStringLiteral("1000000.020 mm  Confidence 0.5  RGB [201, 30, 10]");
        const QString textB = prefix + QStringLiteral("1000000.029 mm  Confidence 0.50000006  RGB [35, 56, 187]");
        const auto pictureA = native->grabFramebuffer();
        QCOMPARE(pictureA.size(),pixels);
        if (pointCloud) QCOMPARE(pictureA.pixelColor(px,py).rgb(), QColor(201,30,10).rgb());
        else QVERIFY(pictureA.pixel(px,py) != pictureA.pixel(1,1));
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),textA,graphics_test::hangLimitMs);

        const auto revisionA = native->property("submittedInspectionRevision").toULongLong();
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(makeFrame(2,202,rgbB,std::nextafter(.5f,1.f))).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong() > revisionA,graphics_test::hangLimitMs);
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),revisionA);
        // A fresh pick still reads A while B is queued. The busy overlay
        // can cover the readout temporarily, so inspect the emitted text.
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
        QVERIFY(!values.isEmpty());
        QVERIFY(values.last().at(0).toString().isEmpty());
        const auto beforePick = values.size();
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QVERIFY(values.size() > beforePick);
        QCOMPARE(values.last().at(0).toString(),textA);
        native->setUpdatesEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > revisionA,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),textB,graphics_test::hangLimitMs);
        const auto pictureB = native->grabFramebuffer();
        QCOMPARE(pictureB.size(),pixels);
        if (pointCloud) QCOMPARE(pictureB.pixelColor(px,py).rgb(), QColor(35,56,187).rgb());
        else QVERIFY(pictureB.pixel(px,py) != pictureB.pixel(1,1));

        const auto revisionB = native->property("submittedInspectionRevision").toULongLong();
        QCOMPARE(viewer.setFrame(makeFrame(3,303,std::nullopt,.75f,false)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > revisionB,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),prefix + QStringLiteral("1000000.038 mm"),graphics_test::hangLimitMs);
        const auto revisionC = native->property("submittedInspectionRevision").toULongLong();
        QCOMPARE(viewer.setFrame(makeFrame(4,404,std::nullopt,0.f)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > revisionC,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),prefix + QStringLiteral("1000000.047 mm  Confidence 0"),graphics_test::hangLimitMs);
        const auto revisionD = native->property("submittedInspectionRevision").toULongLong();
        QCOMPARE(viewer.setFrame(makeFrame(5,505,std::nullopt,std::nullopt)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > revisionD,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),prefix + QStringLiteral("1000000.056 mm"),graphics_test::hangLimitMs);
    }

    void orbitRefitsClipDepthForAFlatRange_data()
    {
        QTest::addColumn<bool>("liveBoundsChange");
        QTest::newRow("first-frame") << false;
        QTest::newRow("after-live-bounds-change") << true;
    }

    void orbitRefitsClipDepthForAFlatRange()
    {
        QFETCH(bool, liveBoundsChange);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        QCOMPARE(viewer.setFrame(rangeFrame(350,101,11)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        if (liveBoundsChange) {
            const auto previous = native->property("submittedInspectionRevision").toULongLong();
            QCOMPARE(viewer.setFrame(rangeFrame(450,202,11)).status, GraphicsSubmitStatus::Accepted);
            QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > previous,graphics_test::hangLimitMs);
        }
        const auto baseline = paintedSamples(native->grabFramebuffer());
        QVERIFY(baseline > 100);
        const auto before = viewer.viewState().camera3D;
        QVERIFY(before);

        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        const QPoint first{native->width()/2, native->height()/2};
        const QPoint last = first + QPoint{native->width()/7,-native->height()/12};
        QTest::mousePress(native,Qt::LeftButton,Qt::NoModifier,first);
        QMouseEvent motion(QEvent::MouseMove,last,native->mapToGlobal(last),Qt::NoButton,
                           Qt::LeftButton,Qt::NoModifier,QPointingDevice::primaryPointingDevice());
        QCoreApplication::sendEvent(native,&motion);
        QTest::mouseRelease(native,Qt::LeftButton,Qt::NoModifier,last);
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto after = viewer.viewState().camera3D;
        QVERIFY(after);
        QVERIFY(after->position != before->position);
        QCOMPARE(after->focalPoint, before->focalPoint);
        QCOMPARE(after->parallelProjection, before->parallelProjection);
        QCOMPARE(after->parallelScale, before->parallelScale);
        const auto coverage = paintedSamples(native->grabFramebuffer());
        QVERIFY2(coverage > baseline / 3, qPrintable(QStringLiteral("Flat range coverage after orbit: %1 vs %2").arg(coverage).arg(baseline)));
    }

    void pointCloudPointSizeUsesLogicalPixelsAndSubmittedFootprint()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend = viewer3DBackend(viewer);
        auto* width = viewer.findChild<QDoubleSpinBox*>(QStringLiteral("GraphicsSettingsPointCloudPointSize"));
        QVERIFY(native && backend && width);
        QCOMPARE(width->value(),1.);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        QCOMPARE(viewer.setFrame(overlappingGeometry(false,false)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        const auto framebuffer = native->grabFramebuffer().size();
        QVERIFY(!framebuffer.isEmpty());
        const QPoint hit{native->width()/2,native->height()/2};
        const QPoint pixel{hit.x() * framebuffer.width() / native->width(),
                           hit.y() * framebuffer.height() / native->height()};
        const double rx = double(framebuffer.width()) / native->width();
        const double ry = double(framebuffer.height()) / native->height();
        const double x = 2. * (pixel.x() + .5) / framebuffer.width() - 1.;
        const double y = 1. - 2. * (pixel.y() + .5) / framebuffer.height();
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 2.;
        const double cx = 1000. - x * camera.parallelScale * double(framebuffer.width()) / framebuffer.height();
        const double cy = -2000. - y * camera.parallelScale;
        camera.position = {cx,cy,25};
        camera.focalPoint = {cx,cy,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,23.}; // Only the red original point is visible.
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);

        const QColor source(201,30,10);
        const auto footprint = [&](const QImage& image) {
            QRect covered;
            if (!image.isNull()) {
                const auto area = image.rect().intersected(QRect(pixel - QPoint(60,60),QSize(121,121)));
                for (int row = area.top(); row <= area.bottom(); ++row)
                    for (int col = area.left(); col <= area.right(); ++col)
                        if (image.pixelColor(col,row) == source)
                            covered = covered.united(QRect(col,row,1,1));
            }
            return covered.size();
        };
        const auto pixelsFor = [&](int width) {
            return QSize(std::max(1,qRound(width * rx)),std::max(1,qRound(width * ry)));
        };
        const auto before = footprint(native->grabFramebuffer());
        auto count = submitted.size();
        width->setValue(13.);
        QCOMPARE(viewer.pointCloudRenderOptions().pointSize,13.);
        const auto enlarged = footprint(native->grabFramebuffer());
        qInfo() << "Native point extent at scale" << rx << ry << ": 1 / 13 logical pixels =" << before << enlarged;
        QCOMPARE(enlarged,pixelsFor(13));
        QCOMPARE(before,pixelsFor(1));
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);

        const auto click = [&](QPoint at) {
            QMouseEvent press(QEvent::MouseButtonPress,at,native->mapToGlobal(at),
                              Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease,at,native->mapToGlobal(at),
                                Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(native,&press);
            QCoreApplication::sendEvent(native,&release);
        };
        const auto near = hit + QPoint(3,2);
        const auto exact = QStringLiteral("Point 1  X 1000000.000  Y -2000000.000  Z 4000.000 \u00B5m  RGB [201, 30, 10]");
        click(near);
        QVERIFY(!values.isEmpty());
        QCOMPARE(values.last().at(0).toString(),exact);

        count = submitted.size();
        native->setUpdatesEnabled(false);
        width->setValue(1.);
        QCOMPARE(submitted.size(),count);
        click(hit + QPoint(14,14));
        QVERIFY(values.last().at(0).toString().isEmpty());
        const auto changed = values.size();
        click(near);
        QCOMPARE(values.size(),changed + 1);
        QCOMPARE(values.last().at(0).toString(),exact);

        native->setUpdatesEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
        QCOMPARE(footprint(native->grabFramebuffer()),pixelsFor(1));
        click(near);
        QVERIFY(values.last().at(0).toString().isEmpty());
        click(hit);
        QCOMPARE(values.last().at(0).toString(),exact);

        for (const auto [setting, rounded] : {std::pair{8.4,8}, std::pair{8.6,9}}) {
            count = submitted.size();
            width->setValue(setting);
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            QCOMPARE(footprint(native->grabFramebuffer()),pixelsFor(rounded));
        }
    }

    void perspectiveDollyRefitsClipDepthAfterAnExplicitCamera()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        QCOMPARE(viewer.setFrame(rangeFrame(350,101,11)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection = false;
        camera.viewAngle = 30;
        camera.position = {0,0,8};
        camera.focalPoint = {0,0,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {8.295,8.305};
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto before = viewer.viewState().camera3D;
        QVERIFY(before);
        QCOMPARE(before->clippingRange, camera.clippingRange);
        const auto baseline = paintedSamples(native->grabFramebuffer());
        QVERIFY(baseline > 100);

        submitted.clear();
        const QPoint center{native->width()/2,native->height()/2};
        QWheelEvent wheel(center,native->mapToGlobal(center),{},QPoint(0,120),Qt::NoButton,
                          Qt::NoModifier,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(native,&wheel);
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto after = viewer.viewState().camera3D;
        QVERIFY(after && !after->parallelProjection);
        QVERIFY(after->position[2] < before->position[2]);
        QCOMPARE(after->focalPoint, before->focalPoint);
        QCOMPARE(after->viewAngle, before->viewAngle);
        const auto coverage = paintedSamples(native->grabFramebuffer());
        QVERIFY2(coverage > baseline, qPrintable(QStringLiteral("Perspective dolly coverage: %1 vs %2").arg(coverage).arg(baseline)));
    }

    void perspectiveNearPlanePreservesNearSurfaceAndPick_data()
    {
        QTest::addColumn<float>("gap");
        QTest::addColumn<bool>("farFirst");
        for (const float gap : {1.f, .02f})
            for (const bool farFirst : {true, false})
                QTest::newRow(qPrintable(QStringLiteral("gap %1 farFirst %2").arg(gap).arg(farFirst))) << gap << farFirst;
    }

    void perspectiveNearPlanePreservesNearSurfaceAndPick()
    {
        QFETCH(float, gap);
        QFETCH(bool, farFirst);
        const auto makeFrame = [gap, farFirst]() {
            GraphicsFrameAssembler builder;
            SurfaceMeshData mesh;
            mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
            std::vector<float> xyz;
            std::vector<std::uint8_t> rgb;
            std::vector<std::uint32_t> triangles;
            const auto addQuad = [&](float z, const std::array<std::uint8_t,3>& color) {
                const auto base = std::uint32_t(xyz.size() / 3U);
                for (const auto& corner : std::array<std::array<float,2>,4>{{{-50,-50},{50,-50},{-50,50},{50,50}}}) {
                    xyz.insert(xyz.end(), {corner[0], corner[1], z});
                    rgb.insert(rgb.end(), color.begin(), color.end());
                }
                triangles.insert(triangles.end(), {base, base + 1, base + 2, base + 1, base + 3, base + 2});
            };
            // The green quad behind the eye after dollying makes the eye
            // land inside the content bounds, where the fitted near plane
            // would otherwise collapse to the absolute minimum.
            if (farFirst) {
                addQuad(-20.f - gap, {0,0,255});
                addQuad(-20.f, {255,0,0});
            } else {
                addQuad(-20.f, {255,0,0});
                addQuad(-20.f - gap, {0,0,255});
            }
            addQuad(50.f, {0,255,0});
            auto points = builder.adopt(std::move(xyz));
            auto colors = builder.adopt(std::move(rgb));
            auto faces = builder.adopt(std::move(triangles));
            if (!points || !colors || !faces) return GraphicsFrame{};
            mesh.xyz = std::move(points).value();
            mesh.rgb = std::move(colors).value();
            mesh.triangles = std::move(faces).value();
            builder.addSurface("primary", std::move(mesh));
            builder.content().surfaces.back().initialView = InitialView3D{{0,0,-1},{0,1,0},1.0,false};
            auto frame = std::move(builder).publish();
            return frame ? std::move(frame).value() : GraphicsFrame{};
        };

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        QVERIFY(native);
        QVERIFY(readout);
        auto appearance = viewer.surfaceRenderOptions();
        appearance.colorMode = ColorMode::Original;
        viewer.setSurfaceRenderOptions(appearance);
        QCOMPARE(viewer.setFrame(makeFrame()).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        // Dolly the eye into the content bounds (still in front of the
        // green quad), refitting the depth planes on every step.
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        const QPoint center{native->width()/2, native->height()/2};
        for (int step = 0; step < 16; ++step) {
            QWheelEvent wheel(center,native->mapToGlobal(center),{},QPoint(0,120),Qt::NoButton,
                              Qt::NoModifier,Qt::NoScrollPhase,false);
            QCoreApplication::sendEvent(native,&wheel);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto camera = viewer.viewState().camera3D;
        QVERIFY(camera && !camera->parallelProjection);
        QVERIFY2(camera->position[2] > -20. && camera->position[2] < 50.,
                 qPrintable(QStringLiteral("Eye z %1 must be inside the content bounds").arg(camera->position[2])));
        qInfo() << "Inside-bounds eye z" << camera->position[2]
                << "near/far" << camera->clippingRange[0] << camera->clippingRange[1];
        const auto centerIsNearRed = [&]() {
            const auto image = native->grabFramebuffer();
            if (image.isNull()) return false;
            const auto color = image.pixelColor(image.width()/2,image.height()/2);
            return color.red() > color.blue() + 30 && color.red() > color.green() + 30;
        };
        QTRY_VERIFY_WITH_TIMEOUT(centerIsNearRed(),graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,center);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().contains(QStringLiteral("Z -20.000 mm")),graphics_test::hangLimitMs);

        // An explicit clipping range is applied exactly as set; refitting
        // happens only on depth motion or a bounds change.
        auto explicitCamera = *camera;
        explicitCamera.clippingRange = {.001,500.};
        QVERIFY(viewer.set3DCamera(explicitCamera));
        QCOMPARE(viewer.viewState().camera3D->clippingRange, explicitCamera.clippingRange);
    }

    void perspectiveDollyKeepsPointsInFrontOfAnOutsideEye_data()
    {
        QTest::addColumn<bool>("grazing");
        QTest::newRow("facing the bounds") << false;
        QTest::newRow("grazing a flat scene") << true;
    }

    void perspectiveDollyKeepsPointsInFrontOfAnOutsideEye()
    {
        // The eye stays outside the bounds, but the nearest point ends up
        // closer than one thousandth of the far plane. In the grazing case
        // the flat bounds also extend behind the eye.
        QFETCH(bool, grazing);
        GraphicsFrameAssembler builder;
        auto xyz = builder.adopt(grazing
            ? std::vector<float>{-.01f,.15f,0.f, 5.f,50.f,0.f, 0.f,200.f,0.f, 0.f,-100.f,0.f}
            : std::vector<float>{-.004f,0.f,100.f, 5.f,0.f,50.f, 0.f,40.f,-100.f, 0.f,-40.f,-100.f});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{255,0,0, 0,0,255, 0,255,0, 0,255,0});
        QVERIFY(xyz && rgb);
        PointCloudData cloud;
        cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
        cloud.xyz = std::move(xyz).value();
        cloud.rgb = std::move(rgb).value();

        ge::rhi::RhiViewerWidget widget;
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(640,480);
        PointCloudRenderOptions options;
        options.pointSize = 16;
        widget.setPointCloudRenderOptions(options);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        widget.setPointCloud(std::move(cloud), 0);
        GraphicsCameraState camera;
        camera.parallelProjection = false;
        camera.viewAngle = 30;
        camera.position = grazing ? std::array<double,3>{0,-.159,.03} : std::array<double,3>{0,0,100.2};
        camera.focalPoint = grazing ? std::array<double,3>{0,100,0} : std::array<double,3>{0,0,0};
        camera.viewUp = grazing ? std::array<double,3>{0,0,1} : std::array<double,3>{0,1,0};
        camera.clippingRange = {.01,300};
        QVERIFY(widget.setCameraState(camera));
        const auto coverage = [&widget] {
            const auto image = widget.grabFramebuffer();
            std::array<int,2> pixels{};
            for (int y=0; y<image.height(); ++y)
                for (int x=0; x<image.width(); ++x) {
                    const auto color = image.pixelColor(x,y);
                    pixels[0] += color.red() > 200 && color.blue() < 60 && color.green() < 60;
                    pixels[1] += color.blue() > 200 && color.red() < 60 && color.green() < 60;
                }
            return pixels;
        };
        const auto before = coverage();
        QVERIFY2(before[0] > 100 && before[1] > 100,
                 qPrintable(QStringLiteral("near %1 middle %2").arg(before[0]).arg(before[1])));

        QSignalSpy submitted(&widget,&QRhiWidget::frameSubmitted);
        const QPoint center = widget.rect().center();
        QWheelEvent wheel(center,widget.mapToGlobal(center),{},QPoint(0,1),Qt::NoButton,
                          Qt::NoModifier,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(&widget,&wheel);
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto moved = *widget.cameraState();
        const double nearestDepth = grazing ? .15 - moved.position[1] : moved.position[2] - 100.;
        QVERIFY2(nearestDepth > 0 && nearestDepth < moved.clippingRange[1] * .001,
                 qPrintable(QString::number(nearestDepth,'g',12)));
        const auto after = coverage();
        QVERIFY2(after[0] > before[0]*9/10 && after[1] > before[1]*9/10,
                 qPrintable(QStringLiteral("near %1 to %2, middle %3 to %4, clip %5..%6")
                     .arg(before[0]).arg(after[0]).arg(before[1]).arg(after[1])
                     .arg(moved.clippingRange[0]).arg(moved.clippingRange[1])));
    }

    void microscopicContentFitsViewport_data()
    {
        QTest::addColumn<double>("halfExtent");
        QTest::addColumn<bool>("parallel");
        for (const double half : {10., 1., .1, .01, 1.e-5, 5.e-6, 1.e-6, 5.e-7})
            for (const bool parallel : {true, false})
                QTest::newRow(qPrintable(QStringLiteral("half %1 parallel %2").arg(half).arg(parallel))) << half << parallel;
    }

    void microscopicContentFitsViewport()
    {
        QFETCH(double, halfExtent);
        QFETCH(bool, parallel);
        const auto half = float(halfExtent);
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{-half,-half,0, half,-half,0, -half,half,0, half,half,0});
        auto faces = builder.adopt(std::vector<std::uint32_t>{0,1,2,1,3,2});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{220,30,30,220,30,30,220,30,30,220,30,30});
        QVERIFY(xyz && faces && rgb);
        mesh.xyz = std::move(xyz).value();
        mesh.triangles = std::move(faces).value();
        mesh.rgb = std::move(rgb).value();
        builder.addSurface("primary", std::move(mesh));
        builder.content().surfaces.back().initialView = InitialView3D{{0,0,-1},{0,1,0},1.0,parallel};
        auto frame = std::move(builder).publish();
        QVERIFY(frame);

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        // Independent oracle: the painted quad's bounding box as a fraction
        // of the framebuffer height, not the production fit formula.
        const auto heightFraction = [&]() {
            const auto image = native->grabFramebuffer();
            if (image.isNull()) return 0.;
            const auto background = image.pixel(1,1);
            int top = image.height(), bottom = -1;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (image.pixel(x,y) != background) {
                        top = std::min(top,y);
                        bottom = std::max(bottom,y);
                    }
            return bottom >= top ? double(bottom - top + 1) / image.height() : 0.;
        };
        QTRY_VERIFY_WITH_TIMEOUT(heightFraction() > .30,graphics_test::hangLimitMs);
        const auto fraction = heightFraction();
        QVERIFY2(fraction < .95, qPrintable(QStringLiteral("Tiny quad overfills the viewport: %1").arg(fraction)));
        const auto camera = *viewer.viewState().camera3D;
        QCOMPARE(camera.parallelProjection, parallel);
        if (parallel) {
            const double aspect = std::max(double(native->width()) / native->height(), .1);
            const double scale = double(half);
            const double expected = 1.25 * std::max(scale / aspect, scale);
            QVERIFY2(std::abs(camera.parallelScale - expected) <= 1.e-6 * expected,
                     qPrintable(QStringLiteral("parallelScale %1 expected %2").arg(camera.parallelScale).arg(expected)));
        } else {
            const double distance = std::hypot(camera.position[0]-camera.focalPoint[0],
                                               camera.position[1]-camera.focalPoint[1],
                                               camera.position[2]-camera.focalPoint[2]);
            const double halfHeight = distance * std::tan(camera.viewAngle * 0.008726646259971648);
            const double visible = double(half) / halfHeight;
            QVERIFY2(visible > .30 && visible < .80,
                     qPrintable(QStringLiteral("Perspective fit fraction %1").arg(visible)));
        }
        qInfo() << "Fit half" << halfExtent << "parallel" << parallel << "painted height fraction" << fraction;
    }

    void nanometreGridRotatesZoomsAndReads_data()
    {
        QTest::addColumn<double>("pitch");
        QTest::addColumn<bool>("parallel");
        for (const double pitch : {1., 2., 5., 10.})
            for (const bool parallel : {true, false})
                QTest::newRow(qPrintable(QStringLiteral("%1 nm parallel %2").arg(pitch).arg(parallel))) << pitch << parallel;
    }

    void nanometreGridRotatesZoomsAndReads()
    {
        QFETCH(double, pitch);
        QFETCH(bool, parallel);
        GraphicsFrameAssembler builder;
        RangeFrame range;
        range.width = range.height = 5;
        range.lengthUnit = GraphicsLengthUnit::Nanometer;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = range.yScale = range.z.scale = pitch;
        range.xOffset = range.yOffset = -2. * pitch;
        auto z = builder.adopt(std::vector<float>(25, 3.f));
        QVERIFY(z);
        GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 5, 5);
        samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange("primary", std::move(range));
        builder.content().ranges.back().initialView = InitialView3D{{0,0,-1},{0,1,0},1.0,parallel};
        auto frame = std::move(builder).publish();
        QVERIFY(frame);

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        QVERIFY(readout);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        // Painted size of the flat square, as fractions of the picture height.
        const auto painted = [native] {
            const auto image = native->grabFramebuffer();
            if (image.isNull()) return QSizeF();
            const auto background = image.pixel(1,1);
            int left = image.width(), right = -1, top = image.height(), bottom = -1;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (image.pixel(x,y) != background) {
                        left = std::min(left,x); right = std::max(right,x);
                        top = std::min(top,y); bottom = std::max(bottom,y);
                    }
            return QSizeF(double(right - left + 1) / image.height(), double(bottom - top + 1) / image.height());
        };
        const auto distance = [](const GraphicsCameraState& camera) {
            return std::hypot(camera.position[0]-camera.focalPoint[0], camera.position[1]-camera.focalPoint[1],
                              camera.position[2]-camera.focalPoint[2]);
        };
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        const auto fit = painted();
        const auto clear = native->grabFramebuffer().pixel(1,1);
        const auto start = *viewer.viewState().camera3D;
        QVERIFY(fit.height() > .3 && fit.height() < .95);

        // The centre sample is under the centre pixel in every step.
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{native->width()/2,native->height()/2});
        const auto expected = QStringLiteral("Sample 12  X 0.000  Y 0.000 (nm)  Z %1.000 nm").arg(3 * int(pitch));
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),expected,graphics_test::hangLimitMs);

        // A 60 degree tilt keeps the eye distance and halves the painted height.
        submitted.clear();
        QVERIFY(viewer.adjust3DCamera(0,60,1));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto tilted = *viewer.viewState().camera3D;
        QVERIFY(std::abs(distance(tilted) / distance(start) - 1) < 1.e-9);
        QVERIFY(std::abs((tilted.position[2]-tilted.focalPoint[2]) / distance(start) - .5) < 1.e-9);
        const auto flat = painted();
        QVERIFY2(flat.height() < fit.height() * .7 && flat.height() > fit.height() * .4,
                 qPrintable(QStringLiteral("tilted %1 of %2").arg(flat.height()).arg(fit.height())));

        // Zooming in by 1/4 and out again scales the picture.
        QVERIFY(viewer.adjust3DCamera(0,-60,1));
        submitted.clear();
        QVERIFY(viewer.adjust3DCamera(0,0,.25));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto small = painted();
        QVERIFY2(std::abs(small.height() / fit.height() - .25) < .03,
                 qPrintable(QStringLiteral("zoomed %1 of %2").arg(small.height()).arg(fit.height())));
        submitted.clear();
        QVERIFY(viewer.adjust3DCamera(0,0,100)); // 25 times the fit: a sixth of one grid cell.
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto filled = native->grabFramebuffer();
        QVERIFY(!filled.isNull());
        for (const int x : {1, filled.width() / 2, filled.width() - 2})
            for (const int y : {1, filled.height() / 2, filled.height() - 2})
                QVERIFY(filled.pixel(x,y) != clear);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{native->width()/2,native->height()/2});
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),expected,graphics_test::hangLimitMs);
    }

    void singlePointGetsFallbackCamera()
    {
        GraphicsFrameAssembler builder;
        PointCloudData cloud;
        cloud.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{3,4,5});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{220,30,30});
        QVERIFY(xyz && rgb);
        cloud.xyz = std::move(xyz).value();
        cloud.rgb = std::move(rgb).value();
        builder.addPointCloud("primary", std::move(cloud));
        auto frame = std::move(builder).publish();
        QVERIFY(frame);

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        const auto camera = *viewer.viewState().camera3D;
        // No extent: the fallback half-extent is 1, as before this change.
        QCOMPARE(camera.parallelScale, 1.25);
        QVERIFY(camera.clippingRange[0] >= 1.e-6 && camera.clippingRange[1] > camera.clippingRange[0]);
    }

    // A frame refuses values that are not finite, so these hints are finite but unusable.
    void unusableViewHintsStillFormCamera_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("valid custom look") << 0;
        QTest::newRow("zero look") << 1;
        QTest::newRow("zero up") << 2;
        QTest::newRow("parallel up") << 3;
        QTest::newRow("antiparallel up") << 4;
        QTest::newRow("tiny look") << 5;
        QTest::newRow("huge up") << 6;
        QTest::newRow("tiny usable look") << 7;
        QTest::newRow("huge usable look") << 8;
        QTest::newRow("overflowing distance scale") << 9;
        QTest::newRow("distance scale beyond the camera range") << 10;
    }

    void unusableViewHintsStillFormCamera()
    {
        QFETCH(int, kind);
        InitialView3D hint{{0,0,-1},{0,1,0},1.0,true};
        if (kind == 0) hint.lookDirection = {.6,0,-.8};
        else if (kind == 1) hint.lookDirection = {0,0,0};
        else if (kind == 2) hint.viewUp = {0,0,0};
        else if (kind == 3) hint.viewUp = {0,0,-2};
        else if (kind == 4) hint.viewUp = {0,0,2};
        else if (kind == 5) hint.lookDirection = {1.e-120,0,0};
        else if (kind == 6) hint.viewUp = {0,1.e150,0};
        else if (kind == 7) hint.lookDirection = {0,0,-1.e-90};
        else if (kind == 8) hint.lookDirection = {0,0,-1.e90};
        else if (kind == 9) hint.distanceScale = std::numeric_limits<double>::max();
        else if (kind == 10) hint.distanceScale = 1.e20;

        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{3,3,5, 7,3,5, 3,7,5, 7,7,5});
        auto faces = builder.adopt(std::vector<std::uint32_t>{0,1,2,1,3,2});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{220,30,30,220,30,30,220,30,30,220,30,30});
        QVERIFY(xyz && faces && rgb);
        mesh.xyz = std::move(xyz).value();
        mesh.triangles = std::move(faces).value();
        mesh.rgb = std::move(rgb).value();
        builder.addSurface("primary", std::move(mesh));
        builder.content().surfaces.back().initialView = hint;
        auto frame = std::move(builder).publish();
        QVERIFY(frame);

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(paintedSamples(native->grabFramebuffer()) > 50,graphics_test::hangLimitMs);

        const auto camera = *viewer.viewState().camera3D;
        const auto length = [](const std::array<double,3>& v) {
            return std::hypot(v[0],v[1],v[2]);
        };
        const std::array<double,3> view{camera.focalPoint[0]-camera.position[0],
                                        camera.focalPoint[1]-camera.position[1],
                                        camera.focalPoint[2]-camera.position[2]};
        const auto up = camera.viewUp;
        const double cross = length({view[1]/length(view)*up[2]/length(up) - view[2]/length(view)*up[1]/length(up),
                                     view[2]/length(view)*up[0]/length(up) - view[0]/length(view)*up[2]/length(up),
                                     view[0]/length(view)*up[1]/length(up) - view[1]/length(view)*up[0]/length(up)});
        QVERIFY2(cross > 1.e-8, "The formed camera must have a non-parallel view up");
        const std::array<double,3> defaultUp{0,1,0};
        if (kind == 0 || kind == 9 || kind == 10) {
            // Valid hints (and a sanitized distance scale) keep the fitted
            // eye position exactly: span 2 fitted at four times the span.
            const std::array<double,3> look = kind == 0 ? std::array<double,3>{.6,0,-.8}
                                                        : std::array<double,3>{0,0,-1};
            for (int axis = 0; axis < 3; ++axis)
                QVERIFY2(std::abs(camera.position[axis] - 5. + 8. * look[axis]) < 1.e-9,
                         qPrintable(QStringLiteral("axis %1 position %2").arg(axis).arg(camera.position[axis])));
            QCOMPARE(camera.viewUp, defaultUp);
        } else if (kind == 1 || kind == 5 || kind == 7 || kind == 8) {
            // Only the unusable look direction is replaced by the default. A
            // usable one sets the direction, never the distance.
            for (int axis = 0; axis < 3; ++axis)
                QVERIFY2(std::abs(camera.position[axis] - (axis == 2 ? 13. : 5.)) < 1.e-9,
                         qPrintable(QStringLiteral("axis %1 position %2").arg(axis).arg(camera.position[axis])));
            QCOMPARE(camera.viewUp, defaultUp);
        }
    }

    void surfaceBackfaceCullingKeepsTheVisibleOriginalSample_data()
    {
        QTest::addColumn<bool>("reflected");
        QTest::newRow("direct surface") << false;
        QTest::newRow("reflected source grid") << true;
    }

    void surfaceBackfaceCullingKeepsTheVisibleOriginalSample()
    {
        QFETCH(bool, reflected);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setWindowTitle(QStringLiteral("GE surface winding verification"));
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(native && backend);
        QSignalSpy submitted(native, &QRhiWidget::frameSubmitted);
        QSignalSpy picked(backend, SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(picked.isValid());
        const auto capture = [&] { return native->grabFramebuffer(); };
        const auto fixture = reflected ? MeshFixture::ReflectedGrid : MeshFixture::BackFacingFront;
        auto appearance = viewer.surfaceRenderOptions();
        appearance.colorMode = ColorMode::Original;
        viewer.setSurfaceRenderOptions(appearance);
        QCOMPARE(viewer.setFrame(overlappingGeometry(true, false, fixture)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 1.0;
        camera.position = {1000.15,-1999.85,25};
        camera.focalPoint = {1000.15,-1999.85,4};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,200};
        auto last = submitted.size();
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > last,graphics_test::hangLimitMs);
        const auto originalRevision = native->property("submittedInspectionRevision");
        const QPoint hit{native->width()/2 + 2, native->height()/2};
        const QPoint offset{0, (reflected ? 1 : -1) * native->height()/4};
        const auto pixel = [&](const QImage& picture, const QPoint where) {
            if (picture.isNull()) return QColor{};
            return picture.pixelColor(where.x() * picture.width() / native->width(),
                                      where.y() * picture.height() / native->height());
        };
        const auto dominant = [&](const QPoint where, bool red) {
            const auto color = pixel(capture(),where);
            return color.isValid() && (red ? color.red() > color.blue() + 35
                                           : color.blue() > color.red() + 35);
        };
        QTRY_VERIFY_WITH_TIMEOUT(dominant(hit,true),graphics_test::hangLimitMs);
        // The triangle extends upwards before reflection and downwards after it.
        // This is an actual framebuffer witness that the reflected row really flipped.
        QTRY_VERIFY_WITH_TIMEOUT(pixel(capture(),hit + offset) != pixel(capture(),{1,1}),graphics_test::hangLimitMs);
        QCOMPARE(pixel(capture(),hit - offset), pixel(capture(),{1,1}));

        const auto first = pixel(capture(),hit);
        const auto pick = [&](const QString& expected) {
            picked.clear();
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
            QTRY_VERIFY_WITH_TIMEOUT(!picked.isEmpty(),graphics_test::hangLimitMs);
            QCOMPARE(picked.last().at(0).toString(),expected);
            QCOMPARE(native->property("submittedInspectionRevision"),originalRevision);
        };
        const QString front = QStringLiteral("Point 3  X 1000000.000  Y -2000000.000  Z 4000.000 \u00B5m  S 11.25  RGB [201, 30, 10]");
        const QString rear = QStringLiteral("Point 0  X 1000000.000  Y -2000000.000  Z -1000.000 \u00B5m  S 1  RGB [4, 5, 203]");
        pick(front);
        last = submitted.size();
        appearance.backfaceCulling = true;
        viewer.setSurfaceRenderOptions(appearance);
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > last,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(dominant(hit,false),graphics_test::hangLimitMs);
        QCOMPARE(pixel(capture(),hit - offset), pixel(capture(),{1,1}));
        pick(rear);

        last = submitted.size();
        appearance.backfaceCulling = false;
        viewer.setSurfaceRenderOptions(appearance);
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > last,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(pixel(capture(),hit),first,graphics_test::hangLimitMs);
        pick(front);
    }


    void selectedPointFieldReadoutFollowsSubmittedColor()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* canvas = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(canvas && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        auto appearance = viewer.pointCloudRenderOptions();
        appearance.pointSize=15.;
        appearance.colorMode=ColorMode::Rainbow;
        appearance.scalarSource=ScalarFieldSource::Intensity;
        viewer.setPointCloudRenderOptions(appearance);
        GraphicsFrameAssembler builder;
        PointCloudData cloud;
        cloud.coordinateUnit=GraphicsLengthUnit::Millimeter;
        auto xyz=builder.adopt(std::vector<float>{-5,-5,0, 5,5,0, 0,0,1, -5,5,0});
        auto rgb=builder.adopt(std::vector<std::uint8_t>{1,2,3, 4,5,6, 12,34,220, 7,8,9});
        auto intensity=builder.adopt(std::vector<float>{4,5,6,7});
        auto confidence=builder.adopt(std::vector<float>{.25f,.5f,.75f,1.f});
        QVERIFY(xyz && rgb && intensity && confidence);
        cloud.xyz=std::move(xyz).value(); cloud.rgb=std::move(rgb).value();
        cloud.scalarFields.push_back({"Intensity",std::move(intensity).value(),{}});
        cloud.scalarFields.push_back({"Confidence",std::move(confidence).value(),{}});
        builder.addPointCloud("primary",std::move(cloud));
        auto frame=std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->isVisible() && canvas->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection=true;
        camera.parallelScale=3;
        camera.position={0,0,25}; camera.focalPoint={0,0,0}; camera.viewUp={0,1,0};
        camera.clippingRange={.1,200};
        QSignalSpy submitted(canvas,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const QPoint center{canvas->width()/2,canvas->height()/2};
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,center);
        QTRY_VERIFY_WITH_TIMEOUT(!values.isEmpty() && !values.last().at(0).toString().isEmpty(),graphics_test::hangLimitMs);
        const auto picked = [&] { return values.last().at(0).toString(); };
        QVERIFY2(picked().contains(QStringLiteral("Point 2"))
            && picked().contains(QStringLiteral("RGB [12, 34, 220]")) && picked().contains(QStringLiteral("Intensity 6")),qPrintable(picked()));
        const auto oldRevision=canvas->property("submittedInspectionRevision").toULongLong();
        appearance.scalarSource=ScalarFieldSource::Confidence;
        viewer.setPointCloudRenderOptions(appearance);
        QTRY_VERIFY_WITH_TIMEOUT(picked().contains(QStringLiteral("Confidence 0.75")),graphics_test::hangLimitMs);
        QVERIFY(!picked().contains(QStringLiteral("Intensity 6")));
        QVERIFY(picked().contains(QStringLiteral("Point 2")) && picked().contains(QStringLiteral("RGB [12, 34, 220]")));
        QCOMPARE(canvas->property("submittedInspectionRevision").toULongLong(),oldRevision);
        appearance.colorMode=ColorMode::Original;
        viewer.setPointCloudRenderOptions(appearance);
        QTRY_VERIFY_WITH_TIMEOUT(!picked().contains(QStringLiteral("Confidence")),graphics_test::hangLimitMs);
        QVERIFY(picked().contains(QStringLiteral("Point 2")) && picked().contains(QStringLiteral("RGB [12, 34, 220]")));
    }

    void pickedGeometryDrawsOneMarkerAtTheProjectedSource()
    {
        QWidget newWindow;
        newWindow.setAttribute(Qt::WA_ShowWithoutActivating);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* canvas=viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend=viewer3DBackend(viewer);
        QVERIFY(canvas && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        auto appearance=viewer.surfaceRenderOptions();
        appearance.colorMode=ColorMode::Original;
        viewer.setSurfaceRenderOptions(appearance);
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit=GraphicsLengthUnit::Millimeter;
        auto xyz=builder.adopt(std::vector<float>{-.25f,-.25f,4.f, 1.f,-.25f,4.f, -.25f,1.f,4.f});
        auto faces=builder.adopt(std::vector<std::uint32_t>{0,1,2});
        auto colors=builder.adopt(std::vector<std::uint8_t>{180,20,25, 180,20,25, 180,20,25});
        QVERIFY(xyz && faces && colors);
        mesh.xyz=std::move(xyz).value();
        mesh.triangles=std::move(faces).value();
        mesh.rgb=std::move(colors).value();
        builder.addSurface("primary",std::move(mesh));
        auto frame=std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->isVisible() && viewer.viewState().camera3D,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        GraphicsCameraState camera;
        camera.parallelProjection=true;
        camera.parallelScale=1.5;
        camera.position={0.,0.,25.};
        camera.focalPoint={0.,0.,4.};
        camera.viewUp={0,1,0};
        camera.clippingRange={.1,200};
        QSignalSpy rendered(canvas,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
        const auto source = [&] {
            const double offset=canvas->height()*.25 / (2. * camera.parallelScale);
            return QPointF(canvas->width()*.5-offset,canvas->height()*.5+offset);
        };
        const auto capture = [&]() -> QImage {
            // The marker is composited over the QRhiWidget, not copied into
            // its raw scene texture.
            return canvas->grab().toImage();
        };
        QTRY_VERIFY_WITH_TIMEOUT(paintedSamples(capture())>100,graphics_test::hangLimitMs);
        QVERIFY(!markerCenter(capture(),canvas->size()));
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,(source()+QPointF(4,-4)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!values.isEmpty() && !values.last().at(0).toString().isEmpty(),graphics_test::hangLimitMs);
        const auto picked=values.last().at(0).toString();
        QVERIFY2(picked.startsWith(QStringLiteral("Point 0")) && picked.contains(QStringLiteral("Z 4.000")),qPrintable(picked));
        QTRY_VERIFY_WITH_TIMEOUT(markerCenter(capture(),canvas->size()),graphics_test::hangLimitMs);
        const auto first=*markerCenter(capture(),canvas->size());
        QVERIFY(QLineF(first,source()).length()<2.);
        qInfo() << "Rendered RHI source marker:" << logged(picked) << first
                << "logical" << canvas->size() << "physical" << capture().size();

        // Yaw about the unchanged focal point foreshortens X but not Y.
        camera.position={18.1865334794732,0.,14.5}; // 60 degrees around +Y.
        QVERIFY(viewer.set3DCamera(camera));
        const auto moved = [&] { return markerCenter(capture(),canvas->size()); };
        QTRY_VERIFY_WITH_TIMEOUT(moved() && moved()->x()>first.x()+10.,graphics_test::hangLimitMs);
        const auto rotated=*moved();
        QVERIFY(std::abs(rotated.y()-first.y())<2.);
        QCOMPARE(values.last().at(0).toString(),picked);

        // The actual wheel route increases projected distance from the view center.
        const QPointF center(canvas->width()*.5,canvas->height()*.5);
        QWheelEvent wheel(center,canvas->mapToGlobal(center),{},QPoint(0,120),Qt::NoButton,
                          Qt::NoModifier,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(canvas,&wheel);
        QTRY_VERIFY_WITH_TIMEOUT(moved() && moved()->y()>rotated.y()+4.,graphics_test::hangLimitMs);
        const auto zoomed=*moved();
        const auto expected=center+1.21*(rotated-center);
        QVERIFY(QLineF(zoomed,expected).length()<2.);
        viewer.resize(850,600);
        QTRY_VERIFY_WITH_TIMEOUT(moved() && QLineF(*moved(),zoomed).length()>10.,graphics_test::hangLimitMs);
        QCOMPARE(values.last().at(0).toString(),picked);
        // Moving to a different QWidget window releases the QRhi resources.
        // Keep the same Viewer/source: only its render context must change.
        const auto revision=canvas->property("submittedInspectionRevision").toULongLong();
        const auto beforeMove=values.size();
        rendered.clear();
        newWindow.resize(viewer.size());
        viewer.setParent(&newWindow);
        viewer.setGeometry(newWindow.rect());
        QTRY_COMPARE_WITH_TIMEOUT(canvas->property("submittedInspectionRevision").toULongLong(),0U,graphics_test::hangLimitMs);
        newWindow.show();
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&newWindow, graphics_test::hangLimitMs));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(canvas->property("submittedInspectionRevision").toULongLong(),revision,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(moved(),graphics_test::hangLimitMs);
        QCOMPARE(values.size(),beforeMove);
        QCOMPARE(values.last().at(0).toString(),picked);

        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,{3,3});
        QTRY_VERIFY_WITH_TIMEOUT(!moved() && values.last().at(0).toString().isEmpty(),graphics_test::hangLimitMs);
    }

    void organizedReadoutFollowsSubmittedRowAndColumn_data()
    {
        QTest::addColumn<bool>("cloud");
        QTest::newRow("surface") << false;
        QTest::newRow("point cloud") << true;
    }

    void organizedReadoutFollowsSubmittedRowAndColumn()
    {
        QFETCH(bool,cloud);
        const auto frameFor = [](int width,float depth,std::uint16_t raw,bool masked,
                                 const char* id="primary",
                                 GraphicsLengthUnit unit=GraphicsLengthUnit::Micrometer,
                                 bool pixelGrid=false) {
            GraphicsFrameAssembler builder;
            RangeFrame range;
            range.width=width;
            range.height=3;
            range.xyCoordinateMode=pixelGrid ? RangeFrameXYCoordinateMode::PixelGrid
                                               : RangeFrameXYCoordinateMode::UniformPhysical;
            range.lengthUnit=unit;
            const double scale=unit == GraphicsLengthUnit::Micrometer ? 1000. : 1.;
            if (!pixelGrid) {
                range.xOffset=999.*scale;
                range.yOffset=-scale;
                range.xScale=range.yScale=scale;
            }
            range.z.scale=.002*scale;
            range.z.offset=-scale;
            (void)raw;
            const auto index=static_cast<std::size_t>(width+1); // Original column 1, row 1.
            std::vector<std::uint8_t> valid(static_cast<std::size_t>(width*3),1);
            valid[index]=masked ? 0 : 1;
            auto z=builder.adopt(std::vector<float>(valid.size(),depth));
            auto mask=builder.adopt(std::move(valid));
            if (!z || !mask) return GraphicsFrame{};
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, width, 3);
            samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
            samples.add(mask.value(), GraphicsChannelRole::Validity, range.z.validity);
            builder.addRange(id,std::move(range));
            auto frame=std::move(builder).publish();
            return frame ? std::move(frame).value() : GraphicsFrame{};
        };
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native=viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout=viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend=viewer3DBackend(viewer);
        QVERIFY(native && readout && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        // Plane n=(3,0,4) through (999.5,0,0.2) mm, evaluation at X=1000 mm.
        // The source is in micrometres; the readout follows the configured unit.
        const auto showIn=[&viewer](GraphicsLengthDisplayUnit unit) {
            auto options=viewer.displayOptions();
            options.lengthDisplayUnit=unit;
            viewer.setDisplayOptions(options);
        };
        showIn(GraphicsLengthDisplayUnit::Millimeter);
        const auto plane=GraphicsReferencePlane::fromPointAndNormal({999.5,0.,.2},{3,0,4});
        QVERIFY(plane && !viewer.setRangeInspectionReferencePlane(plane)); // No selection yet.
        QCOMPARE(viewer.setFrame(frameFor(3,350,101,false)).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(cloud ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection=true;
        camera.parallelScale=2;
        camera.position={1000,0,20};
        camera.focalPoint={1000,0,0};
        camera.viewUp={0,1,0};
        camera.clippingRange={.1,200};
        QSignalSpy rendered(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
        const auto image=native->grabFramebuffer();
        QVERIFY(!image.isNull());
        QPointF position{native->width()*.5+1.5,native->height()*.5+1.5};
        if (cloud) {
            // Select the single painted point at the centre by its physical
            // pixel centre so the one-pixel footprint works at either DPR.
            const auto background=image.pixel(1,1);
            const int x=image.width()/2, y=image.height()/2;
            QPoint pixel{-1,-1};
            for (int j=y-2;j<=y+2 && pixel.x()<0;++j)
                for (int i=x-2;i<=x+2;++i)
                    if (image.pixel(i,j)!=background) { pixel={i,j}; break; }
            QVERIFY(pixel.x()>=0);
            position={(pixel.x()+.5)*native->width()/image.width(),
                      (pixel.y()+.5)*native->height()/image.height()};
        }
        const auto pick = [&] {
            QMouseEvent click(QEvent::MouseButtonRelease,position,native->mapToGlobal(position),
                Qt::LeftButton,Qt::NoButton,Qt::NoModifier,QPointingDevice::primaryPointingDevice());
            QCoreApplication::sendEvent(native,&click);
        };
        pick();
        const QString originalA=QStringLiteral("Sample 4  X 1000.000  Y 0.000 (mm)  Z -0.300 mm");
        const QString expectedA=originalA+QStringLiteral("  Plane deviation -0.1 mm");
        const QString expectedB=QStringLiteral("Sample 5  X 1000.000  Y 0.000 (mm)  Z -0.100 mm  Plane deviation +0.06 mm");
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),originalA,graphics_test::hangLimitMs);
        const auto marker = [&] { return markerCenter(native->grab().toImage(),native->size()); };
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),position).length()<4.,graphics_test::hangLimitMs);
        auto* mark=native->findChild<QWidget*>(QStringLiteral("GraphicsNativePickMarker"),Qt::FindDirectChildrenOnly);
        QVERIFY(mark && mark->isVisible());
        const auto aMarker=mark->pos();

        QVERIFY(viewer.setRangeInspectionReferencePlane(plane));
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),expectedA,graphics_test::hangLimitMs);
        for (const auto& [shown,text] : {
                 std::pair{GraphicsLengthDisplayUnit::Automatic,
                     QStringLiteral("Sample 4  X 1000000.000  Y 0.000 (\u00B5m)  Z -300.000 \u00B5m  Plane deviation -100 \u00B5m")},
                 std::pair{GraphicsLengthDisplayUnit::Nanometer,
                     QStringLiteral("Sample 4  X 1000000000.000  Y 0.000 (nm)  Z -300000.000 nm  Plane deviation -100000 nm")},
                 std::pair{GraphicsLengthDisplayUnit::Millimeter,expectedA}}) {
            showIn(shown);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),text,graphics_test::hangLimitMs);
        }

        const auto a=native->property("submittedInspectionRevision").toULongLong();
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(frameFor(4,450,202,false)).status,GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong()>a,graphics_test::hangLimitMs);
        const auto b=native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),a);
        QVERIFY(!mark->isHidden());
        QCOMPARE(mark->pos(),aMarker); // Do not grab/render the staged frame.

        // Re-evaluating the actual selected sample must not find the queued B value.
        QVERIFY(viewer.setRangeInspectionReferencePlane(std::nullopt));
        QCOMPARE(values.last().at(0).toString(),originalA);
        QVERIFY(viewer.setRangeInspectionReferencePlane(plane));
        QCOMPARE(values.last().at(0).toString(),expectedA);
        native->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),b,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),expectedB,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),position).length()<4.,graphics_test::hangLimitMs);
        qInfo() << "Submitted calibrated reference plane:" << logged(expectedA) << logged(expectedB);

        for (const auto& frame : std::array{
            std::tuple{500.f,std::uint16_t{303},true,"Picked sample has no valid point"},
            std::tuple{550.f,std::uint16_t{404},false,"Sample 5  X 1000.000  Y 0.000 (mm)  Z 0.100 mm  Plane deviation +0.22 mm"}}) {
            const auto [z,raw,masked,expected] = frame;
            const auto before=native->property("submittedInspectionRevision").toULongLong();
            QCOMPARE(viewer.setFrame(frameFor(4,z,raw,masked)).status,GraphicsSubmitStatus::Accepted);
            QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong()>before,graphics_test::hangLimitMs);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),QString::fromLatin1(expected),graphics_test::hangLimitMs);
            QTRY_COMPARE_WITH_TIMEOUT(marker().has_value(),!masked,graphics_test::hangLimitMs);
        }
        {
            const auto before=native->property("submittedInspectionRevision").toULongLong();
            QCOMPARE(viewer.setFrame(frameFor(4,550,414,false,"primary",GraphicsLengthUnit::Unspecified)).status,
                     GraphicsSubmitStatus::Accepted);
            QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong()>before,graphics_test::hangLimitMs);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),
                QStringLiteral("Sample 5  X 1000.000  Y 0.000  Z 0.100"),graphics_test::hangLimitMs);
            QVERIFY(!viewer.setRangeInspectionReferencePlane(plane));
        }
        // A new Range page is not the captured source row/column, even if its
        // geometry and the pixel under the cursor are identical.
        const auto before=native->property("submittedInspectionRevision").toULongLong();
        QCOMPARE(viewer.setFrame(frameFor(4,600,505,false,"replacement")).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(cloud ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong()>before,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);
        QVERIFY(!marker());

        pick();
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().contains(QStringLiteral("Z 0.200 mm")),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(marker(),graphics_test::hangLimitMs);

        QVERIFY(!readout->text().contains(QStringLiteral("Plane deviation")));
        if (!cloud) {
            const auto beforeGrid=native->property("submittedInspectionRevision").toULongLong();
            QCOMPARE(viewer.setFrame(frameFor(4,550,515,false,"pixels",GraphicsLengthUnit::Micrometer,true)).status,
                     GraphicsSubmitStatus::Accepted);
            viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
            QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong()>beforeGrid,graphics_test::hangLimitMs);
            camera.position={1,1,20};
            camera.focalPoint={1,1,0};
            rendered.clear();
            QVERIFY(viewer.set3DCamera(camera));
            QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
            pick();
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),
                QStringLiteral("Sample 5  X 1.000  Y 1.000 (px)  Z 0.100 mm"),graphics_test::hangLimitMs);
            QVERIFY(!viewer.setRangeInspectionReferencePlane(plane));
        }
        viewer.clearData();
    }


    void preparedInstallUsesCarriedBounds()
    {
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("carried-bounds");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));

        // Every vertex sits at (2,2,2); a rescan in present() would centre the
        // camera there, while the carried bounds centre it at (2,4,10).
        ge::rhi::DrawPayload payload;
        payload.vertices.resize(4);
        for (auto& vertex : payload.vertices) {
            vertex.position[0] = 2.f;
            vertex.position[1] = 2.f;
            vertex.position[2] = 2.f;
        }
        payload.boundsMinimum = {-4.0, -2.0, 0.0};
        payload.boundsMaximum = {8.0, 10.0, 20.0};
        const auto revision = widget.allocateConversionRevision();
        widget.submitConversion(revision, slot);
        QVERIFY(widget.installPreparedDrawPayload(std::move(payload), revision));
        const auto camera = widget.cameraState();
        QVERIFY(camera);
        const std::array<double, 3> expectedFocal{2.0, 4.0, 10.0};
        QVERIFY(camera->focalPoint == expectedFocal);
    }

    void selectsOrientedPlaneFromThreeDisplayedRangePicks_data()
    {
        QTest::addColumn<bool>("cloud");
        QTest::newRow("surface") << false;
        QTest::newRow("cloud") << true;
    }

    void selectsOrientedPlaneFromThreeDisplayedRangePicks()
    {
        QFETCH(bool,cloud);
        const auto frameFor = [](float peak, GraphicsLengthUnit unit=GraphicsLengthUnit::Millimeter) {
            GraphicsFrameAssembler builder;
            RangeFrame range;
            range.width=range.height=5;
            range.lengthUnit=unit;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.xOffset=range.yOffset=-2.;
            std::vector<float> depth(25,0.f);
            depth[18]=peak; // (x,y)=(1,1), held off the reference plane.
            std::vector<std::uint8_t> mask(25,1);
            mask[12]=0; // (0,0) is invisible to the picker.
            auto z=builder.adopt(std::move(depth));
            auto valid=builder.adopt(std::move(mask));
            if (!z || !valid) return GraphicsFrame{};
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, 5, 5);
            samples.add(z.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
            samples.add(valid.value(), GraphicsChannelRole::Validity, range.z.validity);
            builder.addRange("primary",std::move(range));
            auto frame=std::move(builder).publish();
            return frame ? std::move(frame).value() : GraphicsFrame{};
        };

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native=viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout=viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend=viewer3DBackend(viewer);
        QVERIFY(native && readout && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        QCOMPARE(viewer.setFrame(frameFor(.25f)).status,GraphicsSubmitStatus::Accepted);
        if (cloud) {
            PointCloudRenderOptions appearance;
            appearance.pointSize=11.;
            viewer.setPointCloudRenderOptions(appearance);
        }
        viewer.setDisplayMode(cloud ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        GraphicsCameraState camera;
        camera.parallelProjection=true;
        camera.parallelScale=3.;
        camera.position={0,0,20};
        camera.focalPoint={0,0,0};
        camera.viewUp={0,1,0};
        camera.clippingRange={.1,200};
        QSignalSpy rendered(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
        QVERIFY(!native->grabFramebuffer().isNull());

        const auto screen = [&](int x, int y) {
            const double pixels=native->height()/6.;
            return QPoint(qRound(native->width()*.5 + pixels*x),
                          qRound(native->height()*.5 - pixels*y));
        };
        const auto click = [&](int x,int y) {
            // For Surface, aim just inside the filled cell away from the central hole.
            // The cursor still maps to the original corner, not an interpolated height.
            const auto offset=(x || y) ? QPoint(x<0 ? -3 : 3, y<0 ? 3 : -3) : QPoint{};
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,screen(x,y)+offset);
        };
        const auto rightClick = [&] {
            const auto at=screen(0,0);
            QContextMenuEvent event(QContextMenuEvent::Mouse,at,native->mapToGlobal(at));
            QCoreApplication::sendEvent(native,&event);
        };
        const auto choose = [&](const QString& name) {
            rightClick();
            auto* menu=native->findChild<QMenu*>(QStringLiteral("GraphicsRangeReferenceMenu"));
            if (!menu || !menu->isVisible()) return false;
            auto* action=menu->findChild<QAction*>(name);
            if (!action || !action->isEnabled() || !action->isVisible()) return false;
            QTest::mouseClick(menu,Qt::LeftButton,Qt::NoModifier,menu->actionGeometry(action).center());
            return !menu->isVisible();
        };
        const auto select=QStringLiteral("GraphicsRangeSelectReferencePlane");
        const auto clear=QStringLiteral("GraphicsRangeClearReferencePlane");
        const auto cancel=QStringLiteral("GraphicsRangeCancelReferencePlane");
        const auto last = [&] { return values.isEmpty() ? QString{} : values.last().at(0).toString(); };
        const auto progress = [](int point) { return QStringLiteral("Select reference point %1 of 3").arg(point); };
        const auto marker = [&] { return markerCenter(native->grab().toImage(),native->size()); };


        QVERIFY(choose(select));
        QVERIFY(last().contains(progress(1)));
        click(0,0);
        QVERIFY(last().contains(progress(1)) && last().contains(QStringLiteral("visible, calibrated")));
        click(-1,-1); // A
        QVERIFY2(last().contains(progress(2)),qPrintable(last()));
        click(-1,-1); // Same A cannot count twice.
        QVERIFY(last().contains(progress(2)) && last().contains(QStringLiteral("different sample")));
        click(0,-1); // B
        QVERIFY2(last().contains(progress(3)),qPrintable(last()));
        click(1,-1); // Collinear with A and B.
        QVERIFY2(last().contains(progress(3)) && last().contains(QStringLiteral("do not form a plane")),
                 qPrintable(last()));
        QVERIFY(!marker()); // An unfinished reference selection is not a regular pick.
        click(-1,0); // C, makes +Z the positive side.
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),screen(-1,0)).length()<3.,graphics_test::hangLimitMs);
        click(1,1);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),
            QStringLiteral("Sample 18  X 1.000  Y 1.000 (mm)  Z 0.250 mm  Plane deviation +0.25 mm"),graphics_test::hangLimitMs);

        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),screen(1,1)).length()<3.,graphics_test::hangLimitMs);
        QVERIFY(choose(select));
        click(-1,-1);
        QVERIFY(last().contains(progress(2)));
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),screen(1,1)).length()<3.,graphics_test::hangLimitMs);
        const auto a=native->property("submittedInspectionRevision").toULongLong();
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(frameFor(.5f)).status,GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong()>a,graphics_test::hangLimitMs);
        const auto b=native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),a);
        click(0,-1); // A and B still come from the same displayed frame.
        QVERIFY(last().contains(progress(3)));
        native->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),b,graphics_test::hangLimitMs);
        QVERIFY(last().contains(QStringLiteral("Frame changed")));
        click(1,1);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().contains(QStringLiteral("Plane deviation +0.5 mm")),graphics_test::hangLimitMs);

        QVERIFY(choose(select)); // Reverse click order, invert the side/sign.
        click(-1,-1);
        click(-1,0);
        click(0,-1);
        click(1,1);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().contains(QStringLiteral("Plane deviation -0.5 mm")),graphics_test::hangLimitMs);
        QVERIFY(choose(select)); // Cancelling a partial replacement preserves that plane.
        click(-1,-1);
        QVERIFY(choose(cancel));
        QTRY_VERIFY_WITH_TIMEOUT(marker() && QLineF(*marker(),screen(1,1)).length()<3.,graphics_test::hangLimitMs);
        QCOMPARE(native->findChildren<QWidget*>(QStringLiteral("GraphicsNativePickMarker"),
                                                Qt::FindDirectChildrenOnly).size(),1);

        QTRY_VERIFY_WITH_TIMEOUT(readout->text().contains(QStringLiteral("Plane deviation -0.5 mm")),graphics_test::hangLimitMs);
        QVERIFY(choose(clear));
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),QStringLiteral("Sample 18  X 1.000  Y 1.000 (mm)  Z 0.500 mm"),graphics_test::hangLimitMs);

        QCOMPARE(viewer.setFrame(frameFor(.5f,GraphicsLengthUnit::Unspecified)).status,GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong()>b,graphics_test::hangLimitMs);
        rightClick();
        QVERIFY(!native->findChild<QMenu*>(QStringLiteral("GraphicsRangeReferenceMenu"))->isVisible());
    }


    void zeroSurfaceOpacityHidesPixelsAndSubmittedPick()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QWidget* canvas = native;
        auto* sidebar = viewer.findChild<QDoubleSpinBox*>(QStringLiteral("GraphicsSettingsSurfaceOpacity"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(canvas && sidebar && readout && backend);
        QCOMPARE(sidebar->value(),1.);
        GraphicsFrameAssembler builder;
        SurfaceMeshData mesh;
        mesh.coordinateUnit = GraphicsLengthUnit::Millimeter;
        auto xyz = builder.adopt(std::vector<float>{0,0,2,1,0,2,0,1,2});
        auto indices = builder.adopt(std::vector<std::uint32_t>{0,1,2});
        auto rgb = builder.adopt(std::vector<std::uint8_t>{235,35,35,235,35,35,235,35,35});
        QVERIFY(xyz && indices && rgb);
        mesh.xyz = std::move(xyz).value();
        mesh.triangles = std::move(indices).value();
        mesh.rgb = std::move(rgb).value();
        builder.addSurface("primary",std::move(mesh));
        auto frame = std::move(builder).publish();
        QVERIFY(frame);
        QCOMPARE(viewer.setFrame(std::move(frame).value()).status,GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->isVisible() && viewer.viewState().camera3D.has_value(),graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 1.5;
        camera.position = {0,0,12};
        camera.focalPoint = {0,0,2};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,100};
        QSignalSpy rendered(backend,SIGNAL(renderFinished()));
        QVERIFY(rendered.isValid());
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(),graphics_test::hangLimitMs);
        const auto capture = [&]() {
            return native->grabFramebuffer();
        };
        const auto redPixels = [&]() {
            const auto image = capture();
            if (image.isNull()) return -1;
            int count=0;
            for (int y=2; y+2<image.height(); y+=2)
                for (int x=2; x+2<image.width(); x+=2) {
                    const auto p=image.pixel(x,y);
                    if (qRed(p)>qGreen(p)+35 && qRed(p)>qBlue(p)+35) ++count;
                }
            return count;
        };
        QTRY_VERIFY_WITH_TIMEOUT(redPixels()>100,graphics_test::hangLimitMs);
        const QPoint hit = canvas->rect().center() + QPoint(4,-4);
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,hit);
        const auto picked = readout->text();
        QVERIFY2(picked.contains(QStringLiteral("Z 2.000")),qPrintable(picked));

        const auto revision = native->property("submittedInspectionRevision");
        native->setUpdatesEnabled(false);
        sidebar->setValue(0.);
        QCOMPARE(native->property("submittedInspectionRevision"),revision);
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,hit);
        QCOMPARE(readout->text(),picked);
        native->setUpdatesEnabled(true);

        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),0ULL,graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(redPixels(),0,graphics_test::hangLimitMs);
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);

        sidebar->setValue(1.);
        QTRY_VERIFY_WITH_TIMEOUT(redPixels()>100,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),picked,graphics_test::hangLimitMs);
        qInfo() << "RHI Surface opacity 1/0/1: pixels and pick restored" << logged(picked);
    }


    void displaySettingsRecolorTheScene_data()
    {
        QTest::addColumn<bool>("cloud");
        QTest::newRow("surface") << false;
        QTest::newRow("point cloud") << true;
    }

    // The color settings of the Viewer reach the drawing, for the shown frame and for a new one.
    void displaySettingsRecolorTheScene()
    {
        QFETCH(bool,cloud);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);
        // Height grows to the right, intensity to the left.
        const auto submit = [&] {
            constexpr int side = 40;
            GraphicsFrameAssembler builder;
            RangeFrame range;
            range.width = range.height = side;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            std::vector<float> z, intensity;
            for (int i = 0; i < side * side; ++i) {
                z.push_back(.01f * float(i % side));
                intensity.push_back(float(side - i % side));
            }
            auto heights = builder.adopt(std::move(z));
            auto values = builder.adopt(std::move(intensity));
            if (!heights || !values) return false;
            GraphicsRangeSamples samples(builder, nextRangeSourceId(builder), {}, side, side);
            samples.add(heights.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
            samples.add(values.value(), GraphicsChannelRole::Intensity, range.intensity.samples);
            builder.addRange("primary",std::move(range));
            auto frame = std::move(builder).publish();
            return frame && viewer.setFrame(std::move(frame).value()).status == GraphicsSubmitStatus::Accepted;
        };
        QVERIFY(submit());
        viewer.setDisplayMode(cloud ? GraphicsDisplayMode::PointCloud3D : GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        auto points = viewer.pointCloudRenderOptions();
        points.pointSize = 20.; // Wider than the grid pitch on screen.
        viewer.setPointCloudRenderOptions(points);
        // Red minus blue near the left and the right border of the drawn grid.
        const auto sides = [&] {
            const auto image = native->grabFramebuffer();
            std::vector<QRgb> row;
            for (int x = 0; x < image.width(); ++x) {
                const auto pixel = image.pixel(x,image.height() / 2);
                if (std::max({qRed(pixel),qGreen(pixel),qBlue(pixel)}) > 60) row.push_back(pixel);
            }
            if (row.size() < 40) return std::pair{0,0};
            const auto difference = [&](std::size_t at) { return qRed(row[at]) - qBlue(row[at]); };
            return std::pair{difference(row.size() / 20),difference(row.size() - 1 - row.size() / 20)};
        };
        const auto grows = [&] { const auto s = sides(); return s.first < -60 && s.second > 60; };
        const auto falls = [&] { const auto s = sides(); return s.first > 60 && s.second < -60; };

        auto display = viewer.displayOptions();
        display.colorOptions.colorMode = ColorMode::Rainbow;
        display.colorOptions.scalarSource = ScalarFieldSource::Height;
        viewer.setDisplayOptions(display);
        QTRY_VERIFY_WITH_TIMEOUT(grows(),graphics_test::hangLimitMs);
        display.colorOptions.scalarSource = ScalarFieldSource::Intensity;
        viewer.setDisplayOptions(display);
        QTRY_VERIFY_WITH_TIMEOUT(falls(),graphics_test::hangLimitMs);
        const auto shown = native->property("submittedInspectionRevision").toULongLong();
        QVERIFY(submit());
        QTRY_VERIFY_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong() > shown,graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(falls(),graphics_test::hangLimitMs);
        // A manual range above every value makes the whole grid blue.
        display.rainbowRangeMode = GraphicsDisplayOptions::RainbowRangeMode::Manual;
        display.rainbowManualRanges.intensity = {1000.,2000.};
        viewer.setDisplayOptions(display);
        QTRY_VERIFY_WITH_TIMEOUT(sides().first < -60 && sides().second < -60,graphics_test::hangLimitMs);
    }

    void directGeometryPicksFrontOriginalVertex_data()
    {
        QTest::addColumn<bool>("mesh");
        QTest::newRow("point cloud") << false;
        QTest::newRow("triangle mesh") << true;
    }

    void directGeometryPicksFrontOriginalVertex()
    {
        QFETCH(bool, mesh);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setWindowTitle(QStringLiteral("GE native Viewer geometry verification"));
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* readout = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        auto* backend = viewer3DBackend(viewer);
        QVERIFY(native && readout && backend);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        QCOMPARE(viewer.setFrame(overlappingGeometry(mesh,false)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(mesh ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        GraphicsCameraState camera;
        camera.parallelProjection = !mesh;
        camera.viewAngle = 12;
        camera.parallelScale = 2;
        camera.position = mesh ? std::array<double,3>{1000.15,-1999.85,25}
                               : std::array<double,3>{1000,-2000,25};
        camera.focalPoint = mesh ? std::array<double,3>{1000.15,-1999.85,4}
                                 : std::array<double,3>{1000,-2000,0};
        camera.viewUp = {0,1,0};
        camera.clippingRange = {.1,200};
        if (!mesh) {
            // A one-pixel point exactly on a pixel edge can legally rasterize
            // to the neighbor. Place the known source point at the center of
            // the actual framebuffer pixel that this logical click samples.
            const auto framebuffer = native->grabFramebuffer().size();
            QVERIFY(!framebuffer.isEmpty());
            const QPoint center{native->width() / 2, native->height() / 2};
            const int px = center.x() * framebuffer.width() / native->width();
            const int py = center.y() * framebuffer.height() / native->height();
            const double x = 2.0 * (px + .5) / framebuffer.width() - 1.0;
            const double y = 1.0 - 2.0 * (py + .5) / framebuffer.height();
            const double aspect = double(framebuffer.width()) / framebuffer.height();
            camera.focalPoint[0] -= x * camera.parallelScale * aspect;
            camera.focalPoint[1] -= y * camera.parallelScale;
            camera.position[0] = camera.focalPoint[0];
            camera.position[1] = camera.focalPoint[1];
        }
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);

        const QPoint hit{native->width() / 2 + (mesh ? 5 : 0),
                         native->height() / 2 - (mesh ? 5 : 0)};
        const auto picture = native->grabFramebuffer();
        QVERIFY(!picture.isNull());
        const auto px = hit.x() * picture.width() / native->width();
        const auto py = hit.y() * picture.height() / native->height();
        QVERIFY(picture.pixel(px,py) != picture.pixel(1,1));
        const auto text = [=](bool second) {
            QString result = QStringLiteral("Point %1  X 1000000.000  Y -2000000.000  Z %2 \u00B5m")
                .arg(mesh ? 3 : 1).arg(second ? QStringLiteral("5000.000") : QStringLiteral("4000.000"));
            if (mesh) result += second ? QStringLiteral("  S 23.75") : QStringLiteral("  S 11.25");
            return result + (second ? QStringLiteral("  RGB [35, 56, 187]") : QStringLiteral("  RGB [201, 30, 10]"));
        };
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),text(false),graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);

        if (mesh) {
            auto clipped = camera;
            clipped.clippingRange[0] = 22;
            auto count = submitted.size();
            QVERIFY(viewer.set3DCamera(clipped));
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),
                QStringLiteral("Point 0  X 1000000.000  Y -2000000.000  Z -1000.000 \u00B5m  S 1  RGB [4, 5, 6]"),graphics_test::hangLimitMs);
            count = submitted.size();
            QVERIFY(viewer.set3DCamera(camera));
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
            QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);

            const auto drag = [&](Qt::MouseButton button, QPoint delta) {
                QTest::mousePress(native,button,Qt::NoModifier,hit);
                const QPoint point = hit + delta;
                QMouseEvent move(QEvent::MouseMove, point, native->mapToGlobal(point),
                    Qt::NoButton, button, Qt::NoModifier);
                QCoreApplication::sendEvent(native,&move);
                QTest::mouseRelease(native,button,Qt::NoModifier,point);
            };
            const auto orbit = viewer.viewState().camera3D;
            QVERIFY(orbit && !orbit->parallelProjection);
            count = submitted.size();
            drag(Qt::LeftButton,{28,-14});
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            const auto rotated = viewer.viewState().camera3D;
            QVERIFY(rotated && rotated->position != orbit->position);
            QCOMPARE(rotated->focalPoint,orbit->focalPoint);
            QVERIFY(readout->text().isEmpty()); // An orbit release is not a click.
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),text(false),graphics_test::hangLimitMs);

            count = submitted.size();
            QWheelEvent wheel(hit,native->mapToGlobal(hit),{},QPoint(0,120),Qt::NoButton,
                Qt::NoModifier,Qt::NoScrollPhase,false);
            QCoreApplication::sendEvent(native,&wheel);
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            const auto zoomed = viewer.viewState().camera3D;
            const auto distance = [](const GraphicsCameraState& c) {
                return std::hypot(c.position[0]-c.focalPoint[0],c.position[1]-c.focalPoint[1],
                                  c.position[2]-c.focalPoint[2]);
            };
            QVERIFY(zoomed && distance(*zoomed) < distance(*rotated));
            QCOMPARE(zoomed->viewAngle,rotated->viewAngle);
            QCOMPARE(zoomed->focalPoint,rotated->focalPoint);
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
            QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);
            QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
            QTRY_COMPARE_WITH_TIMEOUT(readout->text(),text(false),graphics_test::hangLimitMs);

            count = submitted.size();
            drag(Qt::MiddleButton,{25,0});
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
            const auto panned = viewer.viewState().camera3D;
            QVERIFY(panned && panned->focalPoint[0] < zoomed->focalPoint[0]);
            QVERIFY(std::abs(distance(*panned) - distance(*zoomed)) < 1e-8);
            // Restore the submitted zoomed framing before the staged-camera
            // and staged-frame checks below.
            count = submitted.size();
            QVERIFY(viewer.set3DCamera(*zoomed));
            QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
        }
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,{10,10});
        QTRY_VERIFY_WITH_TIMEOUT(readout->text().isEmpty(),graphics_test::hangLimitMs);
        const auto a = native->property("submittedInspectionRevision").toULongLong();
        native->setUpdatesEnabled(false);
        QCOMPARE(viewer.setFrame(overlappingGeometry(mesh,true)).status, GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(native->property("stagedInspectionRevision").toULongLong() > a,graphics_test::hangLimitMs);
        const auto currentCamera = viewer.viewState().camera3D;
        if (mesh) {
            QVERIFY(currentCamera);
            auto stagedCamera = *currentCamera;
            stagedCamera.position[0] += 10;
            stagedCamera.focalPoint[0] += 10;
            QVERIFY(viewer.set3DCamera(stagedCamera));
        }
        const auto b = native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(native->property("submittedInspectionRevision").toULongLong(),a);
        const auto emitted = values.size();
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        // The production busy overlay may temporarily cover pointer text.
        // Require the real backend emission from this click, not cached text.
        QVERIFY(values.size() > emitted);
        QCOMPARE(values.last().at(0).toString(),text(false));
        if (mesh) QVERIFY(viewer.set3DCamera(*currentCamera));
        native->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(native->property("submittedInspectionRevision").toULongLong(),b,graphics_test::hangLimitMs);
        QTest::mouseClick(native,Qt::LeftButton,Qt::NoModifier,hit);
        QTRY_COMPARE_WITH_TIMEOUT(readout->text(),text(true),graphics_test::hangLimitMs);
        qInfo() << (mesh ? "Native direct mesh" : "Native direct cloud") << logged(text(false)) << logged(text(true));
    }

    void pointCloudOpacityControlsPixelsAndSubmittedPick()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740,520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        auto* backend = viewer3DBackend(viewer);
        auto* opacity = viewer.findChild<QDoubleSpinBox*>(QStringLiteral("GraphicsSettingsPointCloudOpacity"));
        QVERIFY(native && backend && opacity);
        QCOMPARE(opacity->value(),1.);
        QSignalSpy values(backend,SIGNAL(hoverInfoChanged(QString)));
        QVERIFY(values.isValid());
        QCOMPARE(viewer.setFrame(overlappingGeometry(false,false)).status, GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible() && native->property("submittedInspectionRevision").toULongLong(),graphics_test::hangLimitMs);

        const auto framebuffer = native->grabFramebuffer().size();
        QVERIFY(!framebuffer.isEmpty());
        const QPoint hit{native->width()/2,native->height()/2};
        const int px = hit.x() * framebuffer.width() / native->width();
        const int py = hit.y() * framebuffer.height() / native->height();
        const double x = 2. * (px + .5) / framebuffer.width() - 1.;
        const double y = 1. - 2. * (py + .5) / framebuffer.height();
        GraphicsCameraState camera;
        camera.parallelProjection = true;
        camera.parallelScale = 2.;
        const double aspect = double(framebuffer.width()) / framebuffer.height();
        const double cx = 1000. - x * camera.parallelScale * aspect;
        const double cy = -2000. - y * camera.parallelScale;
        camera.position = {cx,cy,25};
        camera.focalPoint = {cx,cy,0};
        camera.viewUp = {0,1,0};
        // Leave only the front point in the clip interval; expect a single
        // contribution, not a particular order of coincident translucent points.
        camera.clippingRange = {.1,23.};
        QSignalSpy submitted(native,&QRhiWidget::frameSubmitted);
        QVERIFY(viewer.set3DCamera(camera));
        QTRY_VERIFY_WITH_TIMEOUT(!submitted.isEmpty(),graphics_test::hangLimitMs);
        const auto original = QStringLiteral("Point 1  X 1000000.000  Y -2000000.000  Z 4000.000 \u00B5m  RGB [201, 30, 10]");
        const auto click = [&](QPoint at) {
            QMouseEvent down(QEvent::MouseButtonPress,at,native->mapToGlobal(at),
                             Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QMouseEvent up(QEvent::MouseButtonRelease,at,native->mapToGlobal(at),
                           Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(native,&down);
            QCoreApplication::sendEvent(native,&up);
        };
        const auto opaque = native->grabFramebuffer();
        QVERIFY(!opaque.isNull());
        const auto front = opaque.pixelColor(px,py);
        const auto background = opaque.pixelColor(1,1);
        QVERIFY(front.red() > 180 && front != background);
        click(hit);
        QVERIFY(!values.isEmpty());
        QCOMPARE(values.last().at(0).toString(),original);

        auto count = submitted.size();
        opacity->setValue(.5);
        QCOMPARE(viewer.pointCloudRenderOptions().opacity,.5);
        const auto half = native->grabFramebuffer();
        QVERIFY(!half.isNull());
        const auto blended = half.pixelColor(px,py);
        const auto isHalf = [](int src, int dst, int result) {
            return std::abs(result - (src + dst)/2.) <= 2.;
        };
        QVERIFY2(isHalf(front.red(),background.red(),blended.red())
              && isHalf(front.green(),background.green(),blended.green())
              && isHalf(front.blue(),background.blue(),blended.blue()),
            qPrintable(QStringLiteral("half opacity %1, expected halfway between %2 and %3")
                .arg(blended.name(),front.name(),background.name())));
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);

        count = submitted.size();
        native->setUpdatesEnabled(false);
        opacity->setValue(0.);
        QCOMPARE(viewer.pointCloudRenderOptions().opacity,0.);
        // The submitted frame was still translucent and inspecting it must not
        // use the newly requested zero opacity before composition.
        QCOMPARE(submitted.size(),count);
        click({8,8});
        QVERIFY(values.last().at(0).toString().isEmpty());
        const auto beforeRetry = values.size();
        click(hit);
        QCOMPARE(values.size(),beforeRetry + 1);
        QCOMPARE(values.last().at(0).toString(),original);
        const auto beforeHidden = values.size();
        native->setUpdatesEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
        // The readout retires with the marker when the invisible frame submits,
        // not after another click. Clicking the hidden point cannot restore it.
        QTRY_COMPARE_WITH_TIMEOUT(values.size(),beforeHidden + 1,graphics_test::hangLimitMs);
        QVERIFY(values.last().at(0).toString().isEmpty());
        QVERIFY(!markerCenter(native->grab().toImage(),native->size()));
        const auto hidden = native->grabFramebuffer();
        QVERIFY(!hidden.isNull());
        QCOMPARE(hidden.pixelColor(px,py),background);
        click(hit);
        QCOMPARE(values.size(),beforeHidden + 1);
        QVERIFY(values.last().at(0).toString().isEmpty());

        count = submitted.size();
        opacity->setValue(1.);
        QTRY_VERIFY_WITH_TIMEOUT(submitted.size() > count,graphics_test::hangLimitMs);
        QCOMPARE(native->grabFramebuffer().pixelColor(px,py),front);
        click(hit);
        QCOMPARE(values.last().at(0).toString(),original);
        qInfo() << "Native point opacity (1 / 0.5 / 0):"
                << front.name() << blended.name() << hidden.pixelColor(px,py).name();
    }

    void rhiNormalDrawReportsRendered3DExactlyOnce()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());

        const auto rev = widget.allocateConversionRevision();
        widget.submitConversion(rev, slot);
        widget.setPointCloud(directPointCloud(10.f), rev);
        std::optional<State> state;
        int callbacks = 0;
        widget.observeTarget(rev, [&](State result) { ++callbacks; state = result; });
        bool waiter = false;
        widget.whenRendered([&] { waiter = true; });

        QTRY_VERIFY_WITH_TIMEOUT(callbacks == 1 && waiter, graphics_test::hangLimitMs);
        QCOMPARE(*state, State::Rendered3D);
        QVERIFY(!finished.isEmpty());
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        widget.update();
        QTest::qWait(300);
        QCOMPARE(callbacks, 1);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        QVERIFY(paintedSamples(widget.grabFramebuffer()) > 0);
    }

    void rhiLargeGeometryCompletesOnlyWhenItIsShown_data()
    {
        QTest::addColumn<bool>("hideDuringUpload");
        QTest::newRow("visible") << false;
        QTest::newRow("hidden during the upload") << true;
    }

    void rhiLargeGeometryCompletesOnlyWhenItIsShown()
    {
        QFETCH(bool, hideDuringUpload);
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        const auto present = [&](PointCloudData cloud) {
            const auto revision = widget.allocateConversionRevision();
            widget.submitConversion(revision, slot);
            widget.setPointCloud(std::move(cloud), revision);
            return revision;
        };
        present(directPointCloud(10.f));
        QTRY_COMPARE_WITH_TIMEOUT(counters->renderedFrames(), std::uint64_t{1}, graphics_test::hangLimitMs);
        const auto previous = widget.submittedInspectionRevision();
        // macOS exposes a new window again after about half a second. Let that
        // pass, so that only the upload itself can ask for the next frame.
        QTest::qWait(800);

        // Three upload pieces, so at least two frames still show the previous cloud.
        constexpr int side = 1650;
        const auto large = present(directPointCloud(12.f, side));
        const auto installed = widget.stagedInspectionRevision();
        QVERIFY(installed != previous);
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        std::optional<State> state;
        int callbacks = 0;
        bool waiter = false;
        widget.observeTarget(large, [&](State result) { ++callbacks; state = result; });
        widget.whenRendered([&] { waiter = true; });
        int previousFrames = 0;
        bool early = false;
        connect(&widget, &QRhiWidget::frameSubmitted, &widget, [&] {
            if (widget.submittedInspectionRevision() != previous) return;
            ++previousFrames;
            early |= callbacks || waiter || !finished.isEmpty() || counters->renderedFrames() != 1;
            if (previousFrames != 1) return;
            // The older cloud still accepts a camera gesture.
            widget.zoomCamera(1.1);
            if (hideDuringUpload) QMetaObject::invokeMethod(&widget, &QWidget::hide, Qt::QueuedConnection);
        });
        if (hideDuringUpload) {
            QTRY_VERIFY_WITH_TIMEOUT(callbacks == 1 && waiter, graphics_test::hangLimitMs);
            QCOMPARE(*state, State::SkippedHidden);
            QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
            QCOMPARE(widget.submittedInspectionRevision(), previous);
            QVERIFY(!widget.isVisible() && !early);
            widget.show();
        }
        QTRY_COMPARE_WITH_TIMEOUT(widget.submittedInspectionRevision(), installed, graphics_test::hangLimitMs);
        QTRY_COMPARE_WITH_TIMEOUT(callbacks, 1, graphics_test::hangLimitMs);
        QVERIFY(waiter && (hideDuringUpload || !early));
        // A draw before the shown window is exposed uploads a piece as well.
        QVERIFY2(previousFrames >= (hideDuringUpload ? 1 : 2), qPrintable(QString::number(previousFrames)));
        QCOMPARE(*state, hideDuringUpload ? State::SkippedHidden : State::Rendered3D);
        QTRY_COMPARE_WITH_TIMEOUT(counters->renderedFrames(), std::uint64_t{2}, graphics_test::hangLimitMs);
        // Drawing does not keep itself going once the geometry is complete. A
        // late expose event of the window system may still cause a few frames.
        QTest::qWait(100);
        QSignalSpy idle(&widget, &QRhiWidget::frameSubmitted);
        QTest::qWait(300);
        QVERIFY2(idle.size() < 6, qPrintable(QString::number(idle.size())));
        QCOMPARE(counters->renderedFrames(), std::uint64_t{2});
    }

    void rhiDegenerateViewHintSettlesPresentation()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        // Look direction parallel to view-up: this must settle, whether the
        // draw fails (Cancelled) or a fallback camera renders it (Rendered3D).
        widget.setInitialViewHint(InitialView3D{{0, 1, 0}, {0, 1, 0}, 1., true});
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());

        const auto rev = widget.allocateConversionRevision();
        widget.submitConversion(rev, slot);
        widget.setPointCloud(directPointCloud(10.f), rev);
        std::optional<State> state;
        widget.observeTarget(rev, [&](State result) { state = result; });
        bool waiter = false;
        widget.whenRendered([&] { waiter = true; });

        QTRY_VERIFY_WITH_TIMEOUT(state.has_value() && waiter, graphics_test::hangLimitMs);
        qInfo() << "Degenerate view hint settled as" << int(*state)
                << "renderFinished count" << finished.size()
                << "renderedFrames" << counters->renderedFrames();
        QVERIFY(!finished.isEmpty());
        QVERIFY(*state == State::Cancelled || *state == State::Rendered3D);
        QCOMPARE(counters->renderedFrames(),
                 *state == State::Rendered3D ? std::uint64_t{1} : std::uint64_t{0});
    }

    void rhiUnusableBackendSettlesAsCancelled()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        useUnusableBackend(widget);
        widget.show();
        QTest::qWait(200);
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());

        const auto rev = widget.allocateConversionRevision();
        widget.submitConversion(rev, slot);
        widget.setPointCloud(directPointCloud(10.f), rev);
        std::optional<State> state;
        widget.observeTarget(rev, [&](State result) { state = result; });
        bool waiter = false;
        widget.whenRendered([&] { waiter = true; });

        QTRY_VERIFY_WITH_TIMEOUT(state.has_value() && waiter, graphics_test::hangLimitMs);
        qInfo() << "Unusable backend settled as" << int(*state)
                << "renderFinished count" << finished.size();
        QCOMPARE(*state, State::Cancelled);
        QVERIFY(!finished.isEmpty());
        QCOMPARE(counters->renderedFrames(), std::uint64_t{0});
    }

    void rhiMinimizedWindowSettlesAndRestoreDrawsNewestContent()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        const auto sourceRendered = [&]() {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.size() > slot ? snap[slot].rendered : std::uint64_t{999999};
        };
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        const auto presentCloud = [&](float half) {
            const auto rev = widget.allocateConversionRevision();
            widget.submitConversion(rev, slot);
            widget.setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget.observeTarget(first, [&](State result) { firstState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Rendered3D);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        const int finishedAfterFirst = finished.size();

        widget.showMinimized();
        QTRY_VERIFY_WITH_TIMEOUT(widget.windowHandle() != nullptr
                                 && (widget.windowHandle()->windowState() & Qt::WindowMinimized) == Qt::WindowMinimized,
                                 graphics_test::hangLimitMs);
        qInfo() << "Minimized widget: isVisible" << widget.isVisible()
                << "exposed" << widget.windowHandle()->isExposed()
                << "visibility" << int(widget.windowHandle()->visibility());
        QTRY_VERIFY_WITH_TIMEOUT(!widget.windowHandle()->isExposed(), graphics_test::hangLimitMs);
        qInfo() << "Minimized widget after wait: isVisible" << widget.isVisible()
                << "exposed" << widget.windowHandle()->isExposed()
                << "visibility" << int(widget.windowHandle()->visibility())
                << "windowState" << int(widget.windowHandle()->windowState());

        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget.observeTarget(second, [&](State result) { secondState = result; });
        bool secondWaiter = false;
        widget.whenRendered([&] { secondWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value() && secondWaiter, graphics_test::hangLimitMs);
        qInfo() << "Minimized second revision settled as" << int(*secondState)
                << "renderFinished count" << finished.size();
        QCOMPARE(*secondState, State::SkippedHidden);
        QVERIFY(finished.size() > finishedAfterFirst);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});

        const auto third = presentCloud(8.f);
        std::optional<State> thirdState;
        widget.observeTarget(third, [&](State result) { thirdState = result; });
        bool thirdWaiter = false;
        widget.whenRendered([&] { thirdWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(thirdState.has_value() && thirdWaiter, graphics_test::hangLimitMs);
        QCOMPARE(*thirdState, State::SkippedHidden);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        const auto staged = widget.stagedInspectionRevision();
        QVERIFY(staged != 0);

        widget.showNormal();
        widget.activateWindow();
        {
            QElapsedTimer timer;
            timer.start();
            bool exposed = false;
            while (timer.elapsed() < 2500)
            {
                exposed = widget.windowHandle() && widget.windowHandle()->isExposed();
                if (exposed) break;
                QTest::qWait(50);
            }
            if (!exposed)
                QSKIP("Deminiaturized window does not become exposed in this session");
        }
        QTRY_COMPARE_WITH_TIMEOUT(widget.submittedInspectionRevision(), staged, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(sourceRendered() == 2, graphics_test::hangLimitMs);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{2});
        QTest::qWait(300);
        QCOMPARE(sourceRendered(), std::uint64_t{2});
        QVERIFY(paintedSamples(widget.grabFramebuffer()) > 0);
    }

    void rhiHideAfterRequestSettles()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        const auto presentCloud = [&](float half) {
            const auto rev = widget.allocateConversionRevision();
            widget.submitConversion(rev, slot);
            widget.setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget.observeTarget(first, [&](State result) { firstState = result; });
        bool firstWaiter = false;
        widget.whenRendered([&] { firstWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value() && firstWaiter, graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Rendered3D);
        const int finishedAfterFirst = finished.size();

        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget.observeTarget(second, [&](State result) { secondState = result; });
        bool secondWaiter = false;
        widget.whenRendered([&] { secondWaiter = true; });
        widget.hide();

        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value() && secondWaiter, graphics_test::hangLimitMs);
        qInfo() << "Hidden second revision settled as" << int(*secondState);
        QCOMPARE(*secondState, State::SkippedHidden);
        QVERIFY(finished.size() > finishedAfterFirst);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});

        const auto staged = widget.stagedInspectionRevision();
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QTRY_COMPARE_WITH_TIMEOUT(widget.submittedInspectionRevision(), staged, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(counters->renderedFrames() == 2, graphics_test::hangLimitMs);
    }

    void rhiUnsubmittedFrameSettlesWhenReplaced_data()
    {
        QTest::addColumn<int>("path");
        QTest::newRow("render failed") << 0;
        QTest::newRow("offscreen grab never submitted") << 1;
        QTest::newRow("submitted while hidden") << 2;
        QTest::newRow("cleared after an offscreen grab") << 3;
        QTest::newRow("cleared, then hidden") << 4;
        QTest::newRow("cleared, then render failed") << 5;
        QTest::newRow("cleared, then submitted while hidden") << 6;
    }

    void rhiUnsubmittedFrameSettlesWhenReplaced()
    {
        QFETCH(int, path);
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        const auto source = [&] {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.at(slot);
        };
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        const auto presentCloud = [&](float half) {
            const auto rev = widget.allocateConversionRevision();
            widget.submitConversion(rev, slot);
            widget.setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        // The grab encodes the first content without submitting it. The
        // newer content then arrives before any queued settle can run.
        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget.observeTarget(first, [&](State result) { firstState = result; });
        QVERIFY(paintedSamples(widget.grabFramebuffer()) > 0);
        QVERIFY(!firstState.has_value());
        if (path == 0) emit widget.renderFailed();
        if (path >= 3) {
            // Cleared content is cancelled, whichever path abandons its frame.
            widget.clearData();
            if (path == 4 || path == 6) widget.hide();
            if (path == 5) emit widget.renderFailed();
            if (path == 6) emit widget.frameSubmitted();
            QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
            QCOMPARE(*firstState, State::Cancelled);
            if (path == 4 || path == 6) {
                widget.show();
                QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
                QTest::qWait(200);
            }
            QCOMPARE(source().cancelled, std::uint64_t{1});
            QCOMPARE(source().rendered, std::uint64_t{0});
            return;
        }
        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget.observeTarget(second, [&](State result) { secondState = result; });
        if (path == 2) {
            widget.hide();
            emit widget.frameSubmitted();
        }

        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*secondState, path == 2 ? State::SkippedHidden : State::Rendered3D);
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Superseded);
        QCOMPARE(source().superseded, std::uint64_t{1});
        QCOMPARE(source().rendered, std::uint64_t(path == 2 ? 0 : 1));
    }

    void rhiContentPresentedWhileUnexposedStillFinishes_data()
    {
        QTest::addColumn<int>("state");
        QTest::newRow("never shown") << 0;
        QTest::newRow("hidden") << 1;
        QTest::newRow("minimized") << 2;
    }

    void rhiContentPresentedWhileUnexposedStillFinishes()
    {
        QFETCH(int, state);
        ge::rhi::RhiViewerWidget widget;
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        if (state != 0) {
            widget.show();
            QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
            widget.setPointCloud(directPointCloud(10.f), widget.allocateConversionRevision());
            QTRY_VERIFY_WITH_TIMEOUT(finished.size() > 0, graphics_test::hangLimitMs);
            if (state == 1) widget.hide();
            else {
                widget.showMinimized();
                QTRY_VERIFY_WITH_TIMEOUT(!widget.windowHandle()->isExposed(), graphics_test::hangLimitMs);
            }
            // Drain every settle that the window change itself queued.
            QTest::qWait(1000);
        }

        // Neither a waiter nor an observer asks for these completions, and
        // unchanged bounds leave no other reason to schedule one.
        for (int frame = 0; frame < 2; ++frame) {
            const int before = finished.size();
            widget.setPointCloud(directPointCloud(10.f), widget.allocateConversionRevision());
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(), before + 1, graphics_test::hangLimitMs);
            QTest::qWait(100);
            QCOMPARE(finished.size(), before + 1);
        }
    }

    void rhiDestroyFromRenderFinishedCallbackIsSafe()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");

        // Normal submission: deleting the widget from a renderFinished
        // listener must not let the emitter touch the freed widget afterwards.
        {
            auto* widget = new ge::rhi::RhiViewerWidget;
            widget->setPaintCounters(counters);
            widget->setAttribute(Qt::WA_ShowWithoutActivating);
            widget->resize(320, 240);
            widget->show();
            QVERIFY(QTest::qWaitForWindowExposed(widget, graphics_test::hangLimitMs));
            const auto first = widget->allocateConversionRevision();
            widget->submitConversion(first, slot);
            widget->setPointCloud(directPointCloud(10.f), first);
            std::optional<State> firstState;
            widget->observeTarget(first, [&](State result) { firstState = result; });
            QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
            QCOMPARE(*firstState, State::Rendered3D);

            bool destroyed = false;
            bool waiterRan = false;
            RenderFinishedRelay relay([&widget, &destroyed] {
                if (widget != nullptr)
                {
                    destroyed = true;
                    delete widget;
                    widget = nullptr;
                }
            });
            connect(widget, SIGNAL(renderFinished()), &relay, SLOT(run()));
            const auto second = widget->allocateConversionRevision();
            widget->submitConversion(second, slot);
            widget->setPointCloud(directPointCloud(9.f), second);
            widget->whenRendered([&] { waiterRan = true; });
            QTRY_VERIFY_WITH_TIMEOUT(destroyed, graphics_test::hangLimitMs);
            QVERIFY(widget == nullptr);
            QTest::qWait(200);
            qInfo() << "Destroy from renderFinished (normal): waiter ran" << waiterRan;
        }

        // Failed-draw settlement: the same deletion must be safe on the
        // queued settle path, which also emits renderFinished.
        {
            auto* widget = new ge::rhi::RhiViewerWidget;
            widget->setPaintCounters(counters);
            widget->setAttribute(Qt::WA_ShowWithoutActivating);
            widget->resize(320, 240);
            useUnusableBackend(*widget);
            widget->show();
            QVERIFY(QTest::qWaitForWindowExposed(widget, graphics_test::hangLimitMs));
            bool destroyed = false;
            bool waiterRan = false;
            RenderFinishedRelay relay([&widget, &destroyed] {
                if (widget != nullptr)
                {
                    destroyed = true;
                    delete widget;
                    widget = nullptr;
                }
            });
            connect(widget, SIGNAL(renderFinished()), &relay, SLOT(run()));
            const auto rev = widget->allocateConversionRevision();
            widget->submitConversion(rev, slot);
            widget->setPointCloud(directPointCloud(10.f), rev);
            widget->whenRendered([&] { waiterRan = true; });
            QTRY_VERIFY_WITH_TIMEOUT(destroyed, graphics_test::hangLimitMs);
            QVERIFY(widget == nullptr);
            QTest::qWait(200);
            qInfo() << "Destroy from renderFinished (failed draw): waiter ran" << waiterRan;
        }
    }

    void liveStreamFinishesWhileMinimizedAndAfterRestore()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740, 520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);

        int applied = 0;
        const auto submit = [&](std::uint64_t index, std::uint8_t value) {
            GraphicsSubmitOptions options;
            options.onOutcome = [&applied](const GraphicsFrameEvent& event) {
                if (event.outcome == GraphicsFrameOutcome::Applied) ++applied;
            };
            return viewer.setFrame(liveMonoFrame(index, value), options).status;
        };
        const auto committedIndex = [&]() {
            const auto snapshot = viewer.activeSourceSnapshot();
            return snapshot && snapshot->root ? snapshot->root->metadata().frameIndex.value()
                                              : std::uint64_t{0};
        };

        QCOMPARE(submit(0, 10), GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible()
                                 && native->property("submittedInspectionRevision").toULongLong(),
                                 graphics_test::hangLimitMs);

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.center = QPointF(31.5, 31.5);
        request.region.width = request.region.height = 64;
        QVERIFY(viewer.requestAnalysis(request, true) != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.liveAnalysisBindings().isEmpty(), graphics_test::hangLimitMs);
        const auto bindings = viewer.liveAnalysisBindings();
        const QUuid bindingId =
            QUuid::fromString(bindings.at(0).toObject().value(QStringLiteral("bindingId")).toString());
        QVERIFY(!bindingId.isNull());
        QVERIFY(viewer.setLiveAnalysisBinding(bindingId, true));
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible()
                                 && native->property("submittedInspectionRevision").toULongLong(),
                                 graphics_test::hangLimitMs);

        QCOMPARE(submit(1, 20), GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(applied >= 2 && committedIndex() >= 1, graphics_test::hangLimitMs);
        qInfo() << "Live stream before minimize: applied" << applied
                << "committed frame" << committedIndex();

        viewer.showMinimized();
        QTRY_VERIFY_WITH_TIMEOUT(viewer.windowHandle() != nullptr
                                 && (viewer.windowHandle()->windowState() & Qt::WindowMinimized) == Qt::WindowMinimized,
                                 graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.windowHandle()->isExposed(), graphics_test::hangLimitMs);
        qInfo() << "Minimized viewer: isVisible" << viewer.isVisible()
                << "exposed" << viewer.windowHandle()->isExposed();
        for (std::uint64_t index = 2; index <= 7; ++index)
        {
            QCOMPARE(submit(index, static_cast<std::uint8_t>(10 + index)),
                     GraphicsSubmitStatus::Accepted);
            QTest::qWait(100);
        }
        QTRY_VERIFY_WITH_TIMEOUT(committedIndex() >= 6, graphics_test::hangLimitMs);
        qInfo() << "Live stream while minimized: applied" << applied
                << "committed frame" << committedIndex();

        viewer.showNormal();
        viewer.activateWindow();
        {
            QElapsedTimer timer;
            timer.start();
            bool exposed = false;
            while (timer.elapsed() < 2500)
            {
                exposed = viewer.windowHandle() && viewer.windowHandle()->isExposed();
                if (exposed) break;
                QTest::qWait(50);
            }
            if (!exposed)
                QSKIP("Deminiaturized window does not become exposed in this session");
        }
        const auto restoredRevision = native->property("stagedInspectionRevision").toULongLong();
        QCOMPARE(submit(8, 90), GraphicsSubmitStatus::Accepted);
        QCOMPARE(submit(9, 99), GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(committedIndex() >= 9, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(
            native->property("submittedInspectionRevision").toULongLong() >= restoredRevision
                && native->property("submittedInspectionRevision").toULongLong() != 0,
            graphics_test::hangLimitMs);
        qInfo() << "Live stream after restore: applied" << applied
                << "committed frame" << committedIndex();
    }

    void rhiEmbeddedWidgetSettlesWhileMinimized()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        const auto sourceRendered = [&]() {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.size() > slot ? snap[slot].rendered : std::uint64_t{999999};
        };
        const auto waitUntilExposed = [](const QWidget& host, bool exposed) {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 2500)
            {
                if (host.windowHandle() && host.windowHandle()->isExposed() == exposed) return true;
                QTest::qWait(50);
            }
            return false;
        };

        QWidget top;
        top.setAttribute(Qt::WA_ShowWithoutActivating);
        auto* layout = new QVBoxLayout(&top);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* widget = new ge::rhi::RhiViewerWidget(&top);
        widget->setPaintCounters(counters);
        layout->addWidget(widget);
        top.setGeometry(300, 300, 300, 300);
        top.show();
        QVERIFY(QTest::qWaitForWindowExposed(&top, graphics_test::hangLimitMs));
        QVERIFY(widget->windowHandle() == nullptr);
        qInfo() << "Embedded widget: windowHandle null" << (widget->windowHandle() == nullptr)
                << "visible" << widget->isVisible()
                << "top exposed" << top.windowHandle()->isExposed();
        QSignalSpy finished(widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        const auto presentCloud = [&](float half) {
            const auto rev = widget->allocateConversionRevision();
            widget->submitConversion(rev, slot);
            widget->setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget->observeTarget(first, [&](State result) { firstState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Rendered3D);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        const int finishedAfterFirst = finished.size();

        top.showMinimized();
        QTRY_VERIFY_WITH_TIMEOUT(top.windowHandle() != nullptr
                                 && (top.windowHandle()->windowState() & Qt::WindowMinimized) == Qt::WindowMinimized,
                                 graphics_test::hangLimitMs);
        QTRY_VERIFY(!top.windowHandle()->isExposed());
        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget->observeTarget(second, [&](State result) { secondState = result; });
        bool secondWaiter = false;
        widget->whenRendered([&] { secondWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value() && secondWaiter, graphics_test::hangLimitMs);
        qInfo() << "Minimized embedded second revision settled as" << int(*secondState);
        QCOMPARE(*secondState, State::SkippedHidden);
        QVERIFY(finished.size() > finishedAfterFirst);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});

        const auto third = presentCloud(8.f);
        std::optional<State> thirdState;
        widget->observeTarget(third, [&](State result) { thirdState = result; });
        bool thirdWaiter = false;
        widget->whenRendered([&] { thirdWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(thirdState.has_value() && thirdWaiter, graphics_test::hangLimitMs);
        QCOMPARE(*thirdState, State::SkippedHidden);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        const auto staged = widget->stagedInspectionRevision();
        QVERIFY(staged != 0);

        top.showNormal();
        top.activateWindow();
        if (!waitUntilExposed(top, true))
            QSKIP("Deminiaturized window does not become exposed in this session");
        QTRY_COMPARE_WITH_TIMEOUT(widget->submittedInspectionRevision(), staged, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(sourceRendered() == 2, graphics_test::hangLimitMs);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{2});
        QTest::qWait(300);
        QCOMPARE(sourceRendered(), std::uint64_t{2});
        QVERIFY(paintedSamples(widget->grabFramebuffer()) > 0);
    }

#if defined(Q_OS_MACOS)
    // Only macOS reports a visible but fully covered window as unexposed.
    void rhiEmbeddedWidgetSettlesWhileCovered()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        const auto sourceRendered = [&]() {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.size() > slot ? snap[slot].rendered : std::uint64_t{999999};
        };
        const auto waitUntilExposed = [](const QWidget& host, bool exposed) {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 2500)
            {
                if (host.windowHandle() && host.windowHandle()->isExposed() == exposed) return true;
                QTest::qWait(50);
            }
            return false;
        };

        QWidget top;
        top.setAttribute(Qt::WA_ShowWithoutActivating);
        auto* layout = new QVBoxLayout(&top);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* widget = new ge::rhi::RhiViewerWidget(&top);
        widget->setPaintCounters(counters);
        layout->addWidget(widget);
        top.setGeometry(300, 300, 300, 300);
        top.show();
        QVERIFY(QTest::qWaitForWindowExposed(&top, graphics_test::hangLimitMs));
        QVERIFY(widget->windowHandle() == nullptr);
        QSignalSpy finished(widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        const auto presentCloud = [&](float half) {
            const auto rev = widget->allocateConversionRevision();
            widget->submitConversion(rev, slot);
            widget->setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget->observeTarget(first, [&](State result) { firstState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Rendered3D);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});
        const int finishedAfterFirst = finished.size();

        QWidget cover;
        if (!showCoverWindow(top, cover))
            QSKIP("Platform does not stably report a fully covered window as unexposed in this session");
        if (top.windowHandle()->isExposed())
            QSKIP("Platform does not sustain occlusion of the covered window in this session");
        qInfo() << "Covered embedded widget: top exposed" << top.windowHandle()->isExposed()
                << "widget visible" << widget->isVisible();
        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget->observeTarget(second, [&](State result) { secondState = result; });
        bool secondWaiter = false;
        widget->whenRendered([&] { secondWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value() && secondWaiter, graphics_test::hangLimitMs);
        qInfo() << "Covered second revision settled as" << int(*secondState);
        QCOMPARE(*secondState, State::SkippedHidden);
        QVERIFY(finished.size() > finishedAfterFirst);

        const auto third = presentCloud(8.f);
        std::optional<State> thirdState;
        widget->observeTarget(third, [&](State result) { thirdState = result; });
        bool thirdWaiter = false;
        widget->whenRendered([&] { thirdWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(thirdState.has_value() && thirdWaiter, graphics_test::hangLimitMs);
        QCOMPARE(*thirdState, State::SkippedHidden);
        const auto staged = widget->stagedInspectionRevision();
        QVERIFY(staged != 0);
        // A covered frame may still be submitted internally if exposure
        // flips back before its paint; count contributions relatively and
        // require exactly-once stability after the restore draw below.
        const auto slotBeforeUncover = sourceRendered();

        cover.hide();
        top.raise();
        QVERIFY(waitUntilExposed(top, true));
        QTRY_COMPARE_WITH_TIMEOUT(widget->submittedInspectionRevision(), staged, graphics_test::hangLimitMs);
        QTest::qWait(300);
        const auto slotAfterUncover = sourceRendered();
        QVERIFY(slotAfterUncover == slotBeforeUncover || slotAfterUncover == slotBeforeUncover + 1);
        QVERIFY(slotAfterUncover >= 2);
        widget->update();
        QTest::qWait(300);
        QCOMPARE(sourceRendered(), slotAfterUncover);
        QVERIFY(paintedSamples(widget->grabFramebuffer()) > 0);

        // A request made before coverage settles from the exposure loss
        // itself; hold the paint so no racing paint can settle it first.
        widget->setUpdatesEnabled(false);
        const auto slotBeforeFourth = sourceRendered();
        const auto fourth = presentCloud(7.f);
        std::optional<State> fourthState;
        widget->observeTarget(fourth, [&](State result) { fourthState = result; });
        bool fourthWaiter = false;
        widget->whenRendered([&] { fourthWaiter = true; });
        if (!showCoverWindow(top, cover))
            QSKIP("Platform does not stably report a fully covered window as unexposed in this session");
        QTRY_VERIFY_WITH_TIMEOUT(fourthState.has_value() && fourthWaiter, graphics_test::hangLimitMs);
        qInfo() << "Request pending before coverage settled as" << int(*fourthState);
        QCOMPARE(*fourthState, State::SkippedHidden);
        QCOMPARE(sourceRendered(), slotBeforeFourth);
        const auto stagedFourth = widget->stagedInspectionRevision();

        cover.hide();
        top.raise();
        QVERIFY(waitUntilExposed(top, true));
        widget->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(widget->submittedInspectionRevision(), stagedFourth, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(sourceRendered() == slotBeforeFourth + 1, graphics_test::hangLimitMs);
    }
#endif

    void rhiReparentedAncestorSettlesInSecondWindow()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        const auto sourceRendered = [&]() {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.size() > slot ? snap[slot].rendered : std::uint64_t{999999};
        };
        const auto waitUntilExposed = [](const QWidget& host, bool exposed) {
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 2500)
            {
                if (host.windowHandle() && host.windowHandle()->isExposed() == exposed) return true;
                QTest::qWait(50);
            }
            return false;
        };

        QWidget top1;
        top1.setAttribute(Qt::WA_ShowWithoutActivating);
        auto* layout1 = new QVBoxLayout(&top1);
        layout1->setContentsMargins(0, 0, 0, 0);
        auto* ancestor = new QWidget(&top1);
        auto* ancestorLayout = new QVBoxLayout(ancestor);
        ancestorLayout->setContentsMargins(0, 0, 0, 0);
        auto* widget = new ge::rhi::RhiViewerWidget(ancestor);
        widget->setPaintCounters(counters);
        ancestorLayout->addWidget(widget);
        layout1->addWidget(ancestor);
        top1.resize(400, 300);
        top1.show();
        QVERIFY(QTest::qWaitForWindowExposed(&top1, graphics_test::hangLimitMs));
        QSignalSpy finished(widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());
        const auto presentCloud = [&](float half) {
            const auto rev = widget->allocateConversionRevision();
            widget->submitConversion(rev, slot);
            widget->setPointCloud(directPointCloud(half), rev);
            return rev;
        };

        const auto first = presentCloud(10.f);
        std::optional<State> firstState;
        widget->observeTarget(first, [&](State result) { firstState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Rendered3D);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{1});

        QWidget top2;
        top2.setAttribute(Qt::WA_ShowWithoutActivating);
        auto* layout2 = new QVBoxLayout(&top2);
        layout2->setContentsMargins(0, 0, 0, 0);
        layout2->addWidget(ancestor);
        top2.resize(400, 300);
        top2.show();
        QVERIFY(QTest::qWaitForWindowExposed(&top2, graphics_test::hangLimitMs));
        QTRY_VERIFY_WITH_TIMEOUT(widget->isVisible(), graphics_test::hangLimitMs);

        const auto second = presentCloud(9.f);
        std::optional<State> secondState;
        widget->observeTarget(second, [&](State result) { secondState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value(), graphics_test::hangLimitMs);
        QCOMPARE(*secondState, State::Rendered3D);
        QCOMPARE(sourceRendered(), std::uint64_t{2});

        // Request the next frame, then minimize the second window before the
        // event loop can draw it. The new top-level window's state change
        // must settle the request.
        const auto third = presentCloud(8.f);
        std::optional<State> thirdState;
        widget->observeTarget(third, [&](State result) { thirdState = result; });
        bool thirdWaiter = false;
        widget->whenRendered([&] { thirdWaiter = true; });
        // Hold the paint so the window-state change (not a racing paint)
        // settles it.
        widget->setUpdatesEnabled(false);
        top2.showMinimized();
        QTRY_VERIFY_WITH_TIMEOUT(top2.windowHandle() != nullptr
                                 && (top2.windowHandle()->windowState() & Qt::WindowMinimized) == Qt::WindowMinimized,
                                 graphics_test::hangLimitMs);
        QTRY_VERIFY(!top2.windowHandle()->isExposed());
        QTRY_VERIFY_WITH_TIMEOUT(thirdState.has_value() && thirdWaiter, graphics_test::hangLimitMs);
        qInfo() << "Reparented widget in minimized second window settled as" << int(*thirdState);
        QCOMPARE(*thirdState, State::SkippedHidden);
        QCOMPARE(sourceRendered(), std::uint64_t{2});
        const auto staged = widget->stagedInspectionRevision();

        top2.showNormal();
        top2.activateWindow();
        if (!waitUntilExposed(top2, true))
            QSKIP("Deminiaturized window does not become exposed in this session");
        widget->setUpdatesEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(widget->submittedInspectionRevision(), staged, graphics_test::hangLimitMs);
        QTRY_VERIFY_WITH_TIMEOUT(sourceRendered() == 3, graphics_test::hangLimitMs);
    }

    void rhiSecondObserverAfterFailedDrawSettles()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("direct");
        ge::rhi::RhiViewerWidget widget;
        widget.setPaintCounters(counters);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.resize(320, 240);
        useUnusableBackend(widget);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));
        QSignalSpy finished(&widget, SIGNAL(renderFinished()));
        QVERIFY(finished.isValid());

        const auto rev = widget.allocateConversionRevision();
        widget.submitConversion(rev, slot);
        widget.setPointCloud(directPointCloud(10.f), rev);
        std::optional<State> firstState;
        widget.observeTarget(rev, [&](State result) { firstState = result; });
        bool firstWaiter = false;
        widget.whenRendered([&] { firstWaiter = true; });
        QTRY_VERIFY_WITH_TIMEOUT(firstState.has_value() && firstWaiter, graphics_test::hangLimitMs);
        QCOMPARE(*firstState, State::Cancelled);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{0});

        std::optional<State> secondState;
        int secondCallbacks = 0;
        widget.observeTarget(rev, [&](State result) { ++secondCallbacks; secondState = result; });
        QTRY_VERIFY_WITH_TIMEOUT(secondState.has_value(), graphics_test::hangLimitMs);
        qInfo() << "Second observer after failed settle settled as" << int(*secondState)
                << "callbacks" << secondCallbacks << "renderFinished" << finished.size();
        QCOMPARE(*secondState, State::Cancelled);
        QCOMPARE(secondCallbacks, 1);
        const int finishedAfterSecond = finished.size();
        QTest::qWait(400);
        QCOMPARE(secondCallbacks, 1);
        QCOMPARE(finished.size(), finishedAfterSecond);
        QCOMPARE(counters->renderedFrames(), std::uint64_t{0});
    }

#if defined(Q_OS_MACOS)
    // Only macOS reports a visible but fully covered window as unexposed.
    void liveStreamFinishesWhileCoveredAndAfterUncover()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.setAttribute(Qt::WA_ShowWithoutActivating);
        viewer.resize(740, 520);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer, graphics_test::hangLimitMs));
        auto* native = viewer.findChild<QRhiWidget*>(QStringLiteral("GraphicsNativeRhiView"));
        QVERIFY(native);

        int applied = 0;
        const auto submit = [&](std::uint64_t index, std::uint8_t value) {
            GraphicsSubmitOptions options;
            options.onOutcome = [&applied](const GraphicsFrameEvent& event) {
                if (event.outcome == GraphicsFrameOutcome::Applied) ++applied;
            };
            return viewer.setFrame(liveMonoFrame(index, value), options).status;
        };
        const auto committedIndex = [&]() {
            const auto snapshot = viewer.activeSourceSnapshot();
            return snapshot && snapshot->root ? snapshot->root->metadata().frameIndex.value()
                                              : std::uint64_t{0};
        };

        QCOMPARE(submit(0, 10), GraphicsSubmitStatus::Accepted);
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible()
                                 && native->property("submittedInspectionRevision").toULongLong(),
                                 graphics_test::hangLimitMs);

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.center = QPointF(31.5, 31.5);
        request.region.width = request.region.height = 64;
        QVERIFY(viewer.requestAnalysis(request, true) != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!viewer.liveAnalysisBindings().isEmpty(), graphics_test::hangLimitMs);
        const auto bindings = viewer.liveAnalysisBindings();
        const QUuid bindingId =
            QUuid::fromString(bindings.at(0).toObject().value(QStringLiteral("bindingId")).toString());
        QVERIFY(!bindingId.isNull());
        QVERIFY(viewer.setLiveAnalysisBinding(bindingId, true));
        viewer.setDisplayMode(GraphicsDisplayMode::Surface3D);
        QTRY_VERIFY_WITH_TIMEOUT(native->isVisible()
                                 && native->property("submittedInspectionRevision").toULongLong(),
                                 graphics_test::hangLimitMs);

        QCOMPARE(submit(1, 20), GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(applied >= 2 && committedIndex() >= 1, graphics_test::hangLimitMs);
        qInfo() << "Live stream before cover: applied" << applied
                << "committed frame" << committedIndex();

        QWidget cover;
        if (!showCoverWindow(viewer, cover))
            QSKIP("Platform does not stably report a fully covered window as unexposed in this session");
        QTest::qWait(1000);
        if (viewer.windowHandle() && viewer.windowHandle()->isExposed())
            QSKIP("Platform does not sustain occlusion of the covered window in this session");
        qInfo() << "Covered viewer: isVisible" << viewer.isVisible()
                << "native visible" << native->isVisible()
                << "native windowHandle null" << (native->windowHandle() == nullptr);
        for (std::uint64_t index = 2; index <= 7; ++index)
        {
            QCOMPARE(submit(index, static_cast<std::uint8_t>(10 + index)),
                     GraphicsSubmitStatus::Accepted);
            QTest::qWait(100);
        }
        QTRY_VERIFY_WITH_TIMEOUT(committedIndex() >= 6, graphics_test::hangLimitMs);
        qInfo() << "Live stream while covered: applied" << applied
                << "committed frame" << committedIndex();

        cover.hide();
        viewer.raise();
        QTRY_VERIFY_WITH_TIMEOUT(viewer.windowHandle() && viewer.windowHandle()->isExposed(), graphics_test::hangLimitMs);
        QCOMPARE(submit(8, 90), GraphicsSubmitStatus::Accepted);
        QCOMPARE(submit(9, 99), GraphicsSubmitStatus::Accepted);
        QTRY_VERIFY_WITH_TIMEOUT(committedIndex() >= 9, graphics_test::hangLimitMs);
        qInfo() << "Live stream after uncover: applied" << applied
                << "committed frame" << committedIndex();
    }
#endif

};

QTEST_MAIN(ExperimentalNativeViewerValueProbe)
#include "ExperimentalNativeViewerValueProbe.moc"
