#pragma once

#include "../WorkbenchAdapter.h"
#include "engine/GraphicsViewer.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/rhi/RhiViewerWidget.h"

#include <QApplication>
#include <QDebug>
#include <QGraphicsView>
#include <QImage>
#include <QMouseEvent>
#include <QRhiWidget>
#include <QWindow>
#include <QRegularExpression>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>

namespace ge::workbench::tests {

using ge::rhi::RhiViewerWidget;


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

inline bool expectedRhiApi(const QRhiWidget::Api api)
{
#if defined(Q_OS_MACOS)
    return api == QRhiWidget::Api::Metal;
#elif defined(Q_OS_WIN)
    return api == QRhiWidget::Api::Direct3D11;
#else
    return api == QRhiWidget::Api::Vulkan;
#endif
}

// The calibrated fixture is a 73 x 49 organized height map in micrometres:
// X [-1000, 17000], Y [2000, 26000], Z [2000, 17000] with one invalid block.
// Read the product RHI view's own submitted pick readout rather than trusting
// a visibility flag or a private render payload.
inline bool matchesSurfaceReadout(RhiViewerWidget& view, const QString& text, const bool next)
{
    const QPointF local(view.width() / 2.0, view.height() / 2.0);
    QMouseEvent release(QEvent::MouseButtonRelease, local, view.mapToGlobal(local.toPoint()),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier,
                        QPointingDevice::primaryPointingDevice());
    QApplication::sendEvent(&view, &release);
    static const QRegularExpression xy(QStringLiteral("X\\s+(-?[0-9]+(?:\\.[0-9]+)?)\\s+Y\\s+(-?[0-9]+(?:\\.[0-9]+)?)"));
    static const QRegularExpression z(QStringLiteral("Z\\s+(-?[0-9]+(?:\\.[0-9]+)?)\\s+\\x{00B5}m"));
    const auto m = xy.match(text);
    const auto n = z.match(text);
    if (!text.contains(QStringLiteral("Sample ")) || !m.hasMatch() || !n.hasMatch()) {
        qInfo() << "Surface readout:" << text;
        return false;
    }
    const double x = m.captured(1).toDouble(), y = m.captured(2).toDouble(), depth = n.captured(1).toDouble();
    qInfo() << "Calibrated surface readout" << (next ? "next" : "initial") << text;
    return x >= -1500.0 && x <= 18000.0 && y >= 1500.0 && y <= 27000.0
        && depth >= 1000.0 && depth <= 19000.0;
}

struct PixelProbe
{
    bool surface = false;
    bool selected = false;
    bool replaced = false;
    QImage firstSurface;
    qulonglong firstSubmitted = 0;
    QString surfaceText;
    RhiViewerWidget* connectedView = nullptr;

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
        // The RHI widget submits only to an exposed real window.
        if (!window.windowHandle() || !window.windowHandle()->isExposed()) return {};
        auto* view = adapter.viewer()->findChild<RhiViewerWidget*>();
        if (!view || !view->isVisibleTo(&window)) return {};
        if (connectedView != view) {
            connectedView = view;
            QObject::connect(view, &RhiViewerWidget::hoverInfoChanged, view,
                             [this](const QString& value) { surfaceText = value; });
        }
        if (!expectedRhiApi(view->api())) {
            qCritical("The surface probe is not on the platform RHI API");
            return 1;
        }
        const qulonglong submitted = view->property("submittedInspectionRevision").toULongLong();
        if (submitted == 0) return {};
        if (!view->hasTriangles()) {
            qCritical("The RHI surface view has no installed triangle geometry");
            return 1;
        }
        if (replaced && submitted <= firstSubmitted) return {};
        const auto frame = view->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
        if (frame.isNull()) {
            qCritical("The RHI surface view returned no framebuffer");
            return 1;
        }
        if (!matchesSurfacePixels(frame)) return 1;
        if (!matchesSurfaceReadout(*view, surfaceText, replaced)) return 1;
        if (replaced) {
            if (!surfacePixelsChanged(firstSurface, frame)) return 1;
            qInfo("Calibrated surface geometry and RHI framebuffer verified for both revisions");
            return 0;
        }
        QImage background(frame.size(), QImage::Format_RGB32);
        background.fill(frame.pixelColor(1, 1));
        if (matchesSurfacePixels(background) || surfacePixelsChanged(frame, frame)) return 1;
        qInfo("Blank and stale surface readbacks rejected");
        firstSurface = frame;
        firstSubmitted = submitted;
        replaced = true;
        return adapter.requestSyntheticFrame(FixtureKind::Range, 4) ? std::nullopt
                                                                  : std::optional<int>{1};
    }
};

} // namespace ge::workbench::tests
