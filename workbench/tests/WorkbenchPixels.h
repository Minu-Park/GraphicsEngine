#pragma once

#include "../WorkbenchAdapter.h"
#include "engine/GraphicsViewer.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/vtk/VtkViewWidget.h"

#include <QDebug>
#include <QGraphicsView>
#include <QOpenGLWidget>
#include <vtkPolyData.h>
#ifdef Q_OS_WIN
#include <QCoreApplication>
#include <QFileInfo>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QtCore/qt_windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>

namespace ge::workbench::tests {

struct ImageSample
{
    int x, y, first, next;
};

// A bright marker edge moves between these two fixtures, while the
// unchanged marker interior and two different ramp levels stay identifiable.
inline constexpr std::array imageSamples{
    ImageSample{15, 16, 238, 40}, ImageSample{25, 16, 238, 238},
    ImageSample{19, 31, 43, 47}, ImageSample{88, 70, 91, 95}};

inline bool matchesImage(const QImage& painted, const Graphics2DViewportState& view, bool next)
{
    if (painted.isNull() || !view.transformValid || view.sourceWidth != 161 || view.sourceHeight != 97)
        return false;
    const auto& m = view.sourceToViewport;
    for (const auto s : imageSamples) {
        const double x = s.x + .5, y = s.y + .5;
        const auto dpr = painted.devicePixelRatio();
        const int px = static_cast<int>((m[0] * x + m[1] * y + m[2]) * dpr);
        const int py = static_cast<int>((m[3] * x + m[4] * y + m[5]) * dpr);
        if (!painted.valid(px, py)) return false;
        const QColor color = painted.pixelColor(px, py);
        const int expected = next ? s.next : s.first;
        if (std::abs(color.red() - expected) > 3 || std::abs(color.green() - expected) > 3
            || std::abs(color.blue() - expected) > 3 || color.alpha() != 255)
            return false;
    }
    return true;
}

inline bool matchesSurfaceGeometry(vtkPolyData& mesh, bool next)
{
    // 73 x 49 organized range fixture with a rectangular 8 x 6 invalid mask.
    // The first/last XY samples and the minimum and maximum Z are calibrated
    // coordinates in the Viewer's default display millimetres, not unscaled
    // row/column or camera output coordinates.
    double bounds[6];
    mesh.GetBounds(bounds);
    if (mesh.GetNumberOfPoints() != 3529 || mesh.GetNumberOfPolys() != 6788)
        return false;
    const std::array expected{-1., 17., 2., 26., next ? 2.5 : 2., next ? 16.875 : 16.25};
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (!std::isfinite(bounds[i]) || std::abs(bounds[i] - expected[i]) > 1e-4) return false;
    qInfo() << "Calibrated surface:" << mesh.GetNumberOfPoints() << mesh.GetNumberOfPolys()
            << bounds[0] << bounds[1] << bounds[2] << bounds[3] << bounds[4] << bounds[5];
    return true;
}

inline bool matchesSurfacePixels(const QImage& frame)
{
    if (frame.width() < 128 || frame.height() < 128) return false;
    const auto background = frame.pixelColor(1, 1);
    const int x0 = frame.width() / 4, x1 = frame.width() * 3 / 4;
    const int y0 = frame.height() / 4, y1 = frame.height() * 3 / 4;
    int nonBackground = 0, chromatic = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const auto c = frame.pixelColor(x, y);
            if (std::abs(c.red() - background.red()) + std::abs(c.green() - background.green())
                + std::abs(c.blue() - background.blue()) < 45)
                continue;
            ++nonBackground;
            if ((std::max)({c.red(), c.green(), c.blue()})
                - (std::min)({c.red(), c.green(), c.blue()}) > 25)
                ++chromatic;
        }
    }
    // An empty buffer, the orientation gizmo or an overlaid label is not a
    // rendered surface. Insist on broad colored coverage in the interior.
    const int area = (x1 - x0) * (y1 - y0);
    qInfo() << "Central surface samples:" << nonBackground << chromatic << "of" << area;
    return nonBackground > area / 6 && chromatic > area / 12;
}

inline bool surfacePixelsChanged(const QImage& previous, const QImage& current)
{
    if (previous.isNull() || previous.size() != current.size()) return false;
    const int x0 = current.width() / 4, x1 = current.width() * 3 / 4;
    const int y0 = current.height() / 4, y1 = current.height() * 3 / 4;
    int changed = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const auto a = previous.pixelColor(x, y), b = current.pixelColor(x, y);
            changed += std::abs(a.red() - b.red()) + std::abs(a.green() - b.green())
                    + std::abs(a.blue() - b.blue()) > 40;
        }
    }
    const int area = (x1 - x0) * (y1 - y0);
    qInfo() << "Changed central surface samples:" << changed << "of" << area;
    return changed > area / 100;
}

#ifdef Q_OS_WIN
inline bool appLocalSoftwareWgl()
{
    const auto expected = QFileInfo(QCoreApplication::applicationDirPath() + QStringLiteral("/opengl32.dll"))
        .canonicalFilePath();
    if (expected.isEmpty() || QFileInfo(qEnvironmentVariable("QT_OPENGL_DLL")).canonicalFilePath() != expected)
        return false;

    // Check the mapped module path in addition to Qt's requested path.
    // This does not resolve the individual VTK import-table symbols.
    const auto module = GetModuleHandleW(L"opengl32.dll");
    wchar_t loadedPath[MAX_PATH]{};
    const DWORD count = module ? GetModuleFileNameW(module, loadedPath, MAX_PATH) : 0;
    if (count == 0 || count >= MAX_PATH) return false;
    const auto loaded = QFileInfo(QString::fromWCharArray(loadedPath, static_cast<int>(count))).canonicalFilePath();
    if (loaded.compare(expected, Qt::CaseInsensitive) != 0) {
        qCritical() << "Unexpected mapped opengl32.dll path:" << loaded;
        return false;
    }
    qInfo() << "Mapped app-local opengl32.dll:" << loaded;
    return true;
}

inline bool reportsSoftwareCoreContext(QOpenGLWidget& widget)
{
    widget.makeCurrent();
    auto* context = widget.context();
    if (!context || QOpenGLContext::currentContext() != context) {
        qCritical("The software surface probe has no current Qt OpenGL context");
        return false;
    }
    auto* functions = context->functions();
    const auto format = context->format();
    const QByteArray renderer(reinterpret_cast<const char*>(functions->glGetString(GL_RENDERER)));
    const QByteArray version(reinterpret_cast<const char*>(functions->glGetString(GL_VERSION)));
    widget.doneCurrent();
    qInfo() << "Software WGL framebuffer context:" << renderer << version
            << format.majorVersion() << format.minorVersion() << format.profile();
    return !version.isEmpty() && renderer.toLower().contains("llvmpipe")
        && (format.majorVersion() > 3 || (format.majorVersion() == 3 && format.minorVersion() >= 2))
        && format.profile() == QSurfaceFormat::CoreProfile;
}
#endif

struct PixelProbe
{
    bool surface = false;
    bool synchronizeSurfaceRender = false;
    bool selected = false;
    bool replaced = false;
    QImage firstSurface;
    std::shared_ptr<bool> surfaceRendered;

    std::optional<int> advance(WorkbenchAdapter& adapter, QWidget& window)
    {
        if (!adapter.ready()) return {};
        if (!selected) {
            selected = true;
            if (!(surface ? adapter.setRangeSurface(true) : adapter.selectSource(FixtureKind::Image)))
                return 1;
            return {};
        }
        if (adapter.status().pending) return {};
        const auto snapshot = adapter.viewer()->activeSourceSnapshot();
        if (!snapshot || !snapshot->root) return {};
        if (!surface) {
            if (snapshot->root->metadata().frameIndex != (replaced ? 1U : 0U)) return {};
            for (auto* image : adapter.viewer()->findChildren<ImageViewWidget*>()) {
                if (!image->isVisibleTo(&window)) continue;
                auto* graphics = image->findChild<QGraphicsView*>();
                if (!graphics) continue;
                const auto painted = graphics->viewport()->grab().toImage();
                if (!matchesImage(painted, image->viewportState(), replaced)) continue;
                // The actual capture must not also pass the other revision.
                if (matchesImage(painted, image->viewportState(), !replaced)) return 1;
                if (replaced) {
                    qInfo("2D viewport pixels verified for both revisions; stale fixture rejected");
                    return 0;
                }
                replaced = true;
                return adapter.requestSyntheticFrame(FixtureKind::Image, 1) ? std::nullopt
                                                                          : std::optional<int>{1};
            }
            return {};
        }
        if (adapter.status().mode != GraphicsDisplayMode::Surface3D
            || snapshot->root->ranges().size() != 1)
            return 1;
        if (snapshot->root->metadata().frameIndex != (replaced ? 4U : 0U)) return {};
        for (auto* view : adapter.viewer()->findChildren<VtkViewWidget*>()) {
            if (!view->isVisibleTo(&window)) continue;
            auto* mesh = view->currentPolyData();
            if (!mesh || mesh->GetNumberOfPoints() == 0) continue;
            if (!matchesSurfaceGeometry(*mesh, replaced)) continue;
            if (synchronizeSurfaceRender) {
                // Geometry installation is not a render. Give each expected
                // revision one render after exposure before reading its FBO.
                if (!surfaceRendered) {
                    surfaceRendered = std::make_shared<bool>(false);
                    view->whenRendered([done = surfaceRendered] { *done = true; });
                    return {};
                }
                if (!*surfaceRendered) return {};
            }
            const auto frame = view->captureImage();
            auto* gl = view->findChild<QOpenGLWidget*>();
            if (!gl || !gl->isValid()) {
                qCritical("The probe window could not initialize a VTK OpenGL context");
                return 1;
            }
#ifdef Q_OS_WIN
            if (synchronizeSurfaceRender && !reportsSoftwareCoreContext(*gl)) {
                qCritical("Expected an llvmpipe OpenGL 3.2+ core context for actual VTK framebuffer readback");
                return 1;
            }
#endif
            if (!matchesSurfacePixels(frame)) return 1;
            if (replaced) {
                if (!surfacePixelsChanged(firstSurface, frame)) return 1;
                qInfo("Calibrated surface geometry and VTK framebuffer verified for both revisions");
                return 0;
            }
            QImage background(frame.size(), QImage::Format_RGB32);
            background.fill(frame.pixelColor(1, 1));
            if (matchesSurfacePixels(background) || surfacePixelsChanged(frame, frame)) return 1;
            qInfo("Blank and stale surface readbacks rejected");
            firstSurface = frame;
            replaced = true;
            surfaceRendered.reset();
            return adapter.requestSyntheticFrame(FixtureKind::Range, 4) ? std::nullopt
                                                                      : std::optional<int>{1};
        }
        return {};
    }
};

} // namespace ge::workbench::tests
