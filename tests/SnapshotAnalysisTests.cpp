#include "engine/GraphicsViewer.h"
#include "GraphicsImageFixture.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "engine/analysis/AnalysisComparison.h"

#include <QImage>
#include <QtTest/QtTest>

#include <array>
#include <cmath>
#include <limits>

namespace
{
std::shared_ptr<const GraphicsFrame> imageRoot()
{
    QImage pixels(4, 2, QImage::Format_Grayscale8);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x) pixels.scanLine(y)[x] = static_cast<uchar>(10 * (y * 4 + x + 1));
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    addGraphicsImage(builder, "image", graphicsImageFromQImage(builder, pixels).value(), {});
    return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
}

std::shared_ptr<const GraphicsFrame> coverageImageRoot(bool reported)
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const std::array<std::uint8_t, 12> original{0, 42, 23, 24, 5, 0xA1,
                                               6, 7, 25, 26, 10, 0xB2};
    const std::array<std::uint8_t, 10> independent{11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
    const std::array<std::uint8_t, 10> plain{31, 32, 33, 34, 35, 36, 37, 38, 39, 40};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{5U, 2U};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;

    GraphicsFrameBuilder builder;
    const auto raw = builder.addSourceComponent("original", layout, {{original.data(), original.size()}});
    if (reported)
        raw.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
            {0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable},
            {3, 0, 1, 1, State::Unknown}}};
    builder.addImage("alias", raw, "Reported");
    const auto independentImage = builder.addImage("independent", GraphicsImageSource{
        independent.data(), 5, 2, GraphicsPixelFormat::Mono8, 5, independent.size()}, "Independent");
    independentImage.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, Regions{
        {4, 0, 1, 2, State::Measured}, {0, 0, 1, 2, State::Unavailable}}};
    builder.addImage("plain", GraphicsImageSource{
        plain.data(), 5, 2, GraphicsPixelFormat::Mono8, 5, plain.size()}, "Plain");
    auto frame = builder.publish();
    return frame ? std::make_shared<const GraphicsFrame>(std::move(frame).value()) : nullptr;
}

std::shared_ptr<const GraphicsFrame> rangeRoot()
{
    GraphicsFrameAssembler builder;
    RangeSamples range;
    range.width = 4;
    range.height = 2;
    range.zValues = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F, 7.0F, 8.0F};
    range.validMask = {1, 1, 1, 1, 1, 1, 0, 1};
    range.addTo(builder, "range", "Range");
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

template <typename T>
std::shared_ptr<const GraphicsFrame> typedScalarRangeRoot(const std::string& name, const std::vector<T>& values,
                                                          const MeasurementFieldDescriptor& descriptor = {},
                                                          const double scale = 1.0, const double offset = 0.0)
{
    GraphicsFrameBuilder builder;
    auto range = builder.addRange("range", static_cast<int>(values.size()), 1);
    range->lengthUnit = GraphicsLengthUnit::Millimeter;
    const std::vector<float> z(values.size(), 1.0F);
    range.addZ(z.data());
    range.addScalarField(name, values.data(), descriptor);
    range->scalarFields.back().values.scale = scale;
    range->scalarFields.back().values.offset = offset;
    auto published = builder.publish();
    return published ? std::make_shared<const GraphicsFrame>(std::move(published).value()) : nullptr;
}

AnalysisResult measureRangeScalar(const std::shared_ptr<const GraphicsFrame>& root, const std::string& name)
{
    const auto snapshot = MeasurementSnapshot::fromGraphicsFrame(
        root, "range", AnalysisSourceKind::RangeFrame, "source", RangeFrameChannel::scalar(name));
    if (!snapshot) return {};
    AnalysisRequest request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame);
    request.rangeChannel = RangeFrameChannel::scalar(name);
    request.region.center = QPointF(0.5, 0.0);
    request.region.width = 2.0;
    request.region.height = 1.0;
    return GraphicsViewer::calculateSnapshotAnalysis(request, *snapshot);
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
    void rasterCoverageExcludesUnknownAndUnavailableFromAllAnalysisModes()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        constexpr std::array<std::uint8_t, 10> pixels{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{5U, 2U};
        layout.parts.resize(1U);
        layout.parts[0].kind = GraphicsSampleStorageKind::Raster;
        layout.parts[0].extent = layout.extent;
        layout.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 40U};
        layout.parts[0].byteOrder = GraphicsSampleByteOrder::NotApplicable;
        GraphicsFrameBuilder builder;
        const auto raw = builder.addSourceComponent("source", layout, {{pixels.data(), pixels.size()}});
        raw.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
            {0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable}, {3, 0, 1, 1, State::Unknown}}};
        builder.addImage("covered", raw);
        builder.addImage("plain", {pixels.data(), 5, 2, GraphicsPixelFormat::Mono8});
        auto built = builder.publish();
        QVERIFY(built);
        auto frame = std::make_shared<const GraphicsFrame>(std::move(built).value());
        const auto covered = MeasurementSnapshot::fromGraphicsFrame(frame, "covered", AnalysisSourceKind::Image, "source");
        const auto plain = MeasurementSnapshot::fromGraphicsFrame(frame, "plain", AnalysisSourceKind::Image, "source");
        QVERIFY(covered && plain);
        const auto coverage = covered->imageRasterCoverage();
        QVERIFY(coverage && coverage->resourceId == "source" && coverage->report->sourcePartIndex == 0U);
        QVERIFY(!plain->imageRasterCoverage());
        const auto* originalStorage = frame->firstSourceComponent()->payload.partBytes[0].data();
        frame.reset();
        const auto storedImage = imageBytes(covered->nativeImage);
        QCOMPARE(storedImage.data(), originalStorage);
        QVERIFY(std::equal(pixels.begin(), pixels.end(), storedImage.begin()));

        for (const auto mode : {AnalysisMode::Measure, AnalysisMode::Histogram, AnalysisMode::ProjectionProfile,
                                 AnalysisMode::LineProfile})
        {
            auto request = fullRequest(mode, AnalysisSourceKind::Image);
            request.region.center = QPointF(2.0, 0.5);
            request.region.width = 5.0;
            request.region.height = 2.0;
            if (mode == AnalysisMode::LineProfile)
            {
                request.region.shape = AnalysisRegionShape::Line;
                request.region.line = QLine(0, 0, 4, 0);
            }
            const auto report = AnalysisCalculator::fromSnapshotImage(*covered, request);
            const auto legacy = AnalysisCalculator::fromSnapshotImage(*plain, request);
            if (mode == AnalysisMode::ProjectionProfile)
            {
                QVERIFY(report.hasExactSourceSampleCounts && legacy.hasExactSourceSampleCounts);
                QCOMPARE(report.sourceSampleValid, std::uint64_t(4));
                QCOMPARE(report.sourceSampleTotal, std::uint64_t(10));
                QCOMPARE(legacy.sourceSampleValid, std::uint64_t(10));
                QCOMPARE(legacy.sourceSampleTotal, std::uint64_t(10));
                continue;
            }
            QVERIFY(!report.statistics.empty() && !legacy.statistics.empty());
            const auto& actual = report.statistics.front();
            const auto& control = legacy.statistics.front();
            QCOMPARE(actual.minimum, 0.0);
            QCOMPARE(control.minimum, 0.0);
            if (mode == AnalysisMode::LineProfile)
            {
                QCOMPARE(actual.total, std::uint64_t(5));
                QCOMPARE(actual.count, std::uint64_t(2));
                QCOMPARE(actual.mean, 21.0);
                QCOMPARE(control.total, std::uint64_t(5));
                QCOMPARE(control.count, std::uint64_t(5));
                QVERIFY(!report.series.empty());
                QCOMPARE(report.series.front().y[0], 0.0);
                QCOMPARE(report.series.front().y[1], 42.0);
                QVERIFY(std::isnan(report.series.front().y[2]));
                QVERIFY(std::isnan(report.series.front().y[3]));
            }
            else
            {
                QCOMPARE(actual.total, std::uint64_t(10));
                QCOMPARE(actual.count, std::uint64_t(4));
                QCOMPARE(actual.mean, 13.75);
                QCOMPARE(control.total, std::uint64_t(10));
                QCOMPARE(control.count, std::uint64_t(10));
            }
        }

        // A complete native Float32 image with explicit complete coverage
        // retains independent numerical validity (nonfinite is not measured).
        const std::array<float, 4> floats{0.0F, std::numeric_limits<float>::quiet_NaN(), 3.0F, 5.0F};
        GraphicsFrameBuilder floatBuilder;
        const auto image = floatBuilder.addImage("float", {floats.data(), 2, 2, GraphicsPixelFormat::Mono32f});
        image.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        auto floatFrame = floatBuilder.publish();
        QVERIFY(floatFrame);
        const auto snapshot = MeasurementSnapshot::fromGraphicsFrame(
            std::make_shared<const GraphicsFrame>(std::move(floatFrame).value()), "float", AnalysisSourceKind::Image, "source");
        QVERIFY(snapshot);
        auto request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image);
        request.region.center = QPointF(0.5, 0.5);
        request.region.width = request.region.height = 2.0;
        const auto measured = AnalysisCalculator::fromSnapshotImage(*snapshot, request);
        QVERIFY(!measured.statistics.empty());
        QCOMPARE(measured.statistics.front().count, std::uint64_t(3));
        QCOMPARE(measured.statistics.front().total, std::uint64_t(4));
        QCOMPARE(measured.statistics.front().minimum, 0.0);
        QVERIFY(std::abs(measured.statistics.front().mean - 8.0 / 3.0) < 1e-9);
    }

    void selectedSnapshotCoverageUsesViewerReducer()
    {
        const auto root = coverageImageRoot(true);
        QVERIFY(root);
        const auto snapshot = MeasurementSnapshot::fromGraphicsFrame(
            root, "alias", AnalysisSourceKind::Image, "source");
        QVERIFY(snapshot && snapshot->imageRasterCoverage());

        auto request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image);
        request.region.center = QPointF(2.0, 0.5);
        request.region.width = 5.0;
        const auto measured = GraphicsViewer::calculateSnapshotAnalysis(request, *snapshot);
        QVERIFY2(measured.isReady(), qPrintable(measured.diagnostic));
        QVERIFY(!measured.dataset->statistics.empty());
        const auto& stat = measured.dataset->statistics.front();
        QCOMPARE(stat.total, std::uint64_t(10));
        QCOMPARE(stat.count, std::uint64_t(4));
        QCOMPARE(stat.minimum, 0.0);
        QCOMPARE(stat.mean, 13.75);

        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 4, 0);
        const auto line = GraphicsViewer::calculateSnapshotAnalysis(request, *snapshot);
        QVERIFY2(line.isReady(), qPrintable(line.diagnostic));
        QVERIFY(!line.dataset->statistics.empty() && !line.dataset->series.empty());
        QCOMPARE(line.dataset->statistics.front().count, std::uint64_t(2));
        QCOMPARE(line.dataset->series.front().y[0], 0.0);
        QCOMPARE(line.dataset->series.front().y[1], 42.0);
        QVERIFY(std::isnan(line.dataset->series.front().y[2]));
        QVERIFY(std::isnan(line.dataset->series.front().y[3]));
    }

    void currentImageAnalysisUsesExactSelectedCoverage()
    {
        const auto first = coverageImageRoot(true);
        const auto next = coverageImageRoot(false);
        QVERIFY(first && next);
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.resize(400, 300);
        viewer.show();
        QVERIFY(viewer.setFrame(*first).admitted());
        QCOMPARE(viewer.displayMode(), GraphicsDisplayMode::Image2D);
        QTRY_COMPARE(viewer.viewState().pages.size(), std::size_t(3));
        if (viewer.viewState().sourceLayout != GraphicsSourceLayout::Tabs)
            QVERIFY(viewer.setSourceLayout(GraphicsSourceLayout::Tabs));

        const auto pageFor = [&viewer](const std::string& title) -> QString {
            for (const auto& page : viewer.viewState().pages)
                if (page.title == title) return QString::fromStdString(page.id);
            return {};
        };
        const QString reported = pageFor("Reported");
        const QString independent = pageFor("Independent");
        const QString plain = pageFor("Plain");
        QVERIFY(!reported.isEmpty() && !independent.isEmpty() && !plain.isEmpty());
        QVERIFY(reported != independent && reported != plain && independent != plain);

        auto request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::Image);
        request.region.center = QPointF(2.0, 0.5);
        request.region.width = 5.0;
        const auto expect = [&](const QString& source, std::uint64_t measuredCount, double minimum, double mean) {
            QVERIFY(viewer.setActive2DSource(source));
            auto selected = request;
            selected.region.sourceId = source;
            const auto result = viewer.requestAnalysis(selected);
            QVERIFY(result);
            QVERIFY2(result->isReady(), qPrintable(result->diagnostic));
            QCOMPARE(result->source.sourceId, source);
            QVERIFY(!result->dataset->statistics.empty());
            const auto& stat = result->dataset->statistics.front();
            QCOMPARE(stat.total, std::uint64_t(10));
            QCOMPARE(stat.count, measuredCount);
            QCOMPARE(stat.minimum, minimum);
            QCOMPARE(stat.mean, mean);
        };
        expect(reported, 4, 0.0, 13.75);
        expect(independent, 2, 15.0, 17.5);
        expect(plain, 10, 31.0, 35.5);
        expect(reported, 4, 0.0, 13.75);
        QVERIFY(viewer.setFrame(*next).admitted());
        expect(reported, 10, 0.0, 16.8);
    }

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

    void defaultSourceAliasesMatchCapturedSource()
    {
        AnalysisRequest request = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame);
        request.region.sourceId = QStringLiteral("__default__");
        MeasurementSnapshot snapshot = rangeSnapshot();
        snapshot.sourceId = QStringLiteral("");
        const auto result = GraphicsViewer::calculateSnapshotAnalysis(request, snapshot);
        QVERIFY2(result.isReady(), qPrintable(result.diagnostic));
    }

    void rangeLineProfileKeepsProducerFieldName()
    {
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = 3;
        range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xScale = range.yScale = 1.0;
        range.zValues = {1, 2, 3, 4, 5, 6};
        range.validMask = {1, 0, 1, 1, 1, 1};
        range.intensityValues = {20, 30, 40, 50, 60, 70};
        range.intensityValidMask = {1, 1, 1, 1, 0, 1};
        range.intensityField.id = "reflectance";
        range.intensityField.displayName = "Reflectance";
        range.intensityField.unitSymbol = "%";
        range.intensityField.bitsPerSample = 32;
        range.addTo(builder, "range", "Range");
        const auto root = std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
        const auto snapshot = MeasurementSnapshot::fromGraphicsFrame(
            root, "range", AnalysisSourceKind::RangeFrame, "source", RangeFrameChannel::Intensity);
        QVERIFY(snapshot);

        AnalysisRequest measure = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame);
        measure.region.center = QPointF(1, 0);
        measure.region.width = 3;
        measure.region.height = 1;
        const auto measured = GraphicsViewer::calculateSnapshotAnalysis(measure, *snapshot);
        QVERIFY2(measured.isReady(), qPrintable(measured.diagnostic));
        QCOMPARE(measured.dataset->statistics.size(), 1);
        const auto& measuredRow = measured.dataset->statistics.front();
        QCOMPARE(measuredRow.name, QStringLiteral("Reflectance"));
        QCOMPARE(measuredRow.field.displayName, std::string("Reflectance"));
        QCOMPARE(measuredRow.field.unitSymbol, std::string("%"));

        AnalysisRequest line = fullRequest(AnalysisMode::LineProfile, AnalysisSourceKind::RangeFrame);
        line.region.shape = AnalysisRegionShape::Line;
        line.region.line = QLine(0, 0, 2, 0);
        const auto result = GraphicsViewer::calculateSnapshotAnalysis(line, *snapshot);
        QVERIFY2(result.isReady(), qPrintable(result.diagnostic));
        QCOMPARE(result.source.rangeChannel, std::optional(RangeFrameChannel::Intensity));
        QCOMPARE(result.dataset->series.size(), 1);
        QCOMPARE(result.dataset->statistics.size(), 1);
        QCOMPARE(result.dataset->yField.displayName, std::string("Reflectance"));
        QCOMPARE(result.dataset->yLabel, QStringLiteral("Reflectance"));
        const auto& series = result.dataset->series.front();
        QCOMPARE(series.field.id, std::string("reflectance"));
        QCOMPARE(series.field.displayName, std::string("Reflectance"));
        QCOMPARE(series.field.unitSymbol, std::string("%"));
        QCOMPARE(series.field.bitsPerSample, std::uint8_t{32});
        QCOMPARE(result.dataset->xUnit, std::optional(GraphicsLengthUnit::Millimeter));
        QCOMPARE(series.x, QVector<double>({0, 1, 2}));
        // The middle sample has no valid depth, but its reflectance is valid.
        QCOMPARE(series.y, QVector<double>({20, 30, 40}));
        const auto& row = result.dataset->statistics.front();
        QCOMPARE(row.field.id, measuredRow.field.id);
        QCOMPARE(row.field.displayName, measuredRow.field.displayName);
        QCOMPARE(row.field.unitSymbol, measuredRow.field.unitSymbol);
        QCOMPARE(row.count, std::uint64_t{3});
        QCOMPARE(row.total, std::uint64_t{3});
        QCOMPARE(row.minimum, 20.0);
        QCOMPARE(row.maximum, 40.0);
        QCOMPARE(row.mean, 30.0);
        // The plot legend and the numeric result use the same reported field
        // identity as the axis and the Measure result, not a generic channel.
        QCOMPARE(series.name, QStringLiteral("Reflectance"));
        QCOMPARE(row.name, measuredRow.name);
    }

    void largeOffsetTinyRangeAnalysisKeepsPitch()
    {
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = 2;
        range.height = 1;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xOffset = 1000.0;
        range.xScale = 1.0e-6;
        range.yOffset = 2000.0;
        range.yScale = 1.0e-6;
        range.z.offset = 1000.0;
        range.z.scale = 1.0e-6;
        range.zValues = {0.0F, 1.0F};
        range.addTo(builder, "range", "Range");
        const auto root = std::make_shared<const GraphicsFrame>(
            std::move(builder).publish().value());
        const MeasurementSnapshot snapshot = *MeasurementSnapshot::fromGraphicsFrame(
            root, "range", AnalysisSourceKind::RangeFrame, "source", RangeFrameChannel::Range);

        AnalysisRequest measure = fullRequest(AnalysisMode::Measure, AnalysisSourceKind::RangeFrame);
        measure.region.center = QPointF(0.5, 0.0);
        measure.region.width = 2.0;
        measure.region.height = 1.0;
        const auto measured = GraphicsViewer::calculateSnapshotAnalysis(measure, snapshot);
        QVERIFY2(measured.isReady(), qPrintable(measured.diagnostic));
        QCOMPARE(measured.dataset->statistics.size(), 1);
        const auto& row = measured.dataset->statistics.front();
        QCOMPARE(row.count, std::uint64_t(2));
        QVERIFY(std::abs(row.minimum - 1000.0) < 1e-12);
        QVERIFY(std::abs(row.maximum - 1000.000001) < 1e-12);

        AnalysisRequest histogram = fullRequest(AnalysisMode::Histogram, AnalysisSourceKind::RangeFrame);
        histogram.region = measure.region;
        histogram.bins = 2;
        histogram.histogramBinMode = HistogramBinMode::FixedCount;
        const auto histogramResult = GraphicsViewer::calculateSnapshotAnalysis(histogram, snapshot);
        QVERIFY2(histogramResult.isReady(), qPrintable(histogramResult.diagnostic));
        QCOMPARE(histogramResult.dataset->series.size(), 1);
        QVERIFY(histogramResult.dataset->minX >= 999.999999999);
        QVERIFY(histogramResult.dataset->maxX <= 1000.000002);
        std::uint64_t total = 0;
        for (const auto count : histogramResult.dataset->series.front().binCounts) total += count;
        QCOMPARE(total, std::uint64_t(2));

        AnalysisRequest line = fullRequest(AnalysisMode::LineProfile, AnalysisSourceKind::RangeFrame);
        line.region.shape = AnalysisRegionShape::Line;
        line.region.line = QLine(0, 0, 1, 0);
        const auto lineResult = GraphicsViewer::calculateSnapshotAnalysis(line, snapshot);
        QVERIFY2(lineResult.isReady(), qPrintable(lineResult.diagnostic));
        QCOMPARE(lineResult.dataset->series.size(), 1);
        const auto& series = lineResult.dataset->series.front();
        QCOMPARE(series.x.size(), 2);
        QVERIFY(std::abs(series.x.back() - series.x.front() - 1.0e-6) < 1e-12);
        QVERIFY(std::abs(series.y.front() - 1000.0) < 1e-12);
        QVERIFY(std::abs(series.y.back() - 1000.000001) < 1e-12);
    }

    void signed32DeclaredBitsHistogramCoversSamples()
    {
        GraphicsFrameAssembler builder;
        ImageSamples image;
        image.width = 2;
        image.height = 1;
        image.stride = 8;
        image.format = GraphicsPixelFormat::Data32s;
        image.significantBits = 12;
        image.bytes = bytesOf(std::vector<std::int32_t>{-7, 8});
        image.addTo(builder, "image", "Image");
        const auto root = std::make_shared<const GraphicsFrame>(
            std::move(builder).publish().value());
        const MeasurementSnapshot snapshot = *MeasurementSnapshot::fromGraphicsFrame(
            root, "image", AnalysisSourceKind::Image, "source");
        AnalysisRequest request = fullRequest(AnalysisMode::Histogram, AnalysisSourceKind::Image);
        request.region.center = QPointF(0.5, 0.0);
        request.region.width = 2.0;
        request.region.height = 1.0;
        request.bins = 256;
        request.histogramBinMode = HistogramBinMode::Automatic;
        const auto result = GraphicsViewer::calculateSnapshotAnalysis(request, snapshot);
        QVERIFY2(result.isReady(), qPrintable(result.diagnostic));
        QCOMPARE(result.dataset->series.size(), 1);
        const auto& series = result.dataset->series.front();
        std::uint64_t total = 0;
        for (const auto count : series.binCounts) total += count;
        QCOMPARE(total, std::uint64_t(2));
        QVERIFY(series.binEdges.front() <= -7.0);
        QVERIFY(series.binEdges.back() >= 8.0);
    }

    void rangeScalarDescriptorsCarryStoredTypeAndBits()
    {
        const auto u8 = typedScalarRangeRoot<std::uint8_t>("Reading", {10, 20});
        const auto u16 = typedScalarRangeRoot<std::uint16_t>("Reading", {10, 20});
        const auto s8 = typedScalarRangeRoot<std::int8_t>("Reading", {10, 20});
        QVERIFY(u8 && u16 && s8);
        const auto a = measureRangeScalar(u8, "Reading");
        const auto b = measureRangeScalar(u16, "Reading");
        const auto c = measureRangeScalar(s8, "Reading");
        QVERIFY2(a.isReady(), qPrintable(a.diagnostic));
        QVERIFY2(b.isReady(), qPrintable(b.diagnostic));
        QVERIFY2(c.isReady(), qPrintable(c.diagnostic));
        QCOMPARE(a.dataset->statistics.front().field.bitsPerSample, std::uint8_t{8});
        QCOMPARE(b.dataset->statistics.front().field.bitsPerSample, std::uint8_t{16});
        QCOMPARE(c.dataset->statistics.front().field.bitsPerSample, std::uint8_t{8});
        QCOMPARE(a.dataset->statistics.front().field.displayName, std::string("Reading"));

        QVERIFY(compareAnalysisStatistics(a, a).isComparable());
        const auto differentBits = compareAnalysisStatistics(a, b);
        QVERIFY(!differentBits.isComparable());
        QCOMPARE(differentBits.mismatches, QVector<AnalysisComparisonMismatch>{AnalysisComparisonMismatch::QuantityOrUnit});
        const auto differentTypes = compareAnalysisStatistics(a, c);
        QVERIFY(!differentTypes.isComparable());
        QCOMPARE(differentTypes.mismatches, QVector<AnalysisComparisonMismatch>{AnalysisComparisonMismatch::QuantityOrUnit});

        // A producer descriptor keeps its name, unit, domain and known bit count; only bits it left open are filled.
        const MeasurementFieldDescriptor given{"reading", "Given", "%", MeasurementValueDomain::Decoded,
                                               MeasurementSampleKind::GridSample, 12};
        const auto given16 = typedScalarRangeRoot<std::uint16_t>("Reading", {10, 20}, given);
        const auto givenResult = measureRangeScalar(given16, "Reading");
        QVERIFY2(givenResult.isReady(), qPrintable(givenResult.diagnostic));
        const auto& field = givenResult.dataset->statistics.front().field;
        QCOMPARE(field.id, std::string("reading"));
        QCOMPARE(field.displayName, std::string("Given"));
        QCOMPARE(field.unitSymbol, std::string("%"));
        QCOMPARE(field.domain, MeasurementValueDomain::Decoded);
        QCOMPARE(field.bitsPerSample, std::uint8_t{12});

        // Codes and calibrated values without a unit are different quantities, even if the producer calls both native.
        const MeasurementFieldDescriptor native{"reading", "Given", "", MeasurementValueDomain::Native,
                                                MeasurementSampleKind::GridSample, 8};
        const auto codes = measureRangeScalar(typedScalarRangeRoot<std::uint8_t>("Reading", {10, 20}, native), "Reading");
        const auto scaled = measureRangeScalar(typedScalarRangeRoot<std::uint8_t>("Reading", {10, 20}, native, 0.5), "Reading");
        QVERIFY(codes.isReady() && scaled.isReady());
        QVERIFY(compareAnalysisStatistics(scaled, scaled).isComparable());
        QVERIFY(!compareAnalysisStatistics(codes, scaled).isComparable());

        // Calibration and a unit keep their existing comparison policy across stored types.
        const auto calibrated8 = typedScalarRangeRoot<std::uint8_t>("Reading", {10, 20}, {}, 2.0, 1.0);
        const auto calibrated16 = typedScalarRangeRoot<std::int16_t>("Reading", {10, 20}, {}, 2.0, 1.0);
        const auto calibratedA = measureRangeScalar(calibrated8, "Reading");
        const auto calibratedB = measureRangeScalar(calibrated16, "Reading");
        QVERIFY2(calibratedA.isReady(), qPrintable(calibratedA.diagnostic));
        QVERIFY2(calibratedB.isReady(), qPrintable(calibratedB.diagnostic));
        const auto calibrated = compareAnalysisStatistics(calibratedA, calibratedB);
        QVERIFY(calibrated.isComparable());
        QCOMPARE(calibrated.deltas.front().mean.delta, std::optional<double>(0.0));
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
