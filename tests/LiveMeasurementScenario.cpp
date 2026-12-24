#include "LiveMeasurementScenario.h"

#include "engine/GraphicsViewer.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGraphicsView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>

#include <algorithm>
#include <memory>

namespace
{
bool nativeAction(QGraphicsView* view, QPointF position, const QString& text)
{
    auto selected = std::make_shared<bool>(false);
    QTimer::singleShot(0, view, [selected, text]()
    {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions())
        {
            if (action->text() != text) continue;
            menu->setActiveAction(action);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &enter);
            *selected = true;
            return;
        }
        menu->close();
    });
    const QPoint local = view->mapFromScene(position);
    QContextMenuEvent event(QContextMenuEvent::Mouse, local, view->viewport()->mapToGlobal(local));
    QApplication::sendEvent(view->viewport(), &event);
    return *selected;
}

void nativeClick(QGraphicsView* view, QPointF position)
{
    const QPoint local = view->mapFromScene(position);
    QMouseEvent press(QEvent::MouseButtonPress, local, view->viewport()->mapToGlobal(local),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, local, view->viewport()->mapToGlobal(local),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &release);
}
}

struct LiveMeasurementScenario::State
{
    GraphicsViewer* engine;
    QWidget* window;
    AnalysisPanelManager* panel;
    MultiSourceImageBackend* backend;
    QTabWidget* tabs;
    QPointer<ImageViewWidget> imageView;
    QPointer<QGraphicsView> viewport;
    bool enabled = false;
    bool seedPending = false;

    State(GraphicsViewer* value, QWidget* harness)
        : engine(value), window(harness)
        , panel(engine->findChild<AnalysisPanelManager*>())
        , backend(engine->findChild<MultiSourceImageBackend*>())
        , tabs(panel->widget()->findChild<QTabWidget*>()) {}

    void seedNativeRegions()
    {
        if (!enabled || !seedPending || !viewport || !imageView) return;
        seedPending = false;
        for (const QRect rectangle : {QRect(80, 80, 180, 140), QRect(365, 125, 175, 140)})
        {
            if (!nativeAction(viewport, rectangle.topLeft(), QStringLiteral("Rectangle"))) return;
            nativeClick(viewport, QPointF(rectangle.topLeft()) + QPointF(0.5, 0.5));
            nativeClick(viewport, QPointF(rectangle.bottomRight()) + QPointF(0.5, 0.5));
        }
        const auto regions = imageView->analysisRegionGeometry();
        if (regions.size() != 2) return;
        nativeAction(viewport, regions[0].center + QPointF(0.5, 0.5), QStringLiteral("Histogram"));
        nativeAction(viewport, regions[0].center + QPointF(0.5, 0.5), QStringLiteral("Measure"));
        nativeAction(viewport, regions[1].center + QPointF(0.5, 0.5), QStringLiteral("Histogram"));
        nativeAction(viewport, regions[1].center + QPointF(0.5, 0.5), QStringLiteral("Projection"));
        nativeAction(viewport, regions[1].center + QPointF(0.5, 0.5), QStringLiteral("Measure"));
    }

    StatisticsTableWidget* statistics() const
    {
        return panel->widget()->findChild<StatisticsTableWidget*>();
    }

    PlotViewWidget* plot(AnalysisMode mode, std::uint64_t regionId = 0) const
    {
        for (auto* candidate : panel->widget()->findChildren<PlotViewWidget*>())
        {
            const AnalysisDataset data = candidate->analysisData();
            if (data.mode == mode && (regionId == 0 || data.region.id == regionId)) return candidate;
        }
        return nullptr;
    }
};

LiveMeasurementScenario::LiveMeasurementScenario(GraphicsViewer* engine, QWidget* harness)
    : QObject(harness), m_state(std::make_unique<State>(engine, harness))
{
    auto& state = *m_state;
    connect(state.backend, &MultiSourceImageBackend::activeImagePresented, this, [this]()
    {
        auto& current = *m_state;
        if (!current.imageView)
        {
            for (auto* view : current.engine->findChildren<ImageViewWidget*>())
            {
                if (!view->isVisible()) continue;
                current.imageView = view;
                current.viewport = view->findChild<QGraphicsView*>();
                break;
            }
        }
        current.seedNativeRegions();
    });
}

LiveMeasurementScenario::~LiveMeasurementScenario() = default;

void LiveMeasurementScenario::setEnabled(const bool enabled, const bool seed)
{
    m_state->enabled = enabled;
    m_state->seedPending = enabled && seed;
}

void LiveMeasurementScenario::runSmoke(const QString& captureDirectory)
{
    QTimer::singleShot(1400, this, [this, captureDirectory]()
    {
        auto& state = *m_state;
        QDir directory(captureDirectory);
        auto* table = state.statistics();
        auto* tableWidget = table ? table->findChild<QTableWidget*>() : nullptr;
        auto* graph = state.plot(AnalysisMode::Histogram);
        auto* projection = state.plot(AnalysisMode::ProjectionProfile);
        bool passed = QDir().mkpath(directory.absolutePath()) && state.imageView
            && state.imageView->analysisRegionGeometry().size() == 2 && state.tabs->count() == 4
            && table && tableWidget && tableWidget->rowCount() == 2 && graph && projection;
        if (!passed)
        {
            qCritical("Native live harness measurement seeding failed.");
            QApplication::exit(1);
            return;
        }

        state.tabs->setCurrentWidget(table);
        auto* liveRow = tableWidget->cellWidget(1, 0)
            ? tableWidget->cellWidget(1, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle"))
            : nullptr;
        auto* graphToggle = graph->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
        passed = passed && liveRow && graphToggle && !table->liveModeState(0) && !table->liveModeState(1);
        if (!passed) { QApplication::exit(1); return; }
        liveRow->click();
        graphToggle->click();
        const QVector<double> graphInitial = graph->analysisData().series.front().y;
        const auto regions = state.imageView->analysisRegionGeometry();
        state.tabs->setCurrentWidget(graph);
        QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        passed = state.window->grab().save(directory.filePath(QStringLiteral("01-live-graph.png"))) && passed;
        state.tabs->setCurrentWidget(table);
        QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        passed = state.window->grab().save(directory.filePath(QStringLiteral("02-live-measure.png"))) && passed;

        QTimer::singleShot(400, this, [this, captureDirectory, table, tableWidget, graph, projection,
                                      liveRow, graphToggle, graphInitial, regions, passed]() mutable
        {
            auto& current = *m_state;
            QDir directory(captureDirectory);
            passed = passed && table->liveModeState(0) == false && table->liveModeState(1)
                && graph->analysisData().series.front().y != graphInitial && current.tabs->count() == 4;
            const QVector<double> frozenGraph = graph->analysisData().series.front().y;
            graphToggle->click();
            QTimer::singleShot(300, this, [this, captureDirectory, table, tableWidget, graph, projection,
                                          frozenGraph, regions, passed]() mutable
            {
                auto& current = *m_state;
                QDir directory(captureDirectory);
                passed = passed && !graph->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"))->isChecked()
                    && graph->analysisData().series.front().y == frozenGraph;
                graph->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"))->click();
                projection->findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"))->click();
                current.imageView->setActiveAnalysisRegion(regions[1].id);
                QKeyEvent rotate(QEvent::KeyPress, Qt::Key_BracketRight, Qt::NoModifier);
                QApplication::sendEvent(current.viewport, &rotate);
                QTimer::singleShot(250, this, [this, captureDirectory, table, tableWidget, graph, projection, passed]() mutable
                {
                    auto& state = *m_state;
                    QDir directory(captureDirectory);
                    passed = passed && projection->analysisData().region.angle == 45.0 && state.tabs->count() == 4;
                    table->removeEntryAt(0);
                    passed = passed && tableWidget->rowCount() == 1 && table->liveModeState(0);
                    state.tabs->setCurrentWidget(table);
                    QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
                    passed = state.window->grab().save(directory.filePath(QStringLiteral("03-live-measure-after-delete.png"))) && passed;
                    QFile report(directory.filePath(QStringLiteral("smoke.json")));
                    if (report.open(QIODevice::WriteOnly))
                        report.write(QJsonDocument(QJsonObject{{"passed", passed},
                            {"platform", QGuiApplication::platformName()},
                            {"nativeRois", state.imageView->analysisRegionGeometry().size()},
                            {"nativeAnalysisTabs", state.tabs->count()}, {"seededMeasureRows", 2},
                            {"nativeMeasureRows", tableWidget->rowCount()},
                            {"frame", static_cast<qint64>(state.engine->activeSourceSnapshot() ? state.engine->activeSourceSnapshot()->root->metadata().frameIndex.value_or(0U) : 0U)}}).toJson());
                    else passed = false;
                    QApplication::exit(passed ? 0 : 1);
                });
            });
        });
    });
}
