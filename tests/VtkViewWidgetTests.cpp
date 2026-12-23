#include <QEventLoop>
#include <QScopeGuard>
#include <QTimer>
#include <QApplication>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QVTKOpenGLNativeWidget.h>
#include <QSurfaceFormat>
#include <QColorSpace>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QtTest/QtTest>

#include <vtkCamera.h>
#include <vtkCommand.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkOutputWindow.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>
#include <vtkVersion.h>

#include <vtkActor.h>
#include <vtkActor2D.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPointPicker.h>
#include <vtkRenderWindowInteractor.h>

#include "engine/GraphicsViewer.h"
#include "graphics/vtk/ScreenProjectedInteractorStyle.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"
#include "graphics/vtk/VtkViewWidget.h"
#include "graphics/PresentationPaintCounters.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImage.h"

#include "engine/range/RangeFrameGeometryBuilder.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

namespace
{
void drainTargetReceipts()
{
    QEventLoop loop;
    QTimer::singleShot(500, &loop, &QEventLoop::quit);
    loop.exec();
}

template <typename T>
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameBuilder builder;
    return builder.adopt(std::move(values)).value();
}

template <typename T>
std::vector<T> toVector(const GraphicsSpan<T>& span)
{
    return std::vector<T>(span.begin(), span.end());
}

PointCloudData makePointCloud()
{
    PointCloudData cloud;
    cloud.xyz = makeSpan<float>({
        -1.0F, -1.0F, 0.0F,
        1.0F, -1.0F, 0.0F,
        1.0F, 1.0F, 0.0F,
        -1.0F, 1.0F, 0.0F
    });
    return cloud;
}

constexpr int kWaveWidth = 64;
constexpr int kWaveHeight = 48;

/** @brief Counts VTK errors routed through the installed output window. */
class VtkErrorCounter final : public vtkCommand
{
public:
    static VtkErrorCounter* New() { return new VtkErrorCounter; }

    void Execute(vtkObject*, unsigned long, void* callData) override
    {
        ++count;
        if (first.isEmpty() && callData != nullptr)
        {
            first = QString::fromLocal8Bit(static_cast<const char*>(callData)).trimmed();
        }
    }

    int count = 0;
    QString first;
};

/** Samples actual GL culling state during mapper shader update (inside Render). */
class AfCullStateObserver final : public vtkCommand
{
public:
    static AfCullStateObserver* New() { return new AfCullStateObserver; }

    void Execute(vtkObject*, unsigned long eventId, void*) override
    {
        if (eventId != vtkCommand::UpdateShaderEvent || !samplingActive) return;
        ++samples;
        auto* context = QOpenGLContext::currentContext();
        if (context == nullptr || context != expectedContext)
        {
            ++wrongContext;
            return;
        }
        auto* functions = context->functions();
        lastCullEnabled = functions->glIsEnabled(GL_CULL_FACE) == GL_TRUE;
        functions->glGetIntegerv(GL_CULL_FACE_MODE, &lastCullMode);
        functions->glGetIntegerv(GL_FRONT_FACE, &lastFrontFace);
    }

    QOpenGLContext* expectedContext = nullptr;
    bool samplingActive = false;
    int samples = 0;
    int wrongContext = 0;
    bool lastCullEnabled = false;
    GLint lastCullMode = -1;
    GLint lastFrontFace = -1;
};

/**
 * @brief Explicit opt-in gate for the genuine native-OpenGL slots.
 * @details Unset/empty skips; exactly "1" proceeds only on windows/cocoa QPA.
 */
QString nativeGlBackendSummary()
{
    return QStringLiteral("Qt %1, VTK %2, QPA %3")
        .arg(QLatin1String(qVersion()),
             QLatin1String(vtkVersion::GetVTKVersion()),
             QGuiApplication::platformName());
}

enum class NativeGlGate
{
    NotRequested,
    Ready,
    InvalidValue,
    UnsupportedPlatform
};

struct NativeGlGateResult
{
    NativeGlGate gate = NativeGlGate::NotRequested;
    QString message;
};

NativeGlGateResult nativeGlGate()
{
    const QString platform = QGuiApplication::platformName();
    const QString backend = nativeGlBackendSummary();
    constexpr const char* variable = "GRAPHICSENGINE_TEST_REQUIRE_NATIVE";
    if (!qEnvironmentVariableIsSet(variable)
        || qEnvironmentVariable(variable).isEmpty())
    {
        return {NativeGlGate::NotRequested,
                QStringLiteral("Requires a native OpenGL window: set %1=1 and run "
                               "with the native QPA (windows on Windows, cocoa on "
                               "macOS) (%2)")
                    .arg(QLatin1String(variable), backend)};
    }
    if (qEnvironmentVariable(variable) != QLatin1String("1"))
    {
        return {NativeGlGate::InvalidValue,
                QStringLiteral("%1 must be exactly \"1\" (or unset); got \"%2\" (%3)")
                    .arg(QLatin1String(variable), qEnvironmentVariable(variable), backend)};
    }
    QString expectedPlatform;
#if defined(Q_OS_WIN)
    expectedPlatform = QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    expectedPlatform = QStringLiteral("cocoa");
#else
    return {NativeGlGate::UnsupportedPlatform,
            QStringLiteral("%1=1 native runs are supported only on Windows "
                           "(windows QPA) and macOS (cocoa QPA); Linux is "
                           "unsupported (%2)")
                .arg(QLatin1String(variable), backend)};
#endif
    if (platform != expectedPlatform)
    {
        return {NativeGlGate::UnsupportedPlatform,
                QStringLiteral("%1=1 requires the %2 QPA on this platform; got "
                               "QPA \"%3\" (%4)")
                    .arg(QLatin1String(variable), expectedPlatform, platform, backend)};
    }
    return {NativeGlGate::Ready, backend};
}

/**
 * @brief Verifies the actual `QVTKOpenGLNativeWidget` desktop GL context.
 * @details An already-current target stays current without make/done; after a
 *          switch the previous context/surface is restored on every path.
 */
bool verifyNativeGlContext(QVTKOpenGLNativeWidget* nativeWidget, QString& error)
{
    const QString platform = QGuiApplication::platformName();
    double widgetDevicePixelRatio = -1.0;
    QString glVersion;
    QString glVendor;
    QString glRenderer;
    const auto report = [&](const bool ok, const QString& message) {
        error = message;
        qInfo("Native GL diagnostics: Qt %s, VTK %s, QPA %s, widget DPR %f, "
              "GL version \"%s\", vendor \"%s\", renderer \"%s\"",
              qVersion(), vtkVersion::GetVTKVersion(), qPrintable(platform),
              widgetDevicePixelRatio, qPrintable(glVersion),
              qPrintable(glVendor), qPrintable(glRenderer));
        return ok;
    };
    if (nativeWidget == nullptr)
        return report(false, QStringLiteral("QVTKOpenGLNativeWidget is null"));
    widgetDevicePixelRatio = nativeWidget->devicePixelRatioF();
    QOpenGLContext* const context = nativeWidget->context();
    if (context == nullptr)
        return report(false, QStringLiteral("QVTKOpenGLNativeWidget has no OpenGL context"));
    if (!context->isValid() || !nativeWidget->isValid())
        return report(false, QStringLiteral("QVTKOpenGLNativeWidget OpenGL context is invalid"));

    QOpenGLContext* const previous = QOpenGLContext::currentContext();
    const bool alreadyCurrent = previous == context;
    if (!alreadyCurrent)
        nativeWidget->makeCurrent();
    const bool current = QOpenGLContext::currentContext() == context;
    QString failure;
    if (!current)
    {
        failure = QStringLiteral("QVTKOpenGLNativeWidget context could not be made current");
    }
    else
    {
        QOpenGLFunctions* const functions = context->functions();
        if (functions == nullptr)
        {
            failure = QStringLiteral("QVTKOpenGLNativeWidget context has no OpenGL functions");
        }
        else
        {
            const auto readString = [functions](const GLenum name) {
                const unsigned char* const text = functions->glGetString(name);
                return text != nullptr
                    ? QString::fromLatin1(reinterpret_cast<const char*>(text)).trimmed()
                    : QString();
            };
            glVersion = readString(GL_VERSION);
            glVendor = readString(GL_VENDOR);
            glRenderer = readString(GL_RENDERER);
            static const QRegularExpression versionPattern(QStringLiteral("(\\d+)\\.(\\d+)"));
            const QRegularExpressionMatch match = versionPattern.match(glVersion);
            if (context->isOpenGLES())
            {
                failure = QStringLiteral("requires desktop OpenGL, got OpenGL ES \"%1\"").arg(glVersion);
            }
            else if (glVersion.isEmpty() || glVendor.isEmpty() || glRenderer.isEmpty())
            {
                failure = QStringLiteral("OpenGL context reported an empty version, vendor or renderer string");
            }
            else if (!match.hasMatch())
            {
                failure = QStringLiteral("could not parse OpenGL version \"%1\"").arg(glVersion);
            }
            else if (match.captured(1).toInt() < 3
                     || (match.captured(1).toInt() == 3 && match.captured(2).toInt() < 2))
            {
                failure = QStringLiteral("Native OpenGL %1 is below the required desktop 3.2").arg(glVersion);
            }
        }
    }

    if (!alreadyCurrent)
    {
        if (current)
            nativeWidget->doneCurrent();
        if (previous != nullptr)
        {
            QSurface* const previousSurface = previous->surface();
            if (previousSurface == nullptr || !previous->makeCurrent(previousSurface)
                || QOpenGLContext::currentContext() != previous)
            {
                const QString restoreFailure =
                    QStringLiteral("failed to restore the previous OpenGL context");
                failure = failure.isEmpty() ? restoreFailure
                                            : failure + QStringLiteral("; ") + restoreFailure;
            }
        }
    }
    return report(failure.isEmpty(), failure);
}

/**
 * @brief Dense, origin-centered point grid whose Height spans [zBase, zBase + 10].
 *
 * @details Small coordinates plus a distinct Z range keep the GPU vertex-shader
 *          Height path active (raw coordinates, no shift/scale) while the ramp is
 *          still wide enough that a wrong range is visible.
 */
PointCloudData makeGpuHeightCloud(const float zBase)
{
    constexpr int kColumns = 48;
    constexpr int kRows = 36;
    std::vector<float> xyz;
    xyz.reserve(std::size_t(kColumns) * std::size_t(kRows) * 3U);
    for (int row = 0; row < kRows; ++row)
    {
        for (int column = 0; column < kColumns; ++column)
        {
            xyz.push_back(-0.5F + static_cast<float>(column) / static_cast<float>(kColumns - 1));
            xyz.push_back(-0.5F + static_cast<float>(row) / static_cast<float>(kRows - 1));
            xyz.push_back(zBase + 10.0F * static_cast<float>(row) / static_cast<float>(kRows - 1));
        }
    }
    PointCloudData cloud;
    cloud.xyz = makeSpan<float>(std::move(xyz));
    return cloud;
}

PointCloudData makeConstantZCloud(const float zValue, const float xySpan)
{
    constexpr int kColumns = 48;
    constexpr int kRows = 36;
    std::vector<float> xyz;
    xyz.reserve(std::size_t(kColumns) * std::size_t(kRows) * 3U);
    for (int row = 0; row < kRows; ++row)
    {
        for (int column = 0; column < kColumns; ++column)
        {
            xyz.push_back(xySpan * (-0.5F + static_cast<float>(column) / static_cast<float>(kColumns - 1)));
            xyz.push_back(xySpan * (-0.5F + static_cast<float>(row) / static_cast<float>(kRows - 1)));
            xyz.push_back(zValue);
        }
    }
    PointCloudData cloud;
    cloud.xyz = makeSpan<float>(std::move(xyz));
    return cloud;
}

/**
 * Organized wave whose Z moves by several grid steps per frame. A nearest
 * search seeded with the previous marker would slide along the wave.
 */
RangeFrame makeWaveFrame(const int frameIndex, const int invalidRow = -1,
                         const int width = kWaveWidth, const int height = kWaveHeight)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xScale = 0.01;
    frame.yScale = 0.01;
    std::vector<float> zValues(static_cast<std::size_t>(width) * height);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            zValues[index] = y == invalidRow
                ? std::numeric_limits<float>::quiet_NaN()
                : static_cast<float>(3.0 * std::sin(x * 0.2 + frameIndex * 0.7));
        }
    }
    frame.zValues = makeSpan(std::move(zValues));
    return frame;
}

void presentWave(VtkViewWidget& widget, const bool pointCloud, const int frameIndex,
                 const int invalidRow = -1, const int width = kWaveWidth,
                 const int height = kWaveHeight)
{
    RangeFrame frame = makeWaveFrame(frameIndex, invalidRow, width, height);
    if (!pointCloud)
    {
        widget.setRangeFrame(frame);
        return;
    }
    auto source = std::make_shared<const RangeFrame>(std::move(frame));
    std::vector<std::size_t> rowPointStarts;
    GraphicsFrameBuilder cloudBuilder(GraphicsFrameContext::local());
    PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(
        cloudBuilder, *source, true, &rowPointStarts).value();
    widget.setPointCloud(std::move(cloud), std::move(source), std::move(rowPointStarts));
}

void verifyVector(const double* actual, const double* expected, const int count)
{
    for (int index = 0; index < count; ++index)
    {
        QVERIFY(std::abs(actual[index] - expected[index]) < 1.0e-9);
    }
}
}

class VtkViewWidgetTests final : public QObject
{
    Q_OBJECT

private:
    /** Emulates a user pick of grid sample (x, y) the way updatePickInfo() records it. */
    static void pickSample(VtkViewWidget& widget, vtkPolyData* data, const int x, const int y)
    {
        const std::size_t sample = static_cast<std::size_t>(y) * kWaveWidth + x;
        const vtkIdType pointId = widget.organizedPointId(sample);
        QVERIFY(pointId >= 0);
        double point[3]{};
        data->GetPoint(pointId, point);
        widget.m_pickAnchor = {point[0], point[1], point[2]};
        widget.rememberPickSample(pointId);
        QCOMPARE(widget.m_pickSampleIndex.value_or(0U), sample);
        widget.setPickMarker(pointId, widget.m_activeActorKind, point);
    }

private slots:
    // #749: the default format must request sRGB explicitly so surfaces created
    // from it (seed, VTK contexts, backing store) share one color-space metadata
    // across monitor migrations instead of presenting gamma-shifted flashes.
    void defaultSurfaceFormatRequestsSRgb()
    {
        GraphicsViewer::configureDefaultSurfaceFormat();
        const QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        QCOMPARE(format.colorSpace().primaries(), QColorSpace::Primaries::SRgb);
        QCOMPARE(format.colorSpace().transferFunction(), QColorSpace::TransferFunction::SRgb);
        QCOMPARE(format.samples(), 0);
        QCOMPARE(format.swapInterval(), 0);
        QCOMPARE(format.alphaBufferSize(), 8);
    }

    void appearanceContractsRejectBeforeMutation()
    {
        VtkViewWidget widget;
        SurfaceRenderOptions surface; surface.opacity = 0; surface.edgeColor = {0, 1, 0.5};
        widget.setSurfaceRenderOptions(surface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        auto invalidSurface = surface; invalidSurface.edgeColor[0] = 1.01;
        widget.setSurfaceRenderOptions(invalidSurface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        invalidSurface = surface; invalidSurface.opacity = std::numeric_limits<double>::quiet_NaN();
        widget.setSurfaceRenderOptions(invalidSurface);
        QVERIFY(widget.surfaceRenderOptions() == surface);
        PointCloudRenderOptions points; points.pointSize = 100;
        widget.setPointCloudRenderOptions(points);
        QVERIFY(widget.pointCloudRenderOptions() == points);
        for (double size : {0.999, 100.001, std::numeric_limits<double>::quiet_NaN()}) {
            auto invalidPoints = points; invalidPoints.pointSize = size;
            widget.setPointCloudRenderOptions(invalidPoints);
            QVERIFY(widget.pointCloudRenderOptions() == points);
        }
    }

    void cameraAdjustmentLimitsRejectBeforeMutation()
    {
        VtkViewWidget widget;
        widget.setPointCloud(makePointCloud());
        const auto initial = widget.cameraState();
        QVERIFY(initial);
        for (double invalid : {-361.0, 361.0, std::numeric_limits<double>::quiet_NaN(),
                               std::numeric_limits<double>::infinity()}) {
            widget.rotateCamera(invalid, 0);
            QCOMPARE(widget.cameraState()->position, initial->position);
            widget.rotateCamera(0, invalid);
            QCOMPARE(widget.cameraState()->position, initial->position);
            QCOMPARE(widget.cameraState()->viewUp, initial->viewUp);
        }
        for (double invalid : {0.009, 100.001, std::numeric_limits<double>::quiet_NaN(),
                               std::numeric_limits<double>::infinity()}) {
            widget.zoomCamera(invalid);
            QCOMPARE(widget.cameraState()->position, initial->position);
            QCOMPARE(widget.cameraState()->parallelScale, initial->parallelScale);
        }
        for (double factor : {0.01, 100.0}) {
            QVERIFY(widget.setCameraState(*initial));
            widget.zoomCamera(factor);
            const auto after = widget.cameraState();
            QVERIFY(after);
            QVERIFY(graphicsCameraStateIsValid(*after));
            QVERIFY(after->position != initial->position);
        }
    }

    void constGeometrySettersKeepIndependentSnapshots()
    {
        VtkViewWidget widget;
        PointCloudData cloud = makePointCloud();
        const auto originalCloud = toVector(cloud.xyz);
        widget.setPointCloud(cloud);
        QCOMPARE(toVector(cloud.xyz), originalCloud);
        cloud.xyz = makeSpan<float>({99.0F, -1.0F, 0.0F, 1.0F, -1.0F, 0.0F, 1.0F, 1.0F, 0.0F, -1.0F, 1.0F, 0.0F});
        double point[3]{};
        widget.m_pointCloudPath.polyData()->GetPoint(0, point);
        QCOMPARE(point[0], -1.0);

        SurfaceMeshData mesh;
        mesh.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
        mesh.triangles = makeSpan<std::uint32_t>({0U, 1U, 2U});
        const auto originalMesh = toVector(mesh.xyz);
        widget.setSurfaceMesh(mesh);
        QCOMPARE(toVector(mesh.xyz), originalMesh);
        QCOMPARE(toVector(mesh.triangles), (std::vector<std::uint32_t>{0U, 1U, 2U}));
        mesh.xyz = makeSpan<float>({99.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F});
        widget.m_surfacePath.polyData()->GetPoint(0, point);
        QCOMPARE(point[0], 0.0);
    }

    void invalidGeometrySettersPreserveCurrentScene()
    {
        VtkViewWidget widget;
        widget.setPointCloud(makePointCloud());
        const auto actor = widget.m_activeActorKind;
        const auto camera = widget.cameraState();
        const auto expectWarning = [](const char* warning, auto setter) {
            QTest::ignoreMessage(QtWarningMsg, warning);
            setter();
        };
        RangeFrame range;
        PointCloudData cloud;
        SurfaceMeshData mesh;
        expectWarning("VtkViewWidget::setRangeFrame received an invalid RangeFrame.", [&] { widget.setRangeFrame(range); });
        expectWarning("VtkViewWidget::setRangeFrame received an invalid RangeFrame.", [&] { widget.setRangeFrame(RangeFrame{}); });
        expectWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.", [&] { widget.setPointCloud(cloud); });
        expectWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.", [&] { widget.setPointCloud(PointCloudData{}); });
        expectWarning("VtkViewWidget::setPointCloud received an invalid PointCloudData.", [&] { widget.setPointCloud(PointCloudData{}, {}, {}); });
        expectWarning("VtkViewWidget::setSurfaceMesh received an invalid SurfaceMeshData.", [&] { widget.setSurfaceMesh(mesh); });
        expectWarning("VtkViewWidget::setSurfaceMesh received an invalid SurfaceMeshData.", [&] { widget.setSurfaceMesh(SurfaceMeshData{}); });
        QCOMPARE(widget.m_activeActorKind, actor);
        QVERIFY(camera);
        QCOMPARE(widget.cameraState()->position, camera->position);
    }
    void debugRenderTimingFollowsNativeOptIn()
    {
        const NativeGlGateResult gate = nativeGlGate();
        if (gate.gate == NativeGlGate::NotRequested) QSKIP(qPrintable(gate.message));
        QVERIFY2(gate.gate == NativeGlGate::Ready, qPrintable(gate.message));
        VtkViewWidget widget;
        widget.resize(320, 240);
        widget.setPointCloud(makePointCloud());
        widget.show();
        QVERIFY2(QTest::qWaitForWindowExposed(&widget),
                 qPrintable(QStringLiteral("GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the native window was not exposed (%1)")
                                .arg(nativeGlBackendSummary())));
        QTest::qWait(50);
        QString contextError;
        QVERIFY2(verifyNativeGlContext(widget.m_vtkWidget, contextError), qPrintable(contextError));
        // Real actor-free clear reference on the same context, captured
        // before diagnostics are enabled so the original diagnostic count
        // baseline below is preserved exactly. Visibility is restored
        // straight-line before any assertion.
        widget.m_pointCloudPath.actor()->SetVisibility(false);
        widget.m_renderWindow->Render();
        const QImage clearImage = widget.captureImage();
        widget.m_pointCloudPath.actor()->SetVisibility(true);
        QCOMPARE(widget.m_diagnosticRender.count, quint64(0));
        widget.setDiagnosticsEnabled(true);
        widget.setPointCloud(makePointCloud());
        QTRY_VERIFY_WITH_TIMEOUT(widget.m_diagnosticRender.count > 0, 5000);
        const auto recorded = widget.m_diagnosticRender.count;
        QVERIFY(widget.m_diagnosticRender.maxUs > 0);
        const QImage rendered = widget.captureImage();
        QVERIFY2(!rendered.isNull() && !clearImage.isNull()
                     && rendered.size() == clearImage.size(),
                 qPrintable(QStringLiteral("scene capture %1x%2 vs clear capture %3x%4 must be valid and same-sized")
                                .arg(rendered.width()).arg(rendered.height())
                                .arg(clearImage.width()).arg(clearImage.height())));
        int visiblePixels = 0;
        for (int y = 0; y < rendered.height(); ++y)
            for (int x = 0; x < rendered.width(); ++x)
                if (rendered.pixelColor(x, y) != clearImage.pixelColor(x, y)) ++visiblePixels;
        QVERIFY2(visiblePixels > 0,
                 "the native diagnostic render drew no scene pixels over the actor-free clear capture");
        widget.setDiagnosticsEnabled(false);
        widget.setPointCloud(makePointCloud());
        QTest::qWait(50);
        QCOMPARE(widget.m_diagnosticRender.count, recorded);
        widget.setDiagnosticsEnabled(true);
        QCOMPARE(widget.m_diagnosticRender.count, quint64(0));
    }

    void scalarImagePickReportsPixelAndExactValue()
    {
        VtkViewWidget widget;
        GraphicsFrameBuilder builder;
        auto values = std::make_shared<std::vector<std::uint32_t>>(std::initializer_list<std::uint32_t>{4294967295U,4294967294U,1U,0U});
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            values, reinterpret_cast<const std::uint8_t*>(values->data()), 16U, GraphicsBorrow::Immutable).value();
        image.width = image.height = 2; image.stride = 8;
        image.pixelFormat = GraphicsImagePixelFormat::Mono32;
        widget.setScalarImage(image);
        double xyz[3]; widget.currentPolyData()->GetPoint(0,xyz);
        const auto text = widget.pickInfoText(widget.currentPolyData(),0,xyz);
        QCOMPARE(text,QString("Pixel [0, 0]  Value 4294967295"));
        QCOMPARE(widget.organizedPointId(1),vtkIdType(1));
        widget.setRangeFrame(makeWaveFrame(0));
        QVERIFY(!widget.m_surfacePath.isScalarImageSurface());
    }

    void resetPreservesInitialHintDistance()
    {
        VtkViewWidget widget;
        InitialView3D hint;
        hint.distanceScale = 1.15;
        widget.setInitialViewHint(hint);
        widget.setPreserveCameraOnHintChange(true);
        widget.setPointCloud(makePointCloud());
        auto* camera = widget.m_renderer->GetActiveCamera();
        const double initialDistance = camera->GetDistance();
        widget.rotateCamera(25, 12);
        widget.zoomCamera(2);
        widget.resetCamera();
        QVERIFY(std::abs(camera->GetDistance() - initialDistance) < 1e-8);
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
        const auto distanceFor = [](VtkViewWidget& widget, const double distanceScale) {
            InitialView3D hint;
            hint.distanceScale = distanceScale;
            widget.setInitialViewHint(hint);
            widget.setPointCloud(makePointCloud());
            return widget.m_renderer->GetActiveCamera()->GetDistance();
        };
        VtkViewWidget reference;
        const double fitted = distanceFor(reference, 1.0);
        QVERIFY(fitted > 0.0);
        VtkViewWidget widget;
        const double distance = distanceFor(widget, scale);
        QVERIFY2(std::abs(distance / fitted - expectedScale) < 1.0e-6 * expectedScale,
                 qPrintable(QStringLiteral("distance %1, fitted %2").arg(distance).arg(fitted)));
        widget.resetCamera();
        const double afterReset = widget.m_renderer->GetActiveCamera()->GetDistance();
        QVERIFY2(std::abs(afterReset / fitted - expectedScale) < 1.0e-6 * expectedScale,
                 qPrintable(QStringLiteral("distance after reset %1").arg(afterReset)));
    }

    void resetRestoresCapturedCameraState()
    {
        VtkViewWidget widget;
        widget.setPointCloud(makePointCloud());

        vtkCamera* camera = widget.m_renderer->GetActiveCamera();
        QVERIFY(camera != nullptr);

        double initialPosition[3]{};
        double initialFocalPoint[3]{};
        double initialViewUp[3]{};
        double initialWindowCenter[2]{};
        double initialViewShear[3]{};
        camera->GetPosition(initialPosition);
        camera->GetFocalPoint(initialFocalPoint);
        camera->GetViewUp(initialViewUp);
        camera->GetWindowCenter(initialWindowCenter);
        camera->GetViewShear(initialViewShear);
        const double initialViewAngle = camera->GetViewAngle();
        const double initialParallelScale = camera->GetParallelScale();
        const bool initialParallelProjection = camera->GetParallelProjection() != 0;
        const bool initialHorizontalViewAngle = camera->GetUseHorizontalViewAngle() != 0;

        camera->Azimuth(37.0);
        camera->Elevation(23.0);
        camera->Dolly(1.4);
        camera->SetWindowCenter(0.25, -0.2);
        camera->SetViewShear(0.1, -0.05, 0.8);

        widget.resetCamera();

        double position[3]{};
        double focalPoint[3]{};
        double viewUp[3]{};
        double windowCenter[2]{};
        double viewShear[3]{};
        camera->GetPosition(position);
        camera->GetFocalPoint(focalPoint);
        camera->GetViewUp(viewUp);
        camera->GetWindowCenter(windowCenter);
        camera->GetViewShear(viewShear);
        verifyVector(position, initialPosition, 3);
        verifyVector(focalPoint, initialFocalPoint, 3);
        verifyVector(viewUp, initialViewUp, 3);
        verifyVector(windowCenter, initialWindowCenter, 2);
        verifyVector(viewShear, initialViewShear, 3);
        QVERIFY(std::abs(camera->GetViewAngle() - initialViewAngle) < 1.0e-9);
        QVERIFY(std::abs(camera->GetParallelScale() - initialParallelScale) < 1.0e-9);
        QCOMPARE(camera->GetParallelProjection() != 0, initialParallelProjection);
        QCOMPARE(camera->GetUseHorizontalViewAngle() != 0, initialHorizontalViewAngle);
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
        VtkViewWidget widget;
        const auto present = [&](const RangeFrame& frame) {
            if (pointCloud)
            {
                GraphicsFrameBuilder cloudBuilder(GraphicsFrameContext::local());
                widget.setPointCloud(RangeFrameGeometryBuilder::buildPointCloud(cloudBuilder, frame, true).value());
            }
            else
                widget.setRangeFrame(frame);
        };
        auto frame = makeWaveFrame(0);
        present(frame);
        auto* camera = widget.m_renderer->GetActiveCamera();
        double originalDirection[3]{};
        camera->GetDirectionOfProjection(originalDirection);
        frame.xScale *= 0.1;
        frame.yScale *= 0.1;
        frame.xOffset = 8;
        frame.yOffset = -5;
        present(frame);
        widget.rotateCamera(37, 23);
        widget.zoomCamera(2);
        widget.resetCamera();
        double bounds[6]{};
        widget.currentPolyData()->GetBounds(bounds);
        const double center[] = {(bounds[0]+bounds[1])/2, (bounds[2]+bounds[3])/2,
                                 (bounds[4]+bounds[5])/2};
        verifyVector(camera->GetFocalPoint(), center, 3);
        verifyVector(camera->GetDirectionOfProjection(), originalDirection, 3);
        double position[3]{};
        camera->GetPosition(position);
        widget.resetCamera();
        verifyVector(camera->GetPosition(), position, 3);
    }

    void organizedPickFollowsGridSample_data()
    {
        QTest::addColumn<bool>("pointCloud");
        QTest::newRow("surface") << false;
        QTest::newRow("point cloud") << true;
    }

    void organizedPickFollowsGridSample()
    {
        QFETCH(bool, pointCloud);
        constexpr int pickX = 20;
        constexpr int pickY = 30;
        const std::size_t sample = static_cast<std::size_t>(pickY) * kWaveWidth + pickX;

        VtkViewWidget widget;
        presentWave(widget, pointCloud, 0, 5);
        vtkPolyData* data = pointCloud ? widget.m_pointCloudPath.polyData() : widget.m_surfacePath.polyData();
        pickSample(widget, data, pickX, pickY);

        for (int frameIndex = 1; frameIndex <= 12; ++frameIndex)
        {
            // An invalid row before the pick shifts point IDs every other frame.
            presentWave(widget, pointCloud, frameIndex, frameIndex % 2 == 0 ? 3 : -1);
            const RangeFrame expected = makeWaveFrame(frameIndex);
            QVERIFY(widget.m_pickMarkerResolved);
            QCOMPARE(widget.m_pickSampleIndex.value_or(0U), sample);
            QVERIFY(std::abs(widget.m_pickMarkerPosition[0] - expected.physicalXAt(sample, pickX)) < 1.0e-6);
            QVERIFY(std::abs(widget.m_pickMarkerPosition[1] - expected.physicalYAt(sample, pickY)) < 1.0e-6);
            QVERIFY(std::abs(widget.m_pickMarkerPosition[2] - expected.physicalZAt(sample)) < 1.0e-5);
        }

        // The picked row becomes invalid: keep the pick but hide the marker.
        presentWave(widget, pointCloud, 13, pickY);
        QVERIFY(widget.m_hasPickMarker);
        QVERIFY(!widget.m_pickMarkerResolved);
        QVERIFY(!widget.m_pickMarkerActor->GetVisibility());

        // The sample returns: the marker comes back on the same row and column.
        presentWave(widget, pointCloud, 14);
        QVERIFY(widget.m_pickMarkerResolved);
        const RangeFrame expected = makeWaveFrame(14);
        QVERIFY(std::abs(widget.m_pickMarkerPosition[0] - expected.physicalXAt(sample, pickX)) < 1.0e-6);
        QVERIFY(std::abs(widget.m_pickMarkerPosition[2] - expected.physicalZAt(sample)) < 1.0e-5);
    }

    void pickReadoutFollowsTheUnitDownToOneNanometre_data()
    {
        QTest::addColumn<QString>("kind");
        for (const char* kind : {"surface", "derived cloud", "direct cloud", "mesh"}) QTest::newRow(kind) << QString::fromLatin1(kind);
    }

    void pickReadoutFollowsTheUnitDownToOneNanometre()
    {
        QFETCH(QString, kind);
        VtkViewWidget widget;
        if (kind == QStringLiteral("surface") || kind == QStringLiteral("derived cloud"))
        {
            RangeFrame frame;
            frame.width = frame.height = 2;
            frame.lengthUnit = GraphicsLengthUnit::Nanometer;
            frame.zValues = makeSpan<float>({5.0F, 5.0F, 5.0F, 5.0F});
            if (kind == QStringLiteral("surface")) widget.setRangeFrame(frame);
            else
            {
                auto source = std::make_shared<const RangeFrame>(std::move(frame));
                std::vector<std::size_t> rows;
                GraphicsFrameBuilder builder(GraphicsFrameContext::local());
                auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, *source, true, &rows).value();
                widget.setPointCloud(std::move(cloud), source, std::move(rows));
            }
        }
        else if (kind == QStringLiteral("direct cloud"))
        {
            PointCloudData cloud;
            cloud.coordinateUnit = GraphicsLengthUnit::Nanometer;
            cloud.xyz = makeSpan<float>({0, 0, 5, 1, 0, 5});
            widget.setPointCloud(std::move(cloud));
        }
        else
        {
            SurfaceMeshData mesh;
            mesh.coordinateUnit = GraphicsLengthUnit::Nanometer;
            mesh.xyz = makeSpan<float>({0, 0, 5, 1, 0, 5, 0, 1, 5});
            mesh.triangles = makeSpan<std::uint32_t>({0, 1, 2});
            widget.setSurfaceMesh(std::move(mesh));
        }
        auto* data = widget.currentPolyData();
        QVERIFY(data && data->GetNumberOfPoints() > 1);
        double point[3]{};
        data->GetPoint(1, point);
        widget.setPickMarker(1, widget.m_activeActorKind, point);
        widget.m_pickInfoText = widget.pickInfoText(data, 1, point);
        const auto shows = [&widget](const char* text) {
            return widget.m_pickInfoText.startsWith(QString::fromUtf8(text));
        };
        QVERIFY2(shows("Point 1  X 1.000  Y 0.000  Z 5.000 nm"), qPrintable(widget.m_pickInfoText));

        QSignalSpy changed(&widget, &VtkViewWidget::hoverInfoChanged);
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY2(shows("Point 1  X 0.001  Y 0.000  Z 0.005 \xC2\xB5m"), qPrintable(widget.m_pickInfoText));
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Millimeter);
        QVERIFY2(shows("Point 1  X 0.000001  Y 0.000  Z 0.000005 mm"), qPrintable(widget.m_pickInfoText));
        QCOMPARE(changed.count(), 2);
        QCOMPARE(changed.last().at(0).toString(), widget.m_pickInfoText);

        // The camera of a nanometre view still turns and zooms.
        auto* camera = widget.m_renderer->GetActiveCamera();
        const double distance = camera->GetDistance();
        const std::array<double, 3> before{camera->GetPosition()[0], camera->GetPosition()[1], camera->GetPosition()[2]};
        widget.rotateCamera(30.0, 0.0);
        double moved = 0;
        for (int axis = 0; axis < 3; ++axis) moved += std::pow(camera->GetPosition()[axis] - before[axis], 2);
        QVERIFY(std::abs(std::sqrt(moved) / distance - 2.0 * std::sin(15.0 * 3.14159265358979323846 / 180.0)) < 1.e-6);
    }

    void organizedPickSurvivesGridResize_data()
    {
        organizedPickFollowsGridSample_data();
    }

    void organizedPickSurvivesGridResize()
    {
        QFETCH(bool, pointCloud);
        constexpr int pickX = 20;
        constexpr int pickY = 30;
        VtkViewWidget widget;
        presentWave(widget, pointCloud, 0);
        auto* data = pointCloud ? widget.m_pointCloudPath.polyData() : widget.m_surfacePath.polyData();
        pickSample(widget, data, pickX, pickY);

        // A new row stride must not move the pick to another column or row.
        const int wider = kWaveWidth + 8;
        presentWave(widget, pointCloud, 1, -1, wider);
        const RangeFrame expected = makeWaveFrame(1, -1, wider);
        const auto sample = static_cast<std::size_t>(pickY) * wider + pickX;
        QVERIFY(widget.m_pickMarkerResolved);
        QVERIFY(std::abs(widget.m_pickMarkerPosition[0] - expected.physicalXAt(sample, pickX)) < 1.0e-6);
        QVERIFY(std::abs(widget.m_pickMarkerPosition[1] - expected.physicalYAt(sample, pickY)) < 1.0e-6);

        // Cropping either grid dimension hides the missing sample without choosing a neighbour.
        presentWave(widget, pointCloud, 2, -1, pickX, kWaveHeight);
        QVERIFY(widget.m_hasPickMarker);
        QVERIFY(!widget.m_pickMarkerResolved);
        presentWave(widget, pointCloud, 3, -1, wider, pickY);
        QVERIFY(!widget.m_pickMarkerResolved);
        presentWave(widget, pointCloud, 4);
        QVERIFY(widget.m_pickMarkerResolved);
        const RangeFrame restored = makeWaveFrame(4);
        const auto restoredSample = static_cast<std::size_t>(pickY) * kWaveWidth + pickX;
        QVERIFY(std::abs(widget.m_pickMarkerPosition[0] - restored.physicalXAt(restoredSample, pickX)) < 1.0e-6);
        QVERIFY(std::abs(widget.m_pickMarkerPosition[1] - restored.physicalYAt(restoredSample, pickY)) < 1.0e-6);
    }

    void screenYDownPreservesSurfaceCoordinatesAndPicking()
    {
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(640, 480);
        RangeFrame frame;
        frame.width = 2;
        frame.height = 2;
        frame.zValues = makeSpan<float>({0.0F, 0.0F, 0.0F, 0.25F});
        widget.setScreenProjection({0.0, true});
        widget.setRangeFrame(frame);

        auto* renderer = widget.m_renderer.GetPointer();
        auto* camera = renderer->GetActiveCamera();
        const auto project = [&](vtkIdType id) {
            double point[3];
            widget.currentPolyData()->GetPoint(id, point);
            renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
            renderer->WorldToDisplay();
            const auto* result = renderer->GetDisplayPoint();
            return std::array{result[0], result[1]};
        };

        QVERIFY(camera->GetPosition()[2] > camera->GetFocalPoint()[2]);
        const auto top = project(0);
        const auto bottom = project(3);
        QVERIFY(top[0] < bottom[0]);
        QVERIFY(top[1] > bottom[1]); // VTK display Y is measured from the bottom.

        vtkNew<vtkPointPicker> picker;
        QVERIFY(picker->Pick(bottom[0], bottom[1], 0.0, renderer));
        QCOMPARE(picker->GetPointId(), vtkIdType{3});
        const double expected[] = {1.0, 1.0, 0.25};
        verifyVector(picker->GetPickPosition(), expected, 3);

        widget.rotateCamera(35.0, 12.0);
        widget.resetCamera();
        QVERIFY(camera->GetPosition()[2] > camera->GetFocalPoint()[2]);
        QVERIFY(project(0)[1] > project(3)[1]);

        widget.setScreenProjection({});
        QVERIFY(project(0)[1] < project(3)[1]);
    }

    /**
     * Native gesture regression: a drag must not rotate the image against the
     * pointer. The style is driven through the real VTK interactor events, and a
     * point on the near face of the object is projected before and after. Its
     * screen displacement must have a positive component along the drag.
     *
     * @details This is exactly the reported failure: with the raw display delta,
     *          a downward drag rotated the mirrored image upward. Vertical drags
     *          need 3D depth to be observable, so the probe uses two depth planes.
     */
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
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(width, height);
        widget.setScreenProjection({rotation, reflected});

        // Two depth planes make a vertical drag observable: the near face moves
        // most, which is the content a user perceives as grabbed.
        PointCloudData cloud;
        std::vector<float> xyz;
        for (const float z : {0.6F, -0.6F})
        {
            for (const float x : {-0.5F, 0.5F})
            {
                for (const float y : {-0.5F, 0.5F})
                    xyz.insert(xyz.end(), {x, y, z});
            }
        }
        cloud.xyz = makeSpan(std::move(xyz));
        const PointCloudData cloudCopy = cloud;
        widget.setPointCloud(std::move(cloud));

        auto* renderer = widget.m_renderer.GetPointer();
        auto* window = widget.m_renderWindow.GetPointer();
        vtkPolyData* data = widget.currentPolyData();

        const auto project = [&](const vtkIdType id) {
            double point[3]{};
            data->GetPoint(id, point);
            renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
            renderer->WorldToDisplay();
            const double* display = renderer->GetDisplayPoint();
            return std::array<double, 2>{display[0], display[1]};
        };
        // Probe every corner so the assertion does not depend on one lucky point.
        const std::array<vtkIdType, 8> probes{0, 1, 2, 3, 4, 5, 6, 7};
        std::array<std::array<double, 2>, 8> before{};
        for (std::size_t index = 0; index < probes.size(); ++index)
            before[index] = project(probes[index]);

        auto* interactor = window->GetInteractor();
        interactor->SetEventInformation(width / 2, height / 2);
        interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent, nullptr);
        interactor->SetEventInformation(width / 2 + static_cast<int>(dx), height / 2 + static_cast<int>(dy));
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent, nullptr);
        interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent, nullptr);

        // The near face must travel with the pointer, and it must do so exactly as
        // it would in an unprojected view: the projection may rotate or mirror the
        // gesture but must not add shear. An absolute angle bound would be wrong
        // here, because trackball orbit moves corners along arcs (about 13 degrees
        // off the drag even with no projection), so the plain deviation is the
        // reference this view has to match.
        const auto worstDeviation = [](const std::array<std::array<double, 2>, 8>& start,
                                       const std::array<std::array<double, 2>, 8>& end,
                                       const std::array<double, 2>& drag)
        {
            double worst = 0.0;
            for (std::size_t index = 0; index < 4; ++index)
            {
                const double movedX = end[index][0] - start[index][0];
                const double movedY = end[index][1] - start[index][1];
                const double movedLength = std::hypot(movedX, movedY);
                const double dragLength = std::hypot(drag[0], drag[1]);
                Q_ASSERT(movedLength > 1.0e-9);
                const double cosine = std::clamp((movedX * drag[0] + movedY * drag[1])
                                                / (movedLength * dragLength), -1.0, 1.0);
                worst = std::max(worst, std::acos(cosine) * 180.0 / 3.14159265358979323846);
            }
            return worst;
        };
        int following = 0;
        for (std::size_t index = 0; index < 4; ++index)
        {
            const auto after = project(probes[index]);
            if ((after[0] - before[index][0]) * dx + (after[1] - before[index][1]) * dy > 0.0)
                ++following;
        }
        QVERIFY2(following == 4,
                 qPrintable(QStringLiteral("rotation=%1 reflected=%2 drag=(%3,%4) near-face corners following=%5/4")
                     .arg(rotation).arg(reflected).arg(dx).arg(dy).arg(following)));

        std::array<std::array<double, 2>, 8> after{};
        for (std::size_t index = 0; index < probes.size(); ++index)
            after[index] = project(probes[index]);
        const auto untransformedDrag = GraphicsScreenProjection::displayedDeltaToUntransformed(
            {rotation, reflected}, dx, dy);
        const double applied = worstDeviation(before, after, {dx, dy});

        // Reference: the same gesture with no projection at all. The style feeds
        // the untransformed delta to the camera, and the projection is a
        // rotation plus reflection, which preserves angles in pixel space, so the
        // reference deviation must be measured for that untransformed drag.
        std::array<std::array<double, 2>, 8> plainBefore{};
        std::array<std::array<double, 2>, 8> plainAfter{};
        {
            VtkViewWidget plain;
            plain.m_renderWindow->SetSize(width, height);
            plain.setScreenProjection({});
            plain.setPointCloud(PointCloudData{cloudCopy});
            auto* plainRenderer = plain.m_renderer.GetPointer();
            vtkPolyData* plainData = plain.currentPolyData();
            const auto projectPlain = [&](const vtkIdType id) {
                double point[3]{};
                plainData->GetPoint(id, point);
                plainRenderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
                plainRenderer->WorldToDisplay();
                const double* display = plainRenderer->GetDisplayPoint();
                return std::array<double, 2>{display[0], display[1]};
            };
            for (std::size_t index = 0; index < probes.size(); ++index)
                plainBefore[index] = projectPlain(probes[index]);
            auto* plainInteractor = plain.m_renderWindow->GetInteractor();
            plainInteractor->SetEventInformation(width / 2, height / 2);
            plainInteractor->InvokeEvent(vtkCommand::LeftButtonPressEvent, nullptr);
            plainInteractor->SetEventInformation(
                width / 2 + static_cast<int>(std::lround(untransformedDrag.x)),
                height / 2 + static_cast<int>(std::lround(untransformedDrag.y)));
            plainInteractor->InvokeEvent(vtkCommand::MouseMoveEvent, nullptr);
            plainInteractor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent, nullptr);
            for (std::size_t index = 0; index < probes.size(); ++index)
                plainAfter[index] = projectPlain(probes[index]);
        }
        const double reference = worstDeviation(plainBefore, plainAfter,
                                               {untransformedDrag.x, untransformedDrag.y});
        QVERIFY2(std::abs(applied - reference) < 0.5,
                 qPrintable(QStringLiteral("rotation=%1 reflected=%2 deviation=%3 reference=%4")
                     .arg(rotation).arg(reflected).arg(applied).arg(reference)));
    }

    /** Spin must rotate the displayed image with the pointer under reflection. */
    void nativeSpinFollowsPointerWhenReflected_data()
    {
        QTest::addColumn<bool>("reflected");
        QTest::newRow("plain") << false;
        QTest::newRow("reflected") << true;
    }

    void nativeSpinFollowsPointerWhenReflected()
    {
        QFETCH(bool, reflected);

        VtkViewWidget widget;
        const int width = 640, height = 480;
        widget.m_renderWindow->SetSize(width, height);
        widget.setScreenProjection({0.0, reflected});
        PointCloudData cloud;
        std::vector<float> xyz;
        for (int index = 0; index < 64; ++index)
        {
            const double angle = index * 2.0 * 3.14159265358979323846 / 64.0;
            xyz.insert(xyz.end(), {float(0.5 * std::cos(angle)),
                                   float(0.5 * std::sin(angle)), 0.0F});
        }
        cloud.xyz = makeSpan(std::move(xyz));
        const PointCloudData cloudCopy = cloud;
        widget.setPointCloud(std::move(cloud));

        auto* renderer = widget.m_renderer.GetPointer();
        auto* window = widget.m_renderWindow.GetPointer();
        vtkPolyData* data = widget.currentPolyData();
        const vtkIdType probe = 0; // (0.5, 0) on the ring, right of the center

        const auto angleOnScreen = [&] {
            double point[3]{};
            data->GetPoint(probe, point);
            renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
            renderer->WorldToDisplay();
            const double* display = renderer->GetDisplayPoint();
            return std::atan2(display[1] - height / 2.0, display[0] - width / 2.0) * 180.0
                / 3.14159265358979323846;
        };
        const double before = angleOnScreen();

        // Ctrl+drag starts a spin in vtkInteractorStyleTrackballCamera.
        auto* interactor = window->GetInteractor();
        const int centerX = width / 2, centerY = height / 2;
        const int radius = 100;
        interactor->SetEventInformation(centerX + radius, centerY, 1, 0);
        interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent, nullptr);
        interactor->SetEventInformation(centerX + radius / 2, centerY + radius * 0.866, 1, 0);
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent, nullptr);
        interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent, nullptr);

        // The pointer swept +60 degrees counter-clockwise about the center in the
        // displayed image, so the displayed landmark must follow that direction.
        const double sweep = std::remainder(angleOnScreen() - before, 360.0);
        QVERIFY2(sweep > 30.0 && sweep < 90.0,
                 qPrintable(QStringLiteral("reflected=%1 landmark swept %2 degrees")
                     .arg(reflected).arg(sweep)));
    }

    /** A projection change must not replace or refit the user's camera. */
    void screenProjectionChangeKeepsCameraUntilReset()
    {
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(640, 480);
        widget.setRangeFrame(makeWaveFrame(0));
        auto* camera = widget.m_renderer->GetActiveCamera();
        widget.rotateCamera(37.0, 23.0);
        widget.zoomCamera(1.4);
        const auto tilted = widget.cameraState();
        QVERIFY(tilted.has_value());

        widget.setScreenProjection({90.0, true});
        const auto afterProjection = widget.cameraState();
        QVERIFY(afterProjection.has_value());
        QCOMPARE(afterProjection->position, tilted->position);
        QCOMPARE(afterProjection->focalPoint, tilted->focalPoint);
        QCOMPARE(afterProjection->viewUp, tilted->viewUp);
        QCOMPARE(afterProjection->parallelScale, tilted->parallelScale);

        // Reset returns to the captured initial camera, not to a fresh fit.
        widget.resetCamera();
        const auto reset = widget.cameraState();
        QVERIFY(reset.has_value());
        widget.setScreenProjection({});
        widget.resetCamera();
        const auto resetUntransformed = widget.cameraState();
        QVERIFY(resetUntransformed.has_value());
        QCOMPARE(resetUntransformed->position, reset->position);
        QCOMPARE(resetUntransformed->viewUp, reset->viewUp);
    }

    /**
     * Same-source camera round trip: capture the camera from one view and apply
     * it to another view of the same grid, with and without a screen projection.
     * The transform belongs to the source, not to `GraphicsCameraState`, so the
     * restored view must reproduce the displayed orientation exactly.
     */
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

        const auto present = [&](VtkViewWidget& widget) {
            widget.m_renderWindow->SetSize(640, 480);
            widget.setScreenProjection(projection);
            widget.setRangeFrame(makeWaveFrame(0));
        };
        // Compare two world samples that are far apart, so a lost or doubled
        // reflection shows up as a sign change rather than rounding noise.
        const auto sampleDisplay = [](VtkViewWidget& widget, const double point[3]) {
            widget.m_renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
            widget.m_renderer->WorldToDisplay();
            const double* display = widget.m_renderer->GetDisplayPoint();
            return std::array<double, 2>{display[0], display[1]};
        };
        const std::array<std::array<double, 3>, 2> samples{{{0.0, 0.0, 0.0}, {0.5, 0.4, 0.0}}};

        VtkViewWidget source;
        present(source);
        source.rotateCamera(28.0, 14.0);
        source.zoomCamera(1.6);
        source.m_renderer->GetActiveCamera()->SetWindowCenter(0.18, -0.12);
        const auto captured = source.cameraState();
        QVERIFY(captured.has_value());
        const auto expected = {sampleDisplay(source, samples[0].data()),
                               sampleDisplay(source, samples[1].data())};

        // Anchor the expectation absolutely rather than only against the source
        // view: a projection that never reached the pipeline would otherwise match
        // itself and pass. The reflected view must differ from the unprojected one.
        if (reflected)
        {
            VtkViewWidget unprojected;
            unprojected.m_renderWindow->SetSize(640, 480);
            unprojected.setRangeFrame(makeWaveFrame(0));
            QVERIFY(unprojected.setCameraState(*captured));
            QVERIFY2(std::abs(sampleDisplay(unprojected, samples[1].data())[1]
                              - (*std::next(expected.begin(), 1))[1]) > 1.0,
                     "a reflected view must not coincide with the unprojected view");
        }

        // Apply that camera to a fresh view of the same source grid.
        VtkViewWidget restored;
        present(restored);
        QVERIFY(restored.setCameraState(*captured));
        QCOMPARE(restored.cameraState()->position, captured->position);
        QCOMPARE(restored.cameraState()->viewUp, captured->viewUp);

        // The applied projection must still be installed after the camera write;
        // that is the property that would break if setCameraState dropped it.
        auto* appliedTransform = restored.m_renderer->GetActiveCamera()->GetUserTransform();
        QCOMPARE(appliedTransform != nullptr, reflected || rotation != 0.0);

        const auto actual = {sampleDisplay(restored, samples[0].data()),
                             sampleDisplay(restored, samples[1].data())};
        for (std::size_t index = 0; index < expected.size(); ++index)
        {
            const auto* want = std::next(expected.begin(), static_cast<std::ptrdiff_t>(index));
            const auto* got = std::next(actual.begin(), static_cast<std::ptrdiff_t>(index));
            QVERIFY2(std::abs((*got)[0] - (*want)[0]) < 1.0e-6
                     && std::abs((*got)[1] - (*want)[1]) < 1.0e-6,
                     qPrintable(QStringLiteral("rotation=%1 reflected=%2 sample=%3 got=(%4,%5) want=(%6,%7)")
                         .arg(rotation).arg(reflected).arg(index)
                         .arg((*got)[0]).arg((*got)[1]).arg((*want)[0]).arg((*want)[1])));
        }
    }

    /**
     * A screen rotation must stay a rigid rotation on any viewport. A camera user
     * transform multiplies anisotropic normalized device coordinates, so writing
     * the rotation there directly shears the picture: the previous code reached
     * 148 degrees of orthogonality at 1920x480 instead of 90.
     */
    void screenRotationIsIsometricOnAnyViewport_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("reflected");
        // Aspect ratios that expose anisotropic scaling, plus a square control.
        for (const auto& size : {std::pair{640, 480}, std::pair{1280, 800},
                                 std::pair{1920, 480}, std::pair{300, 900},
                                 std::pair{480, 480}})
        {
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

        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(width, height);
        // A flat unit grid: its two edge vectors must stay perpendicular and equal.
        RangeFrame frame;
        frame.width = 2;
        frame.height = 2;
        frame.xScale = 1.0;
        frame.yScale = 1.0;
        frame.zValues = makeSpan<float>({0.0F, 0.0F, 0.0F, 0.0F});
        widget.setRangeFrame(frame);
        widget.setScreenProjection({rotation, reflected});
        // These widgets never render, so drive the render-start hook that rebuilds
        // the aspect-dependent projection, exactly as a real render would.
        widget.m_renderWindow->InvokeEvent(vtkCommand::StartEvent);

        auto* renderer = widget.m_renderer.GetPointer();
        const auto project = [&](const double x, const double y) {
            renderer->SetWorldPoint(x, y, 0.0, 1.0);
            renderer->WorldToDisplay();
            const double* display = renderer->GetDisplayPoint();
            return std::array<double, 2>{display[0], display[1]};
        };
        const auto origin = project(0.0, 0.0);
        const auto column = project(1.0, 0.0);
        const auto row = project(0.0, 1.0);
        const double columnX = column[0] - origin[0], columnY = column[1] - origin[1];
        const double rowX = row[0] - origin[0], rowY = row[1] - origin[1];
        const double columnLength = std::hypot(columnX, columnY);
        const double rowLength = std::hypot(rowX, rowY);
        QVERIFY(columnLength > 0.0 && rowLength > 0.0);

        const double cosine = std::clamp((columnX * rowX + columnY * rowY)
                                        / (columnLength * rowLength), -1.0, 1.0);
        const double orthogonality = std::acos(cosine) * 180.0 / 3.14159265358979323846;
        QVERIFY2(std::abs(orthogonality - 90.0) < 1.0e-6,
                 qPrintable(QStringLiteral("%1x%2 rotation=%3 reflected=%4 orthogonality=%5")
                     .arg(width).arg(height).arg(rotation).arg(reflected).arg(orthogonality)));
        QVERIFY2(std::abs(columnLength / rowLength - 1.0) < 1.0e-6,
                 qPrintable(QStringLiteral("%1x%2 rotation=%3 reflected=%4 length ratio=%5")
                     .arg(width).arg(height).arg(rotation).arg(reflected)
                     .arg(columnLength / rowLength)));
    }

    /**
     * `clearData()` is the disconnected state: the projection must go with it, or
     * a later unrelated payload would render with a previous file's reflection.
     */
    void clearDataDropsProjectionAndWinding()
    {
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(640, 480);
        widget.setScreenProjection({0.0, true});
        widget.setRangeFrame(makeWaveFrame(0));
        widget.m_renderWindow->InvokeEvent(vtkCommand::StartEvent);
        QVERIFY(widget.m_renderer->GetActiveCamera()->GetUserTransform() != nullptr);
        QCOMPARE(widget.screenProjection().reflected, true);
        // The winding swap is what keeps front faces correct while mirrored.
        QCOMPARE(widget.m_surfacePath.screenReflected(), true);

        widget.clearData();

        QCOMPARE(widget.screenProjection().reflected, false);
        QVERIFY(widget.m_renderer->GetActiveCamera()->GetUserTransform() == nullptr);
        QCOMPARE(widget.m_surfacePath.screenReflected(), false);
        QCOMPARE(widget.m_interactorStyle != nullptr
                     ? widget.m_interactorStyle->screenProjection().reflected : false, false);

        // An unrelated payload presented afterwards must be unmirrored: its
        // display must match a widget that never had a projection at all.
        widget.setRangeFrame(makeWaveFrame(0));
        QVERIFY(widget.m_renderer->GetActiveCamera()->GetUserTransform() == nullptr);

        VtkViewWidget reference;
        reference.m_renderWindow->SetSize(640, 480);
        reference.setRangeFrame(makeWaveFrame(0));
        const auto sampleDisplay = [](VtkViewWidget& target) {
            vtkPolyData* data = target.currentPolyData();
            std::array<std::array<double, 2>, 2> result{};
            const std::array<vtkIdType, 2> ids{0, static_cast<vtkIdType>(data->GetNumberOfPoints() - 1)};
            for (std::size_t index = 0; index < ids.size(); ++index)
            {
                double point[3]{};
                data->GetPoint(ids[index], point);
                target.m_renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
                target.m_renderer->WorldToDisplay();
                const double* display = target.m_renderer->GetDisplayPoint();
                result[index] = {display[0], display[1]};
            }
            return result;
        };
        const auto afterClear = sampleDisplay(widget);
        const auto plain = sampleDisplay(reference);
        for (std::size_t index = 0; index < plain.size(); ++index)
        {
            QVERIFY2(std::abs(afterClear[index][0] - plain[index][0]) < 1.0e-6
                     && std::abs(afterClear[index][1] - plain[index][1]) < 1.0e-6,
                     qPrintable(QStringLiteral("cleared view differs from an unprojected one at sample %1")
                         .arg(index)));
        }
    }

    /**
     * The projection matrix encodes the viewport aspect, so a resize must rebuild
     * it. Without the rebuild the settled image keeps the previous aspect's shear.
     */
    void settledResizeRebuildsProjectionMatrix()
    {
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(640, 480);
        RangeFrame frame;
        frame.width = 2;
        frame.height = 2;
        frame.xScale = 1.0;
        frame.yScale = 1.0;
        frame.zValues = makeSpan<float>({0.0F, 0.0F, 0.0F, 0.0F});
        widget.setRangeFrame(frame);
        widget.setScreenProjection({30.0, false});
        widget.m_renderWindow->InvokeEvent(vtkCommand::StartEvent);

        const auto orthogonality = [&] {
            auto* renderer = widget.m_renderer.GetPointer();
            const auto project = [&](const double x, const double y) {
                renderer->SetWorldPoint(x, y, 0.0, 1.0);
                renderer->WorldToDisplay();
                const double* display = renderer->GetDisplayPoint();
                return std::array<double, 2>{display[0], display[1]};
            };
            const auto origin = project(0.0, 0.0);
            const auto column = project(1.0, 0.0);
            const auto row = project(0.0, 1.0);
            const double columnX = column[0] - origin[0], columnY = column[1] - origin[1];
            const double rowX = row[0] - origin[0], rowY = row[1] - origin[1];
            const double lengths = std::hypot(columnX, columnY) * std::hypot(rowX, rowY);
            if (lengths <= 0.0) return 180.0;
            return std::acos(std::clamp((columnX * rowX + columnY * rowY) / lengths, -1.0, 1.0))
                * 180.0 / 3.14159265358979323846;
        };

        QVERIFY(std::abs(orthogonality() - 90.0) < 1.0e-6);

        // A very different aspect. Drive the `resized` signal that the QVTK child
        // emits from resizeEvent, so a broken connection is caught; the offscreen
        // platform cannot propagate widget geometry to the render window.
        widget.m_renderWindow->SetSize(1920, 480);
        QVERIFY(QMetaObject::invokeMethod(widget.m_vtkWidget, "resized"));
        // The size is recorded only when the matrix is rebuilt for it, so this
        // fails if the resize never reaches the rebuild.
        QTRY_COMPARE_WITH_TIMEOUT(widget.m_screenProjectionSize[0], 1920, 5000);

        QVERIFY2(std::abs(orthogonality() - 90.0) < 1.0e-6,
                 qPrintable(QStringLiteral("orthogonality after resize = %1").arg(orthogonality())));
    }

    /**
     * `setScreenProjection` must not skip a rebuild just because the transform is
     * unchanged: the matrix encodes the viewport aspect. Re-applying the same
     * transform after a resize has to update it, or callers that set a projection
     * without a render see the old aspect's shear.
     */
    void reapplyingSameProjectionAfterResizeRebuildsMatrix()
    {
        VtkViewWidget widget;
        widget.m_renderWindow->SetSize(640, 480);
        RangeFrame frame;
        frame.width = 2;
        frame.height = 2;
        frame.xScale = 1.0;
        frame.yScale = 1.0;
        frame.zValues = makeSpan<float>({0.0F, 0.0F, 0.0F, 0.0F});
        widget.setRangeFrame(frame);
        widget.setScreenProjection({30.0, false});

        const auto orthogonality = [&] {
            auto* renderer = widget.m_renderer.GetPointer();
            const auto project = [&](const double x, const double y) {
                renderer->SetWorldPoint(x, y, 0.0, 1.0);
                renderer->WorldToDisplay();
                const double* display = renderer->GetDisplayPoint();
                return std::array<double, 2>{display[0], display[1]};
            };
            const auto origin = project(0.0, 0.0);
            const auto column = project(1.0, 0.0);
            const auto row = project(0.0, 1.0);
            const double columnX = column[0] - origin[0], columnY = column[1] - origin[1];
            const double rowX = row[0] - origin[0], rowY = row[1] - origin[1];
            const double lengths = std::hypot(columnX, columnY) * std::hypot(rowX, rowY);
            if (lengths <= 0.0) return 180.0;
            return std::acos(std::clamp((columnX * rowX + columnY * rowY) / lengths, -1.0, 1.0))
                * 180.0 / 3.14159265358979323846;
        };
        QVERIFY(std::abs(orthogonality() - 90.0) < 1.0e-6);

        widget.m_renderWindow->SetSize(1920, 480);
        // Same transform: only the size changed, which is exactly the case a
        // transform-only early return would skip.
        widget.setScreenProjection({30.0, false});

        QVERIFY2(std::abs(orthogonality() - 90.0) < 1.0e-6,
                 qPrintable(QStringLiteral("orthogonality after re-apply = %1").arg(orthogonality())));
    }

    void nanometreSurfaceDrawsLikeMillimetreSurface()
    {
        const NativeGlGateResult gate = nativeGlGate();
        if (gate.gate == NativeGlGate::NotRequested) QSKIP(qPrintable(gate.message));
        QVERIFY2(gate.gate == NativeGlGate::Ready, qPrintable(gate.message));

        // Only the unit differs, so the fitted and turned pictures must match.
        const auto draw = [](VtkViewWidget& widget, const GraphicsLengthUnit unit) {
            RangeFrame frame;
            frame.width = frame.height = 9;
            frame.lengthUnit = unit;
            std::vector<float> heights;
            for (int row = 0; row < 9; ++row)
                for (int column = 0; column < 9; ++column) heights.push_back(static_cast<float>(4 - std::abs(column - 4)));
            frame.zValues = makeSpan(std::move(heights));
            widget.resize(320, 240);
            widget.setRangeFrame(frame);
            widget.show();
            if (!QTest::qWaitForWindowExposed(&widget)) return QImage();
            widget.rotateCamera(35.0, 25.0);
            widget.zoomCamera(1.5);
            return widget.captureImage();
        };
        VtkViewWidget reference, small;
        const QImage expected = draw(reference, GraphicsLengthUnit::Millimeter);
        const QImage actual = draw(small, GraphicsLengthUnit::Nanometer);
        QVERIFY(!expected.isNull());
        QCOMPARE(actual.size(), expected.size());
        int painted = 0, different = 0;
        for (int y = 0; y < expected.height(); ++y)
            for (int x = 0; x < expected.width(); ++x)
            {
                const QRgb a = actual.pixel(x, y), b = expected.pixel(x, y);
                if (b != expected.pixel(1, 1)) ++painted;
                if (std::abs(qRed(a) - qRed(b)) > 8 || std::abs(qGreen(a) - qGreen(b)) > 8
                    || std::abs(qBlue(a) - qBlue(b)) > 8) ++different;
            }
        QVERIFY(painted > expected.width() * expected.height() / 10);
        QVERIFY2(different < painted / 50, qPrintable(QStringLiteral("%1 of %2 painted pixels differ").arg(different).arg(painted)));
    }

    /**
     * The reflected winding swap must be visible in the rendered image. Arming a flag
     * or incrementing a counter proves nothing: a mutation can do either without
     * touching OpenGL.
     *
     * @details Each culled render is compared against an independently rendered
     *          unculled reference of the same projection, measured against a
     *          true actor-free clear reference (no hardcoded background or
     *          absolute pixel cutoff). Removing only the restore guard leaves
     *          `GL_FRONT_FACE` flipped after the mirrored render, which the
     *          recurrent render and the sampled front-face restore check catch;
     *          cull mode is reported separately from front-face winding.
     */
    void reflectedRenderKeepsFrontFacesWithBackfaceCulling()
    {
        const NativeGlGateResult gate = nativeGlGate();
        if (gate.gate == NativeGlGate::NotRequested) QSKIP(qPrintable(gate.message));
        QVERIFY2(gate.gate == NativeGlGate::Ready, qPrintable(gate.message));

        // The reflected render must restore GL_FRONT_FACE, because it shares GL state
        // with everything else in the process. Comparing against a separate control
        // render is order-dependent: a leaked flip puts both sides in the same broken
        // state. Rendering the same mirrored scene twice is order-independent — with
        // the restore missing, the second render reads the leaked value, flips it back
        // the "wrong" way, and culls its front faces.
        VtkViewWidget widget;
        widget.resize(320, 240);
        SurfaceRenderOptions options;
        options.backfaceCulling = true;
        options.showEdges = false;
        options.wireframe = false;
        widget.setSurfaceRenderOptions(options);
        widget.setScreenProjection({0.0, true});
        widget.setRangeFrame(makeWaveFrame(0));
        widget.show();
        QVERIFY2(QTest::qWaitForWindowExposed(&widget),
                 qPrintable(QStringLiteral("GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the native window was not exposed (%1)")
                                .arg(nativeGlBackendSummary())));
        // Readiness is the observable valid context (bounded wait on events),
        // not a fixed setup sleep.
        QTRY_VERIFY(widget.m_vtkWidget != nullptr && widget.m_vtkWidget->context() != nullptr
                    && widget.m_vtkWidget->context()->isValid());
        QString contextError;
        QVERIFY2(verifyNativeGlContext(widget.m_vtkWidget, contextError), qPrintable(contextError));

        const auto coveredVs = [](const QImage& image, const QColor& background) {
            int count = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (image.pixelColor(x, y) != background) ++count;
            return count;
        };
        const auto frontFaceNow = [&widget](QString& error) {
            GLint value = -1;
            error.clear();
            auto* nativeWidget = widget.m_vtkWidget;
            if (nativeWidget == nullptr || nativeWidget->context() == nullptr)
            {
                error = QStringLiteral("native widget/context unavailable for GL_FRONT_FACE sample");
                return value;
            }
            QOpenGLContext* previous = QOpenGLContext::currentContext();
            QSurface* previousSurface = previous != nullptr ? previous->surface() : nullptr;
            const bool alreadyCurrent = previous == nativeWidget->context();
            if (!alreadyCurrent)
                nativeWidget->makeCurrent();
            const bool current = QOpenGLContext::currentContext() == nativeWidget->context();
            if (!current)
            {
                error = QStringLiteral("target context could not be made current for GL_FRONT_FACE sample");
            }
            else
            {
                nativeWidget->context()->functions()->glGetIntegerv(GL_FRONT_FACE, &value);
                if (value == -1)
                    error = QStringLiteral("GL_FRONT_FACE sample failed");
            }
            if (!alreadyCurrent)
            {
                if (current)
                    nativeWidget->doneCurrent();
                if (previous != nullptr)
                {
                    if (previousSurface == nullptr || !previous->makeCurrent(previousSurface)
                        || QOpenGLContext::currentContext() != previous)
                    {
                        const QString restoreFailure =
                            QStringLiteral("failed to restore previous GL context");
                        error = error.isEmpty() ? restoreFailure
                                                : error + QStringLiteral("; ") + restoreFailure;
                    }
                }
            }
            return value;
        };

        // True clear reference: an actor-free capture defines the background.
        // Its known clear pixel (0,0) is the reference color; uniformity is
        // asserted against it, so a null or wrong-size capture cannot pass.
        widget.m_surfacePath.actor()->SetVisibility(false);
        widget.m_renderWindow->Render();
        const QImage clearImage = widget.captureImage();
        widget.m_surfacePath.actor()->SetVisibility(true);
        QVERIFY2(!clearImage.isNull(), "actor-free clear capture is null");
        const qreal captureDpr = widget.m_vtkWidget->devicePixelRatioF();
        const QSize expectedCaptureSize(qRound(widget.m_vtkWidget->width() * captureDpr),
                                        qRound(widget.m_vtkWidget->height() * captureDpr));
        QVERIFY2(qAbs(clearImage.width() - expectedCaptureSize.width()) <= 1
                     && qAbs(clearImage.height() - expectedCaptureSize.height()) <= 1,
                 qPrintable(QStringLiteral("clear capture %1x%2 != expected %3x%4 at DPR %5")
                                .arg(clearImage.width()).arg(clearImage.height())
                                .arg(expectedCaptureSize.width()).arg(expectedCaptureSize.height())
                                .arg(captureDpr)));
        const QColor trueBackground = clearImage.pixelColor(0, 0);
        QVERIFY2(coveredVs(clearImage, trueBackground) == 0,
                 "actor-free capture is not the uniform clear color");

        const auto setCase = [&widget](const bool reflected, const bool cull) {
            widget.setScreenProjection({0.0, reflected});
            SurfaceRenderOptions caseOptions;
            caseOptions.backfaceCulling = cull;
            caseOptions.showEdges = false;
            caseOptions.wireframe = false;
            widget.setSurfaceRenderOptions(caseOptions);
        };
        QString frontError;
        const GLint frontBefore = frontFaceNow(frontError);
        QVERIFY2(frontError.isEmpty() && frontBefore != -1,
                 qPrintable(QStringLiteral("GL_FRONT_FACE baseline sample failed: %1").arg(frontError)));

        // Actual culling during draw, sampled at mapper UpdateShaderEvent
        // inside Render on the widget's own current context (the callback
        // never makes a context current itself).
        auto* surfaceMapper = vtkPolyDataMapper::SafeDownCast(widget.m_surfacePath.actor()->GetMapper());
        QVERIFY(surfaceMapper != nullptr);
        auto afCullObserver = vtkSmartPointer<AfCullStateObserver>::New();
        afCullObserver->expectedContext = widget.m_vtkWidget->context();
        unsigned long afCullObserverTag =
            surfaceMapper->AddObserver(vtkCommand::UpdateShaderEvent, afCullObserver);
        const auto afRemoveCullObserver = qScopeGuard([surfaceMapper, &afCullObserverTag] {
            if (afCullObserverTag != 0)
                surfaceMapper->RemoveObserver(afCullObserverTag);
        });
        (void)afRemoveCullObserver;
        int afSamplesBefore = 0;
        // Returns a readable reason (empty when the draw-time culling state
        // matches this case); the caller stops the test on a nonempty reason.
        // Sampling is active only around the explicit Render() call, so
        // grabFramebuffer-driven paintGL samples are not counted here.
        const auto checkCullingAtDraw = [&](const char* name, const bool expectCulled) {
            QString reason;
            if (afCullObserver->samples <= afSamplesBefore)
                reason = QStringLiteral("no UpdateShaderEvent sample during %1 render").arg(QLatin1String(name));
            else if (afCullObserver->wrongContext != 0)
                reason = QStringLiteral("%1 render sampled on wrong/null context (%2 wrong of %3)")
                             .arg(QLatin1String(name)).arg(afCullObserver->wrongContext).arg(afCullObserver->samples);
            else if (expectCulled && !afCullObserver->lastCullEnabled)
                reason = QStringLiteral("%1 render: GL_CULL_FACE disabled during draw").arg(QLatin1String(name));
            else if (expectCulled && afCullObserver->lastCullMode != GL_BACK)
                reason = QStringLiteral("%1 render: GL_CULL_FACE_MODE %2 != GL_BACK during draw")
                             .arg(QLatin1String(name)).arg(afCullObserver->lastCullMode);
            else if (!expectCulled && afCullObserver->lastCullEnabled)
                reason = QStringLiteral("%1 reference render: GL_CULL_FACE enabled during draw").arg(QLatin1String(name));
            qInfo() << "AF-F draw-state" << name
                    << "samplesDelta=" << (afCullObserver->samples - afSamplesBefore)
                    << "cullEnabled=" << afCullObserver->lastCullEnabled
                    << "cullMode=" << afCullObserver->lastCullMode
                    << "frontFace=" << afCullObserver->lastFrontFace;
            afSamplesBefore = afCullObserver->samples;
            return reason;
        };
        const auto renderCoverage = [&]() {
            afCullObserver->samplingActive = true;
            widget.m_renderWindow->Render();
            afCullObserver->samplingActive = false;
            const QImage image = widget.captureImage();
            if (image.isNull() || image.size() != clearImage.size())
            {
                qInfo() << "AF-F invalid render capture" << image.size() << "expected" << clearImage.size();
                return -1;
            }
            return coveredVs(image, trueBackground);
        };

        setCase(false, false);
        const int unreflectedUnculled = renderCoverage();
        const QString unreflectedUnculledReason = checkCullingAtDraw("unreflected-unculled", false);
        QVERIFY2(unreflectedUnculledReason.isEmpty(), qPrintable(unreflectedUnculledReason));
        setCase(false, true);
        const int unreflectedCulled = renderCoverage();
        const QString unreflectedCulledReason = checkCullingAtDraw("unreflected-culled", true);
        QVERIFY2(unreflectedCulledReason.isEmpty(), qPrintable(unreflectedCulledReason));
        setCase(true, false);
        const int reflectedUnculled = renderCoverage();
        const QString reflectedUnculledReason = checkCullingAtDraw("reflected-unculled", false);
        QVERIFY2(reflectedUnculledReason.isEmpty(), qPrintable(reflectedUnculledReason));
        setCase(true, true);
        const int reflectedCulledFirst = renderCoverage();
        const QString reflectedFirstReason = checkCullingAtDraw("reflected-culled-first", true);
        QVERIFY2(reflectedFirstReason.isEmpty(), qPrintable(reflectedFirstReason));
        // Restoration is checked immediately after each reflected render:
        // two leaked flips could cancel by the end of the sequence.
        const GLint frontAfterFirst = frontFaceNow(frontError);
        QVERIFY2(frontError.isEmpty(),
                 qPrintable(QStringLiteral("GL_FRONT_FACE sample after first reflected render failed: %1")
                                .arg(frontError)));
        QCOMPARE(frontAfterFirst, frontBefore);
        // Recurrent identical render: identical result only if the winding
        // was restored after the first mirrored render.
        const int reflectedCulledSecond = renderCoverage();
        const QString reflectedSecondReason = checkCullingAtDraw("reflected-culled-second", true);
        QVERIFY2(reflectedSecondReason.isEmpty(), qPrintable(reflectedSecondReason));
        const GLint frontAfterSecond = frontFaceNow(frontError);
        QVERIFY2(frontError.isEmpty(),
                 qPrintable(QStringLiteral("GL_FRONT_FACE sample after second reflected render failed: %1")
                                .arg(frontError)));
        QCOMPARE(frontAfterSecond, frontBefore);
        // A further render independent of the reflected state must still
        // match its own unreflected unculled reference.
        setCase(false, true);
        const int unreflectedCulledAgain = renderCoverage();
        const QString unreflectedAgainReason = checkCullingAtDraw("unreflected-culled-again", true);
        QVERIFY2(unreflectedAgainReason.isEmpty(), qPrintable(unreflectedAgainReason));
        surfaceMapper->RemoveObserver(afCullObserverTag);
        afCullObserverTag = 0;

        // Two-sided parity with the same-projection unculled reference: the
        // diagnostic baseline matches exactly, so +-10% is a bounded margin
        // for rasterization variance only (enlarged renderings also fail).
        const auto coverageMatches = [](const int culled, const int reference) {
            return culled * 10 >= reference * 9 && culled * 10 <= reference * 11;
        };
        qInfo() << "AF-F final oracle coverages vs true clear" << trueBackground.name()
                << "unreflectedUnculled=" << unreflectedUnculled
                << "unreflectedCulled=" << unreflectedCulled
                << "reflectedUnculled=" << reflectedUnculled
                << "reflectedCulledFirst=" << reflectedCulledFirst
                << "reflectedCulledSecond=" << reflectedCulledSecond
                << "unreflectedCulledAgain=" << unreflectedCulledAgain
                << "frontFace before=" << frontBefore
                << "afterFirst=" << frontAfterFirst << "afterSecond=" << frontAfterSecond;
        QVERIFY2(unreflectedUnculled > 0 && reflectedUnculled > 0,
                 qPrintable(QStringLiteral("unculled references are empty/invalid (bg %1, unreflected %2, reflected %3)")
                                .arg(trueBackground.name()).arg(unreflectedUnculled).arg(reflectedUnculled)));
        QVERIFY2(coverageMatches(unreflectedCulled, unreflectedUnculled),
                 qPrintable(QStringLiteral("unreflected culled %1 mismatches unculled %2 (90%-110% parity)")
                                .arg(unreflectedCulled).arg(unreflectedUnculled)));
        QVERIFY2(coverageMatches(reflectedCulledFirst, reflectedUnculled),
                 qPrintable(QStringLiteral("reflected culled %1 mismatches same-projection unculled %2 "
                                           "(front faces culled: winding flip missing?)")
                                .arg(reflectedCulledFirst).arg(reflectedUnculled)));
        QVERIFY2(coverageMatches(reflectedCulledSecond, reflectedCulledFirst),
                 qPrintable(QStringLiteral("repeat mirrored render changed coverage: %1 then %2 "
                                           "(winding was not restored)")
                                .arg(reflectedCulledFirst).arg(reflectedCulledSecond)));
        QVERIFY2(coverageMatches(unreflectedCulledAgain, unreflectedUnculled),
                 qPrintable(QStringLiteral("post-reflection unreflected culled %1 mismatches unculled %2 "
                                           "(reflected state leaked)")
                                .arg(unreflectedCulledAgain).arg(unreflectedUnculled)));
    }

    /** Surface and PointCloud views of one grid must not flip between modes. */
    void surfaceAndPointCloudShareProjectionAndCamera()
    {
        for (const bool reflected : {false, true})
        {
            VtkViewWidget widget;
            widget.m_renderWindow->SetSize(640, 480);
            widget.setScreenProjection({0.0, reflected});
            widget.setRangeFrame(makeWaveFrame(0));
            vtkPolyData* surface = widget.m_surfacePath.polyData();
            double surfacePoint[3]{};
            surface->GetPoint(0, surfacePoint);
            const auto surfaceDisplay = [&] {
                widget.m_renderer->SetWorldPoint(surfacePoint[0], surfacePoint[1], surfacePoint[2], 1.0);
                widget.m_renderer->WorldToDisplay();
                const double* display = widget.m_renderer->GetDisplayPoint();
                return std::array<double, 2>{display[0], display[1]};
            }();
            const auto surfaceCamera = widget.cameraState();
            QVERIFY(surfaceCamera.has_value());

            // Switch to the derived point cloud without touching the projection.
            auto source = std::make_shared<const RangeFrame>(makeWaveFrame(0));
            std::vector<std::size_t> rowPointStarts;
            // Populate rowPointStarts before moving it: argument evaluation order is unspecified.
            GraphicsFrameBuilder cloudBuilder(GraphicsFrameContext::local());
            PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(
                cloudBuilder, *source, true, &rowPointStarts).value();
            widget.setPointCloud(std::move(cloud), source, std::move(rowPointStarts));
            QCOMPARE(widget.screenProjection().reflected, reflected);
            const auto cloudCamera = widget.cameraState();
            QVERIFY(cloudCamera.has_value());
            QCOMPARE(cloudCamera->position, surfaceCamera->position);
            QCOMPARE(cloudCamera->viewUp, surfaceCamera->viewUp);

            widget.m_renderer->SetWorldPoint(surfacePoint[0], surfacePoint[1], surfacePoint[2], 1.0);
            widget.m_renderer->WorldToDisplay();
            const double* cloudDisplay = widget.m_renderer->GetDisplayPoint();
            QVERIFY(std::abs(cloudDisplay[0] - surfaceDisplay[0]) < 1.0e-6);
            QVERIFY(std::abs(cloudDisplay[1] - surfaceDisplay[1]) < 1.0e-6);

            // Returning to the Surface keeps the same projection and camera.
            widget.setRangeFrame(makeWaveFrame(0));
            QCOMPARE(widget.screenProjection().reflected, reflected);
            const auto returned = widget.cameraState();
            QVERIFY(returned.has_value());
            QCOMPARE(returned->position, surfaceCamera->position);
        }
    }

    // GE-46: a Surface3D <-> PointCloud3D switch keeps an orthographic hint.
    void actorSwitchKeepsHintProjection()
    {
        VtkViewWidget widget;
        InitialView3D hint;
        hint.parallelProjection = true;
        widget.setInitialViewHint(hint);
        presentWave(widget, false, 0);
        vtkCamera* camera = widget.m_renderer->GetActiveCamera();
        QVERIFY(camera->GetParallelProjection() != 0);
        presentWave(widget, true, 0);
        QVERIFY(camera->GetParallelProjection() != 0);

        widget.setInitialViewHint(std::nullopt);
        presentWave(widget, false, 1);
        QVERIFY(camera->GetParallelProjection() == 0);
    }

    // GE-46: a live frame that moves the geometry refits near/far planes
    // without resetting the user's camera.
    void liveFrameRefitsClippingRange()
    {
        VtkViewWidget widget;
        widget.setPointCloud(makePointCloud()); // z = 0, fitted camera on +Z
        vtkCamera* camera = widget.m_renderer->GetActiveCamera();
        double position[3]{};
        camera->GetPosition(position);
        double before[2]{};
        camera->GetClippingRange(before);

        PointCloudData moved;
        std::vector<float> movedXyz = toVector(makePointCloud().xyz);
        for (std::size_t index = 2; index < movedXyz.size(); index += 3)
        {
            movedXyz[index] = -500.0F; // far behind the first fit's far plane
        }
        moved.xyz = makeSpan(std::move(movedXyz));
        widget.setPointCloud(std::move(moved));
        QVERIFY(widget.m_clippingRefitPending);
        // The refit runs at render start; the hidden test widget does not render.
        widget.m_renderWindow->InvokeEvent(vtkCommand::StartEvent);
        QVERIFY(!widget.m_clippingRefitPending);

        double after[2]{};
        camera->GetClippingRange(after);
        double unchanged[3]{};
        camera->GetPosition(unchanged);
        verifyVector(unchanged, position, 3);
        const double depth = position[2] + 500.0;
        QVERIFY2(before[1] < depth, "the first fit must not already contain the moved cloud");
        QVERIFY(after[0] <= depth && after[1] >= depth);
    }

    void unorganizedPickStaysNearOriginalAnchor()
    {
        // A line of points that shifts +0.6 per frame. Re-anchoring on the last
        // result would carry the marker along; the fixed anchor keeps it within
        // half a point spacing of the original pick.
        const auto makeLine = [](const int frameIndex)
        {
            PointCloudData cloud;
            std::vector<float> xyz;
            for (int index = -32; index < 64; ++index)
            {
                xyz.insert(xyz.end(),
                           {static_cast<float>(index + frameIndex * 0.6), 0.0F, 0.0F});
            }
            cloud.xyz = makeSpan(std::move(xyz));
            return cloud;
        };

        VtkViewWidget widget;
        widget.setPointCloud(makeLine(0));
        double point[3]{};
        constexpr vtkIdType pickedId = 42; // x = 10 in frame 0
        widget.m_pointCloudPath.polyData()->GetPoint(pickedId, point);
        QCOMPARE(point[0], 10.0);
        widget.m_pickAnchor = {point[0], point[1], point[2]};
        widget.rememberPickSample(pickedId);
        QVERIFY(!widget.m_pickSampleIndex.has_value());
        widget.setPickMarker(pickedId, widget.m_activeActorKind, point);

        for (int frameIndex = 1; frameIndex <= 20; ++frameIndex)
        {
            widget.setPointCloud(makeLine(frameIndex));
            QVERIFY(std::abs(widget.m_pickMarkerPosition[0] - 10.0) <= 0.5 + 1.0e-6);
        }
    }

    void hiddenTargetObserverDoesNotReportRender()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        VtkViewWidget widget;
        const auto serial = widget.allocateConversionRevision();
        widget.submitConversion(serial, 0U);
        std::optional<State> result;
        widget.observeTarget(serial, [&](State state) { result = state; });
        drainTargetReceipts();
        QVERIFY(result.has_value());
        QCOMPARE(*result, State::SkippedHidden);
    }

    void hidingBeforeTheQueuedRenderSettlesItsObserver()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slot = counters->ensureSlot("a");
        VtkViewWidget widget;
        widget.setPaintCounters(counters);
        widget.resize(320, 240);
        widget.show();
        if (!QTest::qWaitForWindowExposed(&widget)) QSKIP("No native window.");
        QCoreApplication::processEvents();
        counters->resetCounts();

        const auto serial = widget.allocateConversionRevision();
        widget.submitConversion(serial, slot);
        std::vector<State> results;
        widget.observeTarget(serial, [&](State state) { results.push_back(state); });
        widget.setPointCloud(makePointCloud(), serial);
        bool waiterRan = false;
        widget.whenRendered([&]() { waiterRan = true; });
        widget.hide();
        QTRY_VERIFY(waiterRan);
        drainTargetReceipts();
        QCOMPARE(results, std::vector<State>{State::SkippedHidden});
        QCOMPARE(counters->renderedFrames(), std::uint64_t(0U));

        // The content stays pending: the next visible render completes it once.
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        waiterRan = false;
        widget.whenRendered([&]() { waiterRan = true; });
        QTRY_VERIFY(waiterRan);
        drainTargetReceipts();
        QCOMPARE(results.size(), std::size_t(1U));
        std::vector<graphics::PresentationPaintCounters::SourceSnapshot> sources;
        counters->snapshotSources(sources);
        QCOMPARE(sources.at(slot).rendered, std::uint64_t(1U));
    }

    void targetObserversFollowExactConversion()
    {
        using State = graphics::SourceContributionTracker::TargetState;
        VtkViewWidget widget;
        widget.show();
        QVERIFY(widget.isVisible());
        const auto first = widget.allocateConversionRevision();
        widget.submitConversion(first, 0U);
        std::optional<State> firstResult;
        widget.observeTarget(first, [&](State state) { firstResult = state; });
        widget.setPointCloud(makePointCloud(), first);
        const auto second = widget.allocateConversionRevision();
        widget.submitConversion(second, 0U);
        widget.setPointCloud(makePointCloud(), second);
        widget.flushTargetObservations();
        std::optional<State> secondResult;
        widget.observeTarget(second, [&](State state) { secondResult = state; });
        widget.cancelTargetObservations();
        drainTargetReceipts();
        QTRY_VERIFY(firstResult.has_value());
        QCOMPARE(*firstResult, State::Superseded);
        QTRY_VERIFY(secondResult.has_value());
        QCOMPARE(*secondResult, State::Cancelled);
    }

    void vtkRenderIncrementsRenderedSupersededCancelledAndResets()
    {
        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        const std::size_t slotA = counters->ensureSlot("a");
        VtkViewWidget widget;
        widget.setPaintCounters(counters);
        widget.resize(320, 240);
        widget.show();
        if (!QTest::qWaitForWindowExposed(&widget)) QSKIP("No native window.");
        QCoreApplication::processEvents();
        counters->resetCounts();

        const auto snapshotA = [&]()
        {
            std::vector<graphics::PresentationPaintCounters::SourceSnapshot> snap;
            counters->snapshotSources(snap);
            return snap.at(slotA);
        };

        const std::uint64_t rev1 = widget.allocateConversionRevision();
        widget.submitConversion(rev1, slotA);
        std::optional<graphics::SourceContributionTracker::TargetState> targetResult;
        widget.observeTarget(rev1, [&](auto state) { targetResult = state; });
        widget.setPointCloud(makePointCloud(), rev1);
        bool done = false;
        widget.whenRendered([&]() { done = true; });
        QTRY_VERIFY(done);
        drainTargetReceipts();
        QTRY_VERIFY(targetResult.has_value());
        QCOMPARE(*targetResult, graphics::SourceContributionTracker::TargetState::Rendered3D);
        QCOMPARE(counters->renderedFrames(), std::uint64_t(1U));
        QCOMPARE(counters->paintedFrames(), std::uint64_t(1U));
        QCOMPARE(snapshotA().rendered, std::uint64_t(1U));
        QCOMPARE(snapshotA().painted, std::uint64_t(0U));
        QCOMPARE(snapshotA().superseded, std::uint64_t(0U));

        const std::uint64_t rev2 = widget.allocateConversionRevision();
        widget.submitConversion(rev2, slotA);
        widget.setPointCloud(makePointCloud(), rev2);
        const std::uint64_t rev3 = widget.allocateConversionRevision();
        widget.submitConversion(rev3, slotA);
        widget.setPointCloud(makePointCloud(), rev3);
        QCOMPARE(snapshotA().superseded, std::uint64_t(1U));
        QCOMPARE(snapshotA().rendered, std::uint64_t(1U));

        done = false;
        widget.whenRendered([&]() { done = true; });
        QTRY_VERIFY(done);
        QCOMPARE(snapshotA().rendered, std::uint64_t(2U));
        QCOMPARE(snapshotA().superseded, std::uint64_t(1U));

        const std::uint64_t rev4 = widget.allocateConversionRevision();
        widget.submitConversion(rev4, slotA);
        widget.setPointCloud(makePointCloud(), rev4);
        widget.clearData();
        QCoreApplication::processEvents();
        QCOMPARE(snapshotA().cancelled, std::uint64_t(1U));
        QCOMPARE(snapshotA().rendered, std::uint64_t(2U));

        counters->resetCounts();
        QCOMPARE(counters->renderedFrames(), std::uint64_t(0U));
        QCOMPARE(snapshotA().rendered, std::uint64_t(0U));
        QCOMPARE(snapshotA().superseded, std::uint64_t(0U));
        QCOMPARE(snapshotA().cancelled, std::uint64_t(0U));
    }

    /**
     * A render requested with an empty scene must survive coalescing with an
     * earlier queued render from the same event-loop turn.
     *
     * @details Changing render options queues a render that may skip an empty
     * scene; clearing right after must still render (and clear) the empty
     * scene instead of leaving the previous frame on screen. The reverse
     * order must show the new content. The paint-call counter proves the
     * queued render really dispatched; captured pixels prove what it drew
     * when capture demonstrably shows the initial cloud.
     */
    void queuedRenderCoalescingKeepsStrongestRequest_data()
    {
        QTest::addColumn<bool>("clearFirst");
        QTest::newRow("render options then clear") << false;
        QTest::newRow("clear then new content") << true;
    }

    void queuedRenderCoalescingKeepsStrongestRequest()
    {
        QFETCH(bool, clearFirst);

        auto counters = std::make_shared<graphics::PresentationPaintCounters>();
        VtkViewWidget widget;
        widget.setPaintCounters(counters);
        widget.resize(320, 240);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.show();
        if (!QTest::qWaitForWindowExposed(&widget)) QSKIP("No native window.");
        QCoreApplication::processEvents();

        PointCloudRenderOptions initialOptions;
        initialOptions.pointSize = 3.0;
        widget.setPointCloudRenderOptions(initialOptions);
        widget.setPointCloud(makeGpuHeightCloud(0.0F));
        QTRY_VERIFY_WITH_TIMEOUT(counters->paintCalls() > 0, 5000);
        // Drain the resize-settled render so it cannot dispatch during the
        // measured same-turn sequence below and mask the coalescing.
        QTest::qWait(200);
        counters->resetCounts();
        QCoreApplication::processEvents();
        QCOMPARE(counters->paintCalls(), std::uint64_t(0U));

        const auto nonBackgroundPixels = [](const QImage& image) {
            if (image.isNull()) return -1;
            const QRgb background = image.pixel(1, 1);
            int count = 0;
            for (int y = 0; y < image.height(); y += 2)
                for (int x = 0; x < image.width(); x += 2)
                    if (image.pixel(x, y) != background) ++count;
            return count;
        };
        const QImage before = widget.captureImage();
        const int beforePixels = nonBackgroundPixels(before);
        const bool captureShowsContent = beforePixels > 0;
        qInfo() << "coalescing" << (clearFirst ? "clear-first" : "options-first")
                << "beforePixels=" << beforePixels;

        if (!clearFirst)
        {
            PointCloudRenderOptions changedOptions = widget.pointCloudRenderOptions();
            changedOptions.pointSize += 3.0;
            widget.setPointCloudRenderOptions(changedOptions);
            widget.clearData();
        }
        else
        {
            widget.clearData();
            widget.setPointCloud(makeGpuHeightCloud(0.0F));
        }

        QTRY_VERIFY_WITH_TIMEOUT(counters->paintCalls() > 0, 5000);
        if (captureShowsContent)
        {
            const QImage after = widget.captureImage();
            const int afterPixels = nonBackgroundPixels(after);
            qInfo() << "coalescing afterPixels=" << afterPixels;
            if (!clearFirst)
            {
                QCOMPARE(afterPixels, 0);
            }
            else
            {
                QVERIFY2(afterPixels > 0, "the new content was not rendered");
            }
        }
    }

    /**
     * The GPU vertex-shader Height ramp must match the CPU lookup-table render.
     *
     * @details Both images come from the same camera and cloud through one widget:
     *          raw coordinates keep the GPU height path, and `recenterCoordinates`
     *          switches the same scene to the CPU lookup-table oracle. A VTK error
     *          observer proves the injected color shader compiles and links.
     */
    void pointCloudGpuHeightColorMatchesCpuLookupTable()
    {
        const NativeGlGateResult gate = nativeGlGate();
        if (gate.gate == NativeGlGate::NotRequested) QSKIP(qPrintable(gate.message));
        QVERIFY2(gate.gate == NativeGlGate::Ready, qPrintable(gate.message));

        VtkViewWidget widget;
        widget.resize(320, 240);
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        options.pointSize = 6.0;
        options.recenterCoordinates = false;
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeGpuHeightCloud(0.0F));
        widget.show();
        QVERIFY2(QTest::qWaitForWindowExposed(&widget),
                 qPrintable(QStringLiteral("GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1 requested but the native window was not exposed (%1)")
                                .arg(nativeGlBackendSummary())));
        QTest::qWait(80);
        QString contextError;
        QVERIFY2(verifyNativeGlContext(widget.m_vtkWidget, contextError), qPrintable(contextError));

        auto* outputWindow = vtkOutputWindow::GetInstance();
        QVERIFY(outputWindow != nullptr);
        auto errors = vtkSmartPointer<VtkErrorCounter>::New();
        const unsigned long errorObserver = outputWindow->AddObserver(vtkCommand::ErrorEvent, errors);
        const auto removeObserver = qScopeGuard([outputWindow, errorObserver] {
            outputWindow->RemoveObserver(errorObserver);
        });
        (void)removeObserver;

        const QColor background(28, 31, 36);
        const auto capture = [&widget]
        {
            widget.m_renderWindow->Render();
            return widget.captureImage();
        };
        const auto countColored = [&background](const QImage& image)
        {
            int colored = 0;
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    if (image.pixelColor(x, y) != background) ++colored;
                }
            }
            return colored;
        };
        const auto differingPixels = [](const QImage& left, const QImage& right)
        {
            if (left.size() != right.size()) return -1;
            int differing = 0;
            for (int y = 0; y < left.height(); ++y)
            {
                for (int x = 0; x < left.width(); ++x)
                {
                    if (left.pixelColor(x, y) != right.pixelColor(x, y)) ++differing;
                }
            }
            return differing;
        };
        const auto maxChannelDiff = [](const QImage& left, const QImage& right)
        {
            if (left.size() != right.size()) return -1;
            int maximum = 0;
            for (int y = 0; y < left.height(); ++y)
            {
                for (int x = 0; x < left.width(); ++x)
                {
                    const QColor leftColor = left.pixelColor(x, y);
                    const QColor rightColor = right.pixelColor(x, y);
                    maximum = std::max({maximum,
                                        std::abs(leftColor.red() - rightColor.red()),
                                        std::abs(leftColor.green() - rightColor.green()),
                                        std::abs(leftColor.blue() - rightColor.blue())});
                }
            }
            return maximum;
        };

        auto* mapper = vtkPolyDataMapper::SafeDownCast(widget.m_pointCloudPath.actor()->GetMapper());
        QVERIFY(mapper != nullptr);

        // Frame 1: GPU Height color (recenterCoordinates off).
        const QImage gpuFrame = capture();
        QVERIFY(!gpuFrame.isNull());
        QVERIFY2(countColored(gpuFrame) > 0, "the GPU height render drew no points");
        QVERIFY2(mapper->GetColorMapColors() == nullptr,
                 "GPU Height render unexpectedly populated CPU mapped scalar colors");

        // The CPU lookup-table oracle renders the same scene with recentering on.
        PointCloudRenderOptions oracleOptions = widget.pointCloudRenderOptions();
        oracleOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(oracleOptions);
        const QImage cpuFrame = capture();
        QCOMPARE(cpuFrame.size(), gpuFrame.size());
        QVERIFY2(countColored(cpuFrame) > 0, "the CPU lookup-table oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "CPU LUT oracle did not populate mapped scalar colors");
        const int maxChannelDifference = maxChannelDiff(gpuFrame, cpuFrame);
        QVERIFY2(maxChannelDifference <= 2,
                 qPrintable(QStringLiteral("GPU height ramp differs from the lookup table by %1")
                                .arg(maxChannelDifference)));

        // Frame 2: the same view with a shifted cloud must repaint.
        options.recenterCoordinates = false;
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeGpuHeightCloud(10.0F));
        const QImage shiftedFrame = capture();
        QVERIFY2(countColored(shiftedFrame) > 0, "the shifted cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() == nullptr,
                 "Frame 2 GPU Height render unexpectedly populated CPU mapped scalar colors");
        QVERIFY2(differingPixels(gpuFrame, shiftedFrame) > 0,
                 "the shifted cloud did not update the rendered pixels");

        // Frame 2 CPU oracle: the same shifted cloud with recentering on proves
        // the uHeightRange update against the lookup table, not just pixel change.
        PointCloudRenderOptions shiftedOracleOptions = widget.pointCloudRenderOptions();
        shiftedOracleOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(shiftedOracleOptions);
        const QImage shiftedCpuFrame = capture();
        QCOMPARE(shiftedCpuFrame.size(), shiftedFrame.size());
        QVERIFY2(countColored(shiftedCpuFrame) > 0, "the Frame 2 CPU lookup-table oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "Frame 2 CPU LUT oracle did not populate mapped scalar colors");
        const int shiftedMaxChannelDifference = maxChannelDiff(shiftedFrame, shiftedCpuFrame);
        QVERIFY2(shiftedMaxChannelDifference <= 2,
                 qPrintable(QStringLiteral("Frame 2 GPU height ramp differs from the lookup table by %1")
                                .arg(shiftedMaxChannelDifference)));

        // Sphere points, lighting and an Original -> Rainbow round trip must not
        // report a VTK shader or OpenGL error while keeping the path contract.
        options.recenterCoordinates = false;
        options.renderPointsAsSpheres = true;
        widget.setPointCloudRenderOptions(options);
        {
            const QImage sphereFrame = capture();
            QVERIFY2(countColored(sphereFrame) > 0, "the sphere render drew no points");
            QVERIFY2(mapper->GetColorMapColors() != nullptr,
                     "sphere points did not fall back to the CPU lookup table");
        }
        options.renderPointsAsSpheres = false;
        options.lighting = true;
        widget.setPointCloudRenderOptions(options);
        {
            const QImage litFrame = capture();
            QVERIFY2(countColored(litFrame) > 0, "the lit GPU height render drew no points");
            QVERIFY2(mapper->GetColorMapColors() == nullptr,
                     "lit GPU Height render unexpectedly populated CPU mapped scalar colors");
        }
        options.colorMode = ColorMode::Original;
        widget.setPointCloudRenderOptions(options);
        QVERIFY(!capture().isNull());
        options.colorMode = ColorMode::Rainbow;
        widget.setPointCloudRenderOptions(options);
        {
            const QImage rainbowFrame = capture();
            QVERIFY2(countColored(rainbowFrame) > 0, "the Rainbow round trip drew no points");
            QVERIFY2(mapper->GetColorMapColors() == nullptr,
                     "the Rainbow round trip unexpectedly populated CPU mapped scalar colors");
        }

        const auto hasPixel = [&background](const QImage& image, const auto& predicate)
        {
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor color = image.pixelColor(x, y);
                    if (color != background && predicate(color)) return true;
                }
            }
            return false;
        };

        // Case A: a valid but float-unrepresentable Fixed range must render through the
        // CPU lookup table. Z is the range midpoint, so the points must be bin 128 green
        // rather than the collapsed bin 0 blue a float32 uniform would produce.
        options = PointCloudRenderOptions{};
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.pointSize = 6.0;
        options.recenterCoordinates = false;
        options.renderPointsAsSpheres = false;
        options.lighting = false;
        options.rainbowRanges.height = RainbowRange{999.99998, 1000.00002};
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeConstantZCloud(1000.0F, 1.0F));
        widget.resetCamera();
        const QImage fixedFrame = capture();
        QVERIFY2(countColored(fixedFrame) > 0, "the close Fixed range drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the close Fixed range did not fall back to the CPU lookup table");
        QVERIFY2(hasPixel(fixedFrame, [](const QColor& color)
                 {
                     return color.green() > 200 && color.red() < 50 && color.blue() < 50;
                 }),
                 "the close Fixed range collapsed the midpoint away from bin 128 green");

        PointCloudRenderOptions fixedCpuOptions = widget.pointCloudRenderOptions();
        fixedCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(fixedCpuOptions);
        const QImage fixedCpuFrame = capture();
        QVERIFY2(countColored(fixedCpuFrame) > 0, "the close Fixed CPU oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the close Fixed CPU oracle did not populate mapped scalar colors");
        const int fixedMaxChannelDifference = maxChannelDiff(fixedFrame, fixedCpuFrame);
        QVERIFY2(fixedMaxChannelDifference <= 2,
                 qPrintable(QStringLiteral("close Fixed range differs from the CPU oracle by %1")
                                .arg(fixedMaxChannelDifference)));

        // Case A2: bin-boundary Fixed range pair at Z = 1000.625. Exact float32
        // endpoints [1000.0, 1001.0] stay on the GPU (bin 160), while slightly shifted
        // double endpoints [1000.00001, 1001.00001] fall back to the CPU lookup table
        // (bin 159) rather than rounding in float uniforms and shifting channels by > 2.
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.recenterCoordinates = false;
        options.rainbowRanges.height = RainbowRange{1000.0, 1001.0};
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeConstantZCloud(1000.625F, 1.0F));
        widget.resetCamera();
        const QImage exactFixedFrame = capture();
        QVERIFY2(countColored(exactFixedFrame) > 0, "the exact Fixed bin-boundary cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() == nullptr,
                 "the exact float32 Fixed range unexpectedly fell back to the CPU lookup table");

        PointCloudRenderOptions exactFixedCpuOptions = widget.pointCloudRenderOptions();
        exactFixedCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(exactFixedCpuOptions);
        const QImage exactFixedCpuFrame = capture();
        QVERIFY2(countColored(exactFixedCpuFrame) > 0, "the exact Fixed CPU oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the exact Fixed CPU oracle did not populate mapped scalar colors");
        const int exactFixedDiff = maxChannelDiff(exactFixedFrame, exactFixedCpuFrame);
        QVERIFY2(exactFixedDiff <= 2,
                 qPrintable(QStringLiteral("exact Fixed range differs from the CPU oracle by %1")
                                .arg(exactFixedDiff)));

        options.recenterCoordinates = false;
        options.rainbowRanges.height = RainbowRange{1000.00001, 1001.00001};
        widget.setPointCloudRenderOptions(options);
        const QImage roundedFixedFrame = capture();
        QVERIFY2(countColored(roundedFixedFrame) > 0, "the rounded Fixed bin-boundary cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the rounded Fixed range did not fall back to the CPU lookup table");
        QVERIFY2(differingPixels(exactFixedFrame, roundedFixedFrame) > 0,
                 "the rounded Fixed range shifted into the adjacent bin on the GPU");

        PointCloudRenderOptions roundedFixedCpuOptions = widget.pointCloudRenderOptions();
        roundedFixedCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(roundedFixedCpuOptions);
        const QImage roundedFixedCpuFrame = capture();
        QVERIFY2(countColored(roundedFixedCpuFrame) > 0, "the rounded Fixed CPU oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the rounded Fixed CPU oracle did not populate mapped scalar colors");
        const int roundedFixedDiff = maxChannelDiff(roundedFixedFrame, roundedFixedCpuFrame);
        QVERIFY2(roundedFixedDiff <= 2,
                 qPrintable(QStringLiteral("rounded Fixed range differs from the CPU oracle by %1")
                                .arg(roundedFixedDiff)));

        // Case A3: zero-span-error shifted endpoints ([20000001, 20000021] -> [20000000, 20000020]
        // in float32, Z = 20000002): must stay on the CPU lookup table so Z renders as
        // bin 12 (0, 48, 255) rather than shifting to bin 25 (0, 100, 255).
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.recenterCoordinates = false;
        options.rainbowRanges.height = RainbowRange{20000001.0, 20000021.0};
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeConstantZCloud(20000002.0F, 200000.0F));
        widget.resetCamera();
        const QImage shiftedFixedFrame = capture();
        QVERIFY2(countColored(shiftedFixedFrame) > 0, "the shifted-endpoint Fixed cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the shifted-endpoint Fixed range did not fall back to the CPU lookup table");
        QVERIFY2(hasPixel(shiftedFixedFrame, [](const QColor& color)
                 {
                     return color.red() < 20 && color.green() >= 40 && color.green() <= 56 && color.blue() > 200;
                 }),
                 "the shifted-endpoint Fixed range did not render bin 12 (0, 48, 255)");

        PointCloudRenderOptions shiftedFixedCpuOptions = widget.pointCloudRenderOptions();
        shiftedFixedCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(shiftedFixedCpuOptions);
        const QImage shiftedFixedCpuFrame = capture();
        QVERIFY2(countColored(shiftedFixedCpuFrame) > 0, "the shifted-endpoint Fixed CPU oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the shifted-endpoint Fixed CPU oracle did not populate mapped scalar colors");
        const int shiftedFixedDiff = maxChannelDiff(shiftedFixedFrame, shiftedFixedCpuFrame);
        QVERIFY2(shiftedFixedDiff <= 2,
                 qPrintable(QStringLiteral("shifted-endpoint Fixed range differs from the CPU oracle by %1")
                                .arg(shiftedFixedDiff)));

        // Case B: a pinned FirstFrame at a 2^24-scale offset cannot survive float32
        // uniforms. Upload the first frame before pinning so the previous cloud's range
        // does not seed the FirstFrame pin.
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        options.recenterCoordinates = false;
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeConstantZCloud(20000000.0F, 200000.0F));
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        widget.setPointCloudRenderOptions(options);
        widget.resetCamera();
        const QImage pinnedFrame1 = capture();
        QVERIFY2(countColored(pinnedFrame1) > 0, "the pinned FirstFrame cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the pinned FirstFrame did not fall back to the CPU lookup table");
        QVERIFY2(hasPixel(pinnedFrame1, [](const QColor& color)
                 {
                     return color.blue() > 200 && color.red() < 50;
                 }),
                 "the pinned FirstFrame minimum did not render bin 0 blue");

        PointCloudRenderOptions pinnedCpuOptions = widget.pointCloudRenderOptions();
        pinnedCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(pinnedCpuOptions);
        const QImage pinnedCpuFrame1 = capture();
        QVERIFY2(countColored(pinnedCpuFrame1) > 0, "the pinned FirstFrame CPU oracle drew no points");
        QVERIFY2(maxChannelDiff(pinnedFrame1, pinnedCpuFrame1) <= 2,
                 "the pinned FirstFrame differs from the CPU oracle");

        options.recenterCoordinates = false;
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeConstantZCloud(20000002.0F, 200000.0F));
        const QImage pinnedFrame2 = capture();
        QVERIFY2(countColored(pinnedFrame2) > 0, "the pinned Frame 2 cloud drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the pinned Frame 2 did not fall back to the CPU lookup table");
        QVERIFY2(differingPixels(pinnedFrame1, pinnedFrame2) > 0,
                 "the pinned Frame 2 did not update the rendered pixels");
        QVERIFY2(hasPixel(pinnedFrame2, [](const QColor& color)
                 {
                     return color.red() > 200 && color.blue() < 50;
                 }),
                 "the pinned Frame 2 maximum did not render bin 255 red");

        PointCloudRenderOptions pinnedCpuOptions2 = widget.pointCloudRenderOptions();
        pinnedCpuOptions2.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(pinnedCpuOptions2);
        const QImage pinnedCpuFrame2 = capture();
        QVERIFY2(countColored(pinnedCpuFrame2) > 0, "the pinned Frame 2 CPU oracle drew no points");
        const int pinnedFrame2Difference = maxChannelDiff(pinnedFrame2, pinnedCpuFrame2);
        QVERIFY2(pinnedFrame2Difference <= 2,
                 qPrintable(QStringLiteral("pinned Frame 2 differs from the CPU oracle by %1")
                                .arg(pinnedFrame2Difference)));

        // Case C: a representable FrameAuto cloud must return to the GPU Height path.
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        options.recenterCoordinates = false;
        widget.setPointCloudRenderOptions(options);
        widget.setPointCloud(makeGpuHeightCloud(0.0F));
        widget.resetCamera();
        const QImage recoveredFrame = capture();
        QVERIFY2(countColored(recoveredFrame) > 0, "the recovered GPU Height render drew no points");
        QVERIFY2(mapper->GetColorMapColors() == nullptr,
                 "the recovered GPU Height render unexpectedly kept CPU mapped scalar colors");

        PointCloudRenderOptions recoveredCpuOptions = widget.pointCloudRenderOptions();
        recoveredCpuOptions.recenterCoordinates = true;
        widget.setPointCloudRenderOptions(recoveredCpuOptions);
        const QImage recoveredCpuFrame = capture();
        QVERIFY2(countColored(recoveredCpuFrame) > 0, "the recovered CPU oracle drew no points");
        QVERIFY2(mapper->GetColorMapColors() != nullptr,
                 "the recovered CPU oracle did not populate mapped scalar colors");
        const int recoveredMaxChannelDifference = maxChannelDiff(recoveredFrame, recoveredCpuFrame);
        QVERIFY2(recoveredMaxChannelDifference <= 2,
                 qPrintable(QStringLiteral("recovered GPU height ramp differs from the CPU oracle by %1")
                                .arg(recoveredMaxChannelDifference)));

        QVERIFY2(errors->count == 0,
                 qPrintable(QStringLiteral("%1 VTK errors, first: %2")
                                .arg(errors->count)
                                .arg(errors->first)));
    }
};

int main(int argc, char** argv)
{
    if (qEnvironmentVariable("QT_QPA_PLATFORM") == QStringLiteral("offscreen"))
        QApplication::setAttribute(Qt::AA_UseSoftwareOpenGL);
    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat());
    QApplication application(argc, argv);
    VtkViewWidgetTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "VtkViewWidgetTests.moc"
