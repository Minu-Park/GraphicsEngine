#include "engine/analysis/AnalysisPanelManager.h"
#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QAction>
#include <QAbstractItemView>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QHeaderView>
#include <QMenu>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QWidget>
#include <QtTest/QtTest>

class AnalysisPanelManagerTests final : public QObject
{
    Q_OBJECT

private slots:
    void statisticsLifecycle()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData line;
        line.mode = AnalysisMode::LineProfile;
        line.title = QStringLiteral("Line Profile");
        line.region.id = 1;
        line.region.shape = AnalysisRegionShape::Line;
        line.region.sourceId = QStringLiteral("camera");
        line.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});

        AnalysisData histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.title = QStringLiteral("Histogram");
        histogram.region.id = 2;
        histogram.region.shape = AnalysisRegionShape::Rectangle;
        histogram.region.sourceId = QStringLiteral("camera");
        histogram.statistics.push_back({QStringLiteral("Gray"), 4, 2.0, 5.0, 3.0, 1.0});

        manager.show(line);
        manager.show(histogram);

        QVERIFY(manager.widget()->findChild<StatisticsTableWidget*>() == nullptr);

        AnalysisData statisticsData = line;
        statisticsData.mode = AnalysisMode::Statistics;
        statisticsData.title = QStringLiteral("Statistics");
        manager.show(statisticsData);

        AnalysisData secondStatisticsData = histogram;
        secondStatisticsData.mode = AnalysisMode::Statistics;
        secondStatisticsData.title = QStringLiteral("Statistics");
        manager.show(secondStatisticsData);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        QCOMPARE(manager.widget()->findChildren<StatisticsTableWidget*>().size(), 1);

        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera / L1"));
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("Statistics"));
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("camera / R2"));
        QCOMPARE(table->item(1, 1)->text(), QStringLiteral("Statistics"));
        QCOMPARE(table->horizontalHeaderItem(8)->text(), QStringLiteral("Time"));
        QVERIFY(QDateTime::fromString(
                    table->item(0, 8)->text(), QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
                    .isValid());

        statisticsData.statistics[0].mean = 9.0;
        manager.show(statisticsData);
        QCOMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(2, 0)->text(), QStringLiteral("camera / L1"));
        QCOMPARE(table->item(2, 6)->text(), QStringLiteral("9"));

        manager.closeRegion({QStringLiteral("camera"), 1});
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera / R2"));

        manager.closeAll();
        QVERIFY(manager.widget()->findChild<StatisticsTableWidget*>() == nullptr);
        QVERIFY(!manager.hasAnalysis());
    }

    void equalRegionIdsKeepIndependentPlotTabs()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData left;
        left.mode = AnalysisMode::LineProfile;
        left.title = QStringLiteral("Line Profile");
        left.region.id = 7;
        left.region.shape = AnalysisRegionShape::Line;
        left.region.sourceId = QStringLiteral("camera-left");
        left.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default, {0.0, 1.0}, {1.0, 2.0}});

        AnalysisData right = left;
        right.region.sourceId = QStringLiteral("camera-right");
        right.series[0].y = {3.0, 4.0};

        manager.show(left);
        manager.show(right);

        auto* const tabs = manager.widget()->findChild<QTabWidget*>(QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 2);

        manager.closeRegion(left.region.key());
        QCOMPARE(tabs->count(), 1);
        auto* const remaining = qobject_cast<PlotViewWidget*>(tabs->widget(0));
        QVERIFY(remaining != nullptr);
        QCOMPARE(remaining->analysisRegionKey().sourceId, QStringLiteral("camera-right"));
        QCOMPARE(remaining->analysisRegionKey().regionId, std::uint64_t{7});

        manager.closeRegion(right.region.key());
        QCOMPARE(tabs->count(), 0);
        QVERIFY(!manager.hasAnalysis());
    }

    void repeatedRegionProfilesCreateIndependentTabs()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.title = QStringLiteral("Histogram");
        histogram.region.id = 1;
        histogram.region.shape = AnalysisRegionShape::Rectangle;
        histogram.region.sourceId = QStringLiteral("camera");
        histogram.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default,
                                    {0.0, 1.0}, {2.0, 4.0}});

        manager.show(histogram);
        AnalysisData second = histogram;
        second.series[0].y = {5.0, 7.0};
        manager.show(second);
        AnalysisData third = second;
        third.series[0].y = {8.0, 10.0};
        manager.show(third);

        auto* const tabs = manager.widget()->findChild<QTabWidget*>(QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(tabs->tabText(0), QStringLiteral("Histogram (R1)"));
        QCOMPARE(tabs->tabText(1), QStringLiteral("Histogram (R1) - 2"));
        QCOMPARE(tabs->tabText(2), QStringLiteral("Histogram (R1) - 3"));
        QVERIFY(tabs->widget(0) != tabs->widget(1));
        QVERIFY(tabs->widget(1) != tabs->widget(2));

        manager.closeRegion(histogram.region.key());
        QCOMPARE(tabs->count(), 0);
        QVERIFY(!manager.hasAnalysis());
    }

    void equalRegionIdsKeepIndependentStatisticsEntries()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData left;
        left.mode = AnalysisMode::Statistics;
        left.title = QStringLiteral("Statistics");
        left.region.id = 7;
        left.region.shape = AnalysisRegionShape::Rectangle;
        left.region.sourceId = QStringLiteral("camera-left");
        left.statistics.push_back({QStringLiteral("Gray"), 4, 1.0, 4.0, 2.0, 1.0});

        AnalysisData right = left;
        right.region.sourceId = QStringLiteral("camera-right");
        right.statistics[0].mean = 3.0;

        manager.show(left);
        manager.show(right);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera-left / R7"));
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("camera-right / R7"));

        left.statistics[0].mean = 9.0;
        manager.show(left);
        QCOMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("2"));
        QCOMPARE(table->item(1, 6)->text(), QStringLiteral("3"));
        QCOMPARE(table->item(2, 6)->text(), QStringLiteral("9"));

        manager.closeRegion(left.region.key());
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera-right / R7"));
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("3"));
    }

    void defaultSourceAliasesAccumulateRectangleStatistics()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData first;
        first.mode = AnalysisMode::Statistics;
        first.title = QStringLiteral("Statistics");
        first.region.id = 1;
        first.region.shape = AnalysisRegionShape::Rectangle;
        first.statistics.push_back({QStringLiteral("Gray"), 4, 1.0, 8.0, 3.0, 2.0});
        manager.show(first);

        AnalysisData repeated = first;
        repeated.region.sourceId = QStringLiteral("__default__");
        repeated.statistics[0].mean = 6.0;
        manager.show(repeated);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("R1"));
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("R1"));
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("3"));
        QCOMPARE(table->item(1, 6)->text(), QStringLiteral("6"));
    }

    void standardDeviationColumnFillsRemainingWidth()
    {
        StatisticsTableWidget widget;
        widget.resize(1200, 240);
        widget.show();

        AnalysisData data;
        data.mode = AnalysisMode::Statistics;
        data.region.id = 1;
        data.region.shape = AnalysisRegionShape::Line;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        widget.setAnalysisData(data);
        QTest::qWait(10);

        auto* const table = widget.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        const int standardDeviationColumn = table->columnCount() - 2;
        QVERIFY(table->columnWidth(standardDeviationColumn) > 300);
        QVERIFY(table->columnWidth(standardDeviationColumn) > table->columnWidth(standardDeviationColumn - 1));
        QCOMPARE(table->horizontalHeader()->sectionSize(standardDeviationColumn),
                 table->columnWidth(standardDeviationColumn));
    }

    void statisticsContextClearRemovesRetainedEntries()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData data;
        data.mode = AnalysisMode::Statistics;
        data.title = QStringLiteral("Statistics");
        data.region.id = 1;
        data.region.shape = AnalysisRegionShape::Rectangle;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        manager.show(data);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        auto* const clearAction = table->findChild<QAction*>(QStringLiteral("AnalysisStatisticsClearAction"));
        QVERIFY(clearAction != nullptr);
        auto* const deleteAction = table->findChild<QAction*>(QStringLiteral("AnalysisStatisticsDeleteAction"));
        QVERIFY(deleteAction != nullptr);
        QCOMPARE(table->viewport()->contextMenuPolicy(), Qt::CustomContextMenu);
        QCOMPARE(table->selectionBehavior(), QAbstractItemView::SelectRows);
        QCOMPARE(table->selectionMode(), QAbstractItemView::SingleSelection);
        QVERIFY(clearAction->isEnabled());
        QVERIFY(!deleteAction->isEnabled());

        statistics->clearEntries();
        QCOMPARE(table->rowCount(), 0);
        QVERIFY(manager.widget()->findChild<StatisticsTableWidget*>() == statistics);

        manager.show(data);
        QCOMPARE(table->rowCount(), 1);
    }

    void statisticsDeleteRemovesOneRetainedEntry()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisData first;
        first.mode = AnalysisMode::Statistics;
        first.title = QStringLiteral("Statistics");
        first.region.id = 1;
        first.region.shape = AnalysisRegionShape::Rectangle;
        first.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        manager.show(first);

        AnalysisData second = first;
        second.statistics[0].mean = 6.0;
        manager.show(second);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);

        manager.widget()->resize(800, 400);
        manager.widget()->show();
        QApplication::processEvents();

        const QRect firstCell = table->visualItemRect(table->item(0, 0));
        QVERIFY(firstCell.isValid());
        QTest::mouseClick(
            table->viewport(),
            Qt::LeftButton,
            Qt::NoModifier,
            table->visualItemRect(table->item(1, 0)).center());
        QCOMPARE(table->selectionModel()->selectedRows().size(), 1);
        QCOMPARE(table->selectionModel()->selectedRows().front().row(), 1);
        QCOMPARE(table->selectedItems().size(), table->columnCount());

        bool menuOpened = false;
        bool deleteRequested = false;
        QTimer::singleShot(0,
                           [&]
                           {
                               auto* const menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                               if (menu == nullptr)
                               {
                                   return;
                               }
                               menuOpened = true;
                               for (QAction* const action : menu->actions())
                               {
                                   if (action->objectName() == QStringLiteral("AnalysisStatisticsDeleteAction"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       deleteRequested = true;
                                       return;
                                   }
                               }
                           });
        const QPoint globalPosition = table->viewport()->mapToGlobal(firstCell.center());
        QContextMenuEvent contextEvent(
            QContextMenuEvent::Mouse,
            firstCell.center(),
            globalPosition);
        QApplication::sendEvent(table->viewport(), &contextEvent);
        QVERIFY(menuOpened);
        QVERIFY(deleteRequested);
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("6"));

        const QRect remainingCell = table->visualItemRect(table->item(0, 0));
        QVERIFY(remainingCell.isValid());
        bool clearRequested = false;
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
                                   if (action->objectName() == QStringLiteral("AnalysisStatisticsClearAction"))
                                   {
                                       menu->setActiveAction(action);
                                       QTest::keyClick(menu, Qt::Key_Return);
                                       clearRequested = true;
                                       return;
                                   }
                               }
                           });
        const QPoint remainingGlobalPosition = table->viewport()->mapToGlobal(remainingCell.center());
        QContextMenuEvent clearContextEvent(
            QContextMenuEvent::Mouse,
            remainingCell.center(),
            remainingGlobalPosition);
        QApplication::sendEvent(table->viewport(), &clearContextEvent);
        QVERIFY(clearRequested);
        QCOMPARE(table->rowCount(), 0);
        manager.show(first);
        QCOMPARE(table->rowCount(), 1);
        manager.widget()->close();
    }
};

QTEST_MAIN(AnalysisPanelManagerTests)

#include "AnalysisPanelManagerTests.moc"
