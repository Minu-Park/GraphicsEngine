#include "QtTestHangLimit.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/analysis/AnalysisPanelComposition.h"
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/analysis/AnalysisResultFactory.h"
#include "engine/analysis/LiveAnalysisBindings.h"
#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QAction>
#include <QAbstractItemView>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCheckBox>
#include <QDateTime>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QSignalSpy>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QtMath>
#include <QWidget>
#include <QtTest/QtTest>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace
{
/** One image page whose measured value the test sets; stands in for the owning viewer. */
struct LiveBindingFixture
{
    QWidget host;
    AnalysisPanelManager panel{&host};
    std::shared_ptr<const GraphicsFrame> frame = image();
    QVector<AnalysisRegion> regions{region()};
    double mean = 1.0;
    std::string field = "gray";
    bool fail = false;
    int calculations = 0;
    LiveAnalysisBindings bindings{LiveAnalysisBindings::Callbacks{
        [this](const QString& sourceId, QString* const resourceId)
        {
            if (sourceId != QStringLiteral("page")) return std::shared_ptr<const GraphicsFrame>{};
            *resourceId = QStringLiteral("image");
            return frame;
        },
        [this](const QString&) { return regions; },
        [this](const QString& sourceId, const AnalysisSourceKind kind, const std::optional<RangeFrameChannel> channel)
        { return MeasurementSnapshot::fromGraphicsFrame(frame, "image", kind, sourceId, channel); },
        [this](const MeasurementSnapshot&, AnalysisRequest& request)
        {
            ++calculations;
            if (fail) throw std::runtime_error("source cannot be measured");
            return data(request, mean, field);
        },
        []() { return false; },
        [](LiveAnalysisBindings::Diagnostic, quint64) {}}, panel};

    static std::shared_ptr<const GraphicsFrame> image()
    {
        QImage pixels(4, 2, QImage::Format_Grayscale8);
        pixels.fill(7);
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, pixels).value(), {});
        return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
    }

    static AnalysisRegion region()
    {
        AnalysisRegion region;
        region.id = 3;
        region.width = 2.0;
        region.height = 2.0;
        region.sourceId = QStringLiteral("page");
        return region;
    }

    static AnalysisDataset data(const AnalysisRequest& request, const double mean, const std::string& field = "gray")
    {
        AnalysisDataset data;
        data.mode = request.mode;
        data.region = request.region;
        AnalysisStatistics statistics;
        statistics.field.id = field;
        statistics.count = 1;
        statistics.mean = mean;
        data.statistics.push_back(statistics);
        return data;
    }

    static AnalysisResult result(const AnalysisMode mode, const double mean = 0.0)
    {
        AnalysisRequest request;
        request.mode = mode;
        request.region = region();
        MeasurementSnapshot snapshot;
        snapshot.sourceId = QStringLiteral("page");
        return AnalysisResultFactory::fromDataset(data(request, mean), request, snapshot);
    }

    static double shownMean(const PlotViewWidget& plot) { return plot.analysisData().statistics.front().mean; }
    static QCheckBox* toggle(const PlotViewWidget& plot)
    {
        return plot.findChild<QCheckBox*>(QStringLiteral("PlotViewLiveToggle"));
    }
};
}

class AnalysisPanelManagerTests final : public QObject
{
    Q_OBJECT

private slots:
    void analysisPanelCompositionDeclaresSharedStructure()
    {
        QWidget host;
        const AnalysisPanelComposition composition = composeAnalysisPanel(&host);
        QVERIFY(composition.panel);
        QVERIFY(composition.rootLayout);
        QVERIFY(composition.tabs);
        QCOMPARE(composition.panel->objectName(), QStringLiteral("AnalysisPanel"));
        QCOMPARE(composition.panel->minimumHeight(), 240);
        QCOMPARE(composition.rootLayout->objectName(), QStringLiteral("AnalysisPanelRootLayout"));
        QCOMPARE(composition.rootLayout->property("layoutRole").toString(), QStringLiteral("flush"));
        QCOMPARE(composition.tabs->objectName(), QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(composition.tabs->isMovable());
        QVERIFY(!composition.tabs->tabBar()->expanding());
        QCOMPARE(composition.rootLayout->itemAt(0)->widget(),
                 static_cast<QWidget*>(composition.tabs));

        // The runtime panel is the same composition, not a second layout.
        AnalysisPanelManager manager(&host);
        auto* panel = manager.widget();
        QCOMPARE(panel->objectName(), QStringLiteral("AnalysisPanel"));
        QCOMPARE(panel->minimumHeight(), 240);
        auto* root = panel->findChild<QLayout*>(QStringLiteral("AnalysisPanelRootLayout"));
        QVERIFY(root);
        QCOMPARE(root->property("layoutRole").toString(), QStringLiteral("flush"));
    }

    void measureTargetUsesShortSourceName_data()
    {
        QTest::addColumn<QString>("source");
        QTest::addColumn<QString>("display");
        QTest::newRow("windows") << QStringLiteral("C:/images/run/sample.png") << QStringLiteral("sample.png");
        QTest::newRow("backslashes") << QStringLiteral("C:\\images\\run\\sample.png") << QStringLiteral("sample.png");
        QTest::newRow("unix") << QStringLiteral("/data/run/sample.tiff") << QStringLiteral("sample.tiff");
        QTest::newRow("named-device") << QStringLiteral("camera-left") << QStringLiteral("camera-left");
        QTest::newRow("device-path") << QStringLiteral("C:/vendor/Producer.cti / Camera 1") << QStringLiteral("Camera 1");
    }

    void measureTargetUsesShortSourceName()
    {
        QFETCH(QString, source);
        QFETCH(QString, display);
        StatisticsTableWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 7;
        data.region.sourceId = source;
        data.statistics.push_back({QStringLiteral("Gray"), 1, 2., 2., 2., 0.});
        const auto key = data.region.key();
        for (bool live : {false, true}) {
            widget.setLiveControlsVisible(live);
            widget.setEntries({data}, key);
            const auto* table = widget.findChild<QTableWidget*>("AnalysisStatisticsTable");
            const auto* target = table->item(0, live ? 1 : 0);
            QCOMPARE(target->text(), display + QStringLiteral(" / R7"));
            QCOMPARE(target->toolTip(), source + QStringLiteral(" / R7"));
            QVERIFY(widget.analysisRegionKey() == key);
        }
        AnalysisDataset other = data;
        other.region.sourceId = QStringLiteral("/another/folder/") + display;
        widget.setEntries({data, other}, other.region.key());
        QVERIFY(widget.analysisRegionKey() == other.region.key());
        auto* table = widget.findChild<QTableWidget*>("AnalysisStatisticsTable");
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 1)->text(), table->item(1, 1)->text());
        QVERIFY(table->item(0, 1)->toolTip() != table->item(1, 1)->toolTip());
        auto* firstToggle = table->cellWidget(0, 0)->findChild<QCheckBox*>("AnalysisStatisticsLiveToggle");
        auto* secondToggle = table->cellWidget(1, 0)->findChild<QCheckBox*>("AnalysisStatisticsLiveToggle");
        QVERIFY(firstToggle);
        QVERIFY(secondToggle);
        QVERIFY(firstToggle->accessibleName() != secondToggle->accessibleName());
        QCOMPARE(firstToggle->accessibleName(), QStringLiteral("Live update for %1 / R7 Gray").arg(source));
        QCOMPARE(secondToggle->accessibleName(), QStringLiteral("Live update for %1 / R7 Gray").arg(other.region.sourceId));
    }

    void emptyMeasureHeadersKeepTheirColumnAlignment()
    {
        StatisticsTableWidget widget;
        auto* table = widget.findChild<QTableWidget*>("AnalysisStatisticsTable");
        QVERIFY(table);
        const auto verify = [table](int offset) {
            QCOMPARE(table->rowCount(), 0);
            for (int column = 0; column < table->columnCount(); ++column) {
                const int valueColumn = column - offset;
                const auto horizontal = table->horizontalHeaderItem(column)->textAlignment() & Qt::AlignHorizontal_Mask;
                QCOMPARE(horizontal, int(offset && column == 0 ? Qt::AlignHCenter : valueColumn >= 3 && valueColumn <= 7 ? Qt::AlignRight : Qt::AlignLeft));
            }
        };
        verify(0);
        widget.setEntries({});
        verify(0);
        widget.setLiveControlsVisible(true);
        verify(1);
        AnalysisDataset data;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1., 3., 2., 0.5});
        widget.setAnalysisDataset(data);
        widget.clearEntries();
        verify(1);
        widget.setLiveControlsVisible(false);
        verify(0);
    }

    void measureUpdatesRequireStableOwnerRegionAndField()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);
        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.region.sourceId = "source-a";
        data.statistics.push_back({QStringLiteral("R"), 1, 10., 10., 10., 0.});
        data.statistics.front().field.id = "image.r";
        manager.show(data);
        manager.show(data); // Same region and field, different result/row owner.
        auto* table = manager.widget()->findChild<QTableWidget*>("AnalysisStatisticsTable");
        QVERIFY(table);
        const auto first = manager.statisticsEntryIdAt(0);
        const auto second = manager.statisticsEntryIdAt(1);
        QVERIFY(!first.isNull());
        QVERIFY(first != second);
        const auto before = table->item(1, 6)->text();
        data.statistics.front().mean = 99.;
        QVERIFY(!manager.updateStatisticsEntryAt(-1, first, data));
        QVERIFY(!manager.updateStatisticsEntryAt(2, first, data));
        QVERIFY(!manager.updateStatisticsEntryAt(1, first, data));
        QVERIFY(!manager.updateStatisticsEntryAt(1, {}, data));
        auto wrong = data;
        wrong.region.sourceId = "source-b";
        QVERIFY(!manager.updateStatisticsEntryAt(1, second, wrong));
        wrong = data; wrong.region.id = 2;
        QVERIFY(!manager.updateStatisticsEntryAt(1, second, wrong));
        wrong = data; wrong.statistics.front().field.id = "image.g";
        QVERIFY(!manager.updateStatisticsEntryAt(1, second, wrong));
        wrong = data; wrong.statistics.append(wrong.statistics.front());
        QVERIFY(!manager.updateStatisticsEntryAt(1, second, wrong));
        QCOMPARE(table->item(1, 6)->text(), before);
        QVERIFY(manager.updateStatisticsEntryAt(1, second, data));
        QCOMPARE(table->item(1, 6)->text().toDouble(), 99.);
        auto* statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        statistics->removeEntryAt(0);
        QCOMPARE(manager.statisticsEntryIdAt(0), second);
        QVERIFY(!manager.updateStatisticsEntryAt(0, first, data));
        QVERIFY(manager.updateStatisticsEntryAt(0, second, data));
    }

    void measureRemovalBatchesPublishOneSurvivingOwnerMap()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);
        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.sourceId = "source-a";
        data.region.id = 7;
        data.statistics.push_back({QStringLiteral("R"), 1, 10., 10., 10., 0.});
        data.statistics.push_back({QStringLiteral("G"), 1, 20., 20., 20., 0.});
        const auto make = [&]() {
            AnalysisRequest request; request.mode = data.mode; request.region = data.region;
            return std::make_shared<const AnalysisResult>(
                AnalysisResultFactory::fromDataset(data, request, MeasurementSnapshot{}));
        };
        const auto a = make();
        data.region.id = 8;
        const auto b = make();
        data.region.sourceId = "source-b"; data.region.id = 7;
        const auto c = make();
        manager.show(a); manager.show(b); manager.show(c);
        const auto a0 = manager.statisticsEntryIdAt(0);
        const auto a1 = manager.statisticsEntryIdAt(1);
        const auto c0 = manager.statisticsEntryIdAt(4);
        const auto c1 = manager.statisticsEntryIdAt(5);
        QVector<QHash<QUuid, int>> events;
        connect(&manager, &AnalysisPanelManager::statisticsRowsReindexed, this,
            [&](const QHash<QUuid, int>& rows) {
                for (auto it = rows.cbegin(); it != rows.cend(); ++it)
                    QCOMPARE(manager.statisticsEntryIdAt(it.value()), it.key());
                events.append(rows);
            });
        QVERIFY(manager.closeResultViews(b->resultId));
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.back(), (QHash<QUuid, int>{{a0, 0}, {a1, 1}, {c0, 2}, {c1, 3}}));
        QVERIFY(!manager.closeResultViews(b->resultId));
        QCOMPARE(events.size(), 1);
        manager.closeRegion(a->region.key());
        QCOMPARE(events.size(), 2);
        QCOMPARE(events.back(), (QHash<QUuid, int>{{c0, 0}, {c1, 1}}));
        QVERIFY(manager.closeResultViews(c->resultId));
        QCOMPARE(events.size(), 3);
        QVERIFY(events.back().isEmpty());
        QVERIFY(!manager.hasAnalysis());
        manager.closeAll();
        QCOMPARE(events.size(), 3);
        manager.show(a);
        manager.widget()->findChild<StatisticsTableWidget*>()->clearEntries();
        QCOMPARE(events.size(), 4);
        QVERIFY(events.back().isEmpty());
        manager.closeAll();
        QCOMPARE(events.size(), 4);
        manager.show(a);
        manager.closeAll();
        QCOMPARE(events.size(), 5);
        QVERIFY(events.back().isEmpty());
    }

    void f3DetachAndRebindTabResultsWithoutLeakOrDuplication()
    {
        QWidget originHost;
        QWidget detachedHost;
        AnalysisPanelManager originPanel(&originHost);
        AnalysisPanelManager detachedPanel(&detachedHost);

        const auto makePlotData = [](AnalysisMode mode, const QString& sourceId, const QString& title)
        {
            AnalysisDataset data;
            data.mode = mode;
            data.title = title;
            data.region.id = 1;
            data.region.shape = mode == AnalysisMode::LineProfile ? AnalysisRegionShape::Line : AnalysisRegionShape::Rectangle;
            data.region.sourceId = sourceId;
            data.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default, {0.0, 1.0}, {1.0, 2.0}});
            return data;
        };
        const auto makeMeasureData = [](const QString& sourceId, const double mean)
        {
            AnalysisDataset data;
            data.mode = AnalysisMode::Measure;
            data.title = QStringLiteral("Measure");
            data.region.id = 1;
            data.region.shape = AnalysisRegionShape::Rectangle;
            data.region.sourceId = sourceId;
            data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, mean, 0.5});
            return data;
        };
        const auto makeResult = [](const AnalysisDataset& data, const QString& sourceId)
        {
            AnalysisResult result;
            result.resultId = QUuid::createUuid();
            result.mode = data.mode;
            result.region = data.region;
            result.request.mode = data.mode;
            result.request.region = data.region;
            result.title = data.title;
            result.source.sourceId = sourceId;
            result.dataset = std::make_shared<const AnalysisDataset>(data);
            return std::make_shared<const AnalysisResult>(std::move(result));
        };

        const auto tabAPlot = makeResult(makePlotData(AnalysisMode::LineProfile, QStringLiteral("page.1.1"), QStringLiteral("Line Profile")), QStringLiteral("page.1.1"));
        const auto tabAMeasure = makeResult(makeMeasureData(QStringLiteral("page.1.1"), 2.0), QStringLiteral("page.1.1"));
        const auto tabBPlot = makeResult(makePlotData(AnalysisMode::Histogram, QStringLiteral("page.2.1"), QStringLiteral("Histogram")), QStringLiteral("page.2.1"));
        const auto tabBMeasure = makeResult(makeMeasureData(QStringLiteral("page.2.1"), 4.0), QStringLiteral("page.2.1"));
        const auto snapshot = makeResult(makeMeasureData(QStringLiteral(""), 6.0), QStringLiteral(""));
        const QVector<AnalysisResultPtr> tabAResults{tabAPlot, tabAMeasure};

        const auto tabsOf = [](AnalysisPanelManager& panel)
        {
            return panel.widget()->findChild<QTabWidget*>(QStringLiteral("AnalysisPanelTabs"));
        };
        const auto measureTableOf = [](AnalysisPanelManager& panel)
        {
            return panel.widget()->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        };

        originPanel.show(tabAPlot);
        originPanel.show(tabAMeasure);
        originPanel.show(tabBPlot);
        originPanel.show(tabBMeasure);
        originPanel.show(snapshot);
        QVERIFY(originPanel.hasResultView(tabAPlot->resultId));
        QVERIFY(originPanel.hasResultView(tabBPlot->resultId));
        QVERIFY(originPanel.hasResultView(snapshot->resultId));
        QCOMPARE(originPanel.presentedResultIds().size(), 5);
        QCOMPARE(measureTableOf(originPanel)->rowCount(), 3);
        const QUuid tabBEntryId = originPanel.statisticsEntryIdAt(1);
        const QUuid snapshotEntryId = originPanel.statisticsEntryIdAt(2);
        QVERIFY(!tabBEntryId.isNull() && !snapshotEntryId.isNull() && tabBEntryId != snapshotEntryId);

        QSignalSpy reindexedSpy(&originPanel, &AnalysisPanelManager::statisticsRowsReindexed);
        const QVector<QUuid> movedIds = originPanel.closeResultsForSource(QStringLiteral("page.1.1"));
        QVERIFY((movedIds == QVector<QUuid>{tabAPlot->resultId, tabAMeasure->resultId}));
        QCOMPARE(reindexedSpy.count(), 1);
        QVERIFY(!originPanel.hasResultView(tabAPlot->resultId));
        QVERIFY(!originPanel.hasResultView(tabAMeasure->resultId));
        QVERIFY(originPanel.hasResultView(tabBPlot->resultId));
        QVERIFY(originPanel.hasResultView(tabBMeasure->resultId));
        QVERIFY(originPanel.hasResultView(snapshot->resultId));
        QVERIFY((originPanel.presentedResultIds() == QVector<QUuid>{tabBPlot->resultId, tabBMeasure->resultId, snapshot->resultId}));
        QCOMPARE(measureTableOf(originPanel)->rowCount(), 2);
        QCOMPARE(originPanel.statisticsEntryIdAt(0), tabBEntryId);
        QCOMPARE(originPanel.statisticsEntryIdAt(1), snapshotEntryId);

        detachedPanel.presentResults(tabAResults);
        QVERIFY(detachedPanel.hasResultView(tabAPlot->resultId));
        QVERIFY(detachedPanel.hasResultView(tabAMeasure->resultId));
        QVERIFY(!detachedPanel.hasResultView(tabBPlot->resultId));
        QVERIFY(!detachedPanel.hasResultView(tabBMeasure->resultId));
        QVERIFY(!detachedPanel.hasResultView(snapshot->resultId));
        QVERIFY((detachedPanel.presentedResultIds() == QVector<QUuid>{tabAPlot->resultId, tabAMeasure->resultId}));
        QCOMPARE(tabsOf(detachedPanel)->count(), 2);
        QCOMPARE(measureTableOf(detachedPanel)->rowCount(), 1);

        detachedPanel.presentResults({nullptr, tabAPlot, tabAMeasure});
        QVERIFY((detachedPanel.presentedResultIds() == QVector<QUuid>{tabAPlot->resultId, tabAMeasure->resultId}));
        QCOMPARE(tabsOf(detachedPanel)->count(), 2);
        QCOMPARE(measureTableOf(detachedPanel)->rowCount(), 1);

        const QVector<QUuid> backIds = detachedPanel.closeResultsForSource(QStringLiteral("page.1.1"));
        QVERIFY((backIds == QVector<QUuid>{tabAPlot->resultId, tabAMeasure->resultId}));
        QVERIFY(!detachedPanel.hasAnalysis());
        QVERIFY(detachedPanel.presentedResultIds().isEmpty());

        originPanel.presentResults(tabAResults);
        QVERIFY(originPanel.hasAnalysis());
        QVERIFY(originPanel.hasResultView(tabAPlot->resultId));
        QVERIFY(originPanel.hasResultView(tabAMeasure->resultId));
        QVERIFY(originPanel.hasResultView(tabBPlot->resultId));
        QVERIFY(originPanel.hasResultView(tabBMeasure->resultId));
        QVERIFY(originPanel.hasResultView(snapshot->resultId));
        QCOMPARE(originPanel.presentedResultIds().size(), 5);
        QCOMPARE(tabsOf(originPanel)->count(), 3);
        QCOMPARE(measureTableOf(originPanel)->rowCount(), 3);
        QCOMPARE(originPanel.statisticsEntryIdAt(0), tabBEntryId);
        QCOMPARE(originPanel.statisticsEntryIdAt(1), snapshotEntryId);
        const QUuid reboundEntryId = originPanel.statisticsEntryIdAt(2);
        QVERIFY(!reboundEntryId.isNull() && reboundEntryId != tabBEntryId && reboundEntryId != snapshotEntryId);

        originPanel.presentResults(tabAResults);
        QCOMPARE(originPanel.presentedResultIds().size(), 5);
        QCOMPARE(measureTableOf(originPanel)->rowCount(), 3);

        const QVector<QUuid> untaggedIds = originPanel.closeResultsForSource(QStringLiteral(""));
        QVERIFY(untaggedIds == QVector<QUuid>{snapshot->resultId});
        QVERIFY(!originPanel.hasResultView(snapshot->resultId));
        QVERIFY(originPanel.hasResultView(tabAPlot->resultId));
        QVERIFY(originPanel.hasResultView(tabBPlot->resultId));
    }

    void exactResultViewsAreIdempotentAndKeepOtherMeasureRows()
    {
        QWidget host; AnalysisPanelManager manager(&host);
        AnalysisDataset data; data.mode = AnalysisMode::Measure; data.region.id = 1;
        data.region.sourceId = "same-source"; data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        const auto make = [&]() {
            AnalysisRequest request; request.mode = data.mode; request.region = data.region;
            return std::make_shared<const AnalysisResult>(AnalysisResultFactory::fromDataset(data, request, MeasurementSnapshot{}));
        };
        const auto a = make(); const auto b = make();
        manager.show(a); manager.show(a); manager.show(b);
        auto* table = manager.widget()->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable")); QVERIFY(table);
        QCOMPARE(table->rowCount(), 2);
        QVERIFY(manager.closeResultViews(a->resultId)); QCOMPARE(table->rowCount(), 1);
        QVERIFY(!manager.closeResultViews(a->resultId)); QCOMPARE(table->rowCount(), 1);
        manager.show(b); QCOMPARE(table->rowCount(), 1);
        manager.show(a); QCOMPARE(table->rowCount(), 2);
        QVERIFY(manager.closeResultViews(b->resultId)); QCOMPARE(table->rowCount(), 1);
        QVERIFY(manager.closeResultViews(a->resultId)); QVERIFY(!manager.hasAnalysis());
    }

    void presentationObserverReceivesTheNativeViewAndImmutableResult()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);
        AnalysisResultPtr observed;
        QWidget* observedView = nullptr;
        connect(&manager, &AnalysisPanelManager::resultPresented,
                [&](AnalysisResultPtr result, QWidget* view) { observed = result; observedView = view; });
        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        manager.show(data);
        QVERIFY(observed && observed->isReady());
        QCOMPARE(observed->region.id, std::uint64_t(1));
        QCOMPARE(observedView, manager.widget()->findChild<QTabWidget*>()->currentWidget());
        QVERIFY(qobject_cast<StatisticsTableWidget*>(observedView));
        manager.closeAll();
        QCOMPARE(observed->dataset->statistics.front().mean, 2.0);
    }

    void statisticsLifecycle()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset line;
        line.mode = AnalysisMode::LineProfile;
        line.title = QStringLiteral("Line Profile");
        line.region.id = 1;
        line.region.shape = AnalysisRegionShape::Line;
        line.region.sourceId = QStringLiteral("camera");
        line.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});

        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.title = QStringLiteral("Histogram");
        histogram.region.id = 2;
        histogram.region.shape = AnalysisRegionShape::Rectangle;
        histogram.region.sourceId = QStringLiteral("camera");
        histogram.statistics.push_back({QStringLiteral("Gray"), 4, 2.0, 5.0, 3.0, 1.0});

        manager.show(line);
        manager.show(histogram);

        QVERIFY(manager.widget()->findChild<StatisticsTableWidget*>() == nullptr);

        AnalysisDataset statisticsData = line;
        statisticsData.mode = AnalysisMode::Measure;
        statisticsData.title = QStringLiteral("Statistics");
        manager.show(statisticsData);

        AnalysisDataset secondStatisticsData = histogram;
        secondStatisticsData.mode = AnalysisMode::Measure;
        secondStatisticsData.title = QStringLiteral("Statistics");
        manager.show(secondStatisticsData);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        QCOMPARE(manager.widget()->findChildren<StatisticsTableWidget*>().size(), 1);

        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("camera / L1"));
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("Gray"));
        QCOMPARE(table->item(1, 0)->text(), QStringLiteral("camera / R2"));
        QCOMPARE(table->item(1, 1)->text(), QStringLiteral("Gray"));
        QCOMPARE(table->horizontalHeaderItem(6)->text(), QStringLiteral("Mean"));
        QCOMPARE(table->horizontalHeaderItem(7)->text(), QStringLiteral("StdDev (population)"));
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

    void measureUsesTheSharedResultsTable()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.title = QStringLiteral("Measure");
        data.region.id = 3;
        data.region.shape = AnalysisRegionShape::Rectangle;
        data.region.sourceId = QStringLiteral("depth");
        data.statistics.push_back({QStringLiteral("Range"), 2, 1.0, 3.0, 2.0, 1.0});

        manager.show(data);

        auto* const statistics = manager.widget()->findChild<StatisticsTableWidget*>();
        QVERIFY(statistics != nullptr);
        auto* const table = statistics->findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->property("interactionMode").toString(), QStringLiteral("row"));
        QVERIFY(!table->wordWrap());
        QCOMPARE(table->textElideMode(), Qt::ElideRight);
        QCOMPARE(table->verticalHeader()->sectionResizeMode(0), QHeaderView::Fixed);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("depth / R3"));
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("Range"));
        QCOMPARE(table->item(0, 2)->text(), QStringLiteral("—"));
        QCOMPARE(table->item(0, 3)->text(), QStringLiteral("2 / 2"));
    }

    void equalRegionIdsKeepIndependentPlotTabs()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset left;
        left.mode = AnalysisMode::LineProfile;
        left.title = QStringLiteral("Line Profile");
        left.region.id = 7;
        left.region.shape = AnalysisRegionShape::Line;
        left.region.sourceId = QStringLiteral("camera-left");
        left.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default, {0.0, 1.0}, {1.0, 2.0}});

        AnalysisDataset right = left;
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

        AnalysisDataset histogram;
        histogram.mode = AnalysisMode::Histogram;
        histogram.title = QStringLiteral("Histogram");
        histogram.region.id = 1;
        histogram.region.shape = AnalysisRegionShape::Rectangle;
        histogram.region.sourceId = QStringLiteral("camera");
        histogram.series.push_back({QStringLiteral("Gray"), {}, AnalysisSeriesRole::Default,
                                    {0.0, 1.0}, {2.0, 4.0}});

        manager.show(histogram);
        AnalysisDataset second = histogram;
        second.series[0].y = {5.0, 7.0};
        manager.show(second);
        AnalysisDataset third = second;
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

    void linkedHistogramRecalculationRefreshesItsExistingTab()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset firstData;
        firstData.mode = AnalysisMode::Histogram;
        firstData.title = QStringLiteral("Histogram");
        firstData.region.id = 4;
        firstData.region.shape = AnalysisRegionShape::Rectangle;
        firstData.region.sourceId = QStringLiteral("camera");
        AnalysisSeries firstSeries;
        firstSeries.name = QStringLiteral("Gray");
        firstSeries.x = {0.5, 1.5};
        firstSeries.y = {2.0, 4.0};
        firstData.series.push_back(firstSeries);

        AnalysisResult firstResult;
        firstResult.resultId = QUuid::createUuid();
        firstResult.mode = AnalysisMode::Histogram;
        firstResult.region = firstData.region;
        firstResult.dataset = std::make_shared<const AnalysisDataset>(firstData);
        manager.show(std::make_shared<const AnalysisResult>(firstResult));

        auto* const tabs = manager.widget()->findChild<QTabWidget*>(QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 1);
        auto* const originalPlot = qobject_cast<PlotViewWidget*>(tabs->widget(0));
        QVERIFY(originalPlot != nullptr);
        QCOMPARE(originalPlot->analysisResultId(), firstResult.resultId);

        AnalysisDataset recalculatedData = firstData;
        recalculatedData.series[0].y = {8.0, 16.0};
        AnalysisResult recalculatedResult = firstResult;
        recalculatedResult.resultId = QUuid::createUuid();
        recalculatedResult.parentResultId = firstResult.resultId;
        recalculatedResult.dataset = std::make_shared<const AnalysisDataset>(recalculatedData);
        manager.show(std::make_shared<const AnalysisResult>(recalculatedResult));

        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->widget(0), static_cast<QWidget*>(originalPlot));
        QCOMPARE(originalPlot->analysisResultId(), recalculatedResult.resultId);
        QCOMPARE(tabs->tabText(0), QStringLiteral("Histogram (R4)"));

        QSignalSpy requestSpy(&manager,
                              &AnalysisPanelManager::histogramBinSettingsRequested);
        AnalysisRequest updatedRequest = recalculatedResult.request;
        updatedRequest.histogramBinMode = HistogramBinMode::FixedCount;
        updatedRequest.bins = 32;
        emit originalPlot->histogramBinSettingsRequested(updatedRequest);
        QCOMPARE(requestSpy.count(), 1);
        const QList<QVariant> signalArguments = requestSpy.takeFirst();
        QCOMPARE(signalArguments.at(1).toUuid(), recalculatedResult.resultId);

        AnalysisDataset secondRecalculatedData = recalculatedData;
        secondRecalculatedData.series[0].y = {18.0, 32.0};
        AnalysisResult secondRecalculatedResult = recalculatedResult;
        secondRecalculatedResult.resultId = QUuid::createUuid();
        secondRecalculatedResult.parentResultId = recalculatedResult.resultId;
        secondRecalculatedResult.dataset =
            std::make_shared<const AnalysisDataset>(secondRecalculatedData);
        manager.show(std::make_shared<const AnalysisResult>(secondRecalculatedResult));

        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->widget(0), static_cast<QWidget*>(originalPlot));
        QCOMPARE(originalPlot->analysisResultId(), secondRecalculatedResult.resultId);

        requestSpy.clear();
        emit originalPlot->histogramBinSettingsRequested(updatedRequest);
        QCOMPARE(requestSpy.count(), 1);
        QCOMPARE(requestSpy.takeFirst().at(1).toUuid(), secondRecalculatedResult.resultId);
    }

    void equalRegionIdsKeepIndependentStatisticsEntries()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset left;
        left.mode = AnalysisMode::Measure;
        left.title = QStringLiteral("Statistics");
        left.region.id = 7;
        left.region.shape = AnalysisRegionShape::Rectangle;
        left.region.sourceId = QStringLiteral("camera-left");
        left.statistics.push_back({QStringLiteral("Gray"), 4, 1.0, 4.0, 2.0, 1.0});

        AnalysisDataset right = left;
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

        AnalysisDataset first;
        first.mode = AnalysisMode::Measure;
        first.title = QStringLiteral("Statistics");
        first.region.id = 1;
        first.region.shape = AnalysisRegionShape::Rectangle;
        first.statistics.push_back({QStringLiteral("Gray"), 4, 1.0, 8.0, 3.0, 2.0});
        manager.show(first);

        AnalysisDataset repeated = first;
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

    void statisticsTableFormatsWideIntegersWithoutRounding()
    {
        StatisticsTableWidget widget;
        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.statisticsUnit = GraphicsLengthUnit::Unspecified;
        AnalysisStatistics stats;
        stats.name = QStringLiteral("Gray");
        stats.field = MeasurementFieldDescriptor{"image.gray", "Gray value", "", MeasurementValueDomain::Native,
                                                 MeasurementSampleKind::Pixel, 32};
        stats.count = 1;
        stats.total = 1;
        stats.minimum = 4294967295.0;
        stats.maximum = 4294967295.0;
        stats.mean = 4294967295.0;
        stats.stddev = 0.0;
        data.statistics.push_back(stats);
        widget.setEntries({data});
        auto* const table = widget.findChild<QTableWidget*>(
            QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->item(0, 4)->text(), QStringLiteral("4294967295"));
        QCOMPARE(table->item(0, 5)->text(), QStringLiteral("4294967295"));
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("4294967295"));
    }

    void standardDeviationColumnFillsRemainingWidth()
    {
        StatisticsTableWidget widget;
        widget.resize(1200, 240);
        widget.show();

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.region.shape = AnalysisRegionShape::Line;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        widget.setAnalysisDataset(data);
        QTest::qWait(10);

        auto* const table = widget.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        const int standardDeviationColumn = table->columnCount() - 2;
        QVERIFY(table->columnWidth(standardDeviationColumn) > 300);
        QVERIFY(table->columnWidth(standardDeviationColumn) > table->columnWidth(standardDeviationColumn - 1));
        QCOMPARE(table->horizontalHeader()->sectionSize(standardDeviationColumn),
                 table->columnWidth(standardDeviationColumn));
    }

    void liveStatisticsColumnsExpandForLongerValuesWithoutShrinking()
    {
        StatisticsTableWidget widget;
        widget.resize(680, 240);
        widget.show();

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        widget.setEntries({data});
        widget.setLiveControlsVisible(true);

        auto* const table = widget.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        const auto columnFor = [table](const QString& name)
        {
            for (int column = 0; column < table->columnCount(); ++column)
            {
                const QTableWidgetItem* const header = table->horizontalHeaderItem(column);
                if (header != nullptr && header->text() == name) return column;
            }
            return -1;
        };
        const int minColumn = columnFor(QStringLiteral("Min"));
        const int maxColumn = columnFor(QStringLiteral("Max"));
        const int meanColumn = columnFor(QStringLiteral("Mean"));
        const int stddevColumn = columnFor(QStringLiteral("StdDev (population)"));
        const int timeColumn = columnFor(QStringLiteral("Time"));
        QVERIFY(minColumn >= 0 && maxColumn >= 0 && meanColumn >= 0 && stddevColumn >= 0 && timeColumn >= 0);

        const QVector<int> widthsBefore = {table->columnWidth(minColumn), table->columnWidth(maxColumn),
                                           table->columnWidth(meanColumn), table->columnWidth(stddevColumn),
                                           table->columnWidth(timeColumn)};
        data.statistics[0].minimum = -123456.789;
        data.statistics[0].maximum = 987654.321;
        data.statistics[0].mean = 12345.678;
        data.statistics[0].stddev = 98765.4321;
        widget.setEntries({data});
        QCoreApplication::processEvents();

        const QVector<int> columns = {minColumn, maxColumn, meanColumn, stddevColumn, timeColumn};
        const QVector<int> headerWidths = {table->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("Min")),
                                           table->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("Max")),
                                           table->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("Mean")),
                                           table->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("StdDev (population)")),
                                           table->horizontalHeader()->fontMetrics().horizontalAdvance(QStringLiteral("Time"))};
        for (int index = 0; index < columns.size(); ++index)
        {
            const int column = columns[index];
            const QTableWidgetItem* const item = table->item(0, column);
            QVERIFY(item != nullptr);
            const int requiredWidth = std::max(
                headerWidths[index] + 16,
                table->fontMetrics().horizontalAdvance(item->text()) + 12);
            QVERIFY2(table->columnWidth(column) >= requiredWidth,
                     qPrintable(QStringLiteral("Numeric column %1 is clipped.").arg(table->horizontalHeaderItem(column)->text())));
            QVERIFY(table->columnWidth(column) >= widthsBefore[index]);
            QCOMPARE(table->horizontalHeader()->sectionResizeMode(column), QHeaderView::Interactive);
        }
        QCOMPARE(table->horizontalHeader()->sectionResizeMode(timeColumn), QHeaderView::Interactive);
    }

    void liveRowsKeepStateIdentitySelectionAndUserSignals()
    {
        StatisticsTableWidget widget;
        AnalysisDataset first;
        first.mode = AnalysisMode::Measure;
        first.region.id = 1;
        first.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        AnalysisDataset second = first;
        second.region.id = 2;
        second.statistics[0].mean = 4.0;
        widget.setEntries({first, second});
        widget.setLiveControlsVisible(true);
        widget.setLiveModeState(1, true);
        auto* const table = widget.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->columnCount(), 10);
        table->setCurrentCell(1, 2);
        table->selectRow(1);
        auto* const retainedTarget = table->item(1, 1);
        auto* const retainedLive = table->cellWidget(1, 0)
            ? table->cellWidget(1, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle")) : nullptr;
        QVERIFY(retainedLive != nullptr);
        QSignalSpy liveSpy(&widget, &StatisticsTableWidget::liveModeRequested);
        QSignalSpy removedSpy(&widget, &StatisticsTableWidget::entryRemoved);
        QSignalSpy clearSpy(&widget, &StatisticsTableWidget::clearRequested);

        second.statistics[0].mean = 5.0;
        widget.setEntries({first, second}, second.region.key());
        QCOMPARE(liveSpy.count(), 0);
        QCOMPARE(table->item(1, 1), retainedTarget);
        QCOMPARE(table->cellWidget(1, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle")), retainedLive);
        QCOMPARE(table->currentRow(), 1);
        QVERIFY(retainedLive->isChecked());
        QCOMPARE(table->item(1, 7)->text(), QStringLiteral("5"));

        auto* const firstToggle = table->cellWidget(0, 0)
            ? table->cellWidget(0, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle")) : nullptr;
        QVERIFY(firstToggle != nullptr);
        QTest::keyClick(firstToggle, Qt::Key_Space);
        QCOMPARE(liveSpy.count(), 1);
        const QList<QVariant> liveRequest = liveSpy.takeFirst();
        QCOMPARE(liveRequest.at(0).toInt(), 0);
        QCOMPARE(liveRequest.at(1).toBool(), true);
        widget.setLiveModeState(0, false);
        QCOMPARE(liveSpy.count(), 0);
        widget.setLiveControlsVisible(false);
        QCOMPARE(table->columnCount(), 9);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("R1"));
        QVERIFY(!table->item(0, 0)->data(Qt::CheckStateRole).isValid());
        widget.setLiveControlsVisible(true);
        QCOMPARE(table->columnCount(), 10);
        QVERIFY(table->cellWidget(1, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle"))->isChecked());

        widget.removeEntryAt(0);
        QCOMPARE(removedSpy.count(), 1);
        QCOMPARE(removedSpy.takeFirst().at(0).toInt(), 0);
        QCOMPARE(table->rowCount(), 1);
        QVERIFY(widget.liveModeState(0));
        QVERIFY(table->cellWidget(0, 0)->findChild<QCheckBox*>(QStringLiteral("AnalysisStatisticsLiveToggle"))->isChecked());
        widget.clearEntries();
        QCOMPARE(clearSpy.count(), 1);
        QCOMPARE(table->rowCount(), 0);
    }

    void statisticsContextClearRemovesRetainedEntries()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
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

        AnalysisDataset first;
        first.mode = AnalysisMode::Measure;
        first.title = QStringLiteral("Statistics");
        first.region.id = 1;
        first.region.shape = AnalysisRegionShape::Rectangle;
        first.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        manager.show(first);

        AnalysisDataset second = first;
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

    void nonReadyResultIsVisible()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisResult result;
        result.resultId = QUuid::createUuid();
        result.state = AnalysisResultState::Empty;
        result.errorCode = AnalysisErrorCode::NoValidSamples;
        result.mode = AnalysisMode::Histogram;
        result.title = QStringLiteral("Histogram");
        result.diagnostic = QStringLiteral("No finite samples");
        result.source.sourceId = QStringLiteral("__default__");

        manager.show(std::make_shared<const AnalysisResult>(result));

        auto* const tabs = manager.widget()->findChild<QTabWidget*>(
            QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 1);
        auto* const status = tabs->widget(0);
        QVERIFY(status != nullptr);
        QCOMPARE(status->objectName(), QStringLiteral("AnalysisResultStatus"));
        auto* const label = status->findChild<QLabel*>(
            QStringLiteral("AnalysisResultStatusLabel"));
        QVERIFY(label != nullptr);
        QVERIFY(label->text().contains(QStringLiteral("No finite samples")));
        QVERIFY(manager.hasAnalysis());

        AnalysisResult cancelled = result;
        cancelled.resultId = QUuid::createUuid();
        cancelled.state = AnalysisResultState::Cancelled;
        cancelled.errorCode = AnalysisErrorCode::Cancelled;
        cancelled.diagnostic = QStringLiteral("Cancelled by the caller");
        manager.show(std::make_shared<const AnalysisResult>(cancelled));
        QCOMPARE(tabs->count(), 2);
        auto* const cancelledLabel = tabs->currentWidget()->findChild<QLabel*>(
            QStringLiteral("AnalysisResultStatusLabel"));
        QVERIFY(cancelledLabel != nullptr);
        QVERIFY(cancelledLabel->text().contains(QStringLiteral("Analysis cancelled")));
        QVERIFY(cancelledLabel->text().contains(QStringLiteral("Cancelled by the caller")));
    }

    void lineProfileRecalculationKeepsOldTab()
    {
        QWidget host;
        AnalysisPanelManager manager(&host);

        AnalysisDataset original;
        original.mode = AnalysisMode::LineProfile;
        original.title = QStringLiteral("Line Profile");
        original.region.id = 3;
        original.region.shape = AnalysisRegionShape::Line;
        original.series.push_back({
            QStringLiteral("Gray"),
            {},
            AnalysisSeriesRole::Default,
            {0.0, 1.0},
            {1.0, 2.0}});
        manager.show(original);

        auto* const tabs = manager.widget()->findChild<QTabWidget*>(
            QStringLiteral("AnalysisPanelTabs"));
        QVERIFY(tabs != nullptr);
        auto* const oldPlot = qobject_cast<PlotViewWidget*>(tabs->widget(0));
        QVERIFY(oldPlot != nullptr);

        AnalysisDataset recalculated = original;
        recalculated.series[0].y = {9.0, 10.0};
        manager.updateLineProfile(oldPlot, recalculated);

        QCOMPARE(tabs->count(), 2);
        QVERIFY(tabs->widget(0) == oldPlot);
        QVERIFY(tabs->widget(1) != oldPlot);
    }
    void suppressedVisibilitySticksWhileHostHidden()
    {
        // Viewport-only (HMI) suppresses the panel while the host engine may
        // still be hidden; isHidden()-based apply must keep that after show.
        QWidget host;
        AnalysisPanelManager manager(&host);
        QVERIFY(host.isHidden());
        QVERIFY(manager.widget()->isHidden());

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.region.sourceId = QStringLiteral("src");
        data.statistics.push_back({QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5});
        manager.show(data);
        QVERIFY(manager.hasAnalysis());
        // Host still hidden: panel is explicitly shown (not isHidden) even though
        // ancestry keeps isVisible() false.
        QVERIFY(host.isHidden());
        QVERIFY(!manager.widget()->isHidden());
        QVERIFY(!manager.widget()->isVisible());

        manager.setVisibilitySuppressed(true);
        QVERIFY(manager.widget()->isHidden());

        host.resize(400, 300);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        QTRY_VERIFY(host.isVisible());
        QVERIFY(manager.widget()->isHidden());
        QVERIFY(!manager.widget()->isVisible());

        manager.setVisibilitySuppressed(false);
        QVERIFY(!manager.widget()->isHidden());
        QVERIFY(manager.widget()->isVisible());
    }

    void liveStatisticsColumnsFollowDelegateSizeHintWhenValuesWiden()
    {
        class EmphasisHintDelegate final : public QStyledItemDelegate
        {
        public:
            using QStyledItemDelegate::QStyledItemDelegate;

            QSize sizeHint(const QStyleOptionViewItem& option,
                           const QModelIndex& index) const override
            {
                QSize hint = QStyledItemDelegate::sizeHint(option, index);
                QStyleOptionViewItem copy(option);
                initStyleOption(&copy, index);
                if (!copy.text.isEmpty())
                {
                    QFont bold(copy.font);
                    bold.setWeight(QFont::Bold);
                    const int needed = qCeil(QFontMetricsF(bold).horizontalAdvance(copy.text)) + 28;
                    if (hint.width() < needed)
                    {
                        hint.setWidth(needed);
                    }
                }
                return hint;
            }
        };

        StatisticsTableWidget widget;
        widget.resize(900, 240);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget, graphics_test::hangLimitMs));

        auto* const table = widget.findChild<QTableWidget*>(QStringLiteral("AnalysisStatisticsTable"));
        QVERIFY(table != nullptr);
        table->setItemDelegate(new EmphasisHintDelegate(table));

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.region.id = 1;
        data.region.sourceId = QStringLiteral("src");
        AnalysisStatistics stats{QStringLiteral("Gray"), 3, 1.0, 3.0, 2.0, 0.5};
        stats.total = 3;
        data.statistics.push_back(stats);
        data.resultTime = QDateTime(QDate(2026, 12, 2), QTime(12, 0, 0, 0));

        widget.setLiveControlsVisible(true);
        widget.setEntries({data}, data.region.key());
        table->setCurrentCell(0, 1);
        table->selectRow(0);
        QCoreApplication::processEvents();

        // Update the existing row in place (structure unchanged) with wider values.
        data.statistics[0].count = 12582912;
        data.statistics[0].total = 12582912;
        data.statistics[0].minimum = -0.12345678;
        data.statistics[0].maximum = 198.03571;
        data.statistics[0].mean = 12345.678;
        data.statistics[0].stddev = 0.50000012;
        data.resultTime = QDateTime(QDate(2026, 12, 2), QTime(15, 49, 51, 123));
        widget.setEntries({data}, data.region.key());
        QCoreApplication::processEvents();

        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->currentRow(), 0);
        QVERIFY(table->selectionModel()->isRowSelected(0, QModelIndex()));

        const auto columnFor = [table](const QString& name)
        {
            for (int column = 0; column < table->columnCount(); ++column)
            {
                const QTableWidgetItem* const header = table->horizontalHeaderItem(column);
                if (header != nullptr && header->text() == name) return column;
            }
            return -1;
        };
        const QVector<QString> trackedHeaders = {
            QStringLiteral("Valid / Total samples"),
            QStringLiteral("Min"),
            QStringLiteral("Max"),
            QStringLiteral("Mean"),
            QStringLiteral("StdDev (population)"),
            QStringLiteral("Time")
        };
        QVector<int> widenedWidths;
        widenedWidths.reserve(trackedHeaders.size());
        for (const QString& headerName : trackedHeaders)
        {
            const int column = columnFor(headerName);
            QVERIFY2(column >= 0, qPrintable(headerName));
            const int hintWidth = table->sizeHintForIndex(table->model()->index(0, column)).width();
            QVERIFY(hintWidth > 0);
            QVERIFY2(table->columnWidth(column) >= hintWidth,
                     qPrintable(QStringLiteral("%1 width %2 < delegate hint %3")
                                    .arg(headerName)
                                    .arg(table->columnWidth(column))
                                    .arg(hintWidth)));
            widenedWidths.push_back(table->columnWidth(column));
        }

        // Subsequent shorter values in Live mode must keep the widened column widths.
        data.statistics[0].count = 3;
        data.statistics[0].total = 3;
        data.statistics[0].minimum = 1.0;
        data.statistics[0].maximum = 2.0;
        data.statistics[0].mean = 1.5;
        data.statistics[0].stddev = 0.5;
        widget.setEntries({data}, data.region.key());
        QCoreApplication::processEvents();
        for (int index = 0; index < trackedHeaders.size(); ++index)
        {
            const int column = columnFor(trackedHeaders[index]);
            QVERIFY2(table->columnWidth(column) >= widenedWidths[index],
                     qPrintable(trackedHeaders[index]));
        }
    }

    void livePlotFollowsItsSource()
    {
        LiveBindingFixture fixture;
        PlotViewWidget plot;
        fixture.bindings.bindPlot(plot, fixture.result(AnalysisMode::Histogram));
        QCOMPARE(fixture.bindings.size(), qsizetype(1));
        LiveAnalysisBinding& binding = fixture.bindings.front();
        QVERIFY(fixture.toggle(plot)->isEnabled());
        QVERIFY(!fixture.bindings.anyLive());

        // A static view ignores new frames.
        fixture.bindings.requestRefresh(QStringLiteral("page"));
        fixture.bindings.flushPending();
        QCOMPARE(fixture.calculations, 0);

        fixture.bindings.setLive(binding, true);
        QVERIFY(fixture.toggle(plot)->isChecked());
        QCOMPARE(fixture.shownMean(plot), 1.0);
        QCOMPARE(fixture.calculations, 1);

        // Several frames before one refresh are measured once; other sources are not.
        fixture.mean = 2.0;
        fixture.bindings.requestRefresh(QStringLiteral("other"));
        QCOMPARE(fixture.bindings.pendingCount(), 0);
        fixture.bindings.requestRefresh(QStringLiteral("page"));
        fixture.bindings.requestRefresh(QStringLiteral("page"));
        QCOMPARE(fixture.bindings.pendingCount(), 1);
        fixture.bindings.flushPending();
        QCOMPARE(fixture.calculations, 2);
        QCOMPARE(fixture.shownMean(plot), 2.0);

        // A failed calculation keeps the data and the Live state.
        fixture.fail = true;
        fixture.mean = 3.0;
        fixture.bindings.recalculate(binding);
        QCOMPARE(fixture.shownMean(plot), 2.0);
        QVERIFY(binding.live);

        // Another field must not replace the one the plot shows.
        fixture.fail = false;
        fixture.field = "red";
        fixture.bindings.recalculate(binding);
        QCOMPARE(fixture.shownMean(plot), 2.0);
        QVERIFY(!binding.live);
        QVERIFY(!fixture.toggle(plot)->isEnabled());
    }

    void liveBindingBecomesStaleWithItsSourceOrRegion_data()
    {
        QTest::addColumn<QString>("change");
        for (const char* const change : {"source", "registration", "region"})
            QTest::newRow(change) << QString::fromLatin1(change);
    }

    void liveBindingBecomesStaleWithItsSourceOrRegion()
    {
        QFETCH(QString, change);
        LiveBindingFixture fixture;
        PlotViewWidget plot;
        fixture.bindings.bindPlot(plot, fixture.result(AnalysisMode::Histogram));
        fixture.bindings.setLive(fixture.bindings.front(), true);
        const AnalysisResult measuredBefore = fixture.result(AnalysisMode::Histogram);
        fixture.bindings.recordResult(measuredBefore);

        const auto invalidate = [&]()
        {
            if (change == QLatin1String("source")) fixture.bindings.invalidateSource(QStringLiteral(" page "));
            else if (change == QLatin1String("registration")) fixture.bindings.invalidateRegistration();
            else fixture.bindings.removeRegion(fixture.region().key());
        };
        invalidate();
        // The source and region still exist, so only the epoch can tell that they were replaced.
        QVERIFY(!fixture.bindings.isCurrent(fixture.bindings.front()));
        QVERIFY(!fixture.bindings.front().live);
        QVERIFY(!fixture.toggle(plot)->isEnabled());

        // A result measured before the change is presented after it.
        PlotViewWidget latePlot;
        fixture.bindings.bindPlot(latePlot, measuredBefore);
        QVERIFY(!fixture.bindings.isAvailable(fixture.bindings.back()));
        // A result measured after it is current again.
        PlotViewWidget newPlot;
        const AnalysisResult measuredAfter = fixture.result(AnalysisMode::Histogram);
        fixture.bindings.recordResult(measuredAfter);
        fixture.bindings.bindPlot(newPlot, measuredAfter);
        QVERIFY(fixture.bindings.isAvailable(fixture.bindings.back()));
    }

    void replacedRegistrationStalesResultsWithoutBindings()
    {
        // No binding exists yet, so only the registration epoch marks the waiting result.
        LiveBindingFixture fixture;
        const AnalysisResult waiting = fixture.result(AnalysisMode::Histogram);
        fixture.bindings.recordResult(waiting);
        fixture.bindings.invalidateRegistration();
        PlotViewWidget plot;
        fixture.bindings.bindPlot(plot, waiting);
        QVERIFY(!fixture.bindings.isAvailable(fixture.bindings.front()));
    }

    void liveEpochAndResultMapsPruneRetiredKeys()
    {
        LiveBindingFixture fixture;
        for (int index = 0; index < 100; ++index)
            fixture.bindings.invalidateSource(QStringLiteral("retired-%1").arg(index));
        QVERIFY(fixture.bindings.m_sourceEpochs.isEmpty());
        for (int index = 0; index < 100; ++index)
        {
            AnalysisRegion region = fixture.region();
            region.id = static_cast<std::uint64_t>(index + 10);
            fixture.bindings.removeRegion(region.key());
        }
        QVERIFY(fixture.bindings.m_regionEpochs.isEmpty());

        const AnalysisResult measured = fixture.result(AnalysisMode::Histogram);
        fixture.bindings.recordResult(measured);
        QCOMPARE(fixture.bindings.m_resultEpochs.size(), qsizetype(1));
        fixture.bindings.forgetResult(measured.resultId);
        QVERIFY(fixture.bindings.m_resultEpochs.isEmpty());

        PlotViewWidget plot;
        fixture.bindings.bindPlot(plot, fixture.result(AnalysisMode::Histogram));
        fixture.bindings.invalidateSource(QStringLiteral("page"));
        QCOMPARE(fixture.bindings.m_sourceEpochs.size(), qsizetype(1));
        fixture.bindings.clear();
        QVERIFY(fixture.bindings.m_sourceEpochs.isEmpty());
        QVERIFY(fixture.bindings.m_regionEpochs.isEmpty());
        QVERIFY(fixture.bindings.m_resultEpochs.isEmpty());
    }

    void liveBindingFollowsItsRegion()
    {
        LiveBindingFixture fixture;
        PlotViewWidget plot;
        fixture.bindings.bindPlot(plot, fixture.result(AnalysisMode::Histogram));
        fixture.bindings.setLive(fixture.bindings.front(), true);
        const std::uint64_t generation = fixture.bindings.front().requestGeneration;

        AnalysisRegion other = fixture.region();
        other.id = 4;
        fixture.bindings.changeRegion(other);
        QCOMPARE(fixture.bindings.front().requestGeneration, generation);

        fixture.regions.front().width = 4.0;
        fixture.bindings.changeRegion(fixture.regions.front());
        // In-flight work for the previous region is fenced by the request generation.
        QCOMPARE(fixture.bindings.front().requestGeneration, generation + 1);
        QCOMPARE(fixture.bindings.front().displayedRequest.region.width, 4.0);
        QCOMPARE(fixture.calculations, 2);

        fixture.regions.clear();
        fixture.bindings.refreshAvailability();
        QVERIFY(!fixture.bindings.front().live);
    }

    void liveStatisticsFollowTheirRows()
    {
        LiveBindingFixture fixture;
        connect(&fixture.panel, &AnalysisPanelManager::statisticsResultAppended, &fixture.bindings,
                [&fixture](const int row, const AnalysisResultPtr& result)
                { fixture.bindings.bindStatistics(row, *result); });
        for (const double mean : {10.0, 20.0})
            fixture.panel.show(std::make_shared<const AnalysisResult>(fixture.result(AnalysisMode::Measure, mean)));
        QCOMPARE(fixture.bindings.size(), qsizetype(2));
        LiveAnalysisBinding* const second = fixture.bindings.findStatisticsRow(1);
        QVERIFY(second != nullptr);
        const QUuid secondId = second->bindingId;
        fixture.bindings.setLive(*second, true);
        QCOMPARE(fixture.calculations, 1);

        // The first row goes away: its binding too, and the other one keeps its identity.
        fixture.bindings.reindexStatistics({{second->statisticsEntryId, 0}});
        QCOMPARE(fixture.bindings.size(), qsizetype(1));
        QCOMPARE(fixture.bindings.findStatisticsRow(0)->bindingId, secondId);
        QVERIFY(fixture.bindings.front().live);

        fixture.bindings.clear();
        QVERIFY(fixture.bindings.isEmpty());
    }

    void liveBindingMovesToAnotherHost()
    {
        LiveBindingFixture origin;
        PlotViewWidget liveView;
        PlotViewWidget staticView;
        const AnalysisResult liveResult = origin.result(AnalysisMode::Histogram);
        const AnalysisResult staticResult = origin.result(AnalysisMode::LineProfile);
        origin.bindings.bindPlot(liveView, liveResult);
        origin.bindings.bindPlot(staticView, staticResult);
        origin.bindings.setLive(origin.bindings.front(), true);
        const auto captured = origin.bindings.capture(QStringLiteral("page"));
        QCOMPARE(captured.size(), qsizetype(2));
        QVERIFY(origin.bindings.capture(QStringLiteral("other")).isEmpty());

        // The new host presents the views in another order and has its own epochs.
        LiveBindingFixture target;
        target.mean = 5.0;
        target.bindings.invalidateSource(QStringLiteral("page"));
        PlotViewWidget movedStatic;
        PlotViewWidget unrelated;
        PlotViewWidget movedLive;
        // A topology transfer presents the retained immutable results, not
        // independently measured results of the same mode and region. The
        // latter may already exist on the destination and keep their IDs.
        target.bindings.bindPlot(movedStatic, staticResult);
        const AnalysisResult independent = target.result(AnalysisMode::Histogram);
        QVERIFY(independent.resultId != liveResult.resultId);
        target.bindings.bindPlot(unrelated, independent);
        const QUuid unrelatedBinding = target.bindings.findPlot(&unrelated)->bindingId;
        target.bindings.bindPlot(movedLive, liveResult);
        target.bindings.restore(QStringLiteral("page"), captured);
        const LiveAnalysisBinding* const moved = target.bindings.find(captured.front().bindingId);
        QVERIFY(moved != nullptr);
        QCOMPARE(moved->plot.data(), &movedLive);
        QVERIFY(moved->live);
        QCOMPARE(moved->requestGeneration, captured.front().requestGeneration);
        QVERIFY(!target.bindings.findPlot(&movedStatic)->live);
        QCOMPARE(target.bindings.findPlot(&movedStatic)->bindingId, captured[1].bindingId);
        QCOMPARE(target.bindings.findPlot(&unrelated)->bindingId, unrelatedBinding);
        QVERIFY(!target.bindings.findPlot(&unrelated)->live);
        QCOMPARE(target.calculations, 1);
        QCOMPARE(target.shownMean(movedLive), 5.0);
    }

    void closedPlotDropsItsBinding()
    {
        LiveBindingFixture fixture;
        PlotViewWidget kept;
        auto closed = std::make_unique<PlotViewWidget>();
        fixture.bindings.bindPlot(*closed, fixture.result(AnalysisMode::Histogram));
        fixture.bindings.bindPlot(kept, fixture.result(AnalysisMode::Histogram));
        // Presenting again in the same view does not add a second binding.
        fixture.bindings.bindPlot(kept, fixture.result(AnalysisMode::Histogram));
        QCOMPARE(fixture.bindings.size(), qsizetype(2));
        closed.reset();
        QCOMPARE(fixture.bindings.size(), qsizetype(1));
        QCOMPARE(fixture.bindings.front().plot.data(), &kept);
        QJsonArray shown;
        fixture.bindings.appendJson(shown);
        QCOMPARE(shown.size(), 1);
        const QSet<QString> otherPages{QStringLiteral("other")};
        fixture.bindings.appendJson(shown, &otherPages);
        QCOMPARE(shown.size(), 1);
    }

};

QTEST_MAIN(AnalysisPanelManagerTests)

#include "AnalysisPanelManagerTests.moc"
