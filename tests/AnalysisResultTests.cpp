#include "engine/analysis/AnalysisResultFactory.h"
#include "engine/analysis/AnalysisResultStore.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QStringList>
#include <QtTest/QtTest>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
constexpr char kAnalysisDiagnosticCategory[] = "diagnostics.GraphicsEngine.Analysis";

// Qt filters and handlers are process-wide. Keep the capture itself limited
// to this test thread and forward all other messages to the previous handler.
class ScopedAnalysisDiagnostics final
{
public:
    ScopedAnalysisDiagnostics()
    {
        active = this;
        debug.store(true);
        inheritedFilter.store(nullptr);
        previousFilter = QLoggingCategory::installFilter(filter);
        inheritedFilter.store(previousFilter);
        const std::lock_guard lock(handlerMutex);
        inheritedHandler = qInstallMessageHandler(capture);
    }

    ~ScopedAnalysisDiagnostics()
    {
        {
            const std::lock_guard lock(handlerMutex);
            qInstallMessageHandler(inheritedHandler);
        }
        active = nullptr;
        QLoggingCategory::installFilter(previousFilter);
        inheritedFilter.store(nullptr);
    }

    ScopedAnalysisDiagnostics(const ScopedAnalysisDiagnostics&) = delete;
    ScopedAnalysisDiagnostics& operator=(const ScopedAnalysisDiagnostics&) = delete;

    void disableDebug()
    {
        debug.store(false);
        QLoggingCategory::installFilter(filter);
    }

    QStringList messages;

private:
    static void filter(QLoggingCategory* category)
    {
        if (const auto previous = inheritedFilter.load()) previous(category);
        if (std::strcmp(category->categoryName(), kAnalysisDiagnosticCategory) == 0)
            category->setEnabled(QtDebugMsg, debug.load());
    }

    static void capture(QtMsgType type, const QMessageLogContext& context, const QString& text)
    {
        if (active && type == QtDebugMsg && context.category
            && std::strcmp(context.category, kAnalysisDiagnosticCategory) == 0) {
            active->messages.push_back(text);
            return;
        }
        QtMessageHandler previous;
        {
            const std::lock_guard lock(handlerMutex);
            previous = inheritedHandler;
        }
        if (previous) previous(type, context, text);
        else std::fprintf(stderr, "%s\n", qFormatLogMessage(type, context, text).toLocal8Bit().constData());
    }

    QLoggingCategory::CategoryFilter previousFilter = nullptr;
    static inline std::atomic<QLoggingCategory::CategoryFilter> inheritedFilter{nullptr};
    static inline std::atomic<bool> debug{false};
    static inline std::mutex handlerMutex;
    static inline QtMessageHandler inheritedHandler = nullptr;
    static inline thread_local ScopedAnalysisDiagnostics* active = nullptr;
};

QJsonObject analysisDiagnosticRecord(const QString& message)
{
    const auto prefix = QStringLiteral("@diagnostic ");
    if (!message.startsWith(prefix)) return {};
    return QJsonDocument::fromJson(message.mid(prefix.size()).toUtf8()).object();
}

template <typename T>
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameAssembler builder;
    return builder.adopt(std::move(values)).value();
}
}

class AnalysisResultTests final : public QObject
{
    Q_OBJECT

private slots:
    void measureDatasetRetainsMetricsWithoutPlotSeries()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        AnalysisDataset data;
        data.mode = request.mode;
        data.statistics.push_back({QStringLiteral("Depth"), 3, 1, 3, 2, 1, {}, 3});
        const auto snapshot = MeasurementSnapshot::fromImage(QStringLiteral("image"), 1,
            QImage(3, 1, QImage::Format_Grayscale8));
        const auto result = AnalysisResultFactory::fromDataset(data, request, snapshot);
        QVERIFY(result.isReady());
        QVERIFY(result.dataset->series.empty());
        QCOMPARE(result.dataset->statistics.size(), 1);
        QCOMPARE(result.dataset->statistics.front().mean, 2.0);
        QVERIFY(result.dataset->resultTime.isValid());
        data.statistics.front().mean = 99;
        QCOMPARE(result.dataset->statistics.front().mean, 2.0);
    }

    void datasetIdentityIncludesAxesAndRowsOnce()
    {
        AnalysisDataset data;
        data.xField.id = "distance";
        data.projectionYField.id = "position";
        data.yField.id = "value";
        AnalysisSeries series;
        series.field.id = "value";
        data.series.push_back(series);
        data.statistics.push_back({});
        data.statistics.back().field.id = "distance";
        QCOMPARE(analysisFieldIds(data), (QVector<QString>{"distance", "position", "value"}));
        const auto accepted = QDateTime::fromMSecsSinceEpoch(123456);
        const auto rows = measurementRows(data, accepted);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.front().resultTime, accepted);
        QCOMPARE(measurementRows(rows.front(), accepted.addSecs(5)).front().resultTime, accepted);
    }

    void rangeSnapshotOwnsSourcePayload()
    {
        RangeSamples frame;
        frame.width = 2;
        frame.height = 1;
        frame.zValues = {1.0F, 2.0F};
        frame.frameId = "frame-17";
        frame.sensorType = "LMI";

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("heliotis"),
            9,
            publishedRange(frame),
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Range);

        QVERIFY(snapshot.isValid());
        QCOMPARE(snapshot.sourceId, QStringLiteral("heliotis"));
        QCOMPARE(snapshot.generation, std::uint64_t{9});
        QCOMPARE(snapshot.producerFrameId, QStringLiteral("frame-17"));
        QCOMPARE(snapshot.rangeChannel, std::optional<RangeFrameChannel>(RangeFrameChannel::Range));
        QVERIFY(snapshot.rangeFrame);
        QCOMPARE(GraphicsRangeReader(snapshot.rangeFrame).field(RangeFrameChannel::Range).value(0, 0), 1.0);

        frame.zValues = {99.0F, 2.0F};
        QCOMPARE(GraphicsRangeReader(snapshot.rangeFrame).field(RangeFrameChannel::Range).value(0, 0), 1.0);
    }

    void immutableRangeSnapshotSharesStorageAndOwnsItsLifetime()
    {
        RangeSamples range;
        range.width = 2; range.height = 1;
        range.zValues = {1.0F, 2.0F};
        GraphicsFrameAssembler builder;
        range.addTo(builder, "range", "Range");
        auto root = std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
        const GraphicsChannelRef channel = root->ranges().front().payload.z.samples;
        auto samples = samplesOf(*root, channel);
        const std::uint8_t* const data = samples.data();
        const GraphicsAllocationLifeRef sourceLife = samples.allocation()->life();
        samples = {};
        auto snapshot = MeasurementSnapshot::fromGraphicsFrame(
            root, "range", AnalysisSourceKind::RangeFrame, "source", RangeFrameChannel::Range);
        QVERIFY(snapshot && snapshot->isValid());
        QCOMPARE(samplesOf(snapshot->rangeFrame.frame(), snapshot->rangeFrame->z.samples).data(), data);
        root.reset();
        QVERIFY(sourceLife.alive());
        QCOMPARE(GraphicsRangeReader(snapshot->rangeFrame).field(RangeFrameChannel::Range).value(1, 0), 2.0);
        snapshot.reset();
        QVERIFY(!sourceLife.alive());
    }

    void zeroValuedSeriesIsNotMistakenForEmpty()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.id = 4;
        request.region.shape = AnalysisRegionShape::Rectangle;

        AnalysisDataset data;
        data.mode = AnalysisMode::Histogram;
        data.title = QStringLiteral("Histogram");
        data.region = request.region;
        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0};
        series.y = {0.0};
        data.series.push_back(series);
        data.hasExactSourceSampleCounts = true;
        data.sourceSampleTotal = data.sourceSampleValid = 1;

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"),
            3,
            QImage(1, 1, QImage::Format_Grayscale8));
        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            data,
            request,
            snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Ready));
        QCOMPARE(static_cast<int>(result.errorCode), static_cast<int>(AnalysisErrorCode::None));
        QVERIFY(result.dataset != nullptr);
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{1});
        QVERIFY(result.sampleCounts.exact);
        QVERIFY(result.dataset != nullptr);
        QCOMPARE(result.dataset->series.size(), 1);
    }

    void invalidMeasurementSamplesBecomeAnEmptyResult()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.id = 5;

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.title = QStringLiteral("Measure");
        data.region = request.region;
        data.statistics.push_back({QStringLiteral("Depth"),
                                   0,
                                   0.0,
                                   0.0,
                                   0.0,
                                   0.0,
                                   {},
                                   3});

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"),
            4,
            QImage(3, 1, QImage::Format_Grayscale8));
        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            data,
            request,
            snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Empty));
        QCOMPARE(static_cast<int>(result.errorCode),
                 static_cast<int>(AnalysisErrorCode::NoValidSamples));
        QCOMPARE(result.sampleCounts.total, std::uint64_t{3});
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{0});
        QCOMPARE(result.sampleCounts.invalid, std::uint64_t{3});
        QVERIFY(result.diagnostic.contains(QStringLiteral("no valid measurement samples")));
    }

    void projectionReportsSourceObservationsInsteadOfAxisPoints()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        data.hasExactSourceSampleCounts = true;
        data.sourceSampleTotal = 6;
        data.sourceSampleValid = 6;
        data.series.push_back({QStringLiteral("Gray X"), {}, AnalysisSeriesRole::ProjectionX,
                               {0.5, 1.5, 2.5}, {0.0, 0.0, 0.0}});
        data.series.push_back({QStringLiteral("Gray Y"), {}, AnalysisSeriesRole::ProjectionY,
                               {0.5, 1.5}, {0.0, 0.0}});
        data.series[0].sampleCounts = {2U, 2U, 2U};
        data.series[0].totalSampleCounts = {2U, 2U, 2U};
        data.series[1].sampleCounts = {3U, 3U};
        data.series[1].totalSampleCounts = {3U, 3U};
        data.statistics.push_back({QStringLiteral("Gray X"), 3, 0.0, 0.0, 0.0, 0.0, {}, 3});
        data.statistics.push_back({QStringLiteral("Gray Y"), 2, 0.0, 0.0, 0.0, 0.0, {}, 2});
        QImage image(QSize(3, 2), QImage::Format_Grayscale8);
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"), 5, image);
        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            data, request, snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Ready));
        QCOMPARE(result.sampleCounts.total, std::uint64_t{6});
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{6});
        QCOMPARE(result.sampleCounts.invalid, std::uint64_t{0});
        QVERIFY(result.sampleCounts.exact);
        QVERIFY(result.dataset != nullptr);
        QCOMPARE(result.dataset->series.front().sampleCounts,
                 QVector<std::uint64_t>({2U, 2U, 2U}));
        QCOMPARE(result.dataset->series.front().totalSampleCounts,
                 QVector<std::uint64_t>({2U, 2U, 2U}));
    }

    void invalidProjectionReportsZeroOfSourceLocations()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        AnalysisDataset data;
        data.mode = AnalysisMode::ProjectionProfile;
        data.hasExactSourceSampleCounts = true;
        data.sourceSampleTotal = 6;
        data.sourceSampleValid = 0;
        RangeSamples frame;
        frame.width = 3;
        frame.height = 2;
        frame.zValues.assign(6, 0.0F);
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("range"),
            6,
            publishedRange(frame),
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Range);
        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            data, request, snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Empty));
        QCOMPARE(result.sampleCounts.total, std::uint64_t{6});
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{0});
        QCOMPARE(result.sampleCounts.invalid, std::uint64_t{6});
        QVERIFY(result.sampleCounts.exact);
    }

    void cancellationProducesAnExplicitTerminalResult()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        const AnalysisResult result = AnalysisResultFactory::cancelled(
            request,
            std::nullopt,
            QStringLiteral("Cancelled before calculation."));

        QCOMPARE(result.state, AnalysisResultState::Cancelled);
        QCOMPARE(result.errorCode, AnalysisErrorCode::Cancelled);
        QCOMPARE(result.diagnostic, QStringLiteral("Cancelled before calculation."));
    }

    void sourceBindingIsRetainedInResultProvenance()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.sourceKind = AnalysisSourceKind::RangeFrame;
        request.rangeChannel = RangeFrameChannel::Confidence;

        AnalysisDataset data;
        data.mode = AnalysisMode::Measure;
        data.statistics.push_back({QStringLiteral("Confidence"),
                                   1,
                                   0.5,
                                   0.5,
                                   0.5,
                                   0.0,
                                   {"range.confidence",
                                    "Confidence",
                                    "",
                                    MeasurementValueDomain::Native,
                                    MeasurementSampleKind::GridSample,
                                    32},
                                   1});

        RangeSamples frame;
        frame.width = 1;
        frame.height = 1;
        frame.zValues = {1.0F};
        frame.confidenceValues = {0.5F};
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("range"),
            12,
            publishedRange(frame),
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Confidence);

        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            data,
            request,
            snapshot);

        QCOMPARE(result.source.sourceId, QStringLiteral("range"));
        QCOMPARE(result.source.kind, AnalysisSourceKind::RangeFrame);
        QCOMPARE(result.source.rangeChannel,
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Confidence));
        QCOMPARE(result.source.fieldIds, QVector<QString>{QStringLiteral("range.confidence")});
        QCOMPARE(result.request.sourceKind,
                 std::optional<AnalysisSourceKind>(AnalysisSourceKind::RangeFrame));
        QCOMPARE(result.request.rangeChannel,
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Confidence));
    }

    void emptyResultKeepsDiagnostic()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.id = 2;

        const AnalysisResult result = AnalysisResultFactory::empty(
            request,
            std::nullopt,
            QStringLiteral("No finite samples"));

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Empty));
        QCOMPARE(static_cast<int>(result.errorCode),
                 static_cast<int>(AnalysisErrorCode::NoValidSamples));
        QCOMPARE(result.diagnostic, QStringLiteral("No finite samples"));
        QVERIFY(!result.resultId.isNull());
    }

    void storePublishesImmutableRecords()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;

        AnalysisDataset data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.x = {0.0};
        series.y = {5.0};
        data.series.push_back(series);
        data.hasExactSourceSampleCounts = true;
        data.sourceSampleTotal = data.sourceSampleValid = 1;

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"),
            1,
            QImage(1, 1, QImage::Format_Grayscale8));
        AnalysisResultStore store;
        AnalysisResult mutableResult = AnalysisResultFactory::fromDataset(
            data,
            request,
            snapshot);
        const QUuid resultId = mutableResult.resultId;
        const AnalysisResultPtr published = store.append(std::move(mutableResult));

        QVERIFY(published != nullptr);
        QCOMPARE(store.size(), 1);
        QCOMPARE(store.results().front()->resultId, resultId);
        QCOMPARE(store.results().front()->dataset->series.front().y.front(), 5.0);
        QVERIFY(store.remove(resultId));
        QVERIFY(store.results().isEmpty());
    }

    void storeEmitsStructuredAnalysisDiagnostics()
    {
        AnalysisResultStore store;
        ScopedAnalysisDiagnostics diagnostics;
        AnalysisResult result;
        result.mode = AnalysisMode::Measure;
        result.source.sourceId = QStringLiteral("calibration-sample");
        result.source.producerFrameId = QStringLiteral("576460752303423523");
        result.source.generation = 9007199254741497ULL;
        result.region.id = 18014398509481989ULL;
        result.region.shape = AnalysisRegionShape::Rectangle;
        result.region.center = QPointF(-1.75, 3.125);
        result.region.width = 3.5;
        result.region.height = 2.75;
        result.region.angle = 11.25;
        result.sampleCounts.total = 6;
        result.sampleCounts.valid = 2;
        result.sampleCounts.invalid = 4;
        result.sampleCounts.exact = true;
        AnalysisDataset data;
        data.statistics.push_back({QStringLiteral("Calibrated height"), 2, -2.5, 7.5, 2.5, 5.0, {}, 6});
        result.dataset = std::make_shared<const AnalysisDataset>(std::move(data));

        const auto ready = store.append(result);
        QVERIFY(ready && ready->isReady());
        QCOMPARE(diagnostics.messages.size(), 1);
        const auto event = analysisDiagnosticRecord(diagnostics.messages.front());
        QCOMPARE(event.value("event"), QJsonValue(QStringLiteral("analysis_result")));
        const auto fields = event.value("fields").toObject();
        QCOMPARE(fields.value("resultId"), QJsonValue(ready->resultId.toString(QUuid::WithoutBraces)));
        QCOMPARE(fields.value("mode"), QJsonValue(QStringLiteral("Measure")));
        QCOMPARE(fields.value("state"), QJsonValue(static_cast<int>(AnalysisResultState::Ready)));
        QCOMPARE(fields.value("errorCode"), QJsonValue(static_cast<int>(AnalysisErrorCode::None)));
        QCOMPARE(fields.value("sourceId"), QJsonValue(QStringLiteral("calibration-sample")));
        QCOMPARE(fields.value("frameId"), QJsonValue(QStringLiteral("576460752303423523")));
        QCOMPARE(fields.value("generation"), QJsonValue(QStringLiteral("9007199254741497")));
        QCOMPARE(fields.value("regionId"), QJsonValue(QStringLiteral("18014398509481989")));
        QCOMPARE(fields.value("shape"), QJsonValue(static_cast<int>(AnalysisRegionShape::Rectangle)));
        QCOMPARE(fields.value("centerX"), QJsonValue(-1.75));
        QCOMPARE(fields.value("centerY"), QJsonValue(3.125));
        QCOMPARE(fields.value("width"), QJsonValue(3.5));
        QCOMPARE(fields.value("height"), QJsonValue(2.75));
        QCOMPARE(fields.value("angle"), QJsonValue(11.25));
        QCOMPARE(fields.value("samplesTotal"), QJsonValue(QStringLiteral("6")));
        QCOMPARE(fields.value("samplesValid"), QJsonValue(QStringLiteral("2")));
        QCOMPARE(fields.value("samplesInvalid"), QJsonValue(QStringLiteral("4")));
        QCOMPARE(fields.value("countsExact"), QJsonValue(true));
        const QJsonObject expectedStatistics{{"name", "Calibrated height"}, {"count", "2"},
            {"minimum", -2.5}, {"maximum", 7.5}, {"mean", 2.5}, {"stddev", 5.0}};
        QCOMPARE(fields.value("statistics"), QJsonValue(QJsonArray{expectedStatistics}));

        result.state = AnalysisResultState::Error;
        result.errorCode = AnalysisErrorCode::CalculationFailed;
        result.diagnostic = QStringLiteral("Synthetic calibration rejected");
        result.dataset.reset();
        const auto failed = store.append(result);
        QVERIFY(failed && !failed->isReady());
        QCOMPARE(diagnostics.messages.size(), 2);
        const auto failureEvent = analysisDiagnosticRecord(diagnostics.messages.back());
        QCOMPARE(failureEvent.value("event"), QJsonValue(QStringLiteral("analysis_result")));
        const auto failure = failureEvent.value("fields").toObject();
        QCOMPARE(failure.value("resultId"), QJsonValue(failed->resultId.toString(QUuid::WithoutBraces)));
        QCOMPARE(failure.value("state"), QJsonValue(static_cast<int>(AnalysisResultState::Error)));
        QCOMPARE(failure.value("errorCode"), QJsonValue(static_cast<int>(AnalysisErrorCode::CalculationFailed)));
        QCOMPARE(failure.value("diagnostic"), QJsonValue(QStringLiteral("Synthetic calibration rejected")));
        QCOMPARE(failure.value("statistics"), QJsonValue(QJsonArray{}));

        diagnostics.disableDebug();
        const auto silent = store.append(std::move(result));
        QCOMPARE(diagnostics.messages.size(), 2);
        QCOMPARE(store.size(), 3);
        QVERIFY(silent && store.results().back() == silent);
    }
};

QTEST_GUILESS_MAIN(AnalysisResultTests)

#include "AnalysisResultTests.moc"
