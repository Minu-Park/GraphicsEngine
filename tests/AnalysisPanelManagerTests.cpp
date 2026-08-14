#include "engine/analysis/AnalysisPanelManager.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QHeaderView>
#include <QTableWidget>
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

        statisticsData.statistics[0].mean = 9.0;
        manager.show(statisticsData);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("9"));

        manager.closeRegion({QStringLiteral("camera"), 1});
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera / R2"));

        manager.closeAll();
        QVERIFY(manager.widget()->findChild<StatisticsTableWidget*>() == nullptr);
        QVERIFY(!manager.hasAnalysis());
    }

    void defaultSourceAliasesReplaceRectangleStatistics()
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
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("R1"));
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("6"));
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
        const int lastColumn = table->columnCount() - 1;
        QVERIFY(table->columnWidth(lastColumn) > 300);
        QVERIFY(table->columnWidth(lastColumn) > table->columnWidth(lastColumn - 1));
        QCOMPARE(table->horizontalHeader()->sectionSize(lastColumn), table->columnWidth(lastColumn));
    }
};

QTEST_MAIN(AnalysisPanelManagerTests)

#include "AnalysisPanelManagerTests.moc"
