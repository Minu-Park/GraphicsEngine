#include "engine/analysis/AnalysisCompatibilityAdapter.h"
#include "engine/analysis/AnalysisResultStore.h"

#include <QImage>
#include <QtTest/QtTest>

class AnalysisResultTests final : public QObject
{
    Q_OBJECT

private slots:
    void rangeSnapshotOwnsSourcePayload()
    {
        RangeFrame frame;
        frame.width = 2;
        frame.height = 1;
        frame.zValues = {1.0F, 2.0F};
        frame.frameId = "frame-17";
        frame.sensorType = "LMI";

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("heliotis"),
            9,
            frame,
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Range);

        QVERIFY(snapshot.isValid());
        QCOMPARE(snapshot.sourceId, QStringLiteral("heliotis"));
        QCOMPARE(snapshot.generation, std::uint64_t{9});
        QCOMPARE(snapshot.producerFrameId, QStringLiteral("frame-17"));
        QCOMPARE(snapshot.rangeChannel, std::optional<RangeFrameChannel>(RangeFrameChannel::Range));
        QVERIFY(snapshot.rangeFrame.has_value());
        QCOMPARE(snapshot.rangeFrame->zValues[0], 1.0F);

        frame.zValues[0] = 99.0F;
        QCOMPARE(snapshot.rangeFrame->zValues[0], 1.0F);
    }

    void zeroValuedSeriesIsNotMistakenForEmpty()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.id = 4;
        request.region.shape = AnalysisRegionShape::Rectangle;

        AnalysisData data;
        data.mode = AnalysisMode::Histogram;
        data.title = QStringLiteral("Histogram");
        data.region = request.region;
        AnalysisSeries series;
        series.name = QStringLiteral("Gray");
        series.x = {0.0};
        series.y = {0.0};
        data.series.push_back(series);

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"),
            3,
            QImage(1, 1, QImage::Format_Grayscale8));
        const AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
            data,
            request,
            snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Ready));
        QCOMPARE(static_cast<int>(result.errorCode), static_cast<int>(AnalysisErrorCode::None));
        QVERIFY(result.compatibilityData != nullptr);
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{1});
        QVERIFY(!result.sampleCounts.exact);
        QVERIFY(result.plotDataset != nullptr);
        QCOMPARE(result.plotDataset->series.size(), 1);
    }

    void invalidMeasurementSamplesBecomeAnEmptyResult()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.id = 5;

        AnalysisData data;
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
        const AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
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
        AnalysisData data;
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
        const AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
            data, request, snapshot);

        QCOMPARE(static_cast<int>(result.state), static_cast<int>(AnalysisResultState::Ready));
        QCOMPARE(result.sampleCounts.total, std::uint64_t{6});
        QCOMPARE(result.sampleCounts.valid, std::uint64_t{6});
        QCOMPARE(result.sampleCounts.invalid, std::uint64_t{0});
        QVERIFY(result.sampleCounts.exact);
        QVERIFY(result.plotDataset != nullptr);
        QCOMPARE(result.plotDataset->series.front().sampleCounts,
                 QVector<std::uint64_t>({2U, 2U, 2U}));
        QCOMPARE(result.plotDataset->series.front().totalSampleCounts,
                 QVector<std::uint64_t>({2U, 2U, 2U}));
    }

    void invalidProjectionReportsZeroOfSourceLocations()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        AnalysisData data;
        data.mode = AnalysisMode::ProjectionProfile;
        data.hasExactSourceSampleCounts = true;
        data.sourceSampleTotal = 6;
        data.sourceSampleValid = 0;
        RangeFrame frame;
        frame.width = 3;
        frame.height = 2;
        frame.zValues.assign(6, 0.0F);
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("range"),
            6,
            frame,
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Range);
        const AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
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
        const AnalysisResult result = AnalysisCompatibilityAdapter::cancelled(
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

        AnalysisData data;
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

        RangeFrame frame;
        frame.width = 1;
        frame.height = 1;
        frame.zValues = {1.0F};
        frame.confidence = {0.5F};
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("range"),
            12,
            frame,
            QStringLiteral("RangeFrame"),
            RangeFrameChannel::Confidence);

        const AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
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
        request.mode = AnalysisMode::Statistics;
        request.region.id = 2;

        const AnalysisResult result = AnalysisCompatibilityAdapter::empty(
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

        AnalysisData data;
        data.mode = AnalysisMode::LineProfile;
        AnalysisSeries series;
        series.x = {0.0};
        series.y = {5.0};
        data.series.push_back(series);

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("__default__"),
            1,
            QImage(1, 1, QImage::Format_Grayscale8));
        AnalysisResultStore store;
        AnalysisResult mutableResult = AnalysisCompatibilityAdapter::fromLegacy(
            data,
            request,
            snapshot);
        const QUuid resultId = mutableResult.resultId;
        const AnalysisResultPtr published = store.append(std::move(mutableResult));

        QVERIFY(published != nullptr);
        QCOMPARE(store.size(), 1);
        QCOMPARE(store.results().front()->resultId, resultId);
        QCOMPARE(store.results().front()->compatibilityData->series.front().y.front(), 5.0);
        QVERIFY(store.remove(resultId));
        QVERIFY(store.results().isEmpty());
    }
};

QTEST_GUILESS_MAIN(AnalysisResultTests)

#include "AnalysisResultTests.moc"
