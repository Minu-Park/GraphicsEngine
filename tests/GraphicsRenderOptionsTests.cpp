#include "engine/range/RangeFrameImageConverter.h"
#include "engine/range/RangeFramePointCloudBuilder.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QColor>
#include <QSize>
#include <QtTest/QtTest>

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
        frame.zScaleMm = 2.0;
        frame.zOffsetMm = 10.0;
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
        frame.zScaleMm = 2.0;
        frame.zOffsetMm = 10.0;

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
};

QTEST_APPLESS_MAIN(GraphicsRenderOptionsTests)

#include "GraphicsRenderOptionsTests.moc"
