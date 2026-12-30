#pragma once

#include "../WorkbenchAdapter.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsViewer.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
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
#include <set>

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

inline bool readoutMatches(const QString& shown, const double expected)
{
    const int decimal = shown.indexOf(QLatin1Char('.'));
    const int decimals = decimal < 0 ? 0 : int(shown.size()) - decimal - 1;
    const double tolerance = 0.5 * std::pow(10.0, -decimals) + 1e-9;
    return std::abs(shown.toDouble() - expected) <= tolerance;
}

// The calibrated fixture is a 73 x 49 organized height map in micrometres:
// X [-1000, 17000], Y [2000, 26000], Z [2000, 17000] with one invalid block.
// Read the product RHI view's own submitted pick readout at three spread
// positions and compare every coordinate with the committed RangeFrame's
// precise accessors using that readout's rounding. The other fixture revision
// must not match the same sample's Z. The exact 3529 points / 6788 triangles
// are counted with the CPU range geometry builder from the committed frame,
// because RhiViewerWidget exposes only hasTriangles() and no point/cell count.
inline bool matchesSurfaceReadout(RhiViewerWidget& view, QString& text, const GraphicsFrame& current,
                                  const GraphicsFrame& other, const bool next)
{
    if (current.ranges().size() != 1 || other.ranges().size() != 1) return false;
    const auto& range = current.ranges().front().payload;
    const auto& otherRange = other.ranges().front().payload;
    if (current.metadata().frameIndex != (next ? 4U : 0U)
        || other.metadata().frameIndex != (next ? 0U : 4U))
        return false;
    {
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(
            GraphicsFrameContext::local(), GraphicsRangeHandle(current, current.ranges().front()));
        const auto triangles = mesh ? mesh.value()->triangleCount : 0U;
        const auto points = mesh ? mesh.value()->pointCount : 0U;
        if (!mesh || points != 3529U || triangles != 6788U) {
            qInfo() << "CPU range surface counts:" << points << triangles;
            return false;
        }
    }
    const auto click = [&](const double fx, const double fy) {
        const QPointF local(view.width() * fx, view.height() * fy);
        QMouseEvent release(QEvent::MouseButtonRelease, local, view.mapToGlobal(local.toPoint()),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier,
                            QPointingDevice::primaryPointingDevice());
        QApplication::sendEvent(&view, &release);
    };
    static const QRegularExpression samplePattern(QStringLiteral("Sample\\s+(\\d+)"));
    static const QRegularExpression xyPattern(
        QStringLiteral("X\\s+(-?[0-9]+(?:\\.[0-9]+)?)\\s+Y\\s+(-?[0-9]+(?:\\.[0-9]+)?)"));
    static const QRegularExpression zPattern(
        QStringLiteral("Z\\s+(-?[0-9]+(?:\\.[0-9]+)?)\\s+(\\S+)"));
    std::set<std::size_t> samples;
    // The sample under a position depends on the window size, so all three stay in the half of the
    // surface without the invalid block, where a click has no sample to report.
    for (const auto [fx, fy] : std::array<std::pair<double, double>, 3>{
             {{0.38, 0.30}, {0.50, 0.50}, {0.38, 0.70}}})
    {
        (void)click(fx, fy);
        const auto sampleMatch = samplePattern.match(text);
        const auto xyMatch = xyPattern.match(text);
        const auto zMatch = zPattern.match(text);
        if (!sampleMatch.hasMatch() || !xyMatch.hasMatch() || !zMatch.hasMatch()) {
            qInfo() << "Surface readout:" << text;
            return false;
        }
        const auto sample = static_cast<std::size_t>(sampleMatch.captured(1).toULongLong());
        if (sample >= static_cast<std::size_t>(range.width) * range.height) return false;
        const auto column = static_cast<int>(sample % static_cast<std::size_t>(range.width));
        const auto row = static_cast<int>(sample / static_cast<std::size_t>(range.width));
        const auto symbol = zMatch.captured(2);
        GraphicsLengthUnit unit = GraphicsLengthUnit::Unspecified;
        if (symbol == QString::fromUtf8("\xC2\xB5m")) unit = GraphicsLengthUnit::Micrometer;
        else if (symbol == QStringLiteral("mm")) unit = GraphicsLengthUnit::Millimeter;
        else if (symbol == QStringLiteral("nm")) unit = GraphicsLengthUnit::Nanometer;
        if (unit == GraphicsLengthUnit::Unspecified) return false;
        // Use the committed RangeFrame's calibrated accessors (in the shown
        // unit), not the renderer's coordinate helper under test.
        const GraphicsRangeHandle rangeHandle(current, current.ranges().front());
        const GraphicsRangeHandle otherHandle(other, other.ranges().front());
        const GraphicsRangeReader rangeReader(rangeHandle);
        const GraphicsRangeReader otherReader(otherHandle);
        const GraphicsRangeXY expectedXY = rangeReader.physicalXY(column, row, unit);
        const std::optional<double> expectedZ = rangeReader.value(RangeFrameChannel::Range, column, row, unit);
        const std::optional<double> otherZ = otherReader.value(RangeFrameChannel::Range, column, row, unit);
        if (!expectedXY || !expectedZ
            || !readoutMatches(xyMatch.captured(1), expectedXY.x)
            || !readoutMatches(xyMatch.captured(2), expectedXY.y)
            || !readoutMatches(zMatch.captured(1), *expectedZ))
        {
            qInfo() << "Surface readout mismatch" << (next ? "next" : "initial")
                    << text << "expected" << expectedXY.x << expectedXY.y << expectedZ.value_or(-1.0);
            return false;
        }
        if (!otherZ || std::abs(*otherZ - *expectedZ) <= 0.5 * std::pow(10.0, -3) + 1e-9
            || readoutMatches(zMatch.captured(1), *otherZ))
        {
            qInfo() << "Surface readout matches the other revision" << (next ? "next" : "initial")
                    << text << "other Z" << otherZ.value_or(-1.0);
            return false;
        }
        if (!samples.insert(sample).second) return false;
        qInfo() << "Calibrated surface readout" << (next ? "next" : "initial")
                << "row" << row << "column" << column << text;
    }
    return samples.size() == 3;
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
        const auto otherRevision = replaced ? 0U : 4U;
        const auto other = makeSyntheticFrame(FixtureKind::Range, otherRevision);
        if (!other || !matchesSurfaceReadout(*view, surfaceText, *snapshot->root, other.value(), replaced))
            return 1;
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
