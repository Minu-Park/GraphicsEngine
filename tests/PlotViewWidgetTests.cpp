#include "graphics/plot/PlotViewWidget.h"

#include <QToolTip>
#include <QtTest/QtTest>

class PlotViewWidgetTests final : public QObject
{
    Q_OBJECT

private slots:
    void clickPinsReferenceAndHoverCompares()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisData data;
        data.mode = AnalysisMode::LineProfile;
        data.xLabel = QStringLiteral("Coordinate");
        data.yLabel = QStringLiteral("Value");
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0, 2.0};
        series.y = {10.0, 20.0, 30.0};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(350, 150));
        QTest::qWait(10);
        QVERIFY(QToolTip::text().contains(QStringLiteral(
            "Coordinate: 1.000, ref 1.000, delta 0.000")));

        QTest::mouseMove(&widget, QPoint(600, 150));
        QTest::qWait(10);
        const QString comparisonText = QToolTip::text();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Coordinate: 2.000, ref 1.000, delta 1.000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value: 30.00, ref 20.00, delta 10.00")));
        QVERIFY(!comparisonText.contains(QStringLiteral("Range: 30.00")));

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(600, 150));
        QTest::qWait(10);
        QVERIFY(QToolTip::text().contains(QStringLiteral(
            "Coordinate: 2.000, ref 2.000, delta 0.000")));
    }

    void dragKeepsPanWithoutCreatingReference()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisData data;
        data.mode = AnalysisMode::LineProfile;
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0, 2.0};
        series.y = {10.0, 20.0, 30.0};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        const QPoint start(350, 150);
        const QPoint end(430, 150);
        QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(&widget, end);
        QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, end);
        QTest::qWait(10);

        QTest::mouseMove(&widget, QPoint(600, 150));
        QTest::qWait(10);
        QVERIFY(!QToolTip::text().contains(QStringLiteral(", ref ")));
    }

    void histogramComparisonUsesValueAndCountLabels()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisData data;
        data.mode = AnalysisMode::Histogram;
        data.xLabel = QStringLiteral("Value");
        data.yLabel = QStringLiteral("Count");
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0, 2.0};
        series.y = {10.0, 20.0, 30.0};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(600, 150));
        QTest::qWait(10);

        const QString comparisonText = QToolTip::text();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value: 2.000, ref 2.000, delta 0.000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Count: 30.00, ref 30.00, delta 0.000")));
        QVERIFY(!comparisonText.contains(QStringLiteral("current ")));
        QVERIFY(!comparisonText.contains(QStringLiteral("reference ")));
    }

    void multiSeriesTooltipKeepsYAxisLabelAndSeriesIdentity()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisData data;
        data.mode = AnalysisMode::LineProfile;
        data.xLabel = QStringLiteral("Coordinate");
        data.yLabel = QStringLiteral("Value");
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries red;
        red.name = QStringLiteral("Red");
        red.x = {0.0, 1.0, 2.0};
        red.y = {10.0, 20.0, 30.0};
        data.series.push_back(red);

        AnalysisSeries green;
        green.name = QStringLiteral("Green");
        green.x = {0.0, 1.0, 2.0};
        green.y = {40.0, 50.0, 60.0};
        data.series.push_back(green);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(600, 150));
        QTest::qWait(10);

        const QString comparisonText = QToolTip::text();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value (Red): 30.00, ref 30.00, delta 0.000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value (Green): 60.00, ref 60.00, delta 0.000")));
    }
};

QTEST_MAIN(PlotViewWidgetTests)

#include "PlotViewWidgetTests.moc"
