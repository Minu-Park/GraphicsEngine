#include "QtTestHangLimit.h"
#include "graphics/image/ImageOverlayScrollBarController.h"

#include <QCoreApplication>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QScrollBar>
#include <QWidget>
#include <QtTest/QtTest>

namespace
{
// Overlay contract geometry: 12 px thick bars inset 4 px from the viewport
// edges, with the corner reserved only for an axis that is actually needed.
constexpr int kThickness = 12;
constexpr int kInset = 4;
constexpr int kCornerReserve = kThickness + kInset;

QRect expectedHorizontalGeometry(const QSize& viewportSize, bool verticalNeeded)
{
    const int reserve = verticalNeeded ? kCornerReserve : 0;
    return QRect(kInset,
                 viewportSize.height() - kThickness - kInset,
                 qMax(0, viewportSize.width() - 2 * kInset - reserve),
                 kThickness);
}

QRect expectedVerticalGeometry(const QSize& viewportSize, bool horizontalNeeded)
{
    const int reserve = horizontalNeeded ? kCornerReserve : 0;
    return QRect(viewportSize.width() - kThickness - kInset,
                 kInset,
                 kThickness,
                 qMax(0, viewportSize.height() - 2 * kInset - reserve));
}

QScrollBar* overlayBar(const QGraphicsView& view, Qt::Orientation orientation)
{
    for (QScrollBar* const bar : view.viewport()->findChildren<QScrollBar*>())
    {
        if (bar->orientation() == orientation)
        {
            return bar;
        }
    }
    return nullptr;
}

struct Fixture
{
    QWidget parent;
    QGraphicsScene scene;
    QGraphicsView view;
    ImageOverlayScrollBarController controller;

    explicit Fixture(const QRectF& sceneRect)
        : view(&parent)
        , controller(&view)
    {
        scene.setSceneRect(sceneRect);
        scene.addRect(sceneRect, QPen(Qt::black));
        view.setScene(&scene);
        parent.resize(640, 480);
        view.setGeometry(0, 0, 640, 480);
        parent.show();
        QCoreApplication::processEvents();
    }

    QScrollBar* horizontalBar() const { return overlayBar(view, Qt::Horizontal); }
    QScrollBar* verticalBar() const { return overlayBar(view, Qt::Vertical); }
};
} // namespace

class ImageOverlayScrollBarControllerTests final : public QObject
{
    Q_OBJECT

private slots:
    // Regression (#838 item 3): while an ancestor is hidden (the MDI maximize
    // transition), isVisible() reports false for the overlay bars, so a
    // resize-driven sync() used to skip geometry updates and the bars kept
    // their stale pre-resize rects once the ancestor was shown again.
    void geometryUpdatesWhileAncestorHidden()
    {
        Fixture fixture(QRectF(0, 0, 2000, 1600));
        QVERIFY(fixture.view.horizontalScrollBar()->maximum()
                > fixture.view.horizontalScrollBar()->minimum());
        QVERIFY(fixture.view.verticalScrollBar()->maximum()
                > fixture.view.verticalScrollBar()->minimum());
        QVERIFY(fixture.horizontalBar() != nullptr);
        QVERIFY(fixture.verticalBar() != nullptr);

        fixture.controller.reveal();
        QTRY_VERIFY(fixture.horizontalBar()->isVisible());
        QTRY_VERIFY(fixture.verticalBar()->isVisible());
        const QSize initialViewport = fixture.view.viewport()->size();
        QCOMPARE(fixture.horizontalBar()->geometry(),
                 expectedHorizontalGeometry(initialViewport, true));
        QCOMPARE(fixture.verticalBar()->geometry(),
                 expectedVerticalGeometry(initialViewport, true));

        fixture.parent.hide();
        QVERIFY(!fixture.horizontalBar()->isVisible());
        QVERIFY(!fixture.verticalBar()->isVisible());

        fixture.parent.resize(360, 260);
        fixture.view.setGeometry(0, 0, 360, 260);
        fixture.controller.sync();

        fixture.parent.show();
        QCoreApplication::processEvents();
        const QSize resizedViewport = fixture.view.viewport()->size();
        QVERIFY(resizedViewport.width() < initialViewport.width());
        QVERIFY(resizedViewport.height() < initialViewport.height());
        QCOMPARE(fixture.horizontalBar()->geometry(),
                 expectedHorizontalGeometry(resizedViewport, true));
        QCOMPARE(fixture.verticalBar()->geometry(),
                 expectedVerticalGeometry(resizedViewport, true));
    }

    // Only the horizontal axis overflows: the horizontal bar must not reserve
    // the corner for the (hidden) vertical bar, across the same
    // ancestor-hidden resize.
    void geometryReservesCornerOnlyForNeededAxis()
    {
        Fixture fixture(QRectF(0, 0, 2000, 200));
        QVERIFY(fixture.view.horizontalScrollBar()->maximum()
                > fixture.view.horizontalScrollBar()->minimum());
        QVERIFY(fixture.view.verticalScrollBar()->maximum()
                <= fixture.view.verticalScrollBar()->minimum());

        fixture.controller.reveal();
        QTRY_VERIFY(fixture.horizontalBar()->isVisible());
        QVERIFY(fixture.verticalBar()->isHidden());

        fixture.parent.hide();
        fixture.parent.resize(360, 260);
        fixture.view.setGeometry(0, 0, 360, 260);
        fixture.controller.sync();

        fixture.parent.show();
        QCoreApplication::processEvents();
        const QSize resizedViewport = fixture.view.viewport()->size();
        QCOMPARE(fixture.horizontalBar()->geometry(),
                 expectedHorizontalGeometry(resizedViewport, false));
        QVERIFY(fixture.verticalBar()->isHidden());
    }

    // Content that fits needs no bar on either axis.
    void notNeededBarStaysHidden()
    {
        Fixture fixture(QRectF(0, 0, 200, 150));
        fixture.controller.reveal();
        QCoreApplication::processEvents();
        QVERIFY(fixture.horizontalBar() != nullptr);
        QVERIFY(fixture.verticalBar() != nullptr);
        QVERIFY(fixture.horizontalBar()->isHidden());
        QVERIFY(fixture.verticalBar()->isHidden());

        fixture.controller.sync();
        QVERIFY(fixture.horizontalBar()->isHidden());
        QVERIFY(fixture.verticalBar()->isHidden());
    }
};

QTEST_MAIN(ImageOverlayScrollBarControllerTests)

#include "ImageOverlayScrollBarControllerTests.moc"
