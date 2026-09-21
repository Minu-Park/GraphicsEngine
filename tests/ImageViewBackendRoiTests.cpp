#include "engine/backends/ImageViewBackend.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/GraphicsEngine.h"
#include "engine/GraphicsImage.h"
#include "graphics/image/LineProfileOverlayController.h"
#include "graphics/image/ImageViewWidget.h"

#include <QApplication>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTimer>
#include <QtTest/QtTest>

#include <cstdint>
#include <memory>
#include <optional>

namespace
{
GraphicsImage makeNativeImage(
    const GraphicsImagePixelFormat format,
    const int width,
    const int height)
{
    const int stride = GraphicsImageValidation::minimumRowBytes(format, width);
    const std::size_t size = static_cast<std::size_t>(stride)
        * static_cast<std::size_t>(height);
    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[size](),
        std::default_delete<std::uint8_t[]>());
    image.size = size;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = format;
    return image;
}

GraphicsImage makeBayerImage(const int width, const int height)
{
    return makeNativeImage(GraphicsImagePixelFormat::BayerRG8, width, height);
}

void prepareManualZoomView(ImageViewBackend& backend)
{
    backend.resize(160, 120);
    backend.show();
    backend.widget()->setFitMode(false);
    backend.widget()->setZoomFactor(1.0);
}

QImage makeTile(const QSize size)
{
    QImage image(size, QImage::Format_RGB888);
    image.fill(Qt::black);
    return image;
}

bool selectContextAction(LineProfileOverlayController& controller,
                         QGraphicsView& view,
                         const QString& text)
{
    bool selected = false;
    QTimer::singleShot(0,
                       [&]
                       {
                           auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                           if (menu == nullptr)
                           {
                               return;
                           }
                           for (QAction* const action : menu->actions())
                           {
                               if (action->text() == text)
                               {
                                   menu->setActiveAction(action);
                                   QTest::keyClick(menu, Qt::Key_Return);
                                   selected = true;
                                   return;
                               }
                           }
                       });
    controller.showContextMenu(QPointF(1.0, 1.0), view.mapToGlobal(QPoint(10, 10)));
    return selected;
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

    void nativeTileCropsHighResolutionBayerInsteadOfFullFrame()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        const GraphicsImage source = makeBayerImage(800, 600);
        backend.setImage(source);

        QTRY_VERIFY(backend.nativeTileDisplayed());
        const QRect tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < source.width);
        QVERIFY(tile.height() < source.height);
        QCOMPARE(tile.left() % 2, 0);
        QCOMPARE(tile.top() % 2, 0);
        QVERIFY(tile.intersects(backend.widget()->visibleLogicalRect()));
        QVERIFY(backend.widget()->image().width() < source.width);
        QVERIFY(backend.widget()->image().height() < source.height);
    }

    void nativeTileCropsYcbcrAndPackedRgbColorConversion()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        backend.setImage(makeNativeImage(GraphicsImagePixelFormat::YCbCr422_8, 800, 600));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        QRect tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < 800);
        QVERIFY(tile.height() < 600);
        QCOMPARE(tile.left() % 2, 0);
        QCOMPARE(tile.width() % 2, 0);

        backend.setImage(makeNativeImage(GraphicsImagePixelFormat::RGB10Packed, 800, 600));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < 800);
        QVERIFY(tile.height() < 600);
        QCOMPARE(tile.left() % 4, 0);
    }

    void directRgb24KeepsFullFramePathWithoutNativeTiles()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        backend.setImage(makeNativeImage(GraphicsImagePixelFormat::RGB24, 800, 600));
        QTest::qWait(80);
        QVERIFY(!backend.nativeTileDisplayed());
        QVERIFY(backend.displayedNativeTileRect().isNull());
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

    void analysisRequestCapturesActiveColorView()
    {
        ImageViewBackend backend;
        QImage image(QSize(2, 1), QImage::Format_RGB888);
        image.fill(Qt::black);
        backend.setImage(image);
        const ImageColorView greenView{ColorLayerModel::RGB, 0x02U};
        backend.setColorView(greenView);

        std::optional<AnalysisRequest> captured;
        connect(&backend,
                &ImageViewBackend::analysisRequestCreated,
                this,
                [&captured](const AnalysisRequest& request)
                {
                    captured = request;
                });

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        backend.widget()->analysisRequestCreated(request);

        QVERIFY(captured.has_value());
        QCOMPARE(captured->colorView.model, greenView.model);
        QCOMPARE(captured->colorView.mask, greenView.mask);
    }

    void analysisRequestCapturesRangeField()
    {
        ImageViewBackend backend;
        RangeFrame frame;
        frame.width = 2;
        frame.height = 1;
        frame.zValues = {1.0F, 2.0F};
        frame.confidence = {0.25F, 0.75F};
        backend.setRangeFrame(frame, RangeFrameChannel::Confidence);

        std::optional<AnalysisRequest> captured;
        connect(&backend,
                &ImageViewBackend::analysisRequestCreated,
                this,
                [&captured](const AnalysisRequest& request)
                {
                    captured = request;
                });

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        backend.widget()->analysisRequestCreated(request);

        QVERIFY(captured.has_value());
        QVERIFY(!captured->sourceKind.has_value());
        QCOMPARE(captured->rangeChannel,
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Confidence));
    }

    void analysisSourceRetainsNativePayload()
    {
        ImageViewBackend backend;
        const GraphicsImage source = makeBayerImage(4, 3);
        backend.setImage(source);

        const std::optional<GraphicsImage> captured = backend.analysisSourceNativeImage();
        QVERIFY(captured.has_value());
        QCOMPARE(captured->width, source.width);
        QCOMPARE(captured->height, source.height);
        QCOMPARE(captured->stride, source.stride);
        QCOMPARE(captured->pixelFormat, source.pixelFormat);
    }

    void creatingRoiDoesNotRunAnalysis()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        int analysisRequests = 0;
        controller.setAnalysisRequestCallback([&analysisRequests](AnalysisRequest)
        {
            ++analysisRequests;
        });

        bool lineActionSelected = false;
        QTimer::singleShot(0,
                           [&]
                           {
                               auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                               if (menu == nullptr)
                               {
                                   return;
                               }
                               for (QAction* const action : menu->actions())
                               {
                                   if (action->text() == QStringLiteral("Line"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       lineActionSelected = true;
                                       return;
                                   }
                               }
                           });
        controller.showContextMenu(QPointF(1.0, 1.0), view.mapToGlobal(QPoint(10, 10)));
        QVERIFY(lineActionSelected);

        controller.handleSceneClick(QPointF(2.0, 2.0), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.0, 12.0), Qt::LeftButton);

        QCOMPARE(analysisRequests, 0);
    }

    void overlaysUsePixelGeometryAndLineBodyDragStaysScreenSized()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        view.setTransform(QTransform::fromScale(64.0, 64.0));
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        std::optional<AnalysisRequest> request;
        controller.setAnalysisRequestCallback([&request](AnalysisRequest value)
        {
            request = std::move(value);
        });

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Line")));
        controller.handleSceneClick(QPointF(2.2, 2.2), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.2, 2.2), Qt::LeftButton);

        QGraphicsLineItem* lineItem = nullptr;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const line = qgraphicsitem_cast<QGraphicsLineItem*>(item);
                line != nullptr && line->isVisible() && qFuzzyCompare(line->zValue(), 11.0))
            {
                lineItem = line;
                break;
            }
        }
        QVERIFY(lineItem != nullptr);
        QCOMPARE(lineItem->line(), QLineF(2.5, 2.5, 12.5, 2.5));

        controller.handleSceneClick(QPointF(7.5, 2.5), Qt::LeftButton);
        controller.updatePreview(QPointF(8.5, 3.5));
        controller.handleSceneRelease(Qt::LeftButton);
        controller.handleSceneDoubleClick(QPointF(8.5, 3.5), Qt::LeftButton);
        QVERIFY(request.has_value());
        QCOMPARE(request->region.line, QLine(3, 3, 13, 3));

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Rectangle")));
        controller.handleSceneClick(QPointF(4.2, 5.2), Qt::LeftButton);
        controller.updatePreview(QPointF(8.2, 9.2));

        QRectF previewRect;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                previewRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(previewRect, QRectF(4.0, 5.0, 5.0, 5.0));

        controller.handleSceneClick(QPointF(8.2, 9.2), Qt::LeftButton);
        QRectF finalRect;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                finalRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(finalRect, previewRect);

        controller.handleSceneClick(QPointF(9.0, 10.0), Qt::LeftButton);
        controller.updatePreview(QPointF(12.2, 13.2));
        controller.handleSceneRelease(Qt::LeftButton);
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                finalRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(finalRect, QRectF(4.0, 5.0, 9.0, 9.0));
    }

    void clearResultsIsSeparateFromClearRois()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        int analysisRequests = 0;
        controller.setAnalysisRequestCallback([&analysisRequests](AnalysisRequest)
        {
            ++analysisRequests;
        });
        int clearResultsRequests = 0;
        controller.setClearResultsCallback([&clearResultsRequests]
        {
            ++clearResultsRequests;
        });
        controller.setAnalysisAvailabilityCallback([] { return true; });

        bool lineActionSelected = false;
        QTimer::singleShot(0,
                           [&]
                           {
                               auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                               if (menu == nullptr)
                               {
                                   return;
                               }
                               for (QAction* const action : menu->actions())
                               {
                                   if (action->text() == QStringLiteral("Line"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       lineActionSelected = true;
                                       return;
                                   }
                               }
                           });
        controller.showContextMenu(QPointF(1.0, 1.0), view.mapToGlobal(QPoint(10, 10)));
        QVERIFY(lineActionSelected);

        controller.handleSceneClick(QPointF(2.0, 2.0), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.0, 12.0), Qt::LeftButton);
        QCOMPARE(analysisRequests, 0);

        bool clearRoisSelected = false;
        QTimer::singleShot(0,
                           [&]
                           {
                               auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                               if (menu == nullptr)
                               {
                                   return;
                               }
                               for (QAction* const action : menu->actions())
                               {
                                   if (action->text() == QStringLiteral("Clear ROIs"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       clearRoisSelected = true;
                                       return;
                                   }
                               }
                           });
        controller.showContextMenu(QPointF(7.0, 7.0), view.mapToGlobal(QPoint(10, 10)));
        QVERIFY(clearRoisSelected);
        QCOMPARE(clearResultsRequests, 0);

        bool clearResultsSelected = false;
        QTimer::singleShot(0,
                           [&]
                           {
                               auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                               if (menu == nullptr)
                               {
                                   return;
                               }
                               for (QAction* const action : menu->actions())
                               {
                                   if (action->text() == QStringLiteral("Clear Results"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       clearResultsSelected = true;
                                       return;
                                   }
                               }
                           });
        controller.showContextMenu(QPointF(1.0, 1.0), view.mapToGlobal(QPoint(10, 10)));
        QVERIFY(clearResultsSelected);
        QCOMPARE(clearResultsRequests, 1);
    }

    void statusSummaryPropertyMarksNativeTilePath()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        auto* summary = chrome.statusBar()->findChild<QLabel*>(
            QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QVERIFY(summary->property("performancePath").toString().isEmpty());

        chrome.setNativeTileDisplayed(true);
        QCOMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("native-tile"));

        chrome.setNativeTileDisplayed(false);
        QVERIFY(summary->property("performancePath").toString().isEmpty());
    }

    void graphicsEngineStatusSummaryTracksNativeTilePath()
    {
        GraphicsEngine engine;
        engine.resize(240, 180);
        engine.show();

        GraphicsFrame frame;
        frame.setImage(makeBayerImage(800, 600));
        engine.setFrame(std::move(frame));
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        auto* view = engine.findChild<ImageViewWidget*>();
        QVERIFY(view != nullptr);
        view->setFitMode(false);
        view->setZoomFactor(1.0);

        auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("native-tile"));

        view->setFitMode(true);
        QTRY_VERIFY(summary->property("performancePath").toString().isEmpty());
    }
};

QTEST_MAIN(ImageViewBackendRoiTests)

#include "ImageViewBackendRoiTests.moc"
