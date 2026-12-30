#include "graphics/plot/PlotViewWidget.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "TestHangLimit.h"

#include <QApplication>
#include <QWheelEvent>
#include <QComboBox>
#include <QCheckBox>
#include <QFormLayout>
#include <QLayout>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QLabel>
#include <QToolButton>
#include <QFrame>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QSet>
#include <QtTest/QtTest>

#include <cmath>
#include <limits>

namespace
{
[[nodiscard]] QString readoutText(const PlotViewWidget& widget)
{
    const auto* readout = widget.findChild<QLabel*>(QStringLiteral("PlotViewReadoutText"));
    return readout == nullptr ? QString() : readout->text();
}

// Delivers a synthetic hover move. QTest::mouseMove(QWidget*) without a pressed
// button moves the shared OS cursor instead, which races user input.
void hoverMove(QWidget* widget, const QPoint& position)
{
    QWidget* window = widget->window();
    QTest::mouseMove(window->windowHandle(), widget->mapTo(window, position));
}
}

class PlotViewWidgetTests final : public QObject
{
    Q_OBJECT

private slots:
    void popupCompositionsDeclareTheirLayoutRoles()
    {
        PlotViewWidget widget;
        auto* yRoot = widget.m_yRangePopup->layout();
        auto* binRoot = widget.m_histogramBinPopup->layout();
        QVERIFY(yRoot && binRoot);
        QCOMPARE(yRoot->property("layoutRole").toString(), QStringLiteral("content"));
        QCOMPARE(binRoot->property("layoutRole").toString(), QStringLiteral("content"));

        auto* rangeForm = widget.m_yRangePopup->findChild<QFormLayout*>();
        auto* binForm = widget.m_histogramBinPopup->findChild<QFormLayout*>();
        QVERIFY(rangeForm && binForm);
        QCOMPARE(rangeForm->property("layoutRole").toString(), QStringLiteral("compact-form"));
        QCOMPARE(binForm->property("layoutRole").toString(), QStringLiteral("compact-form"));
    }

    void lineProfileEditorsLiveInToolbarBand()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.region.line = QLine(123456, 234567, 345678, 456789);
        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0, 1};
        series.y = {1, 2};
        data.series.append(series);
        widget.setAnalysisDataset(data);
        widget.setLiveControlVisible(true);
        widget.show();
        const auto controls = widget.findChildren<QSpinBox*>("PlotLineProfileCoordinateSpinBox");
        QCOMPARE(controls.size(), 4);
        const auto* group = widget.findChild<QWidget*>("PlotLineProfileCoordinateGroup");
        QVERIFY(group != nullptr);
        const auto labels = widget.findChildren<QLabel*>("PlotLineProfilePointLabel");
        QCOMPARE(labels.size(), 2);
        const auto groupHidden = [&]() {
            if (!group->isHidden())
                return false;
            for (auto* control : controls)
                if (!control->isHidden())
                    return false;
            for (auto* label : labels)
                if (!label->isHidden())
                    return false;
            return true;
        };
        const auto groupShown = [&]() {
            if (group->isHidden())
                return false;
            for (auto* control : controls)
                if (control->isHidden())
                    return false;
            for (auto* label : labels)
                if (label->isHidden())
                    return false;
            return true;
        };

        const auto mappedRect = [&widget](const QWidget* child) {
            return QRect(child->mapTo(&widget, QPoint(0, 0)), child->size());
        };
        const auto visibleToolRects = [&widget, &mappedRect]() {
            QVector<QRect> rects;
            for (QToolButton* button : widget.findChildren<QToolButton*>())
                if (button->parentWidget() == &widget && button->isVisible())
                    rects.append(mappedRect(button));
            return rects;
        };

        // Roomy calibration: measure the natural group span and the right-hand
        // tool span from actual geometries at a proven-roomy width, then derive
        // the fit boundary from those measurements. Nothing here calls the
        // production fit helpers or searches on observed visibility. A native
        // screen may clamp the requested roomy width, so all calibration math
        // below uses the realized widget width.
        constexpr int calibrationWidth = 4000;
        constexpr int separatorGap = 9;
        widget.resize(calibrationWidth, 320);
        QApplication::processEvents();
        const int actualCalibrationWidth = widget.width();
        QVERIFY2(actualCalibrationWidth > 0,
                 "calibration resize produced a zero-width widget");
        QVERIFY2(groupShown(), "coordinate group hidden at calibration width");
        const auto calibrationLayout = widget.layoutMetrics();
        QVERIFY2(calibrationLayout.legendRowForItem.isEmpty()
                     || calibrationLayout.legendRowForItem.last() == 0,
                 "legend is not a single row at calibration width");
        const QRect calibrationGroup = mappedRect(group);
        const QSize editorSize = controls.first()->sizeHint();
        QVERIFY(editorSize.width() > 0 && editorSize.height() > 0);
        QVERIFY(labels.first()->sizeHint().width() > 0
                && labels.first()->sizeHint().height() > 0);
        int calibrationFirstToolLeft = actualCalibrationWidth;
        for (const QRect& tool : visibleToolRects())
            calibrationFirstToolLeft = std::min(calibrationFirstToolLeft, tool.left());
        QVERIFY2(calibrationFirstToolLeft < actualCalibrationWidth,
                 "no visible tool action at calibration width");
        for (auto* control : controls) {
            const QRect mapped = mappedRect(control);
            QCOMPARE(control->width(), editorSize.width());
            QCOMPARE(control->height(), editorSize.height());
            QVERIFY(widget.rect().contains(mapped));
            QVERIFY(mapped.bottom() <= calibrationLayout.plotRect.top());
        }
        for (const QRect& tool : visibleToolRects())
            QVERIFY(!calibrationGroup.intersects(tool));
        // The tool span is anchored to the right edge, so its width at the
        // calibration width is the width at every width on a single row.
        const int toolRightSpan = actualCalibrationWidth - calibrationFirstToolLeft;
        // Fit needs: group right + one gap + separator 2 + one gap <= first tool.
        const int boundaryWidth = calibrationGroup.right() + 1 + 2 * separatorGap + toolRightSpan;
        const int separator1X = calibrationGroup.left() - separatorGap;
        QVERIFY2(boundaryWidth < actualCalibrationWidth,
                 qPrintable(QStringLiteral("derived boundary %1 is not roomier than realized calibration width %2 (requested %3)")
                                .arg(boundaryWidth).arg(actualCalibrationWidth).arg(calibrationWidth)));
        QVERIFY2(boundaryWidth - 1 > widget.minimumWidth(),
                 qPrintable(QStringLiteral("derived fit boundary %1 is not realizable above minimum width %2")
                                .arg(boundaryWidth).arg(widget.minimumWidth())));
        const int insufficientWidth = boundaryWidth - 1;
        const int narrowWidth = std::max(widget.minimumWidth(), boundaryWidth - 120);
        QVERIFY2(narrowWidth < insufficientWidth,
                 "no realizable insufficient width below the boundary");
        {
            const auto* liveToggle = widget.findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
            const QRect liveRect = liveToggle != nullptr ? mappedRect(liveToggle) : QRect();
            qInfo("LineProfile toolbar calibration: requested width %d, actual width %d, style %s, font %s %dpt avgCharWidth %f, "
                  "DPR %f, editor hint %dx%d, label hints %dx%d/%dx%d, legend rect (%d,%d %dx%d), "
                  "Live (%d,%d %dx%d), group %d..%d, first tool %d, tool span %d, boundary %d, shown %d",
                  calibrationWidth, actualCalibrationWidth,
                  QApplication::style()->metaObject()->className(),
                  qPrintable(widget.font().family()), widget.font().pointSize(),
                  QFontMetricsF(widget.font()).averageCharWidth(), widget.devicePixelRatioF(),
                  editorSize.width(), editorSize.height(),
                  labels.first()->sizeHint().width(), labels.first()->sizeHint().height(),
                  labels.last()->sizeHint().width(), labels.last()->sizeHint().height(),
                  qRound(calibrationLayout.legendRect.left()), qRound(calibrationLayout.legendRect.top()),
                  qRound(calibrationLayout.legendRect.width()), qRound(calibrationLayout.legendRect.height()),
                  liveRect.left(), liveRect.top(), liveRect.width(), liveRect.height(),
                  calibrationGroup.left(), calibrationGroup.right(), calibrationFirstToolLeft,
                  toolRightSpan, boundaryWidth, groupShown() ? 1 : 0);
        }

        // Below the boundary the whole group is absent, never partially shown.
        // The actual visible tool bounds at each narrow width must reproduce
        // the calibration right-anchor span; the boundary derivation assumes it.
        for (int width : {narrowWidth, insufficientWidth}) {
            widget.resize(width, 320);
            QApplication::processEvents();
            QCOMPARE(widget.width(), width);
            QVERIFY2(groupHidden(),
                     qPrintable(QStringLiteral("group shown at width %1 (derived boundary %2)")
                                    .arg(width).arg(boundaryWidth)));
            int actualFirstToolLeft = width;
            for (const QRect& tool : visibleToolRects())
                actualFirstToolLeft = std::min(actualFirstToolLeft, tool.left());
            QVERIFY2(actualFirstToolLeft == width - toolRightSpan,
                     qPrintable(QStringLiteral("tool span moved at width %1: first tool %2, expected %3 from calibration span %4")
                                    .arg(width).arg(actualFirstToolLeft)
                                    .arg(width - toolRightSpan).arg(toolRightSpan)));
        }
        {
            // At the insufficient width separator 1 hides with the group;
            // separator 2 stays with the tools (positions measured at calibration).
            const auto narrowLayout = widget.layoutMetrics();
            int narrowFirstToolLeft = insufficientWidth;
            for (const QRect& tool : visibleToolRects())
                narrowFirstToolLeft = std::min(narrowFirstToolLeft, tool.left());
            const int separator2X = narrowFirstToolLeft - separatorGap;
            QImage narrowImage(widget.size(), QImage::Format_ARGB32);
            narrowImage.fill(Qt::white);
            {
                QPainter painter(&narrowImage);
                widget.render(&painter);
            }
            const int centerY = static_cast<int>(narrowLayout.analysisBandHeight) / 2;
            QVERIFY(narrowImage.pixelColor(separator1X, centerY)
                    == narrowImage.pixelColor(separator1X - 4, centerY));
            QVERIFY2(narrowImage.pixelColor(separator2X, centerY)
                         != narrowImage.pixelColor(separator2X - 4, centerY),
                     "pre-tool separator must stay painted when the group hides");
        }

        // Exact derived boundary: shown at boundary, hidden one pixel below
        // (asserted in the loop above).
        widget.resize(boundaryWidth, 320);
        QApplication::processEvents();
        QCOMPARE(widget.width(), boundaryWidth);
        QVERIFY2(groupShown(),
                 qPrintable(QStringLiteral("group hidden at derived fit boundary %1")
                                .arg(boundaryWidth)));
        const auto boundaryLayout = widget.layoutMetrics();
        QVERIFY2(boundaryLayout.legendRowForItem.isEmpty()
                     || boundaryLayout.legendRowForItem.last() == 0,
                 "legend is not a single row at the derived boundary");

        // At the exact boundary every editor/label is whole, inside the
        // widget, and clear of Live and every visible tool action.
        QCOMPARE(widget.width(), boundaryWidth);
        QVERIFY(groupShown());
        const auto layout = widget.layoutMetrics();
        QVector<QRect> toolRects = visibleToolRects();
        QVERIFY(!toolRects.isEmpty());
        int firstToolLeft = boundaryWidth;
        for (const QRect& tool : toolRects)
            firstToolLeft = std::min(firstToolLeft, tool.left());
        if (const auto* liveToggle = widget.findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle")))
            toolRects.append(mappedRect(liveToggle));
        // Group right edge plus the gap before separator 2 (itself one
        // standard gap before the first tool) stays clear of the tools.
        QVERIFY(group->geometry().right() + 1 + separatorGap <= firstToolLeft - separatorGap);
        // Separator 1 sits one standard gap before P1 (position measured at
        // calibration), and P1 starts one more standard gap after it.
        const int separatorX = separator1X;
        const QRect p1 = mappedRect(labels.first());
        QCOMPARE(p1.left(), separatorX + separatorGap);
        QVERIFY(separatorX < p1.left());
        QImage image(widget.size(), QImage::Format_ARGB32);
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            widget.render(&painter);
        }
        const int centerY = p1.center().y();
        QVERIFY(image.rect().contains(separatorX, centerY));
        QVERIFY2(image.pixelColor(separatorX, centerY) != image.pixelColor(separatorX - 4, centerY),
                 "band separator is not painted between legend and P1");
        // Second separator: after Y2 (one standard gap), one standard gap
        // before the first tool action — the Projection band's pattern.
        const int separator2X = firstToolLeft - separatorGap;
        const QRect y2 = mappedRect(controls.last());
        QVERIFY(y2.right() + 1 + separatorGap <= separator2X);
        QVERIFY(separator2X < firstToolLeft);
        QVERIFY2(image.pixelColor(separator2X, centerY) != image.pixelColor(separator2X - 4, centerY),
                 "band separator is not painted before the tool actions");
        for (auto* control : controls) {
            const QRect mapped = mappedRect(control);
            QVERIFY(mapped.bottom() <= layout.plotRect.top());
            QCOMPARE(control->width(), editorSize.width());
            QCOMPARE(control->height(), editorSize.height());
            QVERIFY(widget.rect().contains(mapped));
            for (const QRect& tool : toolRects)
                QVERIFY2(!mapped.intersects(tool), qPrintable(QString("editor at %1 overlaps tool at %2")
                    .arg(mapped.topLeft().x()).arg(tool.topLeft().x())));
        }
        for (const QLabel* label : labels) {
            const QRect mapped = mappedRect(label);
            for (const QRect& tool : toolRects)
                QVERIFY(!mapped.intersects(tool));
        }
        for (int i = 0; i < controls.size(); ++i)
            for (int j = i + 1; j < controls.size(); ++j)
                QVERIFY(!controls[i]->geometry().intersects(controls[j]->geometry()));
        QVERIFY(group->geometry().right() < layout.actionGroupRect.left());
        QVERIFY(widget.rect().contains(layout.liveToggleRect.toAlignedRect()));
        QVERIFY(widget.rect().contains(layout.actionGroupRect.toAlignedRect()));

        // Narrow -> wide -> narrow toggles at the derived widths; values
        // edited while hidden are current when the group reappears, and edits
        // round-trip. The changed dataset keeps the same legend fixture so
        // the derived boundary stays valid.
        widget.resize(narrowWidth, 320);
        QApplication::processEvents();
        QCOMPARE(widget.width(), narrowWidth);
        QVERIFY(groupHidden());
        AnalysisDataset changed;
        changed.mode = AnalysisMode::LineProfile;
        changed.region.line = QLine(11, 22, 33, 44);
        changed.series.append(series);
        widget.setAnalysisDataset(changed);
        QApplication::processEvents();
        QVERIFY(groupHidden());
        widget.resize(boundaryWidth, 320);
        QApplication::processEvents();
        QCOMPARE(widget.width(), boundaryWidth);
        QVERIFY(groupShown());
        QCOMPARE(controls.at(0)->value(), 11);
        QCOMPARE(controls.at(1)->value(), 22);
        QCOMPARE(controls.at(2)->value(), 33);
        QCOMPARE(controls.at(3)->value(), 44);
        QSignalSpy edited(&widget, &PlotViewWidget::lineProfileLineEdited);
        controls.at(0)->setValue(77);
        QCOMPARE(edited.size(), 1);
        QCOMPARE(edited.first().first().value<QLine>(), QLine(77, 22, 33, 44));
        widget.resize(narrowWidth, 320);
        QApplication::processEvents();
        QCOMPARE(widget.width(), narrowWidth);
        QVERIFY(groupHidden());
        widget.resize(boundaryWidth, 320);
        QApplication::processEvents();
        QCOMPARE(widget.width(), boundaryWidth);
        QVERIFY(groupShown());
        QCOMPARE(controls.at(0)->value(), 77);
        QCOMPARE(controls.at(3)->value(), 44);
    }

    void lineProfileGroupHidesWhenLegendWraps()
    {
        PlotViewWidget widget;
        widget.setLiveControlVisible(true);
        widget.show();
        const auto makeData = [](const QStringList& names) {
            AnalysisDataset data;
            data.mode = AnalysisMode::LineProfile;
            data.region.line = QLine(1, 2, 3, 4);
            for (const QString& name : names) {
                AnalysisSeries series;
                series.name = name;
                series.x = {0, 1};
                series.y = {1, 2};
                data.series.append(series);
            }
            return data;
        };
        const auto legendWrapped = [&widget]() {
            const auto layout = widget.layoutMetrics();
            return !layout.legendRowForItem.isEmpty() && layout.legendRowForItem.last() > 0;
        };
        const auto groupWidget = [&widget]() {
            return widget.findChild<QWidget*>("PlotLineProfileCoordinateGroup");
        };

        // Font-independent search: step down from a wide layout until the
        // legend wraps (multi-channel profiles), then assert the group and
        // separator 1 hide while separator 2 stays with the tools.
        widget.setAnalysisDataset(makeData({QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"),
                                            QStringLiteral("Blue channel level with a very long descriptive name that keeps going and going")}));
        int wrapWidth = -1;
        for (int width = 1600; width >= 420; width -= 20) {
            widget.resize(width, 320);
            QApplication::processEvents();
            if (legendWrapped()) {
                wrapWidth = width;
                break;
            }
        }
        QVERIFY2(wrapWidth > 0, "no wrapped-legend width found in [420, 1600]");
        QVERIFY2(groupWidget()->isHidden(),
                 qPrintable(QString("group shown while legend wraps at width %1").arg(wrapWidth)));
        {
            const auto layout = widget.layoutMetrics();
            const int separator1X = static_cast<int>(std::ceil(widget.lineProfileLegendRight(layout) + 9.0));
            const int separator2X = widget.lineProfileFirstToolLeft(layout) - 9;
            QImage image(widget.size(), QImage::Format_ARGB32);
            image.fill(Qt::white);
            {
                QPainter painter(&image);
                widget.render(&painter);
            }
            const int centerY = static_cast<int>(layout.analysisBandHeight) / 2;
            QVERIFY2(image.pixelColor(separator1X, centerY) == image.pixelColor(separator1X - 4, centerY),
                     "separator 1 painted while legend wraps");
            QVERIFY2(image.pixelColor(separator2X, centerY) != image.pixelColor(separator2X - 4, centerY),
                     "pre-tool separator missing while legend wraps");
        }

        // Invariant sweep (no fixed widths): whenever the legend wraps the
        // group is hidden; whenever the group shows the legend is one row.
        bool sawWrapped = false;
        bool sawShown = false;
        for (const QStringList& names : {QStringList{"Red channel level", "Green channel level", "Blue channel level"},
                                         QStringList{"Red channel level", "Green channel level", "Blue channel level",
                                                     "Alpha channel level"},
                                         QStringList{QStringLiteral("R"),
                                                     QStringLiteral("Blue channel level with a very long descriptive name that keeps going and going")}}) {
            widget.setAnalysisDataset(makeData(names));
            for (int width : {420, 640, 775, 800, 1000, 1200, 1400, 1600}) {
                widget.resize(width, 320);
                QApplication::processEvents();
                const bool wrapped = legendWrapped();
                const bool shown = !groupWidget()->isHidden();
                sawWrapped = sawWrapped || wrapped;
                sawShown = sawShown || shown;
                QVERIFY2(!(wrapped && shown),
                         qPrintable(QString("group shown while legend wraps (width %1)").arg(width)));
                if (shown) {
                    QVERIFY2(!wrapped, qPrintable(QString("group shown over wrapped legend at width %1").arg(width)));
                    const auto layout = widget.layoutMetrics();
                    const QRect groupRect = groupWidget()->geometry();
                    QVERIFY2(std::abs(groupRect.center().y() - layout.legendRect.center().y()) <= 2,
                             qPrintable(QString("group not aligned with legend row 0 at width %1").arg(width)));
                }
            }
        }
        QVERIFY2(sawWrapped, "sweep never produced a wrapped legend");
        QVERIFY2(sawShown, "sweep never produced a shown coordinate group");

        // Isolate wrapping from lack of coordinate space: the short first
        // row fits the editors at this width. Give the next item enough text
        // to wrap without shrinking the widget, then remove it again.
        const QString shortName = QStringLiteral("R");
        const auto oneRowData = makeData({shortName});
        widget.resize(1600, 320);
        widget.setAnalysisDataset(oneRowData);
        QApplication::processEvents();
        QVERIFY(!legendWrapped());
        QVERIFY(groupWidget()->isVisible());
        const QRect visibleGroup = groupWidget()->geometry();
        const QFontMetricsF metrics(widget.font());
        const qreal letterWidth = metrics.horizontalAdvance(QStringLiteral("W"));
        QVERIFY(letterWidth > 0);
        const int letterCount = static_cast<int>(std::ceil(widget.layoutMetrics().legendRect.width() / letterWidth));
        widget.setAnalysisDataset(makeData({shortName, QString(letterCount, QLatin1Char('W'))}));
        QApplication::processEvents();
        QVERIFY(legendWrapped());
        QVERIFY2(groupWidget()->isHidden(), "group shown on a wrapped legend despite room on the first row");

        widget.setAnalysisDataset(oneRowData);
        QApplication::processEvents();
        QVERIFY(!legendWrapped());
        QVERIFY(groupWidget()->isVisible());
        QCOMPARE(groupWidget()->geometry(), visibleGroup);
    }

    void narrowPlotSeparatesLegendFromActions()
    {
        PlotViewWidget widget;
        widget.resize(420, 320);
        widget.setLiveControlVisible(true);
        widget.show();
        QApplication::processEvents();
        const auto layout = widget.layoutMetrics();
        QVERIFY(layout.legendRect.right() < layout.actionGroupRect.left());
        QVERIFY(layout.actionGroupRect.bottom() < layout.plotRect.top());
        QVERIFY(widget.rect().contains(layout.actionGroupRect.toAlignedRect()));
    }

    void narrowLiveLegendWrapsAboveCanvas()
    {
        PlotViewWidget widget;
        widget.resize(420, 320);
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        // At 420 px the legend row is only about 160 px wide. Short names such
        // as "Red Green Blue" sit at that threshold, so whether they wrap depends
        // on the installed offscreen font. These names cannot share the narrow
        // row with any font and still fit on one row at 1000 px.
        for (const auto& name : {QStringLiteral("Red channel level"), QStringLiteral("Green channel level"),
                                 QStringLiteral("Blue channel level")}) {
            AnalysisSeries series; series.name = name; series.x = {0, 1}; series.y = {1, 2};
            data.series.append(series);
        }
        widget.setAnalysisDataset(data);
        widget.setLiveControlVisible(true);
        widget.show();
        QApplication::processEvents();
        const auto narrow = widget.layoutMetrics();
        QVERIFY(narrow.analysisBandHeight > 30.0);
        QVERIFY(narrow.legendRect.right() < narrow.actionGroupRect.left());
        QVERIFY(narrow.analysisBandHeight < narrow.plotRect.top());
        widget.resize(1000, 320);
        QApplication::processEvents();
        QVERIFY(widget.layoutMetrics().analysisBandHeight < narrow.analysisBandHeight);
    }

    void emptyPlotUsesConsumerPaletteWithoutThemeAssets()
    {
        PlotViewWidget widget;
        QPalette colors = widget.palette();
        colors.setColor(QPalette::Base, QColor("#dbe5ef"));
        widget.setPalette(colors);
        widget.resize(640, 360);
        widget.show();
        QApplication::processEvents();
        const QImage image = widget.grab().toImage();
        QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2 - 40), QColor("#dbe5ef"));
    }

    void publicYSettingsShareGuiCommandsAndPreserveManualFit()
    {
        PlotViewWidget widget;
        AnalysisDataset data; data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series; series.x = {0, 1, 2}; series.y = {10, 20, 30};
        data.series.append(series); widget.setAnalysisDataset(data);
        const auto revision = widget.viewSettings().dataRevision;
        QVERIFY(widget.setViewSettings({revision, true, -10, 100}));
        QCOMPARE(widget.m_yRangeModeComboBox->currentData().toBool(), true);
        QCOMPARE(widget.m_yRangeMinimumSpinBox->value(), -10.0);
        QCOMPARE(widget.m_yRangeMaximumSpinBox->value(), 100.0);
        widget.fitToData();
        QVERIFY(widget.viewSettings().manualY);
        QCOMPARE(widget.viewSettings().minimum, -10.0);
        QVERIFY(!widget.setViewSettings({revision, true, 5, 5}));
        QVERIFY(!widget.setViewSettings({revision + 1, false, 0, 0}));
        QCOMPARE(widget.viewSettings().maximum, 100.0);
        widget.m_yRangeModeComboBox->setCurrentIndex(0);
        QVERIFY(!widget.viewSettings().manualY);
        QVERIFY(widget.viewSettings().minimum <= 10);
        QVERIFY(widget.viewSettings().maximum >= 30);
        QCOMPARE(widget.m_data.series.first().y, series.y);
    }
    void publicInteractionCommandsReusePickingAndControls()
    {
        PlotViewWidget widget;
        AnalysisDataset data; data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series; series.x = {0, 1, 2}; series.y = {10, 20, 30};
        data.series.append(series); widget.setAnalysisDataset(data);
        PlotInteractionState state; state.pinnedX = 0.2; state.liveX = 1.2;
        QVERIFY(widget.setInteractionState(state));
        QCOMPARE(widget.interactionState().pinnedX, std::optional<double>(0));
        QCOMPARE(widget.interactionState().liveX, std::optional<double>(1));
        QCOMPARE(widget.interactionState().pinnedValues.first().y, std::optional<double>(10));
        QCOMPARE(widget.interactionState().liveValues.first().y, std::optional<double>(20));
        QVERIFY(widget.m_inspectModeButton->isChecked());
        QVERIFY(widget.inspectComparisonDeltaLines().contains(QStringLiteral("Y: 10.00")));
        auto invalid = state; invalid.intervals = {{2, 1}};
        QVERIFY(!widget.setInteractionState(invalid));
        QCOMPARE(widget.interactionState().pinnedX, std::optional<double>(0));
        state.mode = PlotInteractionMode::IntervalCompare; state.intervals = {{0, 1}, {1, 2}};
        QVERIFY(widget.setInteractionState(state)); QVERIFY(widget.m_intervalCompareModeButton->isChecked());
        widget.m_inspectModeButton->click();
        QCOMPARE(widget.interactionState().mode, PlotInteractionMode::Inspect);
        widget.clearInteractionState(); QVERIFY(widget.interactionState().intervals.isEmpty());
        QVERIFY(!widget.interactionState().pinnedX); QVERIFY(!widget.interactionState().liveX);
        data.mode = AnalysisMode::ProjectionProfile;
        data.xField.id = "axis-x"; data.projectionYField.id = "axis-y";
        series.role = AnalysisSeriesRole::ProjectionX; data.series = {series};
        series.role = AnalysisSeriesRole::ProjectionY; data.series.append(series); widget.setAnalysisDataset(data);
        state = {}; state.axis = AnalysisSeriesRole::ProjectionX; state.pinnedX = 0;
        QVERIFY(widget.setInteractionState(state));
        state.axis = AnalysisSeriesRole::ProjectionY; state.pinnedX = 1;
        QVERIFY(widget.setInteractionState(state)); QCOMPARE(widget.interactionState().xField.id, std::string("axis-y"));
        widget.setProjectionAxis(Qt::Horizontal); QCOMPARE(widget.interactionState().pinnedX, std::optional<double>(0));
        widget.clearInteractionState(); widget.setProjectionAxis(Qt::Vertical); QVERIFY(!widget.interactionState().pinnedX);
    }

    void lineInspectionKeepsUnavailableOriginalChannelAtSelectedX_data()
    {
        QTest::addColumn<bool>("partial");
        QTest::newRow("partially-received-green") << true;
        QTest::newRow("complete-rgb") << false;
    }

    void lineInspectionKeepsUnavailableOriginalChannelAtSelectedX()
    {
        QFETCH(bool, partial);
        namespace rgb = GraphicsStandardRgbPlanarSourceFixture;
        auto original = rgb::bytes();
        if (partial) original[1].resize(1U); // A normal producer received only the first green sample.
        const auto layout = rgb::layout();
        std::array<GraphicsSamplePartSource, 3> parts{};
        for (std::size_t i = 0; i < parts.size(); ++i) parts[i] = {original[i].data(), original[i].size()};
        GraphicsFrameBuilder builder;
        const auto source = builder.addSourceComponent("planes", layout, parts.data(), parts.size());
        builder.addImage("image", source);
        const auto published = builder.publish();
        QVERIFY(published);
        const GraphicsImageHandle image(published.value(), published.value().images().front());
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 2, 0);
        const auto profile = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(profile.series.size(), 3);
        for (const auto& series : profile.series) QCOMPARE(series.x, QVector<double>({0, 1, 2}));
        QCOMPARE(profile.series[0].y[1], double(rgb::colors[0][1][0]));
        QCOMPARE(profile.series[2].y[1], double(rgb::colors[0][1][2]));
        if (partial) QVERIFY(std::isnan(profile.series[1].y[1]));
        else QCOMPARE(profile.series[1].y[1], double(rgb::colors[0][1][1]));

        PlotViewWidget widget;
        widget.setAnalysisDataset(profile);
        PlotInteractionState state;
        state.pinnedX = 0.;
        state.liveX = 1.;
        QVERIFY(widget.setInteractionState(state));
        const auto inspection = widget.interactionState();
        QCOMPARE(inspection.pinnedX, std::optional(0.));
        QCOMPARE(inspection.liveX, std::optional(1.));
        QCOMPARE(inspection.pinnedValues.size(), 3);
        QCOMPARE(inspection.liveValues.size(), 3);
        for (int channel = 0; channel < 3; ++channel)
        {
            QCOMPARE(inspection.pinnedValues[channel].x, std::optional(0.));
            QCOMPARE(inspection.pinnedValues[channel].y, std::optional(double(rgb::colors[0][0][channel])));
            QCOMPARE(inspection.liveValues[channel].x, std::optional(1.));
            const auto annotation = widget.inspectYAnnotation(widget.m_data.series[channel], 1.);
            if (partial && channel == 1)
            {
                QVERIFY(!inspection.liveValues[channel].y);
                QCOMPARE(inspection.liveValues[channel].sampleCount, std::uint64_t(0));
                QVERIFY2(annotation.endsWith(QStringLiteral("n/a")), qPrintable(annotation));
            }
            else
            {
                QCOMPARE(inspection.liveValues[channel].y, std::optional(double(rgb::colors[0][1][channel])));
                QVERIFY(!annotation.contains(QStringLiteral("n/a")));
            }
        }
        const auto lines = widget.inspectComparisonDeltaLines();
        QCOMPARE(readoutText(widget), lines.join(QLatin1Char('\n')));
        const int green = lines.indexOf(profile.series[1].name);
        QVERIFY(green >= 0 && green + 1 < lines.size());
        QCOMPARE(lines[green + 1].endsWith(QStringLiteral("n/a")), partial);
    }

    void projectionAxisRestoresCompletedComparisonReadout()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        AnalysisSeries x;
        x.role = AnalysisSeriesRole::ProjectionX;
        x.x = {0, 1, 2, 3};
        x.y = {1, 3, 5, 7};
        AnalysisSeries y;
        y.role = AnalysisSeriesRole::ProjectionY;
        y.x = {0, 2, 4, 6};
        y.y = {10, 20, 40, 80};
        data.series = {x, y};
        widget.setAnalysisDataset(data);
        PlotInteractionState state;
        state.axis = AnalysisSeriesRole::ProjectionX;
        state.mode = PlotInteractionMode::IntervalCompare;
        state.intervals = {{0, 1}, {2, 3}};
        QVERIFY(widget.setInteractionState(state));
        const auto xReadout = readoutText(widget);
        QVERIFY(xReadout.contains(QStringLiteral("Delta (B - A)")));
        QCOMPARE(xReadout, widget.rangeComparisonDeltaLines().join(QLatin1Char('\n')));
        QCOMPARE(widget.interactionState().intervalValues[0].mean, std::optional(2.));
        QCOMPARE(widget.interactionState().intervalValues[1].mean, std::optional(6.));

        // Real axis controls; no hover/mouse movement is needed to recompute completed comparisons.
        widget.m_projectionAxisYButton->click();
        QVERIFY(widget.interactionState().intervals.empty());
        QVERIFY(readoutText(widget).isEmpty());
        widget.m_projectionAxisXButton->click();
        QCOMPARE(widget.interactionState().intervals, state.intervals);
        QCOMPARE(readoutText(widget), xReadout);

        const auto xIntervals = state.intervals;
        state.axis = AnalysisSeriesRole::ProjectionY;
        state.intervals = {{0, 2}, {4, 6}};
        QVERIFY(widget.setInteractionState(state));
        const auto yReadout = readoutText(widget);
        QVERIFY(yReadout.contains(QStringLiteral("Delta (B - A)")));
        QVERIFY(yReadout != xReadout);
        QCOMPARE(widget.interactionState().intervalValues[0].mean, std::optional(15.));
        QCOMPARE(widget.interactionState().intervalValues[1].mean, std::optional(60.));
        widget.m_projectionAxisXButton->click();
        QCOMPARE(widget.interactionState().intervals, xIntervals);
        QCOMPARE(readoutText(widget), xReadout);
        widget.m_projectionAxisYButton->click();
        QCOMPARE(widget.interactionState().intervals, state.intervals);
        QCOMPARE(readoutText(widget), yReadout);
    }

    void liveToggleUsesAnalysisBand()
    {
        PlotViewWidget widget;
        widget.resize(800, 360);
        const auto original = widget.layoutMetrics().plotRect;
        auto* toggle = widget.findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
        QVERIFY(toggle);
        QSignalSpy modeSpy(&widget, &PlotViewWidget::liveModeRequested);
        widget.setLiveControlVisible(true);
        widget.setLiveControlState(false, true);
        widget.show();
        QCoreApplication::processEvents();
        QVERIFY(toggle->isVisible());
        QVERIFY(widget.layoutMetrics().plotRect.top() > original.top());
        QCOMPARE(toggle->text(), QStringLiteral("Live"));
        QVERIFY(widget.layoutMetrics().liveToggleRect.bottom() < widget.layoutMetrics().plotRect.top());
        QVERIFY(widget.layoutMetrics().liveToggleRect.right() < widget.layoutMetrics().inspectModeRect.left());
        const qreal anchor = widget.layoutMetrics().fitRect.right();
        toggle->click();
        QCOMPARE(modeSpy.count(), 1);
        QCOMPARE(modeSpy.takeFirst().at(0).toBool(), true);
        widget.setLiveControlState(true, false);
        QCOMPARE(widget.layoutMetrics().fitRect.right(), anchor);
        QVERIFY(toggle->isChecked());
        QCOMPARE(toggle->text(), QStringLiteral("Live"));
        QVERIFY(!toggle->isEnabled());
        widget.setLiveControlVisible(false);
        QVERIFY(toggle->isHidden());
        QCOMPARE(widget.layoutMetrics().plotRect, original);
    }

    void projectionAxisButtonsShareActionOverlayAndUseArrowCursor()
    {
        PlotViewWidget widget;
        widget.resize(900, 420);
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        AnalysisSeries horizontal;
        horizontal.name = QStringLiteral("Gray X");
        horizontal.role = AnalysisSeriesRole::ProjectionX;
        horizontal.x = {0.0, 1.0};
        horizontal.y = {1.0, 2.0};
        AnalysisSeries vertical = horizontal;
        vertical.name = QStringLiteral("Gray Y");
        vertical.role = AnalysisSeriesRole::ProjectionY;
        data.series = {horizontal, vertical};
        widget.setAnalysisDataset(data);
        widget.setLiveControlVisible(true);
        widget.setLiveControlState(false, true);
        widget.show();
        QCoreApplication::processEvents();

        auto* const xButton = widget.findChild<QToolButton*>(
            QStringLiteral("PlotViewProjectionXAxisButton"));
        auto* const yButton = widget.findChild<QToolButton*>(
            QStringLiteral("PlotViewProjectionYAxisButton"));
        auto* const liveToggle = widget.findChild<QCheckBox*>(
            QStringLiteral("PlotViewLiveToggle"));
        QVERIFY(xButton);
        QVERIFY(yButton);
        QVERIFY(liveToggle);
        QVERIFY(xButton->isVisible());
        QVERIFY(yButton->isVisible());
        QVERIFY(xButton->isCheckable());
        QVERIFY(yButton->isCheckable());
        QVERIFY(xButton->isChecked());
        QVERIFY(!yButton->isChecked());
        QCOMPARE(xButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(yButton->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(liveToggle->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(xButton->property("plotActionRole").toString(), QStringLiteral("action"));
        QCOMPARE(yButton->property("plotActionRole").toString(), QStringLiteral("action"));

        const PlotViewWidget::LayoutMetrics layout = widget.layoutMetrics();
        QVERIFY(layout.actionGroupRect.contains(layout.projectionXRect));
        QVERIFY(layout.actionGroupRect.contains(layout.projectionYRect));
        QVERIFY(layout.liveToggleRect.right() < layout.projectionXRect.left());
        QVERIFY(layout.actionGroupRect.contains(layout.inspectModeRect));
        QCOMPARE(xButton->geometry(), layout.projectionXRect.toAlignedRect());
        QCOMPARE(yButton->geometry(), layout.projectionYRect.toAlignedRect());
        QVERIFY(layout.projectionYRect.right() < layout.inspectModeRect.left());
        QCOMPARE(layout.fitRect.right(), layout.actionGroupRect.right() - 5.0);

        widget.updateHover(layout.plotRect.center().toPoint());
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);
        QTest::mouseClick(yButton, Qt::LeftButton);
        QCOMPARE(widget.m_projectionAxis, Qt::Vertical);
        QVERIFY(yButton->isChecked());
        QVERIFY(!xButton->isChecked());
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);

        widget.refreshAnalysisDataset(data);
        QVERIFY(yButton->isChecked());
        QVERIFY(!xButton->isChecked());

        QTest::mouseClick(xButton, Qt::LeftButton);
        QCOMPARE(widget.m_projectionAxis, Qt::Horizontal);
        QVERIFY(xButton->isChecked());
        QVERIFY(!yButton->isChecked());

        QTest::mouseClick(yButton, Qt::LeftButton);
        widget.setAnalysisDataset(data);
        QVERIFY(xButton->isChecked());
        QVERIFY(!yButton->isChecked());

        widget.setInteractionMode(PlotViewWidget::InteractionMode::IntervalCompare);
        widget.updateHover(widget.layoutMetrics().projectionXRect.center().toPoint());
        QCOMPARE(widget.cursor().shape(), Qt::ArrowCursor);
        widget.updateHover(widget.layoutMetrics().plotRect.center().toPoint());
        QCOMPARE(widget.cursor().shape(), Qt::IBeamCursor);
    }

    void sameToolRefreshKeepsProjectionSelectionsZoomAndActiveDrag()
    {
        PlotViewWidget widget;
        widget.resize(800, 360);
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        data.region.sourceId = QStringLiteral("live");
        data.region.id = 1;
        AnalysisSeries horizontal;
        horizontal.role = AnalysisSeriesRole::ProjectionX;
        horizontal.x = {0.0, 1.0, 2.0};
        horizontal.y = {2.0, 4.0, 6.0};
        AnalysisSeries vertical = horizontal;
        vertical.role = AnalysisSeriesRole::ProjectionY;
        data.series = {horizontal, vertical};
        widget.setAnalysisDataset(data);
        widget.m_pinnedInspectX = 0.5;
        widget.m_rangeSelections = {{0.0, 1.0}};
        widget.setProjectionAxis(Qt::Vertical);
        widget.m_pinnedInspectX = 1.5;
        widget.m_rangeSelections = {{1.0, 2.0}};
        widget.setViewRange({0.5, 1.8, 0.0, 20.0, true});
        widget.m_rangeDragActive = true;
        widget.m_rangeDragStartX = 0.5;
        widget.m_rangeDragCurrentX = 1.5;
        data.series[1].y = {10.0, 20.0, 30.0};
        widget.refreshAnalysisDataset(data);
        QCOMPARE(widget.m_projectionAxis, Qt::Vertical);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.front().minX, 1.0);
        QVERIFY(widget.m_rangeDragActive);
        QCOMPARE(widget.m_rangeDragCurrentX, std::optional<double>(1.5));
        QCOMPARE(widget.axisRange().minX, 0.5);
        QCOMPARE(widget.axisRange().maxX, 1.8);
        QCOMPARE(*widget.activeSeriesMeans().front(), 20.0);
        widget.setProjectionAxis(Qt::Horizontal);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(0.5));
        QCOMPARE(widget.m_rangeSelections.front().minX, 0.0);
    }

    void changedFieldRefreshResetsSelections()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.field = MeasurementFieldDescriptor{"depth", "Depth", "mm", MeasurementValueDomain::Calibrated,
                                                  MeasurementSampleKind::GridSample, 32};
        series.x = {0.0, 1.0};
        series.y = {1.0, 2.0};
        data.series = {series};
        widget.setAnalysisDataset(data);
        widget.m_pinnedInspectX = 0.5;
        widget.m_rangeSelections = {{0.0, 1.0}};
        widget.setViewRange({0.2, 0.8, 0.0, 4.0, true});
        widget.m_manualYRangeActive = true;
        data.series[0].field.unitSymbol = "px";
        data.series[0].field.domain = MeasurementValueDomain::Native;
        widget.refreshAnalysisDataset(data);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());
        QVERIFY(!widget.m_viewRangeActive);
        QVERIFY(!widget.m_manualYRangeActive);
    }

    void representationBitsOnlyRefreshPreservesState()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.field = MeasurementFieldDescriptor{"depth", "Depth", "mm", MeasurementValueDomain::Calibrated,
                                                  MeasurementSampleKind::GridSample, 32};
        series.x = {0.0, 1.0};
        series.y = {1.0, 2.0};
        data.series = {series};
        widget.setAnalysisDataset(data);
        widget.m_pinnedInspectX = 0.5;
        widget.m_rangeSelections = {{0.0, 1.0}};
        widget.setViewRange({0.2, 0.8, 0.0, 4.0, true});
        widget.m_manualYRangeActive = true;

        data.series[0].field.bitsPerSample = 12;
        widget.refreshAnalysisDataset(data);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(0.5));
        QCOMPARE(widget.m_rangeSelections.size(), 1);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
    }

    void nativeCodeBitsChangeResetsState()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.field = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Native,
                                                  MeasurementSampleKind::Pixel, 8};
        series.x = {0.0, 1.0};
        series.y = {1.0, 2.0};
        data.series = {series};
        widget.setAnalysisDataset(data);
        widget.m_pinnedInspectX = 0.5;
        widget.m_rangeSelections = {{0.0, 1.0}};
        widget.setViewRange({0.2, 0.8, 0.0, 4.0, true});
        widget.m_manualYRangeActive = true;

        data.series[0].field.bitsPerSample = 12;
        widget.refreshAnalysisDataset(data);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());
        QVERIFY(!widget.m_viewRangeActive);
        QVERIFY(!widget.m_manualYRangeActive);
    }

    void emptyHistogramRefreshPreservesStateOnlyForTheSameFields()
    {
        const MeasurementFieldDescriptor rangeField{
            "range", "Range", "mm", MeasurementValueDomain::Calibrated,
            MeasurementSampleKind::GridSample, 32};
        AnalysisDataset valid;
        valid.mode = AnalysisMode::Histogram;
        valid.region.sourceId = QStringLiteral("range");
        valid.region.id = 4;
        valid.xLabel = QStringLiteral("Range");
        valid.yLabel = QStringLiteral("Sample count");
        valid.xField = rangeField;
        valid.yField = MeasurementFieldDescriptor{"sample-count", "Sample count", "", MeasurementValueDomain::Native,
                                                  MeasurementSampleKind::Scalar, 64};
        valid.hasXRange = true;
        valid.minX = 0.0;
        valid.maxX = 4.0;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.field = rangeField;
        series.x = {0.5, 1.5, 2.5, 3.5};
        series.y = {1.0, 2.0, 3.0, 4.0};
        valid.series.push_back(series);
        AnalysisStatistics statistics;
        statistics.name = series.name;
        statistics.field = rangeField;
        statistics.count = 4;
        statistics.total = 4;
        valid.statistics.push_back(statistics);

        PlotViewWidget widget;
        widget.resize(720, 400);
        widget.setAnalysisDataset(valid);
        widget.setViewRange({0.5, 3.5, 0.0, 40.0, true});
        widget.m_manualYRange = {2.0, 30.0};
        widget.m_manualYRangeActive = true;
        widget.m_pinnedInspectX = 1.5;
        widget.m_rangeSelections = {{0.5, 1.5}, {2.5, 3.5}};

        AnalysisDataset empty = valid;
        empty.hasXRange = false;
        empty.series.clear();
        empty.statistics.front().count = 0;
        widget.refreshAnalysisDataset(empty);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        QCOMPARE(widget.m_rangeSelections[0].minX, 0.5);
        QCOMPARE(widget.m_rangeSelections[0].maxX, 1.5);
        QCOMPARE(widget.m_rangeSelections[1].minX, 2.5);
        QCOMPARE(widget.m_rangeSelections[1].maxX, 3.5);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        const PlotViewWidget::AxisRange emptyRange = widget.axisRange();
        QVERIFY(emptyRange.valid);
        QCOMPARE(emptyRange.minX, 0.5);
        QCOMPARE(emptyRange.maxX, 3.5);
        QCOMPARE(emptyRange.minY, 0.0);
        QCOMPARE(emptyRange.maxY, 40.0);
        widget.updateHover(QPoint(300, 160));
        QImage emptyPaint(widget.size(), QImage::Format_ARGB32_Premultiplied);
        widget.render(&emptyPaint);
        const PlotViewWidget::AxisRange repeatedViewRange = widget.axisRange();
        QCOMPARE(repeatedViewRange.minX, 0.5);
        QCOMPARE(repeatedViewRange.maxX, 3.5);
        QCOMPARE(repeatedViewRange.minY, 0.0);
        QCOMPARE(repeatedViewRange.maxY, 40.0);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        widget.refreshAnalysisDataset(empty);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        QCOMPARE(widget.axisRange().minX, 0.5);
        QCOMPARE(widget.axisRange().maxX, 3.5);

        widget.refreshAnalysisDataset(valid);
        QVERIFY(!widget.analysisData().series.isEmpty());
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        QCOMPARE(widget.axisRange().minX, 0.5);
        QCOMPARE(widget.axisRange().maxX, 3.5);

        widget.m_viewRangeActive = false;
        widget.m_manualYRange = {2.0, 30.0};
        widget.m_manualYRangeActive = true;
        widget.refreshAnalysisDataset(empty);
        const PlotViewWidget::AxisRange manualRange = widget.axisRange();
        QVERIFY(manualRange.valid);
        QCOMPARE(manualRange.minY, 2.0);
        QCOMPARE(manualRange.maxY, 30.0);
        widget.updateHover(QPoint(300, 160));
        widget.render(&emptyPaint);
        const PlotViewWidget::AxisRange repeatedManualRange = widget.axisRange();
        QCOMPARE(repeatedManualRange.minY, 2.0);
        QCOMPARE(repeatedManualRange.maxY, 30.0);
        QVERIFY(widget.m_manualYRangeActive);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        widget.refreshAnalysisDataset(valid);
        QVERIFY(widget.m_manualYRangeActive);
        QCOMPARE(widget.axisRange().minY, 2.0);
        QCOMPARE(widget.axisRange().maxY, 30.0);

        AnalysisDataset changedPopulatedField = valid;
        changedPopulatedField.xField = MeasurementFieldDescriptor{"intensity", "Intensity", "",
                                                                  MeasurementValueDomain::Native,
                                                                  MeasurementSampleKind::GridSample, 16};
        changedPopulatedField.xLabel = QStringLiteral("Intensity");
        changedPopulatedField.series.front().name = QStringLiteral("Intensity");
        changedPopulatedField.series.front().field = changedPopulatedField.xField;
        changedPopulatedField.statistics.front().name = QStringLiteral("Intensity");
        changedPopulatedField.statistics.front().field = changedPopulatedField.xField;
        widget.refreshAnalysisDataset(changedPopulatedField);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());
        QVERIFY(!widget.m_viewRangeActive);
        QVERIFY(!widget.m_manualYRangeActive);

        widget.setViewRange({0.75, 2.75, 0.0, 25.0, true});
        widget.m_manualYRange = {3.0, 20.0};
        widget.m_manualYRangeActive = true;
        widget.m_pinnedInspectX = 1.0;
        widget.m_rangeSelections = {{0.5, 1.5}};
        AnalysisDataset changedEmptyField = changedPopulatedField;
        changedEmptyField.hasXRange = false;
        changedEmptyField.series.clear();
        changedEmptyField.statistics.front().count = 0;
        widget.refreshAnalysisDataset(changedEmptyField);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.0));
        QCOMPARE(widget.m_rangeSelections.size(), 1);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        QCOMPARE(widget.axisRange().minX, 0.75);

        widget.refreshAnalysisDataset(empty);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());
        QVERIFY(!widget.m_viewRangeActive);
        QVERIFY(!widget.m_manualYRangeActive);
    }

    void plotValuesKeepTinyAndOffsetPrecision()
    {
        PlotViewWidget widget;
        const QString tiny = widget.formatAxisValue(1.0e-9);
        const QString nearbyTiny = widget.formatAxisValue(1.4e-9);
        QVERIFY(tiny != nearbyTiny);
        QVERIFY(tiny != QStringLiteral("0.000000"));
        QVERIFY(widget.formatAxisValue(1.4e-6) != widget.formatAxisValue(1.0e-6));
        // Neighbouring 1 nm steps stay apart, also where the value is nowhere near an integer.
        QCOMPARE(widget.formatAxisValue(1000.123456, 2.0e-6), QStringLiteral("1000.123456"));
        QCOMPARE(widget.formatAxisValue(1000.123457, 2.0e-6), QStringLiteral("1000.123457"));
        QCOMPARE(widget.formatAxisValue(1000.0, 2.0e-6), QStringLiteral("1000"));
        QCOMPARE(widget.formatAxisValue(2000000.00001, 1.0e-5), QStringLiteral("2000000.00001"));
        // A wide axis keeps its short ends.
        QCOMPARE(widget.formatAxisValue(1000.123456, 50.0), QStringLiteral("1000.1235"));
    }

    void lengthReadoutsShowOneNanometreOnAWideAxis()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.yUnit = GraphicsLengthUnit::Millimeter;
        AnalysisSeries series;
        series.name = QStringLiteral("s");
        series.x = {0.0, 10.000001, 20.0};
        series.y = {100.0, 101.234567, 103.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        QCOMPARE(widget.formatXReadout(10.000001), QStringLiteral("10.000001"));
        QCOMPARE(widget.formatYReadout(101.234567), QStringLiteral("101.234567"));
        QCOMPARE(widget.formatYReadout(101.234567 - 100.0), QStringLiteral("1.234567"));
        // Double rounding of a difference is not a value, and Float32 rounding is not a digit.
        QCOMPARE(widget.formatYDifference(100.3 - 100.2 - 0.1), widget.formatYReadout(0.0));
        QCOMPARE(widget.formatYReadout(static_cast<double>(123.456F)), QStringLiteral("123.456"));

        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(widget.formatYReadout(101234.567), QStringLiteral("101234.567"));
        // Without a unit the visible span decides.
        data.xUnit.reset();
        data.yUnit.reset();
        widget.setAnalysisDataset(data);
        QCOMPARE(widget.formatYReadout(101.234567), QStringLiteral("101.2346"));
    }

    void narrowAxisRangesAtOffsetKeepSpanAndDistinctTicks()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.name = QStringLiteral("s");
        series.x = {2.0e6, 2.0e6 + 1.0e-5};
        series.y = {2.0e6, 2.0e6 + 1.0e-6};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        const PlotViewWidget::AxisRange range = widget.axisRange();
        QVERIFY(std::abs((range.maxY - range.minY) - 1.0e-6) < 1.0e-9);
        const double spanX = range.maxX - range.minX;
        QVERIFY(widget.formatAxisValue(range.minX, spanX) != widget.formatAxisValue(range.maxX, spanX));
        const auto ticks = widget.yAxisTicks(range);
        QVERIFY(ticks.offset != 0.0);
        QCOMPARE(ticks.labels.size(), 6);
        QCOMPARE(QSet<QString>(ticks.labels.begin(), ticks.labels.end()).size(), 6);
        const QString annotation = widget.inspectXAnnotation(2.0e6 + 1.0e-5);
        QVERIFY2(annotation.contains(QStringLiteral("2000000.00001")), qPrintable(annotation));

        const auto fallback = widget.yAxisTicks({0, 2, 2.0, 2.0004, true});
        QCOMPARE(fallback.offset, 2.0);
        QCOMPARE(QSet<QString>(fallback.labels.begin(), fallback.labels.end()).size(), 6);
    }

    void closeValuesKeepDistinctReadouts()
    {
        PlotViewWidget widget;
        const auto distinct = [&](const double low, const double high) {
            const QString a = widget.formatAxisValue(low, high - low), b = widget.formatAxisValue(high, high - low);
            QVERIFY2(a != b, qPrintable(a + QStringLiteral(" / ") + b));
            QVERIFY(std::abs(a.toDouble() - low) <= (high - low) / 4.0);
            QVERIFY(std::abs(b.toDouble() - high) <= (high - low) / 4.0);
        };
        distinct(100.0, 100.0 + std::ldexp(1.0, -16)); // Both ends are Float32 values.
        distinct(1.0e-6, 1.000001e-6);
        distinct(1.0e-12, 1.000001e-12);
        distinct(static_cast<double>(1.0e-6F), static_cast<double>(std::nextafter(1.0e-6F, 1.0F)));
        // The digits that only show Float32 rounding stay hidden.
        QCOMPARE(widget.formatAxisValue(static_cast<double>(100.1F), 1.0e-5), QStringLiteral("100.1"));
        QCOMPARE(widget.formatAxisValue(static_cast<double>(1.0e-6F), 1.0e-12), QStringLiteral("1e-06"));
    }

    void smallValuesAreOnlyZeroAsRoundingOfADifference()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.name = QStringLiteral("s");
        series.x = {-1.0e9, 1.0e-5, 1.0e9};
        series.y = {-1.0e9, 1.0e-5, 1.0e9};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        QCOMPARE(widget.formatXReadout(1.0e-5).toDouble(), 1.0e-5);
        QCOMPARE(widget.formatYReadout(1.0e-5).toDouble(), 1.0e-5);
        QCOMPARE(widget.formatXDifference(1.0e-5).toDouble(), 0.0);

        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.xUnit = GraphicsLengthUnit::Millimeter;
        histogram.hasXRange = true;
        histogram.minX = 2.0e6;
        histogram.maxX = 2.0e6 + 1.0e-5;
        AnalysisSeries bins;
        bins.name = QStringLiteral("s");
        bins.hasExactBins = true;
        for (int index = 0; index < 100; ++index)
        {
            bins.x.push_back(2.0e6 + (index + 0.5) * 1.0e-7);
            bins.y.push_back(1.0);
        }
        for (int index = 0; index <= 100; ++index) bins.binEdges.push_back(2.0e6 + index * 1.0e-7);
        histogram.series.push_back(bins);
        widget.setAnalysisDataset(histogram);
        widget.updateHistogramBinPopupControls();
        const QString summary = widget.m_histogramBinSummaryLabel->text();
        QVERIFY2(summary.contains(QStringLiteral("Width: 1.0")) && summary.contains(QStringLiteral("e-07 mm")),
                 qPrintable(summary));

        // A width that is not a power of ten keeps more than its first digit.
        histogram.minX = 0.0;
        histogram.maxX = 3.0e-7;
        histogram.series.front().x = {0.75e-7, 2.25e-7};
        histogram.series.front().y = {1.0, 1.0};
        histogram.series.front().binEdges = {0.0, 1.5e-7, 3.0e-7};
        widget.setAnalysisDataset(histogram);
        widget.updateHistogramBinPopupControls();
        QVERIFY2(std::abs(widget.m_histogramBinWidthSpinBox->value() - 1.5e-7) < 1.0e-9,
                 qPrintable(widget.m_histogramBinWidthSpinBox->text() + QStringLiteral(" | ")
                            + widget.m_histogramBinSummaryLabel->text()));
    }

    void yTicksShareScientificScaleAndFiveGridDivisions()
    {
        PlotViewWidget widget;
        const auto large = widget.yAxisTicks({0, 2, 0, 5e6, true});
        QCOMPARE(large.exponent, 6);
        QCOMPARE(large.scaleLabel, QString::fromUtf8("×10⁶"));
        QCOMPARE(large.labels, QStringList({"0", "1", "2", "3", "4", "5"}));
        QCOMPARE(large.values.size(), 6);
        for (int i = 0; i < 6; ++i) QCOMPARE(large.values[i], i * 1e6);
        const auto small = widget.yAxisTicks({0, 2, 0, 5e-6, true});
        QCOMPARE(small.exponent, -6);
        QCOMPARE(small.scaleLabel, QString::fromUtf8("×10⁻⁶"));
        QCOMPARE(small.labels, large.labels);
        const auto negative = widget.yAxisTicks({0, 2, -5e6, 0, true});
        QCOMPARE(negative.labels, QStringList({"-5", "-4", "-3", "-2", "-1", "0"}));
        const auto narrow = widget.yAxisTicks({0, 2, 1e6, 1e6 + 0.005, true});
        QCOMPARE(narrow.offset, 1e6);
        QCOMPARE(QSet<QString>(narrow.labels.begin(), narrow.labels.end()).size(), 6);
        QVERIFY(narrow.scaleLabel.contains("+ 1000000"));
        const auto compact = widget.yAxisTicks({0, 2, 0, 44838, true});
        QCOMPARE(compact.labels, QStringList({"0", "0.8968", "1.794", "2.69", "3.587", "4.484"}));
        const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            widget.setAttribute(Qt::WA_TranslucentBackground, false);
            widget.setAttribute(Qt::WA_NoSystemBackground, false);
            widget.setAutoFillBackground(true);
            QPalette colors = widget.palette(); colors.setColor(QPalette::Window, Qt::white);
            widget.setPalette(colors);
            widget.resize(900, 400);
            AnalysisDataset data; data.mode = AnalysisMode::Histogram;
            data.xLabel = "Gray value"; data.yLabel = "Pixel count";
            AnalysisSeries series; series.name = "Gray";
            series.x = {0, 1, 2}; series.y = {1e4, 3e4, 4e4}; data.series.append(series);
            widget.setAnalysisDataset(data);
            QVERIFY(widget.setViewSettings({0, true, 0, 44838}));
            widget.show(); QApplication::processEvents();
            widget.updateHover(widget.mapToPlot(1, 3e4, widget.plotRect(), widget.axisRange()).toPoint());
            QDir().mkpath(captureDir);
            QVERIFY(widget.grab().save(captureDir + "/scientific-y-axis.png"));
        }
    }

    void yAxisGutterDoesNotFollowLiveDigitsOrMeanValues()
    {
        PlotViewWidget widget;
        widget.resize(900, 400);
        for (auto mode : {AnalysisMode::Histogram, AnalysisMode::LineProfile}) {
            QRectF fixedPlot;
            for (double maximum : {47.0, 99.0, 100.0, 9999.0, 10000.0, 5e6, 5e-6}) {
                AnalysisDataset data; data.mode = mode;
                AnalysisSeries series;
                series.x = {0, 1, 2}; series.y = {0, maximum / 3.0, maximum};
                data.series.append(series);
                widget.refreshAnalysisDataset(data);
                const auto layout = widget.layoutMetrics();
                if (fixedPlot.isNull()) fixedPlot = layout.plotRect;
                QCOMPARE(layout.plotRect, fixedPlot);
                QCOMPARE(layout.yTickRects.size(), 6);
                const auto range = widget.axisRange();
                const auto ticks = widget.yAxisTicks(range);
                for (int i = 0; i < 6; ++i) {
                    QVERIFY(layout.yTickRects[i].top() >= layout.plotRect.top());
                    QVERIFY(layout.yTickRects[i].bottom() <= layout.plotRect.bottom());
                    QVERIFY(QFontMetricsF(widget.font()).horizontalAdvance(ticks.labels[i]) <= layout.yTickRects[i].width());
                    if (i > 0 && i < 5) {
                        const qreal expected = layout.plotRect.bottom() - layout.plotRect.height() * i / 5.0;
                        QVERIFY(qAbs(layout.yTickRects[i].center().y() - expected) < 0.01);
                    }
                }
                QCOMPARE(layout.plotRect.top() - layout.yScaleRect.bottom(), 2.0);
                QVERIFY(layout.yScaleRect.top() >= 0.0);
                QCOMPARE(layout.maxYRect.left() - layout.yAxisLabelRect.right(), 6.0);
                QCOMPARE(layout.plotRect.left() - layout.maxYRect.right(), 6.0);
                QVERIFY(layout.yAxisLabelRect.left() >= 18.0);
                QVERIFY(layout.yAxisLabelRect.left() >= layout.yAxisLabelRect.width());
            }
        }
    }

    void inspectDrawsHorizontalGuideAtSelectedSampleAndClearsOnLeave()
    {
        PlotViewWidget widget;
        widget.setAttribute(Qt::WA_TranslucentBackground, false);
        widget.setAttribute(Qt::WA_NoSystemBackground, false);
        widget.setAutoFillBackground(true);
        widget.resize(900, 400);
        AnalysisDataset data; data.mode = AnalysisMode::Histogram;
        AnalysisSeries series; series.name = "Gray";
        series.x = {0, 1, 2}; series.y = {1, 4, 8}; data.series.append(series);
        widget.setAnalysisDataset(data);
        widget.show(); QApplication::processEvents();
        const QRectF plot = widget.plotRect();
        const QPoint selected = widget.mapToPlot(1, 4, plot, widget.axisRange()).toPoint();
        // Bounded logical rectangles sampled with grab(rect). At DPR > 1 a
        // logical band copied out of a full-widget grab addresses the wrong
        // physical pixels. Both bands stay clear of the crossing guide,
        // marker and point annotation.
        const QRect band(qRound(plot.right()) - 40, selected.y() - 2, 36, 5);
        const QRect verticalBand(selected.x() - 2, qRound(plot.bottom()) - 40, 5, 36);
        QVERIFY2(!band.isEmpty() && widget.rect().contains(band),
                 qPrintable(QStringLiteral("horizontal band (%1,%2 %3x%4) is empty or outside widget rect (%5,%6 %7x%8)")
                                .arg(band.x()).arg(band.y()).arg(band.width()).arg(band.height())
                                .arg(widget.rect().x()).arg(widget.rect().y())
                                .arg(widget.rect().width()).arg(widget.rect().height())));
        QVERIFY2(!verticalBand.isEmpty() && widget.rect().contains(verticalBand),
                 qPrintable(QStringLiteral("vertical band (%1,%2 %3x%4) is empty or outside widget rect (%5,%6 %7x%8)")
                                .arg(verticalBand.x()).arg(verticalBand.y())
                                .arg(verticalBand.width()).arg(verticalBand.height())
                                .arg(widget.rect().x()).arg(widget.rect().y())
                                .arg(widget.rect().width()).arg(widget.rect().height())));
        const qreal devicePixelRatio = widget.devicePixelRatioF();
        QVERIFY2(devicePixelRatio > 0.0, "widget devicePixelRatio must be positive");
        const auto grabBand = [&widget](const QRect& logicalRect) {
            return widget.grab(logicalRect).toImage();
        };
        const auto collectCaptureProblems = [&](const QImage& image, const QRect& logicalRect,
                                                const QString& label, QStringList& problems) {
            if (image.isNull())
                problems << QStringLiteral("%1 capture is null").arg(label);
            if (qAbs(image.devicePixelRatio() - devicePixelRatio) >= 0.01)
            {
                problems << QStringLiteral("%1 capture DPR %2 != widget DPR %3")
                                .arg(label).arg(image.devicePixelRatio()).arg(devicePixelRatio);
            }
            if (qAbs(image.width() - logicalRect.width() * devicePixelRatio) > 1.0
                || qAbs(image.height() - logicalRect.height() * devicePixelRatio) > 1.0)
            {
                problems << QStringLiteral("%1 capture %2x%3 does not match logical %4x%5 at DPR %6")
                                .arg(label).arg(image.width()).arg(image.height())
                                .arg(logicalRect.width()).arg(logicalRect.height())
                                .arg(devicePixelRatio);
            }
        };
        widget.updateHover(QPoint(0, 0));
        const QImage idleBand = grabBand(band);
        const QImage idleVerticalBand = grabBand(verticalBand);
        widget.updateHover(selected);
        QVERIFY(widget.m_hoverX.has_value());
        QCOMPARE(*widget.m_hoverX, 1.0);
        const QImage inspectedBand = grabBand(band);
        const QImage inspectedVerticalBand = grabBand(verticalBand);
        QEvent leave(QEvent::Leave); QApplication::sendEvent(&widget, &leave);
        QVERIFY(!widget.m_hoverX.has_value());
        const QImage clearedBand = grabBand(band);
        const QImage clearedVerticalBand = grabBand(verticalBand);
        QStringList captureProblems;
        collectCaptureProblems(idleBand, band, QStringLiteral("idle horizontal"), captureProblems);
        collectCaptureProblems(inspectedBand, band, QStringLiteral("inspected horizontal"), captureProblems);
        collectCaptureProblems(clearedBand, band, QStringLiteral("cleared horizontal"), captureProblems);
        collectCaptureProblems(idleVerticalBand, verticalBand, QStringLiteral("idle vertical"), captureProblems);
        collectCaptureProblems(inspectedVerticalBand, verticalBand, QStringLiteral("inspected vertical"), captureProblems);
        collectCaptureProblems(clearedVerticalBand, verticalBand, QStringLiteral("cleared vertical"), captureProblems);
        QVERIFY2(captureProblems.isEmpty(),
                 qPrintable(QStringLiteral("invalid bounded grabs: %1").arg(captureProblems.join(QStringLiteral("; ")))));
        qInfo("Inspect guide: widget DPR %f, selected logical (%d,%d), "
              "horizontal band logical (%d,%d %dx%d) physical %dx%d, "
              "vertical band logical (%d,%d %dx%d) physical %dx%d",
              devicePixelRatio, selected.x(), selected.y(),
              band.x(), band.y(), band.width(), band.height(),
              inspectedBand.width(), inspectedBand.height(),
              verticalBand.x(), verticalBand.y(), verticalBand.width(), verticalBand.height(),
              inspectedVerticalBand.width(), inspectedVerticalBand.height());
        QVERIFY2(inspectedBand != idleBand,
                 "horizontal guide did not change the selected-sample band");
        QVERIFY2(inspectedVerticalBand != idleVerticalBand,
                 "vertical guide did not change the selected-sample band");
        QCOMPARE(clearedBand, idleBand);
        QCOMPARE(clearedVerticalBand, idleVerticalBand);
        const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            widget.updateHover(selected);
            QVERIFY(widget.grab().save(captureDir + "/inspect-crosshair.png"));
        }
    }

    void axisTitlesUseTextOnlyFeedback_data()
    {
        QTest::addColumn<bool>("horizontal");
        QTest::newRow("Histogram X") << true;
        QTest::newRow("Y range") << false;
    }
    void axisTitlesUseTextOnlyFeedback()
    {
        QFETCH(bool, horizontal);
        PlotViewWidget widget;
        widget.resize(900, 360);
        const QColor hover(86, 139, 201), active(21, 72, 127);
        widget.setProperty("plotHoverColor", hover);
        widget.setProperty("plotActiveColor", active);
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xLabel = "Gray value"; data.yLabel = "Pixel count";
        AnalysisSeries series;
        series.name = "Gray"; series.x = {0, 1, 2}; series.y = {10, 20, 10};
        data.series.append(series);
        widget.setAnalysisDataset(data);
        widget.show(); QApplication::processEvents();
        const auto layout = widget.layoutMetrics();
        const QRect label = (horizontal ? layout.xLabelRect : layout.yAxisLabelRect).toAlignedRect();
        widget.updateHover(QPoint(0, 0));
        const QImage before = widget.grab(label).toImage();
        const auto containsColor = [](const QImage& image, const QColor& color) {
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (image.pixelColor(x, y) == color) return true;
            return false;
        };
        widget.updateHover(label.center());
        const QImage hovered = widget.grab(label).toImage();
        QVERIFY(containsColor(hovered, hover));
        // No wide X bubble or clipped Y frame may appear outside the text.
        for (const auto& point : {before.rect().topLeft(), before.rect().topRight(),
                                  before.rect().bottomLeft(), before.rect().bottomRight()})
            QCOMPARE(hovered.pixelColor(point), before.pixelColor(point));
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, label.center());
        QFrame* popup = horizontal ? widget.m_histogramBinPopup : widget.m_yRangePopup;
        QVERIFY(popup->isVisible());
        QVERIFY(containsColor(widget.grab(label).toImage(), active));
        popup->hide();
        widget.updateHover(QPoint(0, 0));
        QCOMPARE(widget.grab(label).toImage(), before);
        if (!horizontal) {
            QVERIFY(widget.setViewSettings({0, true, 0, 30}));
            QVERIFY(containsColor(widget.grab(label).toImage(), active));
        }
        const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            widget.updateHover(label.center());
            QVERIFY(widget.grab().save(captureDir + (horizontal ? "/axis-x-text-hover.png" : "/axis-y-text-active.png")));
        }
    }

    void unitlessPlotPresentationHasNoEmptyUnitText()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisSeries series;
        series.x = {0.0, 1.0};
        series.y = {10.0, 20.0};

        AnalysisDataset line;
        line.mode = AnalysisMode::LineProfile;
        line.xField = MeasurementFieldDescriptor{"range.path", "Distance from start", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::GridSample, 0};
        line.yField = MeasurementFieldDescriptor{"range", "Range", "", MeasurementValueDomain::Calibrated,
                                                 MeasurementSampleKind::GridSample, 0};
        line.xUnit = GraphicsLengthUnit::Unspecified;
        line.yUnit = GraphicsLengthUnit::Unspecified;
        line.lineCoordinateUnit = GraphicsLengthUnit::Unspecified;
        line.lineStartCoordinate = QPointF(1.0, 2.0);
        line.region.line = QLine(0, 0, 1, 0);
        line.series.push_back(series);
        widget.setAnalysisDataset(line);
        QCOMPARE(widget.xAxisLabel(), QStringLiteral("Distance from start"));
        QCOMPARE(widget.yAxisLabel(), QStringLiteral("Range"));
        const QString endpointTooltip = widget.m_lineStartLabel->toolTip();
        QVERIFY(endpointTooltip.contains(QStringLiteral("X 1,")));
        QVERIFY(endpointTooltip.contains(QStringLiteral("Y 2.")));
        QVERIFY(!endpointTooltip.contains(QStringLiteral("mm")));
        QVERIFY(!endpointTooltip.contains(QString::fromUtf8("µm")));

        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.xUnit = GraphicsLengthUnit::Unspecified;
        histogram.xField = MeasurementFieldDescriptor{"range", "Range", "", MeasurementValueDomain::Calibrated,
                                                      MeasurementSampleKind::GridSample, 0};
        histogram.hasXRange = true;
        histogram.minX = 10.0;
        histogram.maxX = 20.0;
        histogram.series.push_back(series);
        widget.setAnalysisDataset(histogram);
        widget.updateHistogramBinPopupControls();
        const QString summary = widget.m_histogramBinSummaryLabel->text();
        QString widthLine;
        for (const QString& textLine : summary.split(QLatin1Char('\n')))
            if (textLine.startsWith(QStringLiteral("Width:"))) widthLine = textLine;
        QVERIFY(!widthLine.isEmpty());
        QVERIFY(!widthLine.endsWith(QLatin1Char(' ')));
        QVERIFY(!widthLine.contains(QStringLiteral("mm")));
    }

    void histogramXAxisHoverColorsTextAndLeavesOtherPlotsUnchanged()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xLabel = QStringLiteral("Gray value");
        data.yLabel = QStringLiteral("Count");
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;
        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0, 2.0};
        series.y = {1.0, 2.0, 1.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);
        const QRect label = widget.layoutMetrics().xLabelRect.toAlignedRect();
        const QPoint point = label.center();
        widget.updateHover(QPoint(0, 0));
        const QImage before = widget.grab(label).toImage();
        widget.updateHover(point);
        QVERIFY(widget.m_xAxisHistogramHovered);
        QCOMPARE(widget.cursor().shape(), Qt::PointingHandCursor);
        const QImage hovered = widget.grab(label).toImage();
        QVERIFY(hovered != before); // Painted feedback, not only a cursor change.
        const QString captureDir = qEnvironmentVariable("GRAPHICSENGINE_TEST_CAPTURE_DIR");
        if (!captureDir.isEmpty())
        {
            QDir().mkpath(captureDir);
            QVERIFY(widget.grab().save(captureDir + "/histogram-x-axis-hover.png"));
        }
        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, point);
        QVERIFY(widget.m_histogramBinPopup->isVisible());
        widget.m_histogramBinPopup->hide();
        widget.updateHover(QPoint(0, 0));
        QVERIFY(!widget.m_xAxisHistogramHovered);
        QCOMPARE(widget.grab(label).toImage(), before);
        widget.updateHover(point);
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&widget, &leave);
        QVERIFY(!widget.m_xAxisHistogramHovered);

        data.mode = AnalysisMode::LineProfile;
        widget.setAnalysisDataset(data);
        widget.updateHover(widget.layoutMetrics().xLabelRect.center().toPoint());
        QVERIFY(!widget.m_xAxisHistogramHovered);
        QVERIFY(widget.cursor().shape() != Qt::PointingHandCursor);
        widget.updateHover(widget.layoutMetrics().yAxisLabelRect.center().toPoint());
        QVERIFY(widget.m_yAxisRangeHovered);
        QCOMPARE(widget.cursor().shape(), Qt::PointingHandCursor);
    }

    void clickPinsReferenceAndKeepsLiveInspection()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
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

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(350, 150));
        QTest::qWait(10);
        QVERIFY(widget.m_pinnedInspectX.has_value());
        QCOMPARE(*widget.m_pinnedInspectX, 1.0);
        const QStringList zeroDelta{
            QStringLiteral("Delta (B - A)"),
            QStringLiteral("X: 0.000000"),
            QStringLiteral("Y: 0.000000")};
        QCOMPARE(widget.inspectComparisonDeltaLines(), zeroDelta);
        QCOMPARE(readoutText(widget), zeroDelta.join(QLatin1Char('\n')));
        QCOMPARE(widget.inspectXAnnotation(*widget.m_pinnedInspectX),
                 QStringLiteral("X: 1.000"));
        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.front(),
                                            *widget.m_pinnedInspectX),
                 QStringLiteral("Y: 20.1235"));
        QCOMPARE(widget.inspectXYAnnotation(widget.m_data.series.front(),
                                             *widget.m_pinnedInspectX,
                                             QStringLiteral("A")),
                 QStringLiteral("A\tX: 1.000\n\tY: 20.1235"));

        // Deliver logical coordinates directly: offscreen cursor bounds depend on DPR.
        const QPointF position(600, 150);
        QMouseEvent move(QEvent::MouseMove, position, widget.mapToGlobal(position.toPoint()),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &move);
        QTest::qWait(10);
        QVERIFY(widget.m_hoverX.has_value());
        QCOMPARE(*widget.m_hoverX, 2.0);
        QCOMPARE(*widget.m_pinnedInspectX, 1.0);
        const QStringList movedDelta{
            QStringLiteral("Delta (B - A)"),
            QStringLiteral("X: 1.000"),
            QStringLiteral("Y: 10.1111")};
        QCOMPARE(widget.inspectComparisonDeltaLines(), movedDelta);
        QCOMPARE(readoutText(widget), movedDelta.join(QLatin1Char('\n')));

        QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(600, 150));
        QTest::qWait(10);
        QCOMPARE(*widget.m_pinnedInspectX, 2.0);
        QCOMPARE(widget.inspectXAnnotation(*widget.m_pinnedInspectX),
                 QStringLiteral("X: 2.000"));

        widget.setInteractionMode(PlotViewWidget::InteractionMode::IntervalCompare);
        QCOMPARE(*widget.m_pinnedInspectX, 2.0);
        widget.setInteractionMode(PlotViewWidget::InteractionMode::Inspect);
        QCOMPARE(*widget.m_pinnedInspectX, 2.0);
    }

    void dragKeepsPanWithoutCreatingReference()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0, 2.0};
        series.y = {10.0, 20.0, 30.0};
        data.series.push_back(series);

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        const QPoint start(350, 150);
        const QPoint end(430, 150);
        QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(&widget, end);
        QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, end);
        QTest::qWait(10);

        hoverMove(&widget, QPoint(600, 150));
        QTest::qWait(10);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(readoutText(widget).isEmpty());
    }

    void rangeCompareKeepsTheTwoMostRecentSelections()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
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

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        auto* moveButton = widget.findChild<QToolButton*>(QStringLiteral("PlotViewInspectModeButton"));
        auto* rangeButton = widget.findChild<QToolButton*>(QStringLiteral("PlotViewIntervalCompareModeButton"));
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
        QVERIFY(readoutText(widget).isEmpty());
        QCOMPARE(widget.m_rangeSelections.size(), 1);
        const QStringList rangeALines = widget.rangeAnnotationLines(
            widget.m_rangeSelections.front(), QStringLiteral("A"));
        QCOMPARE(rangeALines.front(), QStringLiteral("A"));
        QVERIFY(rangeALines.at(1).startsWith(QStringLiteral("X: ")));
        QVERIFY(rangeALines.at(1).contains(QStringLiteral("≤ x ≤")));
        QVERIFY(rangeALines.at(2).startsWith(QStringLiteral("Y (Mean): ")));
        const QString rangeAAnnotation = widget.rangeXYAnnotation(
            widget.m_rangeSelections.front(), QStringLiteral("A"));
        QVERIFY(rangeAAnnotation.startsWith(QStringLiteral("A\tX: ")));
        QVERIFY(rangeAAnnotation.contains(QStringLiteral("≤ x ≤")));
        QVERIFY(rangeAAnnotation.contains(QStringLiteral("\n\tY (Mean): ")));
        hoverMove(&widget, QPoint(420, 150));
        QTest::qWait(10);
        QVERIFY(readoutText(widget).isEmpty());

        dragRange(QPoint(500, 150), QPoint(614, 150));
        QVERIFY(readoutText(widget).contains(QStringLiteral("Delta (B - A)")));
        QVERIFY(readoutText(widget).contains(QStringLiteral("Y (Mean):")));
        QVERIFY(!readoutText(widget).contains(QStringLiteral("|")));
        QVERIFY(!readoutText(widget).contains(QStringLiteral("A: Coordinate")));
        QVERIFY(!readoutText(widget).contains(QStringLiteral("B: Coordinate")));
        hoverMove(&widget, QPoint(560, 150));
        QTest::qWait(10);
        QVERIFY(readoutText(widget).contains(QStringLiteral("Delta (B - A)")));

        dragRange(QPoint(170, 150), QPoint(270, 150));
        QCOMPARE(widget.m_rangeSelections.size(), 2);
        QVERIFY(readoutText(widget).contains(QStringLiteral("Delta (B - A)")));

        QVERIFY(clearButton->isEnabled());
        QTest::mouseClick(moveButton, Qt::LeftButton);
        QCOMPARE(widget.cursor().shape(), Qt::CrossCursor);
        QVERIFY(clearButton->isEnabled());

        QTest::mouseClick(rangeButton, Qt::LeftButton);
        hoverMove(&widget, QPoint(350, 150));
        QTest::qWait(10);
        QVERIFY(readoutText(widget).contains(QStringLiteral("Delta (B - A)")));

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

    void histogramInspectionUsesValueAndCountLabels()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xField = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Decoded,
                                                 MeasurementSampleKind::Pixel, 8};
        data.yField = MeasurementFieldDescriptor{"histogram.pixel-count", "Pixel count", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 0};
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0, 2.0};
        series.y = {10.0, 20.0, 30.0};
        data.series.push_back(series);

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        const QString inclusiveRange = widget.rangeAnnotationLines(
            {0.0, 2.0}, QStringLiteral("A")).at(1);
        QVERIFY(inclusiveRange.startsWith(QStringLiteral("X: ")));
        QVERIFY(inclusiveRange.contains(QStringLiteral("≤ x ≤")));
        QCOMPARE(widget.inspectXAnnotation(2.0), QStringLiteral("X: 2.000"));
        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.front(), 2.0),
                 QStringLiteral("Y (Pixel count): 30"));
        QVERIFY(readoutText(widget).isEmpty());
    }

    void intervalHoverUsesCurrentPlotAndLastMatchingRange()
    {
        PlotViewWidget widget;
        widget.resize(800, 400);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.x = {0, 1, 2, 3, 4};
        series.y = {2, 3, 4, 5, 6};
        data.series.append(series);
        widget.setAnalysisDataset(data);
        PlotInteractionState state;
        state.mode = PlotInteractionMode::IntervalCompare;
        state.intervals = {{0, 3}, {1, 4}};
        QVERIFY(widget.setInteractionState(state));
        widget.show();
        const QPoint overlap = widget.plotRect().center().toPoint();
        hoverMove(&widget, overlap);
        QCOMPARE(widget.m_hoveredRangeIndex, 1);
        hoverMove(&widget, QPoint(qRound(widget.plotRect().left()) + 10, overlap.y()));
        QCOMPARE(widget.m_hoveredRangeIndex, 0);

        // CursorChange is synchronous. The old canvas must not be used after a resize.
        struct ResizeOnCursorChange final : QObject
        {
            bool eventFilter(QObject* watched, QEvent* event) override
            {
                if (event->type() == QEvent::CursorChange)
                    static_cast<QWidget*>(watched)->resize(330, 400);
                return false;
            }
        } resizeOnCursorChange;
        widget.setCursor(Qt::ArrowCursor);
        widget.installEventFilter(&resizeOnCursorChange);
        widget.updateHover(overlap);
        QVERIFY(!widget.plotRect().contains(overlap));
        QCOMPARE(widget.m_hoveredRangeIndex, -1);
    }

    void histogramInspectShowsTheSelectedBinInterval()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xField = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Decoded,
                                                 MeasurementSampleKind::Pixel, 8};
        data.yField = MeasurementFieldDescriptor{"histogram.pixel-count", "Pixel count", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 0};
        data.hasXRange = true;
        data.minX = -0.5;
        data.maxX = 1.5;

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0};
        series.y = {400.0, 700.0};
        series.binEdges = {-0.5, 0.5, 1.5};
        series.binCounts = {4U, 7U};
        series.hasExactBins = true;
        series.hasIntegralSourceValues = true;
        series.hasDiscreteUnitBins = true;
        data.series.push_back(series);

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        QCOMPARE(widget.rangeAnnotationLines({-0.5, 1.5}, QStringLiteral("A")).at(1),
                 QStringLiteral("X: -0.5000 ≤ x < 1.500"));
        const QRectF plot = widget.plotRect();
        const PlotViewWidget::AxisRange range = widget.axisRange();
        const QPoint firstBinHover(
            qRound(widget.mapToPlot(-0.4, 0.0, plot, range).x()),
            qRound(plot.center().y()));
        widget.updateHover(firstBinHover);
        QCOMPARE(widget.m_hoverIndex, 0);
        QVERIFY(widget.m_hoverX.has_value());
        QCOMPARE(*widget.m_hoverX, 0.0);

        const QPoint secondBinHover(
            qRound(widget.mapToPlot(0.6, 0.0, plot, range).x()),
            qRound(plot.center().y()));
        widget.updateHover(secondBinHover);
        QCOMPARE(widget.m_hoverIndex, 1);
        QVERIFY(widget.m_hoverX.has_value());
        QCOMPARE(*widget.m_hoverX, 1.0);

        QCOMPARE(widget.inspectXAnnotation(*widget.m_hoverX),
                 QStringLiteral("X (center): 1"));
        QCOMPARE(widget.inspectXAnnotation(0.5), QStringLiteral("X (center): 1"));
        QCOMPARE(widget.inspectXAnnotation(1.5), QStringLiteral("X (center): 1"));
        const QStringList internalBoundaryRange = widget.rangeAnnotationLines(
            {0.5, 0.5}, QStringLiteral("A"));
        QCOMPARE(internalBoundaryRange.at(2), QStringLiteral("Pixel count: 7"));
        QCOMPARE(internalBoundaryRange.at(3), QStringLiteral("Bin count: 1"));
        const QStringList finalBoundaryRange = widget.rangeAnnotationLines(
            {1.5, 1.5}, QStringLiteral("B"));
        QCOMPARE(finalBoundaryRange.at(2), QStringLiteral("Pixel count: 7"));
        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.front(), *widget.m_hoverX),
                 QStringLiteral("Y (Pixel count): 7"));
        QCOMPARE(widget.inspectXYAnnotation(widget.m_data.series.front(),
                                             *widget.m_hoverX,
                                             QStringLiteral("B")),
                 QStringLiteral("B\tX (center): 1\n\tBin: 1"
                                "\n\tY (Pixel count): 7"));
        widget.m_pinnedInspectX = 0.0;
        widget.m_hoverX = 1.0;
        QCOMPARE(widget.inspectComparisonDeltaLines(),
                 QStringList({QStringLiteral("Delta (B - A)"),
                              QStringLiteral("X: 1"),
                              QStringLiteral("Y (Pixel count): 3")}));
        widget.m_rangeSelections = {{-0.5, 0.5}};
        AnalysisDataset recalculated = data;
        recalculated.series.front().binCounts = {8U, 9U};
        widget.setAnalysisDataset(recalculated);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(0.0));
        QCOMPARE(widget.m_rangeSelections.size(), 1);
        QCOMPARE(widget.m_rangeSelections.front().minX, -0.5);
        QVERIFY(readoutText(widget).isEmpty());
    }

    void histogramGroupedInspectKeepsIntervalBounds()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xField = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Decoded,
                                                 MeasurementSampleKind::Pixel, 8};
        data.yField = MeasurementFieldDescriptor{"histogram.pixel-count", "Pixel count", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 0};

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {1.0};
        series.y = {7.0};
        series.binEdges = {0.5, 1.5};
        series.binCounts = {7U};
        series.hasExactBins = true;
        series.hasIntegralSourceValues = true;
        series.hasDiscreteUnitBins = false;
        data.series.push_back(series);
        widget.setAnalysisDataset(data);

        QCOMPARE(widget.inspectXYAnnotation(widget.m_data.series.front(),
                                             1.0,
                                             QStringLiteral("A")),
                 QStringLiteral("A\tX: 1.000\n\tBin: 0.5000 ≤ X < 1.500"
                                "\n\tY (Pixel count): 7"));
    }

    void histogramRangeAnnotationsSeparateSourceAndDeltaValues()
    {
        PlotViewWidget widget;
        widget.resize(900, 420);

        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xField = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Decoded,
                                                 MeasurementSampleKind::Pixel, 16};
        data.yField = MeasurementFieldDescriptor{"histogram.pixel-count", "Pixel count", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 0};
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 65535.0;

        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x.reserve(256);
        series.y.fill(0.0, 256);
        for (int bin = 0; bin < 256; ++bin)
        {
            series.x.push_back((static_cast<double>(bin) + 0.5) * 256.0);
        }
        series.binEdges.reserve(257);
        series.binCounts.fill(0U, 256);
        for (int edge = 0; edge <= 256; ++edge)
        {
            series.binEdges.push_back(static_cast<double>(edge * 256));
        }
        series.hasExactBins = true;
        series.binCounts[42] = 1000U;
        series.binCounts[89] = 1U;
        series.binCounts[93] = 1U;
        series.binCounts[127] = 1U;
        series.binCounts[165] = 1U;
        data.series.push_back(series);

        widget.setAnalysisDataset(data);
        PlotViewWidget::AxisRange visibleRange;
        visibleRange.minX = -321.6447;
        visibleRange.maxX = 12379.4;
        visibleRange.minY = 0.0;
        visibleRange.maxY = 1.0;
        widget.setViewRange(visibleRange);
        widget.m_rangeSelections = {
            {18688.0, 48628.3501},
            {1536.0, 5911.8973}
        };

        const QStringList rangeA = widget.rangeAnnotationLines(
            widget.m_rangeSelections.front(), QStringLiteral("A"));
        QCOMPARE(rangeA.size(), 5);
        QCOMPARE(rangeA.at(0), QStringLiteral("A"));
        QCOMPARE(rangeA.at(1), QStringLiteral("X: 18688 ≤ x < 48628.3501"));
        QCOMPARE(rangeA.at(2), QStringLiteral("Pixel count: 4"));
        QCOMPARE(rangeA.at(3), QStringLiteral("Bin count: 117"));
        QCOMPARE(rangeA.at(4), QStringLiteral("Mean bin count: 0.03419"));
        QCOMPARE(widget.rangeXYAnnotation(widget.m_rangeSelections.front(),
                                          QStringLiteral("A")),
                 QStringLiteral("A\tX: 18688 ≤ x < 48628.3501"
                                "\n\tPixel count: 4"
                                "\n\tBin count: 117"
                                "\n\tMean bin count: 0.03419"));

        const QStringList rangeB = widget.rangeAnnotationLines(
            widget.m_rangeSelections.back(), QStringLiteral("B"));
        QCOMPARE(rangeB.size(), 5);
        QCOMPARE(rangeB.at(0), QStringLiteral("B"));
        QCOMPARE(rangeB.at(2), QStringLiteral("Pixel count: 0"));
        QCOMPARE(rangeB.at(4), QStringLiteral("Mean bin count: 0.000000"));

        const QStringList comparison = widget.rangeComparisonDeltaLines();
        QCOMPARE(comparison.size(), 4);
        QCOMPARE(comparison.at(0), QStringLiteral("Delta (B - A)"));
        QCOMPARE(comparison.at(1), QStringLiteral("Pixel count: -4"));
        QCOMPARE(comparison.at(2), QStringLiteral("Mean bin count: -0.03419"));
        QCOMPARE(comparison.at(3), QStringLiteral("Share (pp): -0.398406"));
        QVERIFY(!comparison.join(QLatin1Char('\n')).contains(QStringLiteral("A: Gray value")));
        QVERIFY(widget.isYRangeClipped(widget.axisRange()));
    }

    void manualYAxisRangeIsAppliedThroughPopup()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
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

        widget.setAnalysisDataset(data);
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

        const QPoint yAxisTitle = widget.layoutMetrics().yAxisLabelRect.center().toPoint();
        hoverMove(&widget, yAxisTitle);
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

    void manualYFieldTakesACompleteTypedNumber()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;
        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0, 1.0, 2.0};
        series.y = {-3.0, 0.0, 3.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        QVERIFY(widget.setViewSettings({0, true, -10.0, 10.0}));
        widget.show();
        QTest::qWait(10);
        widget.toggleYRangePopup();

        auto* const minimum = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewYRangeMinimumSpinBox"));
        QVERIFY(minimum != nullptr && minimum->isEnabled());
        minimum->setLocale(QLocale::c());
        minimum->selectAll();
        QTest::keyClicks(minimum, QStringLiteral("1.5"));
        QCOMPARE(minimum->cleanText(), QStringLiteral("1.5"));
        QCOMPARE(widget.viewSettings().minimum, -10.0);
        QTest::keyClick(minimum, Qt::Key_Return);
        QCOMPARE(widget.viewSettings().minimum, 1.5);
        QCOMPARE(widget.viewSettings().maximum, 10.0);
        QCOMPARE(minimum->value(), 1.5);
    }

    void histogramRefreshKeepsAnUnconfirmedBinEdit()
    {
        const auto histogram = [](const int bins) {
            AnalysisDataset data;
            data.mode = AnalysisMode::Histogram;
            data.hasXRange = true;
            data.minX = 0.0;
            data.maxX = 100.0;
            AnalysisSeries series;
            series.name = QStringLiteral("Range");
            const double width = 100.0 / bins;
            series.binEdges.push_back(0.0);
            for (int bin = 0; bin < bins; ++bin)
            {
                series.x.push_back((bin + 0.5) * width);
                series.y.push_back(1.0);
                series.binEdges.push_back((bin + 1) * width);
                series.binCounts.push_back(1U);
            }
            series.hasExactBins = true;
            data.series.push_back(series);
            return data;
        };
        PlotViewWidget widget;
        widget.resize(640, 360);
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.histogramBinMode = HistogramBinMode::FixedCount;
        request.bins = 4;
        widget.setAnalysisRequest(request);
        widget.setAnalysisDataset(histogram(4));
        widget.show();
        QTest::qWait(10);
        widget.toggleHistogramBinPopup();

        auto* const count = widget.findChild<QSpinBox*>(
            QStringLiteral("PlotViewHistogramBinCountSpinBox"));
        auto* const width = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewHistogramBinWidthSpinBox"));
        QVERIFY(count != nullptr && width != nullptr && count->isEnabled());
        QCOMPARE(count->value(), 4);
        QCOMPARE(width->value(), 25.0);
        QVector<int> requestedBins;
        connect(&widget, &PlotViewWidget::histogramBinSettingsRequested, this,
                [&requestedBins](const AnalysisRequest& settings) { requestedBins.push_back(settings.bins); });

        // A number that is being typed, or an emptied field, survives a Live result.
        count->setFocus();
        count->selectAll();
        QTest::keyClick(count, Qt::Key_Delete);
        widget.refreshAnalysisDataset(histogram(4));
        QCOMPARE(count->cleanText(), QString());
        QTest::keyClicks(count, QStringLiteral("2"));
        widget.refreshAnalysisDataset(histogram(4));
        QTest::keyClicks(count, QStringLiteral("0"));
        QCOMPARE(count->cleanText(), QStringLiteral("20"));
        QVERIFY(requestedBins.isEmpty());
        QTest::keyClick(count, Qt::Key_Return);
        QVERIFY(!requestedBins.isEmpty());
        QCOMPARE(requestedBins.constLast(), 20);

        // The confirmed field follows the results again, and so does the other field.
        widget.refreshAnalysisDataset(histogram(20));
        QCOMPARE(count->value(), 20);
        QCOMPARE(width->value(), 5.0);
        widget.refreshAnalysisDataset(histogram(10));
        QCOMPARE(count->value(), 10);

        // A step is confirmed like a typed number and is kept until then.
        count->stepUp();
        widget.refreshAnalysisDataset(histogram(10));
        QCOMPARE(count->value(), 11);

        // Reopening shows the displayed result.
        widget.toggleHistogramBinPopup();
        widget.toggleHistogramBinPopup();
        QCOMPARE(count->value(), 10);
    }

    void manualYPopupKeepsNarrowRangeAtOffset()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.region.shape = AnalysisRegionShape::Line;
        data.region.line = QLine(0, 0, 1, 0);
        AnalysisSeries series;
        series.name = QStringLiteral("s");
        series.x = {0.0, 1.0};
        series.y = {1000.0, 1000.000001};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);
        widget.toggleYRangePopup();
        auto* const mode = widget.findChild<QComboBox*>(
            QStringLiteral("PlotViewYRangeModeComboBox"));
        auto* const minimum = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewYRangeMinimumSpinBox"));
        auto* const maximum = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewYRangeMaximumSpinBox"));
        QVERIFY(mode != nullptr && minimum != nullptr && maximum != nullptr);
        QVERIFY(minimum->value() < maximum->value());
        QVERIFY2(minimum->decimals() >= 6, qPrintable(QString::number(minimum->decimals())));
        mode->setCurrentIndex(1);
        const PlotViewSettings settings = widget.viewSettings();
        QVERIFY2(settings.manualY, "Manual Y range lost a 1 nm span at a 1 m offset");
        QVERIFY(std::abs((settings.maximum - settings.minimum) - 1.0e-6) < 1.0e-12);
    }

    void histogramBinWidthSpinboxKeepsTinyWidth()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0e-7;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0e-7};
        series.y = {1.0, 1.0};
        series.binEdges = {0.0, 1.0e-7, 2.0e-7};
        series.binCounts = {1U, 1U};
        series.hasExactBins = true;
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        auto* const width = widget.findChild<QDoubleSpinBox*>(
            QStringLiteral("PlotViewHistogramBinWidthSpinBox"));
        QVERIFY(width != nullptr);
        QVERIFY2(width->decimals() >= 7, qPrintable(QString::number(width->decimals())));
        QVERIFY(std::abs(width->value() - 1.0e-7) < 1.0e-12);
    }

    void endpointAxisLabelsStayInsideThePlotSpan()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.hasXRange = true;
        data.minX = -123456.789;
        data.maxX = 987654.321;

        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {data.minX, data.maxX};
        series.y = {-98765.4321, 123456.789};
        data.series.push_back(series);

        widget.setAnalysisDataset(data);
        const PlotViewWidget::LayoutMetrics layout = widget.layoutMetrics();
        constexpr qreal tolerance = 0.001;

        QVERIFY(qAbs(layout.minXRect.left() - layout.plotRect.left()) < tolerance);
        QVERIFY(qAbs(layout.maxXRect.right() - layout.plotRect.right()) < tolerance);
        QVERIFY(qAbs(layout.maxYRect.top() - layout.plotRect.top()) < tolerance);
        QVERIFY(qAbs(layout.minYRect.bottom() - layout.plotRect.bottom()) < tolerance);
        QVERIFY(layout.minXRect.left() >= layout.plotRect.left() - tolerance);
        QVERIFY(layout.maxXRect.right() <= layout.plotRect.right() + tolerance);
        QVERIFY(layout.maxYRect.top() >= layout.plotRect.top() - tolerance);
        QVERIFY(layout.minYRect.bottom() <= layout.plotRect.bottom() + tolerance);
    }

    void multiSeriesAnnotationsKeepYAxisLabelAndSeriesIdentity()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.xField = MeasurementFieldDescriptor{"profile.distance", "Distance from start", "px",
                                                 MeasurementValueDomain::Decoded, MeasurementSampleKind::Pixel, 0};
        data.yField = MeasurementFieldDescriptor{"image.value", "Intensity", "counts", MeasurementValueDomain::Decoded,
                                                 MeasurementSampleKind::Pixel, 8};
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

        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.at(0), 2.0),
                 QStringLiteral("Y (counts) [Red]: 30.00"));
        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.at(1), 2.0),
                 QStringLiteral("Y (counts) [Green]: 60.00"));
        const QString rangeAnnotation = widget.rangeXYAnnotation(
            {0.0, 2.0}, QStringLiteral("A"));
        QCOMPARE(rangeAnnotation.count(QLatin1Char('\n')), 2);
        QVERIFY(rangeAnnotation.startsWith(QStringLiteral("A\tX (px): ")));
        QVERIFY(rangeAnnotation.contains(QStringLiteral("≤ x ≤")));
        QVERIFY(rangeAnnotation.contains(
            QStringLiteral("\n\tY (Mean) (counts) [Red]: 20.00")));
        QVERIFY(rangeAnnotation.contains(
            QStringLiteral("\n\tY (Mean) (counts) [Green]: 50.00")));
        widget.m_pinnedInspectX = 0.0;
        widget.m_hoverX = 2.0;
        QCOMPARE(widget.inspectComparisonDeltaLines(),
                 QStringList({QStringLiteral("Delta (B - A)"),
                              QStringLiteral("X (px): 2.000"),
                              QStringLiteral("Red"),
                              QStringLiteral("  Y (counts): 20.00"),
                              QStringLiteral("Green"),
                              QStringLiteral("  Y (counts): 20.00")}));
        QVERIFY(readoutText(widget).isEmpty());
    }

    void projectionInspectUsesMeanLabelsAndCenteredAnnotations()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        data.xField = MeasurementFieldDescriptor{"projection.x", "Position along ROI width", "px",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Pixel, 0};
        data.yField = MeasurementFieldDescriptor{"image.gray.mean", "Mean Gray value", "",
                                                 MeasurementValueDomain::Derived, MeasurementSampleKind::Pixel, 8};
        AnalysisSeries series;
        series.name = QStringLiteral("Gray X");
        series.role = AnalysisSeriesRole::ProjectionX;
        series.x = {0.5, 1.5, 2.5};
        series.y = {10.0, 12.0, std::numeric_limits<double>::quiet_NaN()};
        series.sampleCounts = {3U, 2U, 0U};
        series.totalSampleCounts = {4U, 2U, 5U};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);

        QCOMPARE(widget.inspectYAnnotation(widget.m_data.series.front(), 0.5),
                 QStringLiteral("Y (Mean): 10.00"));
        QCOMPARE(widget.inspectXYAnnotation(widget.m_data.series.front(),
                                             0.5,
                                             QStringLiteral("A")),
                 QStringLiteral("A\tX (px): 0.5000\n\tY (Mean): 10.00"
                                "\n\tN (valid/total): 3/4"));
        QCOMPARE(widget.inspectXYAnnotation(widget.m_data.series.front(),
                                             2.5,
                                             QStringLiteral("B")),
                 QStringLiteral("B\tX (px): 2.500\n\tY (Mean): n/a"
                                "\n\tN (valid/total): 0/5"));
        QCOMPARE(widget.axisRange().maxX, 2.5);
        widget.m_pinnedInspectX = 0.5;
        widget.m_rangeSelections = {{0.5, 1.5}};
        widget.setProjectionAxis(Qt::Vertical);
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());
        widget.m_pinnedInspectX = 1.5;
        widget.m_rangeSelections = {{1.5, 2.5}};
        widget.setProjectionAxis(Qt::Horizontal);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(0.5));
        QCOMPARE(widget.m_rangeSelections.size(), 1);
        QCOMPARE(widget.m_rangeSelections.front().minX, 0.5);
        widget.setProjectionAxis(Qt::Vertical);
        QCOMPARE(widget.m_pinnedInspectX, std::optional<double>(1.5));
        QCOMPARE(widget.m_rangeSelections.front().minX, 1.5);
        widget.setProjectionAxis(Qt::Horizontal);
        widget.m_pinnedInspectX = 0.5;
        widget.m_hoverX = 1.5;
        QVERIFY(widget.inspectComparisonDeltaLines().contains(QStringLiteral("Y (Mean): 2.000")));

        const QRectF plot(10.0, 10.0, 200.0, 100.0);
        const QPointF anchor(100.0, 60.0);
        const QVector<QRectF> candidates = widget.dataAnnotationCandidates(
            anchor, 80.0, 30.0, plot);
        QCOMPARE(candidates.size(), 4);
        QCOMPARE(candidates.front().center().x(), anchor.x());
        for (const QRectF& candidate : candidates)
        {
            QVERIFY(candidate.left() >= plot.left() + 5.0);
            QVERIFY(candidate.right() <= plot.right() - 5.0);
        }
    }

    void comparisonReadoutUsesCommonRightAnchor()
    {
        const auto verify = [](const AnalysisDataset& data, const bool projection)
        {
            PlotViewWidget widget;
            widget.resize(900, 420);
            widget.setAnalysisDataset(data);
            widget.show();
            widget.m_pinnedInspectX = 0.0;
            widget.m_hoverX = 1.0;
            widget.updateReadout();
            QTest::qWait(10);

            auto* const readout = widget.findChild<QWidget*>(QStringLiteral("PlotViewReadout"));
            QVERIFY(readout != nullptr);
            const PlotViewWidget::LayoutMetrics layout = widget.layoutMetrics();
            QCOMPARE(readout->geometry().right(), qRound(layout.actionGroupRect.right()) - 1);
            if (projection)
            {
                QVERIFY(layout.actionGroupRect.contains(layout.projectionXRect));
                QVERIFY(layout.actionGroupRect.contains(layout.projectionYRect));
            }
        };

        AnalysisDataset line;
        line.mode = AnalysisMode::LineProfile;
        line.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default,
                               {0.0, 1.0}, {1.0, 2.0}});
        verify(line, false);

        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default,
                                    {0.0, 1.0}, {1.0, 2.0}});
        verify(histogram, false);

        AnalysisDataset projectionData;
        projectionData.mode = AnalysisMode::ProjectionProfile;
        AnalysisSeries projectionSeries;
        projectionSeries.name = QStringLiteral("Gray X");
        projectionSeries.role = AnalysisSeriesRole::ProjectionX;
        projectionSeries.x = {0.0, 1.0};
        projectionSeries.y = {1.0, 2.0};
        projectionData.series.push_back(projectionSeries);
        verify(projectionData, true);
    }

    // GE-48: per-series summaries are computed once per data revision. New
    // data, a length-unit change, or a projection-axis toggle must never
    // reuse a stale mean, interval summary, or clipped flag.
    void summaryCachesFollowDataRevision()
    {
        PlotViewWidget widget;
        widget.resize(640, 360);

        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.hasXRange = true;
        data.minX = 0.0;
        data.maxX = 2.0;
        data.yUnit = GraphicsLengthUnit::Millimeter;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0, 2.0};
        series.y = {1.0, 2.0, 3.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.show();
        QTest::qWait(10);

        QCOMPARE(widget.activeSeriesMeans().size(), 1);
        QCOMPARE(*widget.activeSeriesMeans().front(), 2.0);
        const PlotViewWidget::XRangeSelection firstTwo{0.0, 1.0};
        QCOMPARE(*widget.activeRangeSummaries(firstTwo.minX, firstTwo.maxX).front().mean(), 1.5);
        PlotViewWidget::AxisRange tight = widget.axisRange();
        tight.minY = 0.0;
        tight.maxY = 3.5;
        QVERIFY(!widget.isYRangeClipped(tight));

        data.series.front().y = {10.0, 20.0, 30.0};
        widget.setAnalysisDataset(data);
        QCOMPARE(*widget.activeSeriesMeans().front(), 20.0);
        QCOMPARE(*widget.activeRangeSummaries(firstTwo.minX, firstTwo.maxX).front().mean(), 15.0);
        QVERIFY(widget.isYRangeClipped(tight)); // same range, new data
        QVERIFY(widget.rangeAnnotationLines(firstTwo, QStringLiteral("A")).join('\n')
                    .contains(QStringLiteral("15.0")));

        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(*widget.activeSeriesMeans().front(), 20000.0);
        QCOMPARE(*widget.activeRangeSummaries(firstTwo.minX, firstTwo.maxX).front().mean(), 15000.0);

        // More intervals than cache slots: every lookup is still exact.
        for (int index = 0; index < 12; ++index)
        {
            const double upper = static_cast<double>(index % 3);
            QCOMPARE(widget.activeRangeSummaries(0.0, upper).front().pointCount,
                     static_cast<std::uint64_t>(index % 3 + 1));
        }

        AnalysisDataset projection;
        projection.mode = AnalysisMode::ProjectionProfile;
        AnalysisSeries horizontal;
        horizontal.role = AnalysisSeriesRole::ProjectionX;
        horizontal.x = {0.0, 1.0};
        horizontal.y = {1.0, 3.0};
        AnalysisSeries vertical;
        vertical.role = AnalysisSeriesRole::ProjectionY;
        vertical.x = {0.0, 1.0};
        vertical.y = {100.0, 300.0};
        projection.series = {horizontal, vertical};
        widget.setAnalysisDataset(projection);
        QCOMPARE(*widget.activeSeriesMeans().front(), 2.0);
        widget.setProjectionAxis(Qt::Vertical);
        QCOMPARE(*widget.activeSeriesMeans().front(), 200.0);
        QCOMPARE(*widget.activeRangeSummaries(0.0, 1.0).front().mean(), 200.0);
        QTest::qWait(10); // paint with warm caches
    }

    void wheelZoomKeepsTheCursorValueAndFitRestoresTheDataRange()
    {
        PlotViewWidget widget;
        widget.resize(720, 400);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 2.5, 5.0, 7.5, 10.0};
        series.y = {1.0, 2.0, 3.0, 2.0, 1.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));

        const PlotViewWidget::AxisRange fitted = widget.axisRange();
        const QRectF plot = widget.plotRect();
        const QPointF cursor(plot.left() + plot.width() * 0.25, plot.center().y());
        const double cursorX = widget.plotToX(cursor.x(), plot, fitted);
        QWheelEvent zoomIn(cursor, widget.mapToGlobal(cursor), QPoint(), QPoint(0, 120),
                           Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&widget, &zoomIn);
        QVERIFY(zoomIn.isAccepted());
        QVERIFY(widget.m_viewRangeActive);
        const PlotViewWidget::AxisRange zoomed = widget.axisRange();
        QVERIFY(qFuzzyCompare(zoomed.maxX - zoomed.minX, (fitted.maxX - fitted.minX) / 1.2));
        QVERIFY(qAbs(widget.plotToX(cursor.x(), plot, zoomed) - cursorX) < 1e-9);
        QCOMPARE(zoomed.minY, fitted.minY);
        QCOMPARE(zoomed.maxY, fitted.maxY);

        QWheelEvent pan(cursor, widget.mapToGlobal(cursor), QPoint(), QPoint(0, -120),
                        Qt::NoButton, Qt::ShiftModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&widget, &pan);
        const PlotViewWidget::AxisRange panned = widget.axisRange();
        const double span = zoomed.maxX - zoomed.minX;
        QVERIFY(qFuzzyCompare(panned.maxX - panned.minX, span));
        QVERIFY(qAbs(panned.minX - (zoomed.minX + span * 0.1)) < 1e-9);

        widget.fitToData();
        QVERIFY(!widget.m_viewRangeActive);
        QCOMPARE(widget.axisRange().minX, fitted.minX);
        QCOMPARE(widget.axisRange().maxX, fitted.maxX);
    }

    void displayedSeriesStaySharedUntilUnitConversion()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.yUnit = GraphicsLengthUnit::Micrometer;
        data.hasXRange = true;
        data.minX = -0.5;
        data.maxX = 1.5;
        AnalysisSeries series;
        series.x = {0, 1};
        series.y = {1000, 2000};
        series.binEdges = {-0.5, 0.5, 1.5};
        data.series.append(series);
        widget.setAnalysisDataset(data);
        QVERIFY(widget.m_data.series.constData() == data.series.constData());
        widget.refreshAnalysisDataset(data);
        QVERIFY(widget.m_data.series.constData() == data.series.constData());

        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(widget.m_data.series.constFirst().x, QVector<double>({0, 1000}));
        QCOMPARE(widget.m_data.series.constFirst().binEdges, QVector<double>({-500, 500, 1500}));
        QCOMPARE(widget.m_data.minX, -500.0);
        QCOMPARE(widget.m_data.maxX, 1500.0);
        QCOMPARE(widget.m_data.series.constFirst().y, series.y);

        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(widget.m_data.series.constFirst().y, QVector<double>({1, 2}));
        QCOMPARE(widget.m_data.series.constFirst().x, series.x);
        QCOMPARE(widget.m_data.series.constFirst().binEdges, series.binEdges);
        QCOMPARE(widget.m_data.minX, data.minX);
        QCOMPARE(widget.m_data.maxX, data.maxX);
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Automatic);
        QVERIFY(widget.m_data.series.constData() == data.series.constData());
        QCOMPARE(widget.analysisData().series.constFirst().y, series.y);
    }

    void lengthUnitChangeRefreshKeepsZoomAndManualYRange()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.region.shape = AnalysisRegionShape::Line;
        data.region.id = 1;
        data.region.line = QLine(0, 0, 2, 0);
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.yUnit = GraphicsLengthUnit::Millimeter;
        data.xField = MeasurementFieldDescriptor{"range.path-distance", "Distance from start", "mm",
                                                 MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample,
                                                 0};
        data.yField = MeasurementFieldDescriptor{"range", "Range", "mm", MeasurementValueDomain::Calibrated,
                                                 MeasurementSampleKind::GridSample, 0};
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.field = data.yField;
        series.x = {0.0, 0.001, 0.002};
        series.y = {1.0, 1.001, 1.002};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        QVERIFY(widget.setViewSettings({0, true, 1.0005, 1.0015}));
        widget.setViewRange({0.0005, 0.0015, 1.0005, 1.0015, true});
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Nanometer);
        QVERIFY(widget.viewSettings().manualY);

        AnalysisDataset refreshed = data;
        refreshed.xUnit = GraphicsLengthUnit::Nanometer;
        refreshed.yUnit = GraphicsLengthUnit::Nanometer;
        refreshed.xField.unitSymbol = "nm";
        refreshed.yField.unitSymbol = "nm";
        refreshed.series.front().field = refreshed.yField;
        for (double& value : refreshed.series.front().x) value *= 1.0e6;
        for (double& value : refreshed.series.front().y) value *= 1.0e6;
        widget.refreshAnalysisDataset(refreshed);
        const PlotViewSettings settings = widget.viewSettings();
        QVERIFY2(settings.manualY, "A Live refresh after a unit change discarded the manual Y range");
        QVERIFY(std::abs(settings.minimum - 1000500.0) < 1e-6);
        QVERIFY(std::abs(settings.maximum - 1001500.0) < 1e-6);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(std::abs(widget.axisRange().minX - 500.0) < 1e-6);
        QVERIFY(std::abs(widget.axisRange().maxX - 1500.0) < 1e-6);
    }

    void lengthUnitChangeRefreshKeepsHistogramZoomAndManualYRange()
    {
        // A Range Histogram has the length on its X axis only, and its series name that field.
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.xField = MeasurementFieldDescriptor{"range", "Range", "mm", MeasurementValueDomain::Calibrated,
                                                 MeasurementSampleKind::GridSample, 0};
        data.yField = MeasurementFieldDescriptor{"histogram.count", "Count", "", MeasurementValueDomain::Derived,
                                                 MeasurementSampleKind::GridSample, 0};
        data.hasXRange = true;
        data.minX = 1.0;
        data.maxX = 3.0;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.field = data.xField;
        series.x = {1.5, 2.5};
        series.y = {4.0, 6.0};
        series.binEdges = {1.0, 2.0, 3.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        QVERIFY(widget.setViewSettings({0, true, 1.0, 5.0}));
        widget.setViewRange({1.5, 2.5, 1.0, 5.0, true});
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY(widget.viewSettings().manualY);
        QCOMPARE(widget.m_data.series.front().field.unitSymbol,
                 std::string(graphicsLengthUnitSymbol(GraphicsLengthUnit::Micrometer)));

        AnalysisDataset refreshed = data;
        refreshed.xUnit = GraphicsLengthUnit::Micrometer;
        refreshed.xField.unitSymbol = graphicsLengthUnitSymbol(GraphicsLengthUnit::Micrometer);
        refreshed.minX *= 1000.0;
        refreshed.maxX *= 1000.0;
        refreshed.series.front().field = refreshed.xField;
        for (double& value : refreshed.series.front().x) value *= 1000.0;
        for (double& value : refreshed.series.front().binEdges) value *= 1000.0;
        widget.refreshAnalysisDataset(refreshed);
        const PlotViewSettings settings = widget.viewSettings();
        QVERIFY2(settings.manualY, "A Live refresh after a unit change discarded the manual Y range");
        QCOMPARE(settings.minimum, 1.0);
        QCOMPARE(settings.maximum, 5.0);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(std::abs(widget.axisRange().minX - 1500.0) < 1e-6);
        QVERIFY(std::abs(widget.axisRange().maxX - 2500.0) < 1e-6);
    }

    void lengthUnitChangeConvertsZoomAndManualYRange()
    {
        PlotViewWidget widget;
        widget.resize(720, 400);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.xUnit = GraphicsLengthUnit::Millimeter;
        data.yUnit = GraphicsLengthUnit::Millimeter;
        AnalysisSeries series;
        series.name = QStringLiteral("Height");
        series.x = {0.0, 1.0, 2.0};
        series.y = {1.0, 2.0, 3.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Millimeter);
        widget.setViewRange({0.5, 1.5, 0.5, 3.5, true});
        QVERIFY(widget.setViewSettings({0, true, 0.5, 3.5, {}}));
        widget.m_pinnedInspectX = 1.0;
        widget.m_rangeSelections = {{0.5, 1.0}};

        widget.setLengthDisplayUnit(GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY(widget.m_viewRangeActive);
        QVERIFY(widget.m_manualYRangeActive);
        const PlotViewWidget::AxisRange range = widget.axisRange();
        QCOMPARE(range.minX, 500.0);
        QCOMPARE(range.maxX, 1500.0);
        QCOMPARE(range.minY, 500.0);
        QCOMPARE(range.maxY, 3500.0);
        QCOMPARE(widget.m_manualYRange.minY, 500.0);
        QCOMPARE(widget.m_manualYRange.maxY, 3500.0);
        // Interval and point selections are not converted; they are cleared.
        QVERIFY(!widget.m_pinnedInspectX.has_value());
        QVERIFY(widget.m_rangeSelections.isEmpty());

        widget.fitToData();
        QCOMPARE(widget.axisRange().minX, 0.0);
        QCOMPARE(widget.axisRange().maxX, 2000.0);
    }

    void emptySameDomainRefreshDropsZoomOnceAndAxisRangeOnlyReads()
    {
        PlotViewWidget widget;
        widget.resize(720, 400);
        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        data.region.sourceId = QStringLiteral("live");
        data.region.id = 2;
        AnalysisSeries series;
        series.name = QStringLiteral("Range");
        series.x = {0.0, 1.0, 2.0};
        series.y = {1.0, 2.0, 3.0};
        data.series.push_back(series);
        widget.setAnalysisDataset(data);
        widget.setViewRange({0.5, 1.5, 0.0, 4.0, true});
        widget.m_xPanActive = true; // a pan in progress skips the hover refresh

        AnalysisDataset empty = data;
        empty.series.front().x.clear();
        empty.series.front().y.clear();
        widget.refreshAnalysisDataset(empty);
        QVERIFY(!widget.m_viewRangeActive);
        QVERIFY(!widget.axisRange().valid);
        QVERIFY(!widget.viewSettings().manualY);

        // An empty line profile has no axis range for a zoom to keep.
        widget.m_xPanActive = false;
        widget.setViewRange({0.5, 1.5, 0.0, 4.0, true});
        QVERIFY(widget.m_viewRangeActive);
        const PlotViewWidget::AxisRange held = widget.axisRange();
        QCOMPARE(held.minX, 0.5);
        QVERIFY(widget.m_viewRangeActive); // reading the range changes no state

        widget.refreshAnalysisDataset(data);
        QVERIFY(widget.axisRange().valid);
        QCOMPARE(widget.axisRange().minX, 0.5);
        QCOMPARE(widget.axisRange().maxX, 1.5);
    }

    void finiteExtremePlotMeans()
    {
        const double large = 1e308;
        QCOMPARE(PlotSeriesSummary::finiteMean({-large, large}), std::optional<double>(0));
        QCOMPARE(PlotSeriesSummary::finiteMean({large, large}), std::optional<double>(large));
        AnalysisSeries series;
        series.x = {0, 1};
        series.y = {large, large};
        series.sampleCounts = {2, 3};
        series.totalSampleCounts = {3, 4};
        auto summary = PlotSeriesSummary::summarizeRange(series, 0, 1);
        QCOMPARE(summary.pointCount, std::uint64_t(2));
        QCOMPARE(summary.sampleCount, std::uint64_t(5));
        QCOMPARE(summary.totalSampleCount, std::uint64_t(7));
        QVERIFY(summary.mean().has_value());
        QCOMPARE(*summary.mean(), large);
        QVERIFY(std::isnan(summary.sum));
        series.y = {-large, large};
        summary = PlotSeriesSummary::summarizeRange(series, 0, 1);
        QVERIFY(summary.mean().has_value());
        QVERIFY(std::abs(*summary.mean() / large - 0.2) < 1e-14);
        QCOMPARE(static_cast<double>(summary.sum), large);
        series.sampleCounts = {3, 3};
        summary = PlotSeriesSummary::summarizeRange(series, 0, 1);
        QCOMPARE(summary.mean(), std::optional<double>(0));
        QCOMPARE(summary.sum, 0.0L);
    }

    void exactBinEdgesNeedOneEdgeMoreThanValues()
    {
        AnalysisSeries series;
        series.hasExactBins = true;
        series.x = {0.5, 1.5};
        series.y = {3.0, 4.0};
        series.binEdges = {0.0, 1.0, 2.0};
        QVERIFY(PlotSeriesSummary::hasExactBinEdges(series));

        AnalysisSeries notExact = series;
        notExact.hasExactBins = false;
        QVERIFY(!PlotSeriesSummary::hasExactBinEdges(notExact));

        AnalysisSeries missingEdge = series;
        missingEdge.binEdges = {0.0, 1.0};
        QVERIFY(!PlotSeriesSummary::hasExactBinEdges(missingEdge));

        // The value count, not x alone, decides: a shorter y leaves one value.
        AnalysisSeries shortY = series;
        shortY.y = {3.0};
        QVERIFY(!PlotSeriesSummary::hasExactBinEdges(shortY));
        shortY.binEdges = {0.0, 1.0};
        QVERIFY(PlotSeriesSummary::hasExactBinEdges(shortY));

        AnalysisSeries empty;
        empty.hasExactBins = true;
        empty.binEdges = {0.0};
        QVERIFY(!PlotSeriesSummary::hasExactBinEdges(empty));
    }

    void histogramSnapSkipsSeriesWithoutExactEdges()
    {
        PlotViewWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;

        AnalysisSeries exact;
        exact.name = QStringLiteral("Exact");
        exact.x = {0.0, 1.0};
        exact.y = {4.0, 7.0};
        exact.binEdges = {-0.5, 0.5, 1.5};
        exact.hasExactBins = true;
        data.series.push_back(exact);

        // Flagged exact, but one edge short: its edges must not attract the snap.
        AnalysisSeries shortEdges;
        shortEdges.name = QStringLiteral("Short");
        shortEdges.x = {0.0, 1.0};
        shortEdges.y = {2.0, 3.0};
        shortEdges.binEdges = {0.1, 0.9};
        shortEdges.hasExactBins = true;
        data.series.push_back(shortEdges);

        widget.setAnalysisDataset(data);
        QCOMPARE(widget.snapHistogramX(0.15), 0.5);
        QCOMPARE(widget.snapHistogramX(0.85), 0.5);
        QCOMPARE(widget.snapHistogramX(1.4), 1.5);
    }

    void hoverPicksTheNearestAnchorAcrossSeries()
    {
        PlotViewWidget widget;
        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;

        AnalysisSeries bins;
        bins.name = QStringLiteral("Bins");
        bins.x = {0.0, 1.0, 2.0};
        bins.y = {4.0, std::numeric_limits<double>::quiet_NaN(), 6.0};
        bins.binEdges = {-0.5, 0.5, 1.5, 2.5};
        bins.hasExactBins = true;
        histogram.series.push_back(bins);
        widget.setAnalysisDataset(histogram);

        // Inside a bin the hover anchors at its center.
        widget.selectHoverAtX(0.3);
        QCOMPARE(widget.m_hoverIndex, 0);
        QCOMPARE(widget.m_hoverX, std::optional<double>(0.0));
        widget.selectHoverAtX(2.4);
        QCOMPARE(widget.m_hoverIndex, 2);
        QCOMPARE(widget.m_hoverX, std::optional<double>(2.0));

        // A bin without a value does not hover, and no other series answers.
        widget.selectHoverAtX(1.1);
        QVERIFY(!widget.m_hoverX.has_value());

        AnalysisSeries samples;
        samples.name = QStringLiteral("Samples");
        samples.x = {0.9, 1.4};
        samples.y = {1.0, 2.0};
        AnalysisDataset withSamples = histogram;
        withSamples.series.push_back(samples);
        widget.setAnalysisDataset(withSamples);

        // The empty bin gives way to the plain series, whose nearest sample wins.
        widget.selectHoverAtX(1.1);
        QCOMPARE(widget.m_hoverIndex, 0);
        QCOMPARE(widget.m_hoverX, std::optional<double>(0.9));
        // A bin center closer than any sample wins over the samples.
        widget.selectHoverAtX(2.1);
        QCOMPARE(widget.m_hoverIndex, 2);
        QCOMPARE(widget.m_hoverX, std::optional<double>(2.0));
    }

    void comparedRangesAreTheTwoMostRecentOldestFirst()
    {
        using Range = PlotViewWidget::XRangeSelection;
        QVector<Range> selections;
        QVERIFY(PlotViewWidget::comparedRanges(selections).isEmpty());

        PlotViewWidget::appendComparedRange(selections, {1.0, 2.0});
        QCOMPARE(PlotViewWidget::comparedRanges(selections).size(), 1);
        QCOMPARE(PlotViewWidget::comparedRanges(selections).front().minX, 1.0);

        PlotViewWidget::appendComparedRange(selections, {3.0, 4.0});
        PlotViewWidget::appendComparedRange(selections, {5.0, 6.0});
        QCOMPARE(selections.size(), 2);
        QCOMPARE(selections[0].minX, 3.0); // the previous B becomes A
        QCOMPARE(selections[1].minX, 5.0);

        const QVector<Range> longer{{1.0, 2.0}, {3.0, 4.0}, {5.0, 6.0}};
        const QVector<Range> compared = PlotViewWidget::comparedRanges(longer);
        QCOMPARE(compared.size(), 2);
        QCOMPARE(compared[0].minX, 3.0);
        QCOMPARE(compared[1].minX, 5.0);
    }
};

QTEST_MAIN(PlotViewWidgetTests)

#include "PlotViewWidgetTests.moc"
