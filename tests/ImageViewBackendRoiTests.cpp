#include "engine/backends/ImageViewBackend.h"
#include "graphics/image/ImageViewWidget.h"

#include <QGraphicsView>
#include <QImage>
#include <QSignalSpy>
#include <QtTest/QtTest>

#include <cstdint>
#include <memory>

namespace
{
GraphicsImage makeBayerImage(const int width, const int height)
{
    const std::size_t size = static_cast<std::size_t>(width)
        * static_cast<std::size_t>(height);
    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[size](),
        std::default_delete<std::uint8_t[]>());
    image.size = size;
    image.width = width;
    image.height = height;
    image.stride = width;
    image.pixelFormat = GraphicsImagePixelFormat::BayerRG8;
    return image;
}

QImage makeTile(const QSize size)
{
    QImage image(size, QImage::Format_RGB888);
    image.fill(Qt::black);
    return image;
}
}

class ImageViewBackendRoiTests final : public QObject
{
    Q_OBJECT

private slots:
    void supportedColorViewReactivatesNativeTiles()
    {
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);

        const GraphicsImage source = makeBayerImage(640, 480);
        backend.setImage(source);
        const QRect fullSource(QPoint(), QSize(source.width, source.height));
        const QImage tile = makeTile(fullSource.size());
        QVERIFY(backend.widget()->setTileImage(tile, fullSource));

        backend.setColorView({ColorLayerModel::RGB, 0x01U});
        QVERIFY(!backend.widget()->setTileImage(tile, fullSource));

        backend.setColorView({ColorLayerModel::Source, 0U});
        QVERIFY(backend.widget()->setTileImage(tile, fullSource));
    }

    void sourceGeometryChangeResetsTiledSceneBounds()
    {
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);

        backend.setImage(makeBayerImage(640, 480));
        const QSize nextSize(100, 80);
        backend.setImage(makeBayerImage(nextSize.width(), nextSize.height()));

        const QRect visible = backend.widget()->visibleLogicalRect();
        QVERIFY(visible.isValid());
        QVERIFY(visible.width() <= nextSize.width());
        QVERIFY(visible.height() <= nextSize.height());
    }

    void nativeTileStateTracksDisplayedTile()
    {
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);

        QSignalSpy stateSpy(&backend, &ImageViewBackend::nativeTileDisplayedChanged);
        backend.setImage(makeBayerImage(640, 480));

        QTRY_VERIFY(backend.nativeTileDisplayed());
        QVERIFY(!stateSpy.isEmpty());
        QCOMPARE(stateSpy.last().at(0).toBool(), true);

        backend.widget()->setFitMode(true);
        QTRY_VERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(stateSpy.last().at(0).toBool(), false);
    }

    void movingOverlaysKeepAntialiasingDirtyPadding()
    {
        ImageViewBackend backend;
        const auto* view = backend.widget()->findChild<QGraphicsView*>();

        QVERIFY(view != nullptr);
        QVERIFY(!view->optimizationFlags().testFlag(QGraphicsView::DontAdjustForAntialiasing));
        QCOMPARE(view->viewportUpdateMode(), QGraphicsView::MinimalViewportUpdate);
    }
};

QTEST_MAIN(ImageViewBackendRoiTests)

#include "ImageViewBackendRoiTests.moc"
