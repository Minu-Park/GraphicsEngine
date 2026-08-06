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
    void missingSourceUsesInvalidFallback()
    {
        ColorMappingSettings settings;
        settings.colorMode = ColorSource::Rgb;
        settings.missingDataFallback = MissingColorDataFallback::Invalid;

        QCOMPARE(resolveColorSource(settings, false, false, true), ColorSource::Solid);
        QVERIFY(!isColorSourceAvailable(ColorSource::Rgb, false, false, true));
    }

    void rangeColorMapProducesColorImage()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMap = ColorMap::Viridis;
        options.colorMode = ColorSource::Scalar;
        options.scalarSource = ScalarFieldSource::Scalar;

        const QImage image = converter.convert(makeRangeFrame(), RangeFrameChannel::Intensity, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        QCOMPARE(image.size(), QSize(2, 1));
        QVERIFY(image.pixelColor(0, 0) != image.pixelColor(1, 0));
    }

    void missingRgbImageIsNotBlackByDefaultWhenInvalidFallbackSelected()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorSource::Rgb;
        options.missingDataFallback = MissingColorDataFallback::Invalid;
        options.invalidColor = {1.0, 0.0, 0.5};

        const QImage image = converter.convert(makeRangeFrame(), RangeFrameChannel::Range, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        const QColor pixel = image.pixelColor(0, 0);
        QCOMPARE(pixel.red(), 255);
        QCOMPARE(pixel.green(), 0);
        QCOMPARE(pixel.blue(), 128);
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
};

QTEST_APPLESS_MAIN(GraphicsRenderOptionsTests)

#include "GraphicsRenderOptionsTests.moc"
