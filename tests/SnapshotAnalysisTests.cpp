#include "engine/GraphicsViewer.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/analysis/MeasurementSnapshot.h"

#include <QImage>
#include <QtTest/QtTest>

#include <cmath>
#include <limits>

namespace
{
std::shared_ptr<const GraphicsFrame> imageRoot()
{
    QImage pixels(4, 2, QImage::Format_Grayscale8);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x) pixels.scanLine(y)[x] = static_cast<uchar>(10 * (y * 4 + x + 1));
    GraphicsFrameBuilder builder(GraphicsFrameContext::local());
    builder.addImage("image", graphicsImageFromQImage(builder, pixels).value());
    return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
}

std::shared_ptr<const GraphicsFrame> rangeRoot()
{
    GraphicsFrameBuilder builder;
    RangeFrame range;
    range.width = 4;
    range.height = 2;
    range.zValues = builder.adopt(std::vector<float>{1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F, 7.0F, 8.0F}).value();
    range.validMask = builder.adopt(std::vector<std::uint8_t>{1, 1, 1, 1, 1, 1, 0, 1}).value();
    builder.addRange("range", std::move(range), "Range");
    return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
}

MeasurementSnapshot imageSnapshot()
{
    return *MeasurementSnapshot::fromGraphicsFrame(imageRoot(), "image", AnalysisSourceKind::Image, "source");
}

MeasurementSnapshot rangeSnapshot()
{
    return *MeasurementSnapshot::fromGraphicsFrame(rangeRoot(), "range", AnalysisSourceKind::RangeFrame, "source", RangeFrameChannel::Range);
}

AnalysisRequest fullRequest(const AnalysisMode mode, const AnalysisSourceKind kind)
{
    AnalysisRequest request;
    request.mode = mode;
    request.sourceKind = kind;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(1.5, 0.5);
    request.region.width = 4;
    request.region.height = 2;
    return request;
}

void compareStatistics(const AnalysisResult& left, const AnalysisResult& right)
{
    QVERIFY(left.isReady());
    QVERIFY(right.isReady());
    QCOMPARE(left.dataset->statistics.size(), right.dataset->statistics.size());
    for (std::size_t index = 0; index < left.dataset->statistics.size(); ++index)
    {
        const auto& a = left.dataset->statistics[index];
        const auto& b = right.dataset->statistics[index];
        QCOMPARE(a.name, b.name);
        QCOMPARE(a.count, b.count);
        QCOMPARE(a.total, b.total);
        QCOMPARE(a.minimum, b.minimum);
        QCOMPARE(a.maximum, b.maximum);
        QCOMPARE(a.mean, b.mean);
        QCOMPARE(a.stddev, b.stddev);
    }
}
}

class SnapshotAnalysisTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { GraphicsViewer::installDefaultSurfaceFormat(); }

    void imageStatisticsHaveIndependentExpectedValues()
    {
        const auto result = GraphicsViewer::calculateSnapshotAnalysis(fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image), imageSnapshot());
        QVERIFY2(result.isReady(), qPrintable(result.diagnostic));
        QCOMPARE(result.source.sourceId, QStringLiteral("source"));
        QCOMPARE(result.source.resourceId, QStringLiteral("image"));
        QVERIFY(!result.dataset->statistics.empty());
        const auto& row = result.dataset->statistics.front();
        // Eight samples 10, 20, ... 80: population stddev is sqrt(525).
        QCOMPARE(row.count, std::uint64_t(8));
        QCOMPARE(row.total, std::uint64_t(8));
        QCOMPARE(row.minimum, 10.0);
        QCOMPARE(row.maximum, 80.0);
        QCOMPARE(row.mean, 45.0);
        QVERIFY(std::abs(row.stddev - std::sqrt(525.0)) < 1e-9);
    }

    void rangeStatisticsSeparateValidFromInvalidCounts()
    {
        const auto result = GraphicsViewer::calculateSnapshotAnalysis(fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame), rangeSnapshot());
        QVERIFY2(result.isReady(), qPrintable(result.diagnostic));
        const auto& row = result.dataset->statistics.front();
        QCOMPARE(row.total, std::uint64_t(8));
        QCOMPARE(row.count, std::uint64_t(7));
        QCOMPARE(row.minimum, 1.0);
        QCOMPARE(row.maximum, 8.0);
        QVERIFY(std::abs(row.mean - 29.0 / 7.0) < 1e-9);
    }

    void matchesRequestAnalysisAndRetainsNothing_data()
    {
        QTest::addColumn<bool>("range");
        QTest::addColumn<int>("mode");
        for (const auto mode : {AnalysisMode::Measure, AnalysisMode::Histogram, AnalysisMode::ProjectionProfile})
        {
            QTest::addRow("image-%d", static_cast<int>(mode)) << false << static_cast<int>(mode);
            QTest::addRow("range-%d", static_cast<int>(mode)) << true << static_cast<int>(mode);
        }
    }

    void matchesRequestAnalysisAndRetainsNothing()
    {
        QFETCH(bool, range);
        QFETCH(int, mode);
        const auto kind = range ? AnalysisSourceKind::RangeFrame : AnalysisSourceKind::Image;
        const auto request = fullRequest(static_cast<AnalysisMode>(mode), kind);
        GraphicsViewer engine(GraphicsFrameContext::local());
        const auto before = engine.analysisResults();
        const auto direct = GraphicsViewer::calculateSnapshotAnalysis(request, range ? rangeSnapshot() : imageSnapshot());
        QCOMPARE(engine.analysisResults().size(), before.size());
        const auto published = engine.requestAnalysis(request, range ? rangeSnapshot() : imageSnapshot(), false);
        QVERIFY(published);
        QCOMPARE(engine.analysisResults().size(), before.size() + 1);
        compareStatistics(direct, *published);
        QCOMPARE(direct.sampleCounts.valid, published->sampleCounts.valid);
        QCOMPARE(direct.sampleCounts.total, published->sampleCounts.total);
    }

    void refusesUnsupportedRequestsWithDiagnostics()
    {
        auto request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image);
        request.region.sourceId = QStringLiteral("elsewhere");
        auto result = GraphicsViewer::calculateSnapshotAnalysis(request, imageSnapshot());
        QVERIFY(!result.isReady());
        QCOMPARE(static_cast<int>(result.errorCode), static_cast<int>(AnalysisErrorCode::UnsupportedSource));
        QVERIFY(!result.diagnostic.isEmpty());

        result = GraphicsViewer::calculateSnapshotAnalysis(fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image), MeasurementSnapshot{});
        QVERIFY(!result.isReady());
        QCOMPARE(static_cast<int>(result.errorCode), static_cast<int>(AnalysisErrorCode::EmptySource));

        // A request kind that disagrees with the captured payload is refused, not reinterpreted.
        result = GraphicsViewer::calculateSnapshotAnalysis(fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame), imageSnapshot());
        QVERIFY(!result.isReady());
        QVERIFY(!result.diagnostic.isEmpty());
    }
};

QTEST_MAIN(SnapshotAnalysisTests)

#include "SnapshotAnalysisTests.moc"
