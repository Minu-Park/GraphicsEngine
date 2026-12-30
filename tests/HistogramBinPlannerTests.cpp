#include "GraphicsImageFixture.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "engine/analysis/HistogramBinPlanner.h"
#include "GraphicsResourceFixture.h"
#include "engine/GraphicsFrameInternals.h"

#include <QImage>
#include <QtTest/QtTest>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
void setRectangle(AnalysisRegion& region, const QRect& rectangle)
{
    region.shape = AnalysisRegionShape::Rectangle;
    region.center = QPointF(rectangle.left() + (rectangle.width() - 1.0) / 2.0,
                            rectangle.top() + (rectangle.height() - 1.0) / 2.0);
    region.width = rectangle.width();
    region.height = rectangle.height();
}

std::uint64_t fnv1a(const void* data, const std::size_t size, std::uint64_t hash)
{
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t index = 0; index < size; ++index)
    {
        hash ^= bytes[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

template <typename T>
std::uint64_t mix(std::uint64_t hash, const T& value)
{
    return fnv1a(&value, sizeof(value), hash);
}

/** Bit-exact digest of every planned quantity: edges, centers, counts, flags, and statistics. */
std::uint64_t digest(const AnalysisDataset& data)
{
    std::uint64_t hash = 1469598103934665603ULL;
    hash = mix(hash, data.hasXRange);
    hash = mix(hash, data.minX);
    hash = mix(hash, data.maxX);
    hash = mix(hash, static_cast<int>(data.series.size()));
    for (const AnalysisSeries& series : data.series)
    {
        hash = mix(hash, static_cast<int>(series.binEdges.size()));
        for (const double edge : series.binEdges) hash = mix(hash, edge);
        for (const double center : series.x) hash = mix(hash, center);
        for (const double count : series.y) hash = mix(hash, count);
        for (const std::uint64_t count : series.binCounts) hash = mix(hash, count);
        hash = mix(hash, series.hasExactBins);
        hash = mix(hash, series.hasIntegralSourceValues);
        hash = mix(hash, series.hasDiscreteUnitBins);
        hash = mix(hash, series.hasObservedDomain);
    }
    hash = mix(hash, static_cast<int>(data.statistics.size()));
    for (const AnalysisStatistics& statistics : data.statistics)
    {
        hash = mix(hash, statistics.count);
        hash = mix(hash, statistics.total);
        hash = mix(hash, statistics.minimum);
        hash = mix(hash, statistics.maximum);
    }
    return hash;
}

AnalysisRequest histogramRequest(const HistogramBinMode mode,
                                 const int bins,
                                 const double width,
                                 const QRect& rect)
{
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.histogramBinMode = mode;
    request.bins = bins;
    request.histogramBinWidth = width;
    setRectangle(request.region, rect);
    return request;
}

QImage grayRamp(const QImage::Format format, const int maxCode)
{
    QImage image(QSize(16, 8), format);
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            const int code = ((y * image.width() + x) * 37) % (maxCode + 1);
            if (format == QImage::Format_Grayscale16)
            {
                reinterpret_cast<quint16*>(image.scanLine(y))[x] = static_cast<quint16>(code);
            }
            else
            {
                image.scanLine(y)[x] = static_cast<uchar>(code);
            }
        }
    }
    return image;
}

QImage floatImage(const std::vector<float>& reds)
{
    QImage image(QSize(static_cast<int>(reds.size()), 1), QImage::Format_RGBA32FPx4);
    image.fill(Qt::black);
    auto* pixels = reinterpret_cast<float*>(image.scanLine(0));
    for (std::size_t index = 0; index < reds.size(); ++index)
    {
        pixels[index * 4] = reds[index];
        pixels[index * 4 + 3] = 1.0F;
    }
    return image;
}

GraphicsImageHandle mono32(const std::vector<std::uint32_t>& codes)
{
    return publishedImage({static_cast<int>(codes.size()), 1, GraphicsPixelFormat::Mono32, bytesOf(codes)});
}

GraphicsRangeHandle rangeFrame(const std::vector<float>& z)
{
    RangeSamples frame;
    frame.width = static_cast<int>(z.size());
    frame.height = 1;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.zValues = z;
    frame.intensityValues.resize(z.size());
    for (std::size_t index = 0; index < z.size(); ++index)
    {
        frame.intensityValues[index] = static_cast<float>((index * 7U) % 13U);
    }
    frame.intensityValidMask.assign(z.size(), 1U);
    return publishedRange(frame);
}

std::vector<float> zRamp()
{
    std::vector<float> z;
    for (int index = 0; index < 40; ++index)
    {
        z.push_back(static_cast<float>(0.013 * index * index - 1.7));
    }
    z[5] = std::numeric_limits<float>::quiet_NaN();
    return z;
}
}

class HistogramBinPlannerTests final : public QObject
{
    Q_OBJECT

private slots:
    void tinyWidthPreservesFiniteHistogram_data()
    {
        QTest::addColumn<bool>("rangeSource");
        QTest::addColumn<double>("minimum");
        QTest::addColumn<double>("maximum");
        QTest::addColumn<double>("width");
        QTest::newRow("image-positive") << false << 2.0 << 4.0 << 1.0e-310;
        QTest::newRow("image-negative") << false << -4.0 << -2.0 << 1.0e-310;
        QTest::newRow("range-positive") << true << 2.0 << 4.0 << 1.0e-310;
        QTest::newRow("range-negative") << true << -4.0 << -2.0 << 1.0e-310;
        const double constant = static_cast<double>(1.0e20F);
        QTest::newRow("range-large-constant") << true << constant << constant << 1.0e-12;
    }

    void tinyWidthPreservesFiniteHistogram()
    {
        QFETCH(bool, rangeSource);
        QFETCH(double, minimum);
        QFETCH(double, maximum);
        QFETCH(double, width);
        const QRect region(0, 0, 3, 1);
        const auto request = histogramRequest(HistogramBinMode::Width, 256, width, region);
        const std::vector<float> values = {static_cast<float>(minimum),
                                          static_cast<float>((minimum + maximum) * 0.5),
                                          static_cast<float>(maximum)};
        const auto data = rangeSource
            ? AnalysisCalculator::fromRangeFrame(rangeFrame(values), RangeFrameChannel::Range, request)
            : AnalysisCalculator::fromImage(floatImage(values), request);
        QVERIFY(!data.series.isEmpty());
        const auto& series = data.series.front();
        QVERIFY(std::isfinite(series.binEdges.front()));
        QVERIFY(std::isfinite(series.binEdges.back()));
        QVERIFY(series.binEdges.front() <= minimum);
        QVERIFY(series.binEdges.back() >= maximum);
        QVERIFY(series.binEdges.back() > series.binEdges.front());
        std::uint64_t count = 0;
        for (const auto binCount : series.binCounts) count += binCount;
        QCOMPARE(count, std::uint64_t(3));
        QCOMPARE(data.statistics.front().count, std::uint64_t(3));
    }

    /**
     * GE-48: the shared bin planner must reproduce both previous histogram
     * paths bit for bit. Both full reference sets were recorded from the
     * per-path implementation before the planner existed.
     */
    void builderHistogramsMatchRecordedDigests()
    {
        using Mode = HistogramBinMode;
        std::map<std::string, std::uint64_t> actual;
        const auto image = [&actual](const std::string& name, const QImage& source,
                                     const Mode mode, const int bins, const double width)
        {
            actual[name] = digest(AnalysisCalculator::fromImage(
                source, histogramRequest(mode, bins, width, source.rect())));
        };
        const auto native = [&actual](const std::string& name, const GraphicsImageHandle& source,
                                      const Mode mode, const int bins, const double width)
        {
            actual[name] = digest(AnalysisCalculator::fromGraphicsImage(
                source, histogramRequest(mode, bins, width, QRect(0, 0, source->width, source->height))));
        };
        const auto range = [&actual](const std::string& name, const GraphicsRangeHandle& frame,
                                     const RangeFrameChannel channel, const Mode mode,
                                     const int bins, const double width,
                                     const std::optional<GraphicsLengthUnit> widthUnit = std::nullopt)
        {
            AnalysisRequest request = histogramRequest(
                mode, bins, width, QRect(0, 0, frame->width, frame->height));
            request.histogramBinUnit = widthUnit;
            actual[name] = digest(AnalysisCalculator::fromRangeFrame(frame, channel, request));
        };

        const QImage gray8 = grayRamp(QImage::Format_Grayscale8, 255);
        image("gray8.auto", gray8, Mode::Automatic, 256, 0.0);
        image("gray8.exact", gray8, Mode::Exact, 256, 0.0);
        image("gray8.count1", gray8, Mode::FixedCount, 1, 0.0);
        image("gray8.count7", gray8, Mode::FixedCount, 7, 0.0);
        image("gray8.count64", gray8, Mode::FixedCount, 64, 0.0);
        image("gray8.width0.37", gray8, Mode::Width, 256, 0.37);
        image("gray8.width10", gray8, Mode::Width, 256, 10.0);
        image("gray8.widthCap", gray8, Mode::Width, 256, 1.0e-9);
        image("gray8.widthInvalid", gray8, Mode::Width, 12, 0.0);
        const QImage gray16 = grayRamp(QImage::Format_Grayscale16, 60000);
        image("gray16.auto", gray16, Mode::Automatic, 256, 0.0);
        image("gray16.count100", gray16, Mode::FixedCount, 100, 0.0);
        image("gray16.width3", gray16, Mode::Width, 256, 3.0);

        const QImage floatInside = floatImage({0.0F, 0.1F, 0.25F, 0.5F, 0.75F, 1.0F});
        image("float.inside.count64", floatInside, Mode::FixedCount, 64, 0.0);
        image("float.inside.auto", floatInside, Mode::Automatic, 17, 0.0);
        image("float.inside.width0.01", floatInside, Mode::Width, 256, 0.01);
        const QImage floatOutside = floatImage({-0.5F, 0.2F, 0.7F, 1.9F, 4.0F});
        image("float.outside.count17", floatOutside, Mode::FixedCount, 17, 0.0);
        image("float.outside.width0.3", floatOutside, Mode::Width, 256, 0.3);
        const QImage floatConstant = floatImage({5.0F, 5.0F, 5.0F});
        image("float.constant.count8", floatConstant, Mode::FixedCount, 8, 0.0);
        image("float.constant.width0.5", floatConstant, Mode::Width, 256, 0.5);
        const QImage floatInvalid = floatImage(
            {0.3F, std::numeric_limits<float>::quiet_NaN(), 2.5F,
             std::numeric_limits<float>::infinity()});
        image("float.invalid.count9", floatInvalid, Mode::FixedCount, 9, 0.0);

        native("mono32.small.auto", mono32({100U, 102U, 100U, 107U}), Mode::Automatic, 256, 0.0);
        native("mono32.small.count3", mono32({100U, 102U, 100U, 107U}), Mode::FixedCount, 3, 0.0);
        native("mono32.wide.auto", mono32({0U, 4000000000U, 17U}), Mode::Automatic, 256, 0.0);
        native("mono32.wide.width1e6", mono32({0U, 4000000000U, 17U}), Mode::Width, 256, 1.0e6);
        native("mono32.constant.auto", mono32({9U, 9U}), Mode::Automatic, 256, 0.0);

        const auto ramp = rangeFrame(zRamp());
        range("range.auto", ramp, RangeFrameChannel::Range, Mode::Automatic, 256, 0.0);
        range("range.exact", ramp, RangeFrameChannel::Range, Mode::Exact, 32, 0.0);
        range("range.count1", ramp, RangeFrameChannel::Range, Mode::FixedCount, 1, 0.0);
        range("range.count2", ramp, RangeFrameChannel::Range, Mode::FixedCount, 2, 0.0);
        range("range.count33", ramp, RangeFrameChannel::Range, Mode::FixedCount, 33, 0.0);
        range("range.width0.1", ramp, RangeFrameChannel::Range, Mode::Width, 256, 0.1);
        range("range.width0.7", ramp, RangeFrameChannel::Range, Mode::Width, 256, 0.7);
        range("range.widthCap", ramp, RangeFrameChannel::Range, Mode::Width, 256, 1.0e-12);
        range("range.widthMicrometer", ramp, RangeFrameChannel::Range, Mode::Width, 256, 250.0,
              GraphicsLengthUnit::Micrometer);
        range("range.intensity.auto", ramp, RangeFrameChannel::Intensity, Mode::Automatic, 256, 0.0);
        range("range.intensity.width2", ramp, RangeFrameChannel::Intensity, Mode::Width, 256, 2.0);
        const auto constant = rangeFrame({2.5F, 2.5F, 2.5F});
        range("range.constant.count4", constant, RangeFrameChannel::Range, Mode::FixedCount, 4, 0.0);
        range("range.constant.width0.25", constant, RangeFrameChannel::Range, Mode::Width, 256, 0.25);
        const auto zero = rangeFrame({0.0F, 0.0F});
        range("range.zero.count4", zero, RangeFrameChannel::Range, Mode::FixedCount, 4, 0.0);
        const auto nearConstant = rangeFrame({1.0F, std::nextafter(1.0F, 2.0F)});
        range("range.nearConstant.count4", nearConstant, RangeFrameChannel::Range, Mode::FixedCount, 4, 0.0);

        const std::map<std::string, std::uint64_t> recorded = {
            {"float.constant.count8", 0x260930d33ab9502fULL},
            {"float.constant.width0.5", 0x531a55af10eb1adfULL},
            {"float.inside.auto", 0xb4e33fb8782c16ffULL},
            {"float.inside.count64", 0x1e57534163211c46ULL},
            {"float.inside.width0.01", 0x40699b8f90439e61ULL},
            {"float.invalid.count9", 0xb8232f3a46af412cULL},
            {"float.outside.count17", 0x3d6c2852dc3d0b7eULL},
            {"float.outside.width0.3", 0x98eb16b1cfe6adceULL},
            {"gray16.auto", 0xb9a5003aa73957d1ULL},
            {"gray16.count100", 0x9e29e3cb5fe9c291ULL},
            {"gray16.width3", 0xf70e67f24094981aULL},
            {"gray8.auto", 0x002f7fd5dd8be112ULL},
            {"gray8.count1", 0xc2dad604aa4b2439ULL},
            {"gray8.count64", 0x7af396f203651472ULL},
            {"gray8.count7", 0x302296210c44cef1ULL},
            {"gray8.exact", 0x002f7fd5dd8be112ULL},
            {"gray8.width0.37", 0x8df23940d004e367ULL},
            {"gray8.width10", 0x37be619d0a112672ULL},
            {"gray8.widthCap", 0x7ef867a4e7de4f32ULL},
            {"gray8.widthInvalid", 0x7390bd1058906b82ULL},
            {"mono32.constant.auto", 0x11f79f28e33dff08ULL},
            {"mono32.small.auto", 0x80d11fd1f58c5888ULL},
            {"mono32.small.count3", 0xf7055254ad15f828ULL},
            {"mono32.wide.auto", 0xc86be0f3a4e4b649ULL},
            {"mono32.wide.width1e6", 0x4021aa39f1c7fdfbULL},
            {"range.auto", 0x611270d221ea0266ULL},
            {"range.constant.count4", 0xa858830fc3cdad98ULL},
            {"range.constant.width0.25", 0xc072436e196b3ba4ULL},
            {"range.count1", 0xb6d503d749c7879bULL},
            {"range.count2", 0xb6d503d749c7879bULL},
            {"range.count33", 0xa32c4203fc971c3dULL},
            {"range.exact", 0xdbfb9b432b6ebae7ULL},
            {"range.intensity.auto", 0x76bd3b2fb58b739fULL},
            {"range.intensity.width2", 0xae4a180ab4f10aceULL},
            {"range.nearConstant.count4", 0x6632c9570e479bdcULL},
            {"range.width0.1", 0x67b2a27dc0ceff30ULL},
            {"range.width0.7", 0x3d85486fab1aaa76ULL},
            {"range.widthCap", 0x1657b545569bf305ULL},
            {"range.widthMicrometer", 0x71d7a6ce3f00c1d2ULL},
            {"range.zero.count4", 0x626b0b1ce815230fULL},
        };
        // Floating-point code generation can select either historical result.
        // In particular, GCC 14.2 x86-64 matched the MSVC x64 baseline while
        // GCC 15 x86-64 matches the common baseline. Match one complete set,
        // not a mixture of counts, bin geometry, or statistics from both.
        const std::map<std::string, std::uint64_t> alternateDigests = {
            {"float.outside.count17", 0x9b65acfc459f3d35ULL},
            {"float.outside.width0.3", 0xbb0b5c69c63d285fULL},
            {"range.count33", 0x3bed25bdbddf558fULL},
            {"range.width0.1", 0x4cb0d624995d1d2cULL},
            {"range.width0.7", 0x1d38b5530330a02fULL},
            {"range.widthCap", 0xaf4b82ccc0c7b4c0ULL},
        };
        auto alternate = recorded;
        for (const auto& [name, hash] : alternateDigests)
        {
            alternate.at(name) = hash;
        }
        if (actual == recorded || actual == alternate)
        {
            return;
        }

        const auto hex = [](const std::uint64_t hash) {
            return QStringLiteral("0x%1").arg(hash, 16, 16, QLatin1Char('0'));
        };
        for (const auto& [name, hash] : actual)
        {
            const auto expected = recorded.find(name);
            if (expected == recorded.end())
            {
                qInfo().noquote() << "Unexpected:" << QString::fromStdString(name) << hex(hash);
            }
            else if (expected->second != hash)
            {
                qInfo().noquote() << QString::fromStdString(name) << "actual:" << hex(hash)
                    << "common:" << hex(expected->second) << "alternate:" << hex(alternate.at(name));
            }
        }
        for (const auto& [name, hash] : recorded)
        {
            if (actual.count(name) == 0)
            {
                qInfo().noquote() << "Missing:" << QString::fromStdString(name) << hex(hash);
            }
        }
        QFAIL("Histogram digests do not match either complete historical baseline.");
    }

    // The rules that intentionally differ between image channels and
    // RangeFrame fields stay distinct inside the one planner.
    void sourceRulesStayDistinct()
    {
        HistogramBinPlanInput image;
        image.rules = HistogramBinRules::ImageChannel;
        image.domain = HistogramDomainRule::Declared;
        image.declaredMinimum = 0.0;
        image.declaredMaximum = 255.0;
        image.integralCodes = true;
        image.denseExactBinCount = 256;

        HistogramBinPlan plan = planHistogramBins(image);
        QVERIFY(plan.valid && plan.discreteUnitBins && !plan.observedDomain);
        QCOMPARE(plan.bins, 256);
        QCOMPARE(plan.edge(0), -0.5);
        QCOMPARE(plan.edge(256), 255.5);
        QCOMPARE(plan.center(255), 255.0);

        image.mode = HistogramBinMode::FixedCount;
        image.requestedBins = 1;
        plan = planHistogramBins(image);
        QCOMPARE(plan.bins, 1); // images allow one bin
        QCOMPARE(plan.width, 256.0); // integral codes span [0, 256)

        HistogramBinPlanInput range;
        range.rules = HistogramBinRules::RangeField;
        range.domain = HistogramDomainRule::ObservedValues;
        range.observedMinimum = 0.0;
        range.observedMaximum = 1.0;
        range.mode = HistogramBinMode::FixedCount;
        range.requestedBins = 1;
        plan = planHistogramBins(range);
        QVERIFY(plan.valid && plan.observedDomain);
        QCOMPARE(plan.bins, 2); // range fields keep at least two bins

        // Width 0.3 over [0, 1]: the RangeFrame edges cover the maximum.
        range.mode = HistogramBinMode::Width;
        range.requestedWidth = 0.3;
        plan = planHistogramBins(range);
        QCOMPARE(plan.bins, 4);
        QVERIFY(plan.edge(plan.bins) >= 1.0);

        // A value whose quotient overflows is clamped for images but skipped
        // for RangeFrame fields.
        HistogramBinPlan clamped;
        clamped.valid = true;
        clamped.rules = HistogramBinRules::ImageChannel;
        clamped.bins = 4;
        clamped.minimum = -std::numeric_limits<double>::max();
        clamped.width = 1.0e-300;
        QCOMPARE(clamped.binIndex(std::numeric_limits<double>::max()), 3);
        QCOMPARE(clamped.binIndex(std::numeric_limits<double>::quiet_NaN()), -1);
        HistogramBinPlan skipped = clamped;
        skipped.rules = HistogramBinRules::RangeField;
        QCOMPARE(skipped.binIndex(std::numeric_limits<double>::max()), -1);

        // Distinguish an overflowing quotient outside a valid planned Range
        // from finite observations inside a representable wide domain.
        range.mode = HistogramBinMode::FixedCount;
        range.requestedBins = 4;
        range.observedMinimum = -1.0e308;
        range.observedMaximum = 1.0e308;
        const auto wide = planHistogramBins(range);
        QVERIFY(wide.valid && wide.observedDomain && wide.bins == 4);
        QCOMPARE(wide.binIndex(range.observedMinimum), 0);
        QCOMPARE(wide.binIndex(0.0), 2);
        QCOMPARE(wide.binIndex(9.0e307), 3); // (value - minimum) overflows inside the domain
        QCOMPARE(wide.binIndex(range.observedMaximum), 3);
        QCOMPARE(wide.binIndex(std::numeric_limits<double>::max()), -1); // outside the domain
        QCOMPARE(wide.binIndex(-1.01e308), 0); // finite quotient still clamps

        // A nearly constant RangeFrame field gets a centered window.
        range.mode = HistogramBinMode::FixedCount;
        range.requestedBins = 4;
        range.observedMinimum = 1.0;
        range.observedMaximum = std::nextafter(1.0, 2.0);
        plan = planHistogramBins(range);
        QVERIFY(plan.valid);
        QCOMPARE(plan.edge(0), 0.5);
        QCOMPARE(plan.edge(4), 1.5);
    }
};

QTEST_APPLESS_MAIN(HistogramBinPlannerTests)

#include "HistogramBinPlannerTests.moc"
