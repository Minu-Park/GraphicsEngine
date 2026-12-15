#include "engine/analysis/AnalysisComparison.h"

#include <QtTest/QtTest>

#include <limits>

namespace
{
MeasurementFieldDescriptor depthField()
{
    MeasurementFieldDescriptor field;
    field.id = "range.z";
    field.displayName = "Depth";
    field.unitSymbol = "mm";
    field.domain = MeasurementValueDomain::Calibrated;
    return field;
}

AnalysisStatistics row(const QString& name, std::uint64_t count, double minimum, double maximum, double mean, double stddev)
{
    return {name, count, minimum, maximum, mean, stddev, depthField(), count + 1};
}

/** @brief Builds a Ready Measure result over one rectangle with two statistics rows. */
AnalysisResult measureResult(const double meanOffset = 0.0)
{
    AnalysisResult result;
    result.mode = AnalysisMode::Measure;
    result.algorithmVersion = QStringLiteral("analysis-v1");
    result.source.kind = AnalysisSourceKind::RangeFrame;
    result.source.rangeChannel = RangeFrameChannel::Range;
    result.source.sourceFormat = QStringLiteral("Coord3D_C32f");
    result.region.shape = AnalysisRegionShape::Rectangle;
    result.region.center = {10.5, 20.5};
    result.region.width = 8;
    result.region.height = 6;
    result.request.mode = result.mode;
    result.request.region = result.region;
    auto dataset = std::make_shared<AnalysisDataset>();
    dataset->mode = result.mode;
    dataset->statisticsUnit = GraphicsLengthUnit::Millimeter;
    dataset->statistics = {row(QStringLiteral("Depth"), 48, 1.0, 5.0, 3.0 + meanOffset, 0.5),
                           row(QStringLiteral("Depth valid"), 40, 2.0, 4.0, 3.5 + meanOffset, 0.25)};
    result.dataset = std::move(dataset);
    return result;
}

AnalysisDataset& mutableDataset(AnalysisResult& result)
{
    auto copy = std::make_shared<AnalysisDataset>(*result.dataset);
    auto& reference = *copy;
    result.dataset = std::move(copy);
    return reference;
}

QVector<AnalysisComparisonMismatch> only(AnalysisComparisonMismatch value) { return {value}; }
}

class AnalysisComparisonTests final : public QObject
{
    Q_OBJECT

private slots:
    void compatibleResultsProduceAfterMinusBeforeDeltasInBeforeOrder()
    {
        const auto before = measureResult();
        auto after = measureResult(0.75);
        // Reverse after row order: identity, not position, pairs rows.
        auto& rows = mutableDataset(after).statistics;
        std::reverse(rows.begin(), rows.end());
        rows[1].count = 50;
        const auto comparison = compareAnalysisStatistics(before, after);
        QVERIFY(comparison.isComparable());
        QCOMPARE(comparison.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(comparison.deltas.size(), 2);
        const auto& first = comparison.deltas[0];
        QCOMPARE(first.name, QStringLiteral("Depth"));
        QCOMPARE(first.field.unitSymbol, std::string("mm"));
        QCOMPARE(first.beforeCount, std::uint64_t(48));
        QCOMPARE(first.afterCount, std::uint64_t(50));
        QCOMPARE(first.beforeTotal, std::uint64_t(49));
        QCOMPARE(first.mean.before, 3.0);
        QCOMPARE(first.mean.after, 3.75);
        QCOMPARE(first.mean.delta, std::optional<double>(0.75));
        QCOMPARE(first.minimum.delta, std::optional<double>(0.0));
        QCOMPARE(comparison.deltas[1].name, QStringLiteral("Depth valid"));
        QCOMPARE(comparison.deltas[1].mean.delta, std::optional<double>(0.75));
    }

    void representationPrecisionIsNotNumericIdentity()
    {
        auto before = measureResult();
        auto after = measureResult(0.5);
        for (auto& row : mutableDataset(before).statistics) row.field.bitsPerSample = 16;
        for (auto& row : mutableDataset(after).statistics) row.field.bitsPerSample = 12;
        const auto comparison = compareAnalysisStatistics(before, after);
        QVERIFY(comparison.isComparable());
        QCOMPARE(comparison.deltas.size(), 2);
        QCOMPARE(comparison.deltas[0].field.bitsPerSample, std::uint8_t(16));
        QCOMPARE(comparison.deltas[0].mean.delta, std::optional<double>(0.5));
    }

    void fieldPrecisionIdentity_data()
    {
        QTest::addColumn<int>("domain");
        QTest::addColumn<QString>("unit");
        QTest::addColumn<bool>("comparableAfterPrecisionChange");
        QTest::newRow("calibrated-without-unit")
            << int(MeasurementValueDomain::Calibrated) << QString() << true;
        QTest::newRow("native-with-declared-unit")
            << int(MeasurementValueDomain::Native) << QStringLiteral("count") << true;
        QTest::newRow("native-code")
            << int(MeasurementValueDomain::Native) << QString() << false;
        QTest::newRow("decoded-code")
            << int(MeasurementValueDomain::Decoded) << QString() << false;
    }

    void fieldPrecisionIdentity()
    {
        QFETCH(int, domain);
        QFETCH(QString, unit);
        QFETCH(bool, comparableAfterPrecisionChange);
        auto before = measureResult();
        auto after = measureResult(0.5);
        const auto setPrecision = [&](AnalysisResult& result, std::uint8_t bits) {
            for (auto& row : mutableDataset(result).statistics)
            {
                row.field.domain = static_cast<MeasurementValueDomain>(domain);
                row.field.unitSymbol = unit.toStdString();
                row.field.bitsPerSample = bits;
            }
        };
        setPrecision(before, 8);
        setPrecision(after, 8);
        // The identities must be unique before the precision change, so a
        // repeated row cannot independently cause the expected refusal.
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());

        setPrecision(after, 12);
        const auto comparison = compareAnalysisStatistics(before, after);
        if (comparableAfterPrecisionChange)
        {
            QVERIFY(comparison.isComparable());
            QCOMPARE(comparison.deltas.size(), 2);
            QCOMPARE(comparison.deltas[0].mean.delta, std::optional<double>(0.5));
        }
        else
        {
            QCOMPARE(comparison.mismatches, only(AnalysisComparisonMismatch::QuantityOrUnit));
            QVERIFY(comparison.deltas.isEmpty());
        }
    }

    void eachContractMismatchIsReportedAlone_data()
    {
        QTest::addColumn<int>("reason");
        for (const auto value : {AnalysisComparisonMismatch::Mode, AnalysisComparisonMismatch::SourceKind,
                 AnalysisComparisonMismatch::RangeChannel, AnalysisComparisonMismatch::SourceFormat,
                 AnalysisComparisonMismatch::AlgorithmVersion, AnalysisComparisonMismatch::Geometry,
                 AnalysisComparisonMismatch::Request})
            QTest::newRow(analysisComparisonMismatchName(value)) << int(value);
    }

    void eachContractMismatchIsReportedAlone()
    {
        QFETCH(int, reason);
        const auto expected = AnalysisComparisonMismatch(reason);
        auto before = measureResult();
        auto after = measureResult();
        switch (expected)
        {
        case AnalysisComparisonMismatch::Mode: after.mode = AnalysisMode::Histogram; break;
        case AnalysisComparisonMismatch::SourceKind: after.source.kind = AnalysisSourceKind::Image; break;
        case AnalysisComparisonMismatch::RangeChannel: after.source.rangeChannel = RangeFrameChannel::Intensity; break;
        case AnalysisComparisonMismatch::SourceFormat: after.source.sourceFormat = QStringLiteral("Mono16"); break;
        case AnalysisComparisonMismatch::AlgorithmVersion: after.algorithmVersion = QStringLiteral("analysis-v2"); break;
        case AnalysisComparisonMismatch::Geometry: after.region.width = 8.0000001; break;
        case AnalysisComparisonMismatch::Request:
            before.mode = after.mode = AnalysisMode::Histogram;
            after.request.bins = 128;
            break;
        default: QFAIL("unexpected row");
        }
        const auto comparison = compareAnalysisStatistics(before, after);
        QVERIFY(!comparison.isComparable());
        QCOMPARE(comparison.mismatches, only(expected));
        QVERIFY(comparison.deltas.isEmpty());
        QVERIFY(!comparison.statisticsUnit.has_value());
    }

    void geometryComparesShapeSpecificValues()
    {
        auto before = measureResult();
        auto after = measureResult();
        after.region.shape = AnalysisRegionShape::Ellipse;
        QCOMPARE(compareAnalysisStatistics(before, after).mismatches, only(AnalysisComparisonMismatch::Geometry));

        before.region = {};
        before.region.shape = AnalysisRegionShape::Line;
        before.region.line = QLine(0, 0, 10, 0);
        after.region = before.region;
        after.region.center = {99, 99}; // unused by a line
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after.region.line = QLine(0, 0, 10, 1);
        QCOMPARE(compareAnalysisStatistics(before, after).mismatches, only(AnalysisComparisonMismatch::Geometry));

        before.region = {};
        before.region.shape = AnalysisRegionShape::Polygon;
        before.region.vertices = {QPoint(0, 0), QPoint(4, 0), QPoint(2, 3)};
        after.region = before.region;
        after.region.width = 50; // unused by a polygon
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after.region.vertices[2] = QPoint(2, 4);
        QCOMPARE(compareAnalysisStatistics(before, after).mismatches, only(AnalysisComparisonMismatch::Geometry));
        after.region.vertices = {QPoint(0, 0), QPoint(4, 0)};
        QCOMPARE(compareAnalysisStatistics(before, after).mismatches, only(AnalysisComparisonMismatch::Geometry));
    }

    void nonHistogramModesIgnoreBinSettings()
    {
        const auto before = measureResult();
        auto after = measureResult();
        after.request.bins = 16;
        after.request.histogramBinMode = HistogramBinMode::Width;
        after.request.histogramBinWidth = 2.5;
        after.request.histogramBinUnit = GraphicsLengthUnit::Micrometer;
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
    }

    void histogramRequestComparesPlannerInputs()
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        auto before = measureResult();
        before.mode = AnalysisMode::Histogram;
        auto after = before;
        const auto refused = [&] { return compareAnalysisStatistics(before, after).mismatches == only(AnalysisComparisonMismatch::Request); };

        // Outside Width mode a width or unit is not read: 0.0, NaN and a stale value are equivalent.
        before.request.histogramBinWidth = 0.0;
        after.request.histogramBinWidth = nan;
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after.request.histogramBinWidth = 4.0;
        after.request.histogramBinUnit = GraphicsLengthUnit::Micrometer;
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after = before;

        after.request.histogramBinMode = HistogramBinMode::FixedCount;
        QVERIFY(refused());
        after = before;

        // Width mode without a finite positive width falls back to the bin count.
        before.request.histogramBinMode = after.request.histogramBinMode = HistogramBinMode::Width;
        before.request.histogramBinWidth = 0.0;
        after.request.histogramBinWidth = nan;
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after.request.histogramBinWidth = 0.5;
        QVERIFY(refused());
        before.request.histogramBinWidth = 0.5;
        QVERIFY(compareAnalysisStatistics(before, after).isComparable());
        after.request.histogramBinUnit = GraphicsLengthUnit::Micrometer;
        QVERIFY(refused());
        after.request.histogramBinUnit.reset();
        after.request.histogramBinWidth = 0.25;
        QVERIFY(refused());
    }

    void nonReadyStateRefusesDeltas()
    {
        const auto before = measureResult();
        auto after = measureResult();
        after.state = AnalysisResultState::Error;
        auto comparison = compareAnalysisStatistics(before, after);
        QCOMPARE(comparison.mismatches, only(AnalysisComparisonMismatch::State));
        QVERIFY(comparison.deltas.isEmpty());

        // A missing dataset is not Ready and has no rows to pair.
        after = measureResult();
        after.dataset.reset();
        comparison = compareAnalysisStatistics(before, after);
        QCOMPARE(comparison.mismatches, (QVector<AnalysisComparisonMismatch>{
            AnalysisComparisonMismatch::State, AnalysisComparisonMismatch::QuantityOrUnit}));
    }

    void quantityOrUnitMismatchRefusesDeltas_data()
    {
        QTest::addColumn<int>("variant");
        QTest::newRow("field-unit") << 0;
        QTest::newRow("field-id") << 1;
        QTest::newRow("row-name") << 2;
        QTest::newRow("missing-row") << 3;
        QTest::newRow("repeated-identity") << 4;
        QTest::newRow("statistics-unit") << 5;
        QTest::newRow("field-domain") << 6;
    }

    void quantityOrUnitMismatchRefusesDeltas()
    {
        QFETCH(int, variant);
        const auto before = measureResult();
        auto after = measureResult();
        auto& rows = mutableDataset(after).statistics;
        switch (variant)
        {
        case 0: rows[0].field.unitSymbol = "um"; break;
        case 1: rows[0].field.id = "range.intensity"; break;
        case 2: rows[0].name = QStringLiteral("Height"); break;
        case 3: rows.removeLast(); break;
        case 4: rows[1] = rows[0]; break;
        case 5: mutableDataset(after).statisticsUnit = GraphicsLengthUnit::Micrometer; break;
        case 6: rows[0].field.domain = MeasurementValueDomain::Decoded; break;
        default: QFAIL("unexpected row");
        }
        const auto comparison = compareAnalysisStatistics(before, after);
        QCOMPARE(comparison.mismatches, only(AnalysisComparisonMismatch::QuantityOrUnit));
        QVERIFY(comparison.deltas.isEmpty());
    }

    void allMismatchesAreReportedInDeclarationOrder()
    {
        const auto before = measureResult();
        auto after = measureResult();
        after.algorithmVersion = QStringLiteral("analysis-v2");
        after.mode = AnalysisMode::Histogram;
        after.state = AnalysisResultState::Empty;
        mutableDataset(after).statistics.clear();
        QCOMPARE(compareAnalysisStatistics(before, after).mismatches, (QVector<AnalysisComparisonMismatch>{
            AnalysisComparisonMismatch::Mode, AnalysisComparisonMismatch::AlgorithmVersion,
            AnalysisComparisonMismatch::State, AnalysisComparisonMismatch::QuantityOrUnit}));
    }

    void nonFiniteValuesHaveNoDelta()
    {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double maximum = std::numeric_limits<double>::max();
        auto after = measureResult();
        auto& rows = mutableDataset(after).statistics;
        rows[0].minimum = nan;
        rows[0].maximum = std::numeric_limits<double>::infinity();
        rows[0].mean = maximum;
        auto reference = measureResult();
        mutableDataset(reference).statistics[0].mean = -maximum;
        const auto comparison = compareAnalysisStatistics(reference, after);
        QVERIFY(comparison.isComparable());
        const auto& first = comparison.deltas[0];
        QVERIFY(std::isnan(first.minimum.after));
        QVERIFY(!first.minimum.delta.has_value());
        QVERIFY(!first.maximum.delta.has_value());
        // Finite inputs whose difference overflows also report no delta.
        QVERIFY(!first.mean.delta.has_value());
        QCOMPARE(first.stddev.delta, std::optional<double>(0.0));
    }

    void mismatchNamesAreStable()
    {
        QCOMPARE(QByteArray(analysisComparisonMismatchName(AnalysisComparisonMismatch::QuantityOrUnit)), QByteArray("quantity-or-unit"));
        QCOMPARE(QByteArray(analysisComparisonMismatchName(AnalysisComparisonMismatch::SourceKind)), QByteArray("source-kind"));
    }
};

QTEST_APPLESS_MAIN(AnalysisComparisonTests)
#include "AnalysisComparisonTests.moc"
