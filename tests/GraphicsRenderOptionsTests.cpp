#include "engine/range/RangeFrameImageConverter.h"
#include "engine/range/RangeFramePointCloudBuilder.h"
#include "engine/analysis/AnalysisDataBuilder.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QColor>
#include <QImage>
#include <QSize>
#include <QtTest/QtTest>

#include <cmath>
#include <vector>

namespace
{
RangeFrame makeRangeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 1;
    frame.zValues = {1.0F, 2.0F};
    frame.validMask = {1U, 1U};
    frame.intensity = {10.0F, 20.0F};
    return frame;
}

RangeFrame makePhysicalRangeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.xScale = 2.0;
    frame.xOffset = 100.0;
    frame.yScale = 3.0;
    frame.yOffset = 50.0;
    frame.zValues = {1000.0F, 2000.0F, 3000.0F, 4000.0F};
    frame.validMask = {1U, 1U, 1U, 1U};
    frame.intensity = {10.0F, 20.0F, 30.0F, 40.0F};
    frame.confidence = {0.1F, 0.2F, 0.3F, 0.4F};
    return frame;
}
}

class GraphicsRenderOptionsTests final : public QObject
{
    Q_OBJECT

private slots:
    void missingSourceResolvesToUnavailable()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Original;

        QCOMPARE(resolveColorSource(settings, false, false, true), ResolvedColorSource::Unavailable);
        QVERIFY(!isColorModeAvailable(settings, false, false, true));
    }

    void rainbowCanOverrideAvailableRgb()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;

        QCOMPARE(resolveColorSource(settings, true, false, true), ResolvedColorSource::Height);
    }

    void rainbowMissingSourceDoesNotUseRgbOrHeight()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = ScalarFieldSource::Intensity;

        QCOMPARE(resolveColorSource(settings, true, false, true), ResolvedColorSource::Unavailable);
        QVERIFY(!isColorModeAvailable(settings, true, false, true));
    }

    void rainbowUsesManualRange()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {0.0, 100.0};

        RangeFrame frame = makeRangeFrame();
        frame.zScale = 2.0;
        frame.zOffset = 10.0;
        const QImage image = converter.convert(frame, RangeFrameChannel::Intensity, options);
        const auto expected = sampleRainbow(0.1);
        const QColor pixel = image.pixelColor(0, 0);
        QCOMPARE(pixel.red(), static_cast<int>(expected[0] * 255.0 + 0.5));
        QCOMPARE(pixel.green(), static_cast<int>(expected[1] * 255.0 + 0.5));
        QCOMPARE(pixel.blue(), static_cast<int>(expected[2] * 255.0 + 0.5));

        options.rainbowRanges.at(RainbowRangeKey::Height) = {10.0, 20.0};
        const QImage rangeImage = converter.convert(frame, RangeFrameChannel::Range, options);
        const auto rangeExpected = sampleRainbow(0.2);
        const QColor rangePixel = rangeImage.pixelColor(0, 0);
        QCOMPARE(rangePixel.red(), static_cast<int>(rangeExpected[0] * 255.0 + 0.5));
        QCOMPARE(rangePixel.green(), static_cast<int>(rangeExpected[1] * 255.0 + 0.5));
        QCOMPARE(rangePixel.blue(), static_cast<int>(rangeExpected[2] * 255.0 + 0.5));
    }

    void rainbowIgnoresAvailableRgbPayload()
    {
        RangeFrame frame = makeRangeFrame();
        frame.rgb = {255U, 0U, 0U, 0U, 255U, 0U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;

        const QImage image = converter.convert(frame, RangeFrameChannel::Intensity, options);
        QVERIFY(image.pixelColor(0, 0).blue() > image.pixelColor(0, 0).red());
        QVERIFY(image.pixelColor(1, 0).red() > image.pixelColor(1, 0).blue());
    }

    void rangeRainbowCanUseIndependentIntensityAndConfidence()
    {
        RangeFrame frame = makeRangeFrame();
        frame.confidence = {0.25F, 0.75F};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::Fixed;

        options.scalarSource = ScalarFieldSource::Intensity;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {0.0, 100.0};
        const QImage intensityImage = converter.convert(frame, RangeFrameChannel::Range, options);
        QVERIFY(intensityImage.pixelColor(0, 0) != intensityImage.pixelColor(1, 0));

        options.scalarSource = ScalarFieldSource::Confidence;
        options.rainbowRanges.at(RainbowRangeKey::Confidence) = {0.0, 1.0};
        const QImage confidenceImage = converter.convert(frame, RangeFrameChannel::Range, options);
        QVERIFY(confidenceImage.pixelColor(0, 0) != confidenceImage.pixelColor(1, 0));
    }

    void rangeRainbowProducesColorImage()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;

        const QImage image = converter.convert(makeRangeFrame(), RangeFrameChannel::Intensity, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        QCOMPARE(image.size(), QSize(2, 1));
        QVERIFY(image.pixelColor(0, 0) != image.pixelColor(1, 0));
    }

    void originalRgbDoesNotRequireScalarData()
    {
        RangeFrame frame = makeRangeFrame();
        frame.rgb = {12U, 34U, 56U, 78U, 90U, 123U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Original;
        options.scalarSource = ScalarFieldSource::Confidence;

        const QImage image = converter.convert(frame, RangeFrameChannel::Confidence, options);
        QCOMPARE(image.pixelColor(0, 0), QColor(12, 34, 56));
        QCOMPARE(image.pixelColor(1, 0), QColor(78, 90, 123));
    }

    void missingRgbImageUsesBlackWhenOriginalIsRequested()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Original;

        const QImage image = converter.convert(makeRangeFrame(), RangeFrameChannel::Range, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        const QColor pixel = image.pixelColor(0, 0);
        QCOMPARE(pixel.red(), 0);
        QCOMPARE(pixel.green(), 0);
        QCOMPARE(pixel.blue(), 0);
    }

    void missingRainbowSourceUsesBlackEvenWhenOtherFieldsExist()
    {
        RangeFrame frame = makeRangeFrame();
        frame.rgb = {12U, 34U, 56U, 78U, 90U, 123U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Confidence;

        const QImage image = converter.convert(frame, RangeFrameChannel::Range, options);
        QCOMPARE(image.pixelColor(0, 0), QColor(0, 0, 0));
        QCOMPARE(image.pixelColor(1, 0), QColor(0, 0, 0));
    }

    void invalidSamplesAreBlack()
    {
        RangeFrame frame = makeRangeFrame();
        frame.validMask = {1U, 0U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;

        const QImage image = converter.convert(frame, RangeFrameChannel::Intensity, options);
        QCOMPARE(image.pixelColor(1, 0), QColor(0, 0, 0));
    }

    void rangePointCloudPreservesScalarFields()
    {
        const PointCloudData cloud = RangeFramePointCloudBuilder::build(makeRangeFrame());
        QVERIFY(cloud.isValid());
        QVERIFY(cloud.rgb.empty());
        QCOMPARE(cloud.scalarFields.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(cloud.scalarFields.front().name), QStringLiteral("Intensity"));
        QVERIFY(cloud.scalarFields.front().values == std::vector<float>({10.0F, 20.0F}));
    }

    void range2dAndPointCloudShareCanonicalHeight()
    {
        RangeFrame frame = makeRangeFrame();
        frame.zScale = 2.0;
        frame.zOffset = 10.0;

        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Height) = {10.0, 20.0};

        RangeFrameImageConverter converter;
        const QImage image = converter.convert(frame, RangeFrameChannel::Range, options);
        const auto expected = sampleRainbow(0.2);
        const QColor pixel = image.pixelColor(0, 0);
        QCOMPARE(pixel.red(), static_cast<int>(expected[0] * 255.0 + 0.5));
        QCOMPARE(pixel.green(), static_cast<int>(expected[1] * 255.0 + 0.5));
        QCOMPARE(pixel.blue(), static_cast<int>(expected[2] * 255.0 + 0.5));

        const PointCloudData cloud = RangeFramePointCloudBuilder::build(frame);
        QVERIFY(cloud.isValid());
        QCOMPARE(frame.valueAt(0, 0), 12.0F);
        QCOMPARE(cloud.xyz.at(2), 12.0F);
        QCOMPARE(cloud.xyz.at(5), 14.0F);
    }

    void physicalUnitsConvertForAnalysisDisplay()
    {
        RangeFrame frame = makeRangeFrame();
        frame.lengthUnit = GraphicsLengthUnit::Micrometer;
        frame.xScale = 2.0;
        frame.xOffset = 100.0;
        frame.zValues = {1000.0F, 2000.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.rectangle = QRect(0, 0, 2, 1);
        request.region.line = QLine(0, 0, 1, 0);

        const AnalysisData millimeters = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(millimeters.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(millimeters.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(millimeters.series.front().y.front(), 1.0);
        QCOMPARE(millimeters.series.front().y.back(), 2.0);
        QVERIFY(std::abs(millimeters.series.front().x.front() - 0.1) < 0.000001);
        QVERIFY(std::abs(millimeters.series.front().x.back() - 0.102) < 0.000001);

        const AnalysisData micrometers = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(micrometers.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(micrometers.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(micrometers.series.front().y.front(), 1000.0);
        QCOMPARE(micrometers.series.front().y.back(), 2000.0);
        QVERIFY(std::abs(micrometers.series.front().x.front() - 100.0) < 0.000001);
        QVERIFY(std::abs(micrometers.series.front().x.back() - 102.0) < 0.000001);

        request.mode = AnalysisMode::Histogram;
        request.bins = 2;
        const AnalysisData histogramMicrometers = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(histogramMicrometers.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(histogramMicrometers.statisticsUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(histogramMicrometers.minX, 1000.0);
        QCOMPARE(histogramMicrometers.maxX, 2000.0);
        QCOMPARE(histogramMicrometers.series.front().x.front(), 1000.0);
        QCOMPARE(histogramMicrometers.series.front().x.back(), 1500.0);

        const AnalysisData histogramMillimeters = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(histogramMillimeters.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(histogramMillimeters.statisticsUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(histogramMillimeters.minX, 1.0);
        QCOMPARE(histogramMillimeters.maxX, 2.0);
        QCOMPARE(histogramMillimeters.series.front().x.front(), 1.0);
        QCOMPARE(histogramMillimeters.series.front().x.back(), 1.5);
    }

    void histogramAxisLabelsUseValueAndCount()
    {
        QImage image(QSize(2, 1), QImage::Format_Grayscale8);
        image.fill(42);

        AnalysisRequest request;
        request.region.rectangle = image.rect();
        request.bins = 4;
        for (const AnalysisMode mode : {AnalysisMode::Histogram, AnalysisMode::RoiHistogram})
        {
            request.mode = mode;
            const AnalysisData imageHistogram = AnalysisDataBuilder::fromImage(image, request);
            QCOMPARE(imageHistogram.xLabel, QStringLiteral("Value"));
            QCOMPARE(imageHistogram.yLabel, QStringLiteral("Count"));
        }

        RangeFrame frame = makeRangeFrame();
        request.region.rectangle = QRect(0, 0, frame.width, frame.height);
        for (const AnalysisMode mode : {AnalysisMode::Histogram, AnalysisMode::RoiHistogram})
        {
            request.mode = mode;
            const AnalysisData rangeHistogram = AnalysisDataBuilder::fromRangeFrame(
                frame,
                RangeFrameChannel::Range,
                request,
                GraphicsLengthDisplayUnit::Automatic);
            QCOMPARE(rangeHistogram.xLabel, QStringLiteral("Value"));
            QCOMPARE(rangeHistogram.yLabel, QStringLiteral("Count"));
        }
    }

    void physicalUnitsApplyToAllRangeProfiles()
    {
        const RangeFrame frame = makePhysicalRangeFrame();

        AnalysisRequest request;
        request.region.rectangle = QRect(0, 0, 2, 2);
        request.region.line = QLine(0, 0, 1, 0);

        request.mode = AnalysisMode::LineProfile;
        const AnalysisData line = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(line.xLabel, QStringLiteral("X"));
        QCOMPARE(line.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.lineCoordinateUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QVERIFY(line.lineStartCoordinate.has_value());
        QVERIFY(line.lineEndCoordinate.has_value());
        QCOMPARE(*line.lineStartCoordinate, QPointF(100.0, 50.0));
        QCOMPARE(*line.lineEndCoordinate, QPointF(102.0, 50.0));
        QVERIFY(std::abs(line.series.front().x.front() - 100.0) < 0.000001);
        QVERIFY(std::abs(line.series.front().x.back() - 102.0) < 0.000001);

        request.mode = AnalysisMode::ProjectionProfile;
        const AnalysisData projection = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(projection.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(projection.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(projection.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(projection.series.size(), 2);
        const AnalysisSeries* projectionX = nullptr;
        const AnalysisSeries* projectionY = nullptr;
        for (const AnalysisSeries& series : projection.series)
        {
            if (series.role == AnalysisSeriesRole::ProjectionX)
            {
                projectionX = &series;
            }
            else if (series.role == AnalysisSeriesRole::ProjectionY)
            {
                projectionY = &series;
            }
        }
        QVERIFY(projectionX != nullptr);
        QVERIFY(projectionY != nullptr);
        QCOMPARE(projectionX->x, QVector<double>({100.0, 102.0}));
        QCOMPARE(projectionY->x, QVector<double>({50.0, 53.0}));

        request.mode = AnalysisMode::RoiProjection;
        const AnalysisData roiProjection = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(roiProjection.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(roiProjection.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(roiProjection.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(roiProjection.series.size(), 2);
        QVERIFY(std::abs(roiProjection.series.front().x.front() - 0.1) < 0.000001);
        QVERIFY(std::abs(roiProjection.series.front().x.back() - 0.102) < 0.000001);

        request.mode = AnalysisMode::LineProfile;
        const AnalysisData intensityLine = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Intensity,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(intensityLine.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QVERIFY(!intensityLine.yUnit.has_value());
        QVERIFY(!intensityLine.statisticsUnit.has_value());
        QCOMPARE(intensityLine.series.front().x, QVector<double>({100.0, 102.0}));
    }

    void uncalibratedRangeProfilesUsePixelAxes()
    {
        RangeFrame frame = makePhysicalRangeFrame();
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ImagePixels;

        AnalysisRequest request;
        request.region.rectangle = QRect(0, 0, 2, 2);
        request.region.line = QLine(0, 0, 1, 0);
        request.mode = AnalysisMode::LineProfile;
        const AnalysisData line = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(line.xLabel, QStringLiteral("Pixel X"));
        QVERIFY(!line.xUnit.has_value());
        QVERIFY(!line.lineCoordinateUnit.has_value());
        QVERIFY(!line.lineStartCoordinate.has_value());
        QVERIFY(!line.lineEndCoordinate.has_value());
        QCOMPARE(line.series.front().x, QVector<double>({0.0, 1.0}));

        request.mode = AnalysisMode::ProjectionProfile;
        const AnalysisData projection = AnalysisDataBuilder::fromRangeFrame(
            frame,
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY(!projection.xUnit.has_value());
        QCOMPARE(projection.series.size(), 2);
        QCOMPARE(projection.series.front().x, QVector<double>({0.0, 1.0}));
        QCOMPARE(projection.series.back().x, QVector<double>({0.0, 1.0}));
    }

    void micrometerUsesSiSymbol()
    {
        QCOMPARE(QString::fromUtf8(graphicsLengthUnitSymbol(GraphicsLengthUnit::Micrometer)),
                 QStringLiteral("µm"));
    }
};

QTEST_APPLESS_MAIN(GraphicsRenderOptionsTests)

#include "GraphicsRenderOptionsTests.moc"
