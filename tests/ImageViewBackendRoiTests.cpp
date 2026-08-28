#include "engine/backends/ImageViewBackend.h"
#include "graphics/image/LineProfileOverlayController.h"
#include "graphics/image/ImageViewWidget.h"

#include <QApplication>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QImage>
#include <QMenu>
#include <QSignalSpy>
#include <QTimer>
#include <QtTest/QtTest>

#include <cstdint>
#include <memory>
#include <optional>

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

    void analysisRequestCapturesRangeFieldAndPayloadKind()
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
        QCOMPARE(captured->sourceKind,
                 std::optional<AnalysisSourceKind>(AnalysisSourceKind::RangeFrame));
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
};

QTEST_MAIN(ImageViewBackendRoiTests)

#include "ImageViewBackendRoiTests.moc"
