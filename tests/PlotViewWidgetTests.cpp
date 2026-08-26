#include "graphics/plot/PlotViewWidget.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QTextDocument>
#include <QToolButton>
#include <QToolTip>
#include <QtTest/QtTest>

namespace
{
[[nodiscard]] QString tooltipPlainText()
{
    QTextDocument document;
    document.setHtml(QToolTip::text());
    return document.toPlainText();
}
}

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
        series.y = {10.0, 20.123456, 30.234567};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(350, 150));
        QTest::qWait(10);
        QVERIFY(tooltipPlainText().contains(QStringLiteral(
            "Coordinate: 1.000, ref 1.000, delta 0.000")));

        QTest::mouseMove(&widget, QPoint(600, 150));
        QTest::qWait(10);
        const QString comparisonText = tooltipPlainText();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Coordinate: 2.000, ref 1.000, delta 1.000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value: 30.2346, ref 20.1235, delta 10.1111")));
        QVERIFY(!comparisonText.contains(QStringLiteral("Range: 30.2346")));
        QVERIFY(QToolTip::text().contains(QStringLiteral("color:#D66600")));

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(600, 150));
        QTest::qWait(10);
        QVERIFY(tooltipPlainText().contains(QStringLiteral(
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

    void rangeCompareKeepsTheTwoMostRecentSelections()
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
        series.x = {0.0, 0.5, 1.0, 1.5, 2.0};
        series.y = {0.0, 10.0, 20.0, 30.0, 40.0};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);
        QToolTip::hideText();

        auto* moveButton = widget.findChild<QToolButton*>(QStringLiteral("PlotViewDefaultModeButton"));
        auto* rangeButton = widget.findChild<QToolButton*>(QStringLiteral("PlotViewRangeModeButton"));
        auto* clearButton = widget.findChild<QToolButton*>(
            QStringLiteral("PlotViewClearComparisonButton"));
        QVERIFY(moveButton != nullptr);
        QVERIFY(rangeButton != nullptr);
        QVERIFY(clearButton != nullptr);
        const auto actionButtons = widget.findChildren<QToolButton*>(QStringLiteral("PlotViewActionButton"));
        QCOMPARE(actionButtons.size(), 3);
        for (QToolButton* const actionButton : actionButtons)
            QCOMPARE(actionButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(moveButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(rangeButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(clearButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(moveButton->size(), QSize(20, 20));
        QCOMPARE(rangeButton->size(), QSize(20, 20));
        QCOMPARE(clearButton->size(), QSize(20, 20));
        QVERIFY(moveButton->x() < rangeButton->x());
        QVERIFY(rangeButton->x() < clearButton->x());
        QVERIFY(moveButton->isChecked());
        QVERIFY(!rangeButton->isChecked());
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);

        QTest::mouseClick(rangeButton, Qt::LeftButton);
        QVERIFY(!moveButton->isChecked());
        QVERIFY(rangeButton->isChecked());
        QCOMPARE(widget.cursor().shape(), Qt::IBeamCursor);

        const auto dragRange = [&widget](const QPoint start, const QPoint end)
        {
            QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(&widget, end);
            QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, end);
            QTest::qWait(10);
        };

        dragRange(QPoint(300, 150), QPoint(400, 150));
        QVERIFY(QToolTip::text().isEmpty());
        QTest::mouseMove(&widget, QPoint(420, 150));
        QTest::qWait(10);
        QVERIFY(QToolTip::text().isEmpty());

        dragRange(QPoint(500, 150), QPoint(614, 150));
        QVERIFY(QToolTip::text().isEmpty());
        QTest::mouseMove(&widget, QPoint(560, 150));
        QTest::qWait(10);
        QVERIFY(QToolTip::text().isEmpty());

        dragRange(QPoint(170, 150), QPoint(270, 150));
        QVERIFY(QToolTip::text().isEmpty());

        QVERIFY(clearButton->isEnabled());
        QTest::mouseClick(moveButton, Qt::LeftButton);
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);
        QVERIFY(clearButton->isEnabled());

        QTest::mouseClick(rangeButton, Qt::LeftButton);
        QTest::mouseMove(&widget, QPoint(350, 150));
        QTest::qWait(10);
        QVERIFY(QToolTip::text().isEmpty());

        QTest::mouseClick(moveButton, Qt::LeftButton);
        QTest::mouseClick(clearButton, Qt::LeftButton);
        QVERIFY(!clearButton->isEnabled());

        const QPoint panStart(300, 150);
        const QPoint panEnd(360, 150);
        QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, panStart);
        QCOMPARE(widget.cursor().shape(), Qt::ClosedHandCursor);
        QTest::mouseMove(&widget, panEnd);
        QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, panEnd);
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);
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

        const QString comparisonText = tooltipPlainText();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value: 2.000, ref 2.000, delta 0.000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Count: 30.00, ref 30.00, delta 0.000")));
        QVERIFY(!comparisonText.contains(QStringLiteral("current ")));
        QVERIFY(!comparisonText.contains(QStringLiteral("reference ")));
    }

    void manualYAxisRangeIsAppliedThroughPopup()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisData data;
        data.mode = AnalysisMode::LineProfile;
        data.yLabel = QStringLiteral("Value");
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0, 2.0};
        series.y = {-3.0, 0.0, 3.0};
        data.series.push_back(series);

        widget.setAnalysisData(data);
        widget.show();
        QTest::qWait(10);

        auto* minimumSpinBox = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewYRangeMinimumSpinBox"));
        auto* maximumSpinBox = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewYRangeMaximumSpinBox"));
        auto* modeComboBox = widget.findChild<QComboBox*>(
            QStringLiteral("PlotViewYRangeModeComboBox"));
        QVERIFY(minimumSpinBox != nullptr);
        QVERIFY(maximumSpinBox != nullptr);
        QVERIFY(modeComboBox != nullptr);

        const QPoint yAxisTitle(18, 180);
        QTest::mouseMove(&widget, yAxisTitle);
        QCOMPARE(widget.cursor().shape(), Qt::PointingHandCursor);
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, yAxisTitle);
        QCOMPARE(modeComboBox->currentData().toBool(), false);
        QVERIFY(!minimumSpinBox->isEnabled());
        QVERIFY(!maximumSpinBox->isEnabled());
        QCOMPARE(minimumSpinBox->value(), -3.0);
        QCOMPARE(maximumSpinBox->value(), 3.0);

        modeComboBox->setCurrentIndex(1);
        QVERIFY(minimumSpinBox->isEnabled());
        QVERIFY(maximumSpinBox->isEnabled());
        minimumSpinBox->setValue(-10.0);
        maximumSpinBox->setValue(10.0);

        auto* popup = minimumSpinBox->parentWidget();
        QVERIFY(popup != nullptr);
        popup->hide();
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, yAxisTitle);
        QCOMPARE(modeComboBox->currentData().toBool(), true);
        QCOMPARE(minimumSpinBox->value(), -10.0);
        QCOMPARE(maximumSpinBox->value(), 10.0);

        minimumSpinBox->setValue(12.0);
        maximumSpinBox->setValue(10.0);
        QVERIFY(!minimumSpinBox->toolTip().isEmpty());
        modeComboBox->setCurrentIndex(0);
        QVERIFY(!minimumSpinBox->isEnabled());
        QVERIFY(!maximumSpinBox->isEnabled());
        popup->hide();

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, yAxisTitle);
        QCOMPARE(modeComboBox->currentData().toBool(), false);
        QVERIFY(!minimumSpinBox->isEnabled());
        QVERIFY(!maximumSpinBox->isEnabled());
        QCOMPARE(minimumSpinBox->value(), -3.0);
        QCOMPARE(maximumSpinBox->value(), 3.0);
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

        const QString comparisonText = tooltipPlainText();
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value (Red): 30.00, ref 30.00, delta 0.000000")));
        QVERIFY(comparisonText.contains(QStringLiteral(
            "Value (Green): 60.00, ref 60.00, delta 0.000000")));
        QVERIFY(QToolTip::text().contains(QStringLiteral("color:#D66600")));
    }
};

QTEST_MAIN(PlotViewWidgetTests)

#include "PlotViewWidgetTests.moc"
