#include "GraphicsImageFixture.h"
#include "GraphicsMeaningFixture.h"
#include "GraphicsStandardC16DiagnosticSourceFixture.h"
#include "GraphicsStandardConfidenceSourceFixture.h"
#include "graphics/data/MeasurementIdentity.h"
#include "engine/range/RangeFrameImageConverter.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/analysis/AnalysisResultFactory.h"
#include "engine/analysis/AnalysisCalculator.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/ImageChannelConversion.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/NativePixelDecoding.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QColor>
#include <QImage>
#include <QSize>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace
{
template <typename T>
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameAssembler builder;
    return builder.adopt(std::move(values)).value();
}

RangeSamples makeRangeFrame()
{
    RangeSamples frame;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.width = 2;
    frame.height = 1;
    frame.zValues = {1.0F, 2.0F};
    frame.validMask = {1U, 1U};
    frame.intensityValues = {10.0F, 20.0F};
    return frame;
}

RangeSamples makePhysicalRangeFrame()
{
    RangeSamples frame;
    frame.width = 2;
    frame.height = 2;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = 2.0;
    frame.xOffset = 100.0;
    frame.yScale = 3.0;
    frame.yOffset = 50.0;
    frame.zValues = {1000.0F, 2000.0F, 3000.0F, 4000.0F};
    frame.validMask = {1U, 1U, 1U, 1U};
    frame.intensityValues = {10.0F, 20.0F, 30.0F, 40.0F};
    frame.confidenceValues = {0.1F, 0.2F, 0.3F, 0.4F};
    return frame;
}

/** The samples of makePhysicalRangeFrame() from a sensor that does not know its X/Y distances. */
RangeSamples makePixelGridRangeFrame()
{
    RangeSamples frame = makePhysicalRangeFrame();
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
    frame.xScale = frame.yScale = 1.0;
    frame.xOffset = frame.yOffset = 0.0;
    return frame;
}

RangeSamples makeBentRangeLineFrame()
{
    RangeSamples frame;
    frame.width = 5;
    frame.height = 3;
    frame.lengthUnit = GraphicsLengthUnit::Micrometer;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    frame.z.scale = 250.0;
    frame.z.offset = 500.0;
    // The rounded diagonal samples indices 0, 6, 7, 13, 14. The repeated
    // coordinates at 6 and 7 must not remove either measurement position.
    std::vector<float> x(15), y(15), z(15);
    x[6] = x[7] = 3000.0F;
    y[6] = y[7] = y[13] = 4000.0F;
    z[0] = 2.0F;
    z[6] = 500.0F;
    z[7] = 6.0F;
    z[13] = std::numeric_limits<float>::quiet_NaN();
    z[14] = 14.0F;
    std::vector<std::uint8_t> depthMask(15, 1U);
    depthMask[6] = 0U;
    std::vector<float> intensity(15, 9.0F);
    intensity[6] = 20.0F;
    intensity[13] = 80.0F;
    std::vector<std::uint8_t> intensityMask(15);
    intensityMask[6] = intensityMask[13] = 1U;
    frame.xValues = std::move(x);
    frame.yValues = std::move(y);
    frame.zValues = std::move(z);
    frame.validMask = std::move(depthMask);
    frame.intensityValues = std::move(intensity);
    frame.intensityValidMask = std::move(intensityMask);
    return frame;
}

[[nodiscard]] float rampValue(const int x)
{
    return 0.25F + 0.5F * static_cast<float>(x) / 15.0F;
}

/** 16 x 1 RGBA32FPx4 image whose red ramps over [0.25, 0.75]; overrides replace red samples. */
QImage makeFloatRedRamp(const std::vector<std::pair<int, float>>& redOverrides)
{
    QImage image(QSize(16, 1), QImage::Format_RGBA32FPx4);
    auto* pixels = reinterpret_cast<float*>(image.scanLine(0));
    for (int x = 0; x < image.width(); ++x)
    {
        pixels[x * 4] = rampValue(x);
        pixels[x * 4 + 1] = 0.5F;
        pixels[x * 4 + 2] = 0.5F;
        pixels[x * 4 + 3] = 1.0F;
    }
    for (const auto& [x, value] : redOverrides)
    {
        pixels[x * 4] = value;
    }
    return image;
}

[[nodiscard]] std::uint64_t binTotal(const AnalysisSeries& series)
{
    std::uint64_t total = 0U;
    for (const std::uint64_t count : series.binCounts)
    {
        total += count;
    }
    return total;
}

/** Range2D Rainbow contract: within one 8-bit level of sampleRainbow() per channel. */
[[nodiscard]] bool matchesRainbow(const QColor& pixel, const double normalized)
{
    const auto expected = sampleRainbow(normalized);
    const auto level = [](const double value) { return static_cast<int>(value * 255.0 + 0.5); };
    return std::abs(pixel.red() - level(expected[0])) <= 1
        && std::abs(pixel.green() - level(expected[1])) <= 1
        && std::abs(pixel.blue() - level(expected[2])) <= 1;
}

QImage makePatternImage(const QImage::Format format)
{
    QImage image(1024, 512, QImage::Format_ARGB32);
    for (int y = 0; y < image.height(); ++y)
    {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            line[x] = qRgba((x * 5) & 0xFF, (y * 3 + x) & 0xFF, (x ^ y) & 0xFF, (x + 2 * y) & 0xFF);
        }
    }
    return image.convertToFormat(format);
}

QImage transformed(const QImage& source, const ImageColorView view)
{
    ImageDisplayTransform transform;
    transform.setSourceImage(source);
    transform.setView(view);
    return transform.displayImage();
}

/** The pre-GE-40 per-pixel QColor layer conversion, kept as the reference. */
QImage referenceLayer(const QImage& source, const ImageColorView view)
{
    const QImage argb = source.convertToFormat(QImage::Format_ARGB32);
    QImage output(argb.size(), QImage::Format_ARGB32);
    for (int y = 0; y < argb.height(); ++y)
    {
        const auto* in = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        auto* out = reinterpret_cast<QRgb*>(output.scanLine(y));
        for (int x = 0; x < argb.width(); ++x)
        {
            const QRgb pixel = in[x];
            const QColor color(pixel);
            QColor filtered = color;
            if (view.model == ColorLayerModel::RGB)
            {
                filtered = QColor::fromRgb((view.mask & 1U) ? qRed(pixel) : 0, (view.mask & 2U) ? qGreen(pixel) : 0,
                                           (view.mask & 4U) ? qBlue(pixel) : 0, qAlpha(pixel));
            }
            else if (view.model == ColorLayerModel::CMYK)
            {
                const QColor c = color.toCmyk();
                filtered = QColor::fromCmyk((view.mask & 1U) ? c.cyan() : 0, (view.mask & 2U) ? c.magenta() : 0,
                                            (view.mask & 4U) ? c.yellow() : 0, (view.mask & 8U) ? c.black() : 0,
                                            c.alpha());
            }
            out[x] = filtered.rgba();
        }
    }
    return output;
}

/** Compares displayed colors, independent of the storage format. */
bool sameColors(const QImage& actual, const QImage& expected)
{
    if (actual.size() != expected.size())
    {
        return false;
    }
    const QImage a = actual.convertToFormat(QImage::Format_ARGB32);
    const QImage e = expected.convertToFormat(QImage::Format_ARGB32);
    const bool opaque = !actual.hasAlphaChannel();
    for (int y = 0; y < a.height(); ++y)
    {
        const auto* al = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* el = reinterpret_cast<const QRgb*>(e.constScanLine(y));
        for (int x = 0; x < a.width(); ++x)
        {
            // An opaque format carries no alpha; compare RGB only.
            if (opaque ? (al[x] & 0x00FFFFFFU) != (el[x] & 0x00FFFFFFU) : al[x] != el[x])
            {
                return false;
            }
        }
    }
    return true;
}

void setRectangle(AnalysisRegion& region, const QRect& rectangle, const double angle = 0.0)
{
    const QRect normalized = rectangle.normalized();
    region.shape = AnalysisRegionShape::Rectangle;
    region.center = QPointF(normalized.left() + (normalized.width() - 1.0) / 2.0,
                            normalized.top() + (normalized.height() - 1.0) / 2.0);
    region.width = normalized.width();
    region.height = normalized.height();
    region.angle = angle;
}

AnalysisRequest floatHistogramRequest(const QImage& image)
{
    AnalysisRequest request;
    request.mode = AnalysisMode::Histogram;
    request.bins = 64;
    request.histogramBinMode = HistogramBinMode::FixedCount;
    request.colorView.model = ColorLayerModel::RGB;
    request.colorView.mask = 0x01U;
    setRectangle(request.region, image.rect());
    return request;
}

GraphicsImageHandle makeNativeImage(
    const GraphicsPixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::vector<std::uint8_t>& bytes,
    const std::uint8_t significantBits = 0U)
{
    return publishedImage({width, height, format, bytes, stride, significantBits});
}

void appendLittleEndian16(std::vector<std::uint8_t>& bytes, const std::uint16_t value)
{
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
}

void appendLittleEndian32(std::vector<std::uint8_t>& bytes, const std::uint32_t value)
{
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(value >> 24U));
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

        RangeSamples frame = makeRangeFrame();
        frame.z.scale = 2.0;
        frame.z.offset = 10.0;
        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Intensity, options);
        QVERIFY(matchesRainbow(image.pixelColor(0, 0), 0.1));

        options.rainbowRanges.at(RainbowRangeKey::Height) = {10.0, 20.0};
        const QImage rangeImage = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(matchesRainbow(rangeImage.pixelColor(0, 0), 0.2));
    }

    void rangeRainbowKeepsCalibratedHeightPrecision_data()
    {
        QTest::addColumn<int>("sourceUnit");
        QTest::addColumn<int>("rangeMode");
        for (auto unit : {GraphicsLengthUnit::Millimeter, GraphicsLengthUnit::Micrometer,
                          GraphicsLengthUnit::Unspecified})
            for (auto mode : {ScalarRangeMode::FrameAuto, ScalarRangeMode::Fixed, ScalarRangeMode::FirstFrame})
            {
                const QByteArray name = QString("unit-%1-mode-%2").arg(int(unit)).arg(int(mode)).toLatin1();
                QTest::newRow(name.constData()) << int(unit) << int(mode);
            }
    }

    void rangeRainbowKeepsCalibratedHeightPrecision()
    {
        QFETCH(int, sourceUnit);
        QFETCH(int, rangeMode);
        RangeSamples frame;
        frame.width = 4; frame.height = 1;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.lengthUnit = static_cast<GraphicsLengthUnit>(sourceUnit);
        // Ordinary 1 nm calibrated Z samples at an offset of 100 mm, as in
        // the existing precise range readout/export contract. A unitless
        // source retains the same bare numeric values.
        const bool nativeMicrometres = frame.lengthUnit == GraphicsLengthUnit::Micrometer;
        frame.z.offset = nativeMicrometres ? 100000.0 : 100.0;
        frame.z.scale = nativeMicrometres ? 0.001 : 0.000001;
        frame.zValues = {0.0F, 1.0F, 2.0F, 3.0F};
        frame.validMask = {1U, 1U, 1U, 0U};
        QVERIFY(publishedRange(frame).isValid());
        const double unitFactor = nativeMicrometres ? 0.001 : 1.0;
        const double low = frame.z.offset * unitFactor;
        const double high = (frame.z.offset + 2.0 * frame.z.scale) * unitFactor;
        QVERIFY(high > low);

        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = static_cast<ScalarRangeMode>(rangeMode);
        if (options.scalarRangeMode == ScalarRangeMode::Fixed)
            options.rainbowRanges.at(RainbowRangeKey::Height) = {low, high};
        RangeFrameImageConverter converter;
        const auto image = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QCOMPARE(image.size(), QSize(4, 1));
        const auto observed = converter.resolvedOptions().rainbowRanges.at(RainbowRangeKey::Height);
        // Min/max describes the actual full source, including the physical
        // distinction of adjacent calibrated samples (not the masked pixel).
        const auto checkRange = [&] {
            QVERIFY(std::abs(observed.minimum - low) < 1.e-12);
            QVERIFY(std::abs(observed.maximum - high) < 1.e-12);
        };
        checkRange();
        QVERIFY(matchesRainbow(image.pixelColor(0, 0), 0.0));
        QVERIFY(matchesRainbow(image.pixelColor(1, 0), 0.5));
        QVERIFY(matchesRainbow(image.pixelColor(2, 0), 1.0));
        QCOMPARE(image.pixelColor(3, 0), QColor(0,0,0));
    }

    void firstFrameRangeWaitsForValidSamples_data()
    {
        QTest::addColumn<bool>("intensity");
        QTest::addColumn<bool>("masked");
        QTest::newRow("height masked") << false << true;
        QTest::newRow("height nonfinite") << false << false;
        QTest::newRow("intensity masked") << true << true;
        QTest::newRow("intensity nonfinite") << true << false;
    }

    void firstFrameRangeWaitsForValidSamples()
    {
        QFETCH(bool, intensity);
        QFETCH(bool, masked);
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = intensity ? ScalarFieldSource::Intensity : ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        RangeSamples frame = makeRangeFrame();
        auto& values = intensity ? frame.intensityValues : frame.zValues;
        auto& mask = intensity ? frame.intensityValidMask : frame.validMask;
        if (masked) mask = {0U, 0U};
        else values = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()};
        QVERIFY(!converter.convert(publishedRange(frame), RangeFrameChannel::Range, options).isNull());

        // Empty startup frames must not freeze the fallback [0, 1] range.
        mask = {1U, 1U};
        values = {10.0F, 20.0F};
        const QImage firstValid = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(matchesRainbow(firstValid.pixelColor(0, 0), 0.0));
        QVERIFY(matchesRainbow(firstValid.pixelColor(1, 0), 1.0));
        values = {15.0F, 25.0F};
        const QImage next = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(matchesRainbow(next.pixelColor(0, 0), 0.5));
        QVERIFY(matchesRainbow(next.pixelColor(1, 0), 1.0));
    }

    void aFirstRangeBelongsToTheMeaningOfTheNumbers()
    {
        for (const RangeFrameChannel& channel : {RangeFrameChannel::scalar("Width"), RangeFrameChannel(RangeFrameChannel::Intensity)})
        {
            const bool named = channel.kind() == RangeFrameChannel::Scalar;
            RangeFrameImageConverter converter;
            RangeImageDisplayOptions options;
            options.colorMode = ColorMode::Rainbow;
            options.scalarSource = named ? ScalarFieldSource::Scalar : ScalarFieldSource::Intensity;
            options.scalarField = channel.name();
            options.scalarRangeMode = ScalarRangeMode::FirstFrame;
            std::uint64_t revision = 0;
            for (const auto& step : GraphicsMeaningFixture::steps(channel))
            {
                QVERIFY(!converter.convert(step.range, channel, options, {}, {}, ++revision).isNull());
                const RainbowRange shown = converter.resolvedOptions().rainbowRanges.at(
                    named ? RainbowRangeKey::Scalar : RainbowRangeKey::Intensity);
                QVERIFY2(shown == (RainbowRange{step.minimum, step.maximum}), step.what);
            }
        }
    }

    void aFirstHeightRangeBelongsToAKnownUnit()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        const auto shown = [&](const GraphicsLengthUnit unit, const float first, const float last) {
            RangeSamples frame = makeRangeFrame();
            frame.lengthUnit = unit;
            frame.zValues = {first, last};
            (void)converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
            return converter.resolvedOptions().rainbowRanges.at(RainbowRangeKey::Height);
        };
        QVERIFY(shown(GraphicsLengthUnit::Millimeter, 1.0F, 2.0F) == (RainbowRange{1.0, 2.0}));
        QVERIFY(shown(GraphicsLengthUnit::Unspecified, 100.0F, 900.0F) == (RainbowRange{100.0, 900.0}));
        // Known units are shown in millimeters, so their numbers mean the same.
        QVERIFY(shown(GraphicsLengthUnit::Micrometer, 5.0F, 7000.0F) == (RainbowRange{1.0, 2.0}));
    }

    // The same rule as the 3D view: a frame without the selected channel shows Height
    // with the range of Height and leaves the range of the channel as it is.
    void missingChannelUsesTheRangeOfHeight()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Automatic;
        options.scalarSource = ScalarFieldSource::Intensity;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        RangeSamples with = makeRangeFrame(); // Intensity 10 and 20, Height 1 and 2.
        RangeSamples without = with;
        without.intensityValues = {};
        without.intensityValidMask = {};
        std::uint64_t revision = 0;
        const auto shows = [&](const RangeSamples& frame, double first, double second) {
            const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options, {}, {}, ++revision);
            return matchesRainbow(image.pixelColor(0, 0), first) && matchesRainbow(image.pixelColor(1, 0), second);
        };
        QVERIFY(shows(with, 0.0, 1.0));
        QVERIFY(shows(without, 0.0, 1.0));
        with.intensityValues = {15.0F, 40.0F};
        QVERIFY(shows(with, 0.5, 1.0));
        without.zValues = {1.5F, 9.0F};
        QVERIFY(shows(without, 0.5, 1.0));
        QCOMPARE(converter.resolvedOptions().rainbowRanges.at(RainbowRangeKey::Height).maximum, 2.0);

        converter.resetPinnedRange();
        QVERIFY(shows(with, 0.0, 1.0));

        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {0.0, 1000.0};
        options.rainbowRanges.at(RainbowRangeKey::Height) = {0.0, 3.0};
        QVERIFY(shows(without, 0.5, 1.0));
        QVERIFY(shows(with, 0.015, 0.04));
    }

    // GE-40: the Rainbow lookup stays within one level of sampleRainbow() everywhere.
    void rainbowLookupStaysWithinOneLevel()
    {
        constexpr int width = 20001; // Finer than the table, so every entry boundary is crossed.
        RangeSamples frame;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = width;
        frame.height = 1;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        std::vector<float> zValues(width);
        for (int x = 0; x < width; ++x)
        {
            zValues[static_cast<std::size_t>(x)] = static_cast<float>(x) / static_cast<float>(width - 1);
        }
        frame.zValues = std::move(zValues);
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Height) = {0.0, 1.0};

        RangeFrameImageConverter converter;
        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        for (int x = 0; x < width; ++x)
        {
            const double normalized = static_cast<double>(frame.zValues[static_cast<std::size_t>(x)]);
            QVERIFY2(matchesRainbow(image.pixelColor(x, 0), normalized),
                     qPrintable(QStringLiteral("x %1").arg(x)));
        }
        // End points and out-of-range values clamp exactly like sampleRainbow().
        QVERIFY(matchesRainbow(image.pixelColor(0, 0), 0.0));
        QVERIFY(matchesRainbow(image.pixelColor(width - 1, 0), 1.0));
        options.rainbowRanges.at(RainbowRangeKey::Height) = {0.25, 0.75};
        const QImage clamped = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(matchesRainbow(clamped.pixelColor(0, 0), 0.0));
        QVERIFY(matchesRainbow(clamped.pixelColor(width - 1, 0), 1.0));
    }

    // GE-40: parallel, buffer-reusing layer views match the per-pixel QColor reference.
    void displayTransformLayersMatchQColorReference()
    {
        // 1024 x 512 reaches the row-parallel threshold.
        const QImage rgb = makePatternImage(QImage::Format_RGB888);
        const QImage bgr = rgb.convertToFormat(QImage::Format_BGR888);
        const QImage rgba = makePatternImage(QImage::Format_RGBA8888);
        const QImage argb = rgba.convertToFormat(QImage::Format_ARGB32);

        for (const quint8 mask : {quint8{0x01U}, quint8{0x02U}, quint8{0x05U}})
        {
            const ImageColorView view{ColorLayerModel::RGB, mask};
            for (const QImage& source : {rgb, bgr, rgba, argb})
            {
                QVERIFY2(sameColors(transformed(source, view), referenceLayer(source, view)),
                         qPrintable(QStringLiteral("RGB mask %1 format %2").arg(mask).arg(source.format())));
            }
        }

        // Layer models reachable from a QImage color model.
        const QImage cmyk = makePatternImage(QImage::Format_ARGB32).convertToFormat(QImage::Format_CMYK8888);
        const ImageColorView cyanBlack{ColorLayerModel::CMYK, 0x09U};
        QVERIFY(sameColors(transformed(cmyk, cyanBlack), referenceLayer(cmyk, cyanBlack)));
    }

    // W1.4: native YCbCr decoding and the layer view share this integer
    // inverse. Qt exposes no YUV QImage format, so the helper is pinned on
    // known triples at the black, white, and colored ends.
    void ycbcrInverseUsesSharedLookupMath()
    {
        const auto black = NativePixelDecoding::ycbcrToRgb(0, 128, 128);
        QCOMPARE(int(black[0]), 0);
        QCOMPARE(int(black[1]), 0);
        QCOMPARE(int(black[2]), 0);

        const auto white = NativePixelDecoding::ycbcrToRgb(255, 128, 128);
        QCOMPARE(int(white[0]), 255);
        QCOMPARE(int(white[1]), 255);
        QCOMPARE(int(white[2]), 255);

        const auto color = NativePixelDecoding::ycbcrToRgb(135, 74, 174);
        QCOMPARE(int(color[0]), 200);
        QCOMPARE(int(color[1]), 121);
        QCOMPARE(int(color[2]), 39);
    }

    // GE-40: the Mono window runs row-parallel and keeps returned images immutable.
    void displayTransformMonoWindowMatchesReferenceAndStaysImmutable()
    {
        QImage source(1024, 512, QImage::Format_Grayscale16);
        for (int y = 0; y < source.height(); ++y)
        {
            auto* line = reinterpret_cast<quint16*>(source.scanLine(y));
            for (int x = 0; x < source.width(); ++x)
            {
                line[x] = static_cast<quint16>((x * 61 + y * 17) & 0x0FFF);
            }
        }

        ImageDisplayTransform transform;
        transform.setSourceImage(source, 12U);
        ImageColorView view = transform.view();
        view.monoShift = 2;
        transform.setView(view);
        const QImage first = transform.displayImage();
        QCOMPARE(first.format(), QImage::Format_Grayscale8);
        for (int y = 0; y < source.height(); y += 37)
        {
            const auto* line = reinterpret_cast<const quint16*>(source.constScanLine(y));
            for (int x = 0; x < source.width(); x += 13)
            {
                QCOMPARE(static_cast<int>(first.constScanLine(y)[x]), (line[x] >> 2) & 0xFF);
            }
        }

        // Later frames must not rewrite an image the view still holds.
        const QImage snapshot = first.copy();
        view.monoShift = 4;
        transform.setView(view);
        const QImage second = transform.displayImage();
        const QImage third = transform.displayImage();
        QCOMPARE(first, snapshot);
        QVERIFY(second.constBits() != first.constBits());
        QVERIFY(third.constBits() != second.constBits());
        QCOMPARE(second, third);
    }

    // GE-40: a returned image is never rewritten by a later conversion.
    void returnedImagesStayImmutableAcrossConversions()
    {
        RangeSamples first = makeRangeFrame();
        RangeSamples second = makeRangeFrame();
        second.zValues = {2.0F, 1.0F};
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;

        RangeFrameImageConverter converter;
        const QImage a = converter.convert(publishedRange(first), RangeFrameChannel::Range, options);
        const QColor aLeft = a.pixelColor(0, 0);
        const QImage b = converter.convert(publishedRange(second), RangeFrameChannel::Range, options);
        const QImage c = converter.convert(publishedRange(second), RangeFrameChannel::Range, options);
        QCOMPARE(a.pixelColor(0, 0), aLeft);
        QVERIFY(a.pixelColor(0, 0) != b.pixelColor(0, 0));
        QCOMPARE(b.pixelColor(0, 0), c.pixelColor(0, 0));
        QVERIFY(a.constBits() != b.constBits());
        QVERIFY(b.constBits() != c.constBits());
    }

    void rainbowIgnoresAvailableRgbPayload()
    {
        RangeSamples frame = makeRangeFrame();
        frame.rgb = {255U, 0U, 0U, 0U, 255U, 0U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;

        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Intensity, options);
        QVERIFY(image.pixelColor(0, 0).blue() > image.pixelColor(0, 0).red());
        QVERIFY(image.pixelColor(1, 0).red() > image.pixelColor(1, 0).blue());
    }

    void rangeRainbowCanUseIndependentIntensityAndConfidence()
    {
        RangeSamples frame = makeRangeFrame();
        frame.confidenceValues = {0.25F, 0.75F};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::Fixed;

        options.scalarSource = ScalarFieldSource::Intensity;
        options.rainbowRanges.at(RainbowRangeKey::Intensity) = {0.0, 100.0};
        const QImage intensityImage = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(intensityImage.pixelColor(0, 0) != intensityImage.pixelColor(1, 0));

        options.scalarSource = ScalarFieldSource::Confidence;
        options.rainbowRanges.at(RainbowRangeKey::Confidence) = {0.0, 1.0};
        const QImage confidenceImage = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(confidenceImage.pixelColor(0, 0) != confidenceImage.pixelColor(1, 0));
    }

    void auxiliaryAnalysisUsesItsOwnValidityMask()
    {
        RangeSamples frame = makeRangeFrame();
        frame.validMask = {0U, 1U};
        frame.intensityValidMask = {1U, 1U};

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 1));

        const AnalysisDataset intensity = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Intensity,
            request);
        QCOMPARE(intensity.statistics.size(), 1);
        QCOMPARE(intensity.statistics.front().count, std::uint64_t(2));
        QCOMPARE(intensity.statistics.front().total, std::uint64_t(2));
        QCOMPARE(intensity.statistics.front().minimum, 10.0);
        QCOMPARE(intensity.statistics.front().maximum, 20.0);

        const AnalysisDataset range = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request);
        QCOMPARE(range.statistics.size(), 1);
        QCOMPARE(range.statistics.front().count, std::uint64_t(1));
        QCOMPARE(range.statistics.front().total, std::uint64_t(2));
        QCOMPARE(range.statistics.front().minimum, 2.0);
    }

    void zeroRangeHistogramRemainsVisibleAndExact()
    {
        RangeSamples frame = makeRangeFrame();
        frame.zValues = {0.0F, 0.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.bins = 4;
        setRectangle(request.region, QRect(0, 0, 2, 1));

        const AnalysisDataset histogram = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request);
        QCOMPARE(histogram.statistics.size(), 1);
        QCOMPARE(histogram.statistics.front().count, std::uint64_t(2));
        QCOMPARE(histogram.statistics.front().total, std::uint64_t(2));
        QVERIFY(histogram.hasXRange);
        QVERIFY(histogram.minX < 0.0);
        QVERIFY(histogram.maxX > 0.0);
        QVERIFY(histogram.series.front().hasExactBins);
        QCOMPARE(histogram.series.front().binCounts.size(), 4);
        QCOMPARE(histogram.series.front().x.size(), 4);
        for (int bin = 0; bin < histogram.series.front().x.size(); ++bin)
        {
            QCOMPARE(histogram.series.front().x[bin],
                     (histogram.series.front().binEdges[bin]
                      + histogram.series.front().binEdges[bin + 1]) * 0.5);
        }
        std::uint64_t total = 0U;
        for (const std::uint64_t count : histogram.series.front().binCounts)
        {
            total += count;
        }
        QCOMPARE(total, std::uint64_t(2));
    }

    void rangeTilesUseWholeSourceRangesAndExactSamples()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 17; frame.height = 11;
        frame.z.scale = 2.5; frame.z.offset = -7;
        const std::size_t count = 17U * 11U;
        std::vector<float> zValues(count);
        std::vector<float> intensityValues(count);
        std::vector<float> confidence(count);
        std::vector<std::uint8_t> validMask(count, 1U);
        std::vector<std::uint8_t> intensityValidMask(count, 1U);
        std::vector<std::uint8_t> confidenceValidMask(count, 1U);
        std::vector<std::uint8_t> rgb(count * 3U);
        for (std::size_t i = 0; i < count; ++i) {
            zValues[i] = static_cast<float>(i) - 80;
            intensityValues[i] = static_cast<float>(i * 3U);
            confidence[i] = static_cast<float>(i % 19U);
            for (std::size_t c = 0; c < 3U; ++c) rgb[i * 3U + c] = static_cast<std::uint8_t>(i + c);
        }
        validMask[70] = intensityValidMask[70] = confidenceValidMask[70] = 0;
        zValues[71] = std::numeric_limits<float>::quiet_NaN();
        frame.zValues = std::move(zValues);
        frame.intensityValues = std::move(intensityValues);
        frame.confidenceValues = std::move(confidence);
        frame.validMask = std::move(validMask);
        frame.intensityValidMask = std::move(intensityValidMask);
        frame.confidenceValidMask = std::move(confidenceValidMask);
        frame.rgb = std::move(rgb);
        const QRect rect(2, 3, 9, 7);
        for (const auto channel : {RangeFrameChannel::Range, RangeFrameChannel::Intensity, RangeFrameChannel::Confidence})
            for (const auto source : {ScalarFieldSource::Scalar, ScalarFieldSource::Height,
                                      ScalarFieldSource::Intensity, ScalarFieldSource::Confidence})
                for (const auto mode : {ColorMode::Rainbow, ColorMode::Original}) {
                    RangeImageDisplayOptions options;
                    options.scalarSource = source; options.colorMode = mode;
                    RangeFrameImageConverter fullConverter, tileConverter;
                    const auto full = fullConverter.convert(publishedRange(frame), channel, options);
                    QCOMPARE(tileConverter.convert(publishedRange(frame), channel, options, rect, {}, 1), full.copy(rect));
                    const auto small = tileConverter.convert(publishedRange(frame), channel, options, rect, QSize(3, 2), 1);
                    QCOMPARE(small.size(), QSize(3, 2));
                    for (int y = 0; y < 2; ++y) for (int x = 0; x < 3; ++x)
                        QCOMPARE(small.pixelColor(x, y), full.pixelColor(rect.x() + x * 9 / 3, rect.y() + y * 7 / 2));
                    QCOMPARE(tileConverter.convert(publishedRange(frame), channel, options, rect, QSize(900, 700), 1).size(), rect.size());
                }
    }

    void rangeTileFirstFramePinsValuesOutsideViewport()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 4; frame.height = 1;
        frame.zValues = {0, 10, 20, 100};
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        RangeFrameImageConverter converter, reference;
        const auto full = reference.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        const auto tile = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options, QRect(1, 0, 2, 1), {}, 1);
        QCOMPARE(tile, full.copy(1, 0, 2, 1));
        const auto resolved = converter.resolvedOptions();
        frame.zValues = {0, 10, 20, 10000};
        QCOMPARE(converter.convert(publishedRange(frame), RangeFrameChannel::Range, options, QRect(1, 0, 2, 1), {}, 2), tile);
        RangeFrameImageConverter exportConverter;
        QCOMPARE(exportConverter.convert(publishedRange(frame), RangeFrameChannel::Range, resolved),
                 reference.convert(publishedRange(frame), RangeFrameChannel::Range, options));
    }

    void tallRangePreviewUsesTheWholeSourceRange()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 1; frame.height = 600001;
        std::vector<float> zValues(600001, 500.0F);
        zValues.front() = 0; zValues.back() = 1000;
        frame.zValues = std::move(zValues);
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        RangeFrameImageConverter automatic, fixed;
        const auto preview = automatic.convert(publishedRange(frame), RangeFrameChannel::Range, options, {}, QSize(1, 4), 1);
        QCOMPARE(preview.size(), QSize(1, 4));
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Height) = {0, 1000};
        QCOMPARE(preview, fixed.convert(publishedRange(frame), RangeFrameChannel::Range, options, {}, QSize(1, 4)));
    }

    void cancelledRangeTileDoesNotPinAFirstFrame()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 2; frame.height = 1;
        frame.zValues = {0, 100};
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        RangeFrameImageConverter converter, reference;
        std::atomic<bool> cancelled{true};
        QVERIFY(converter.convert(publishedRange(frame), RangeFrameChannel::Range, options,
                                  {}, {}, 1, &cancelled).isNull());
        frame.zValues = {20, 80};
        cancelled.store(false);
        QCOMPARE(converter.convert(publishedRange(frame), RangeFrameChannel::Range, options, {}, {}, 2, &cancelled),
                 reference.convert(publishedRange(frame), RangeFrameChannel::Range, options));
    }

    void rangeRainbowProducesColorImage()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;

        const QImage image = converter.convert(publishedRange(makeRangeFrame()), RangeFrameChannel::Intensity, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        QCOMPARE(image.size(), QSize(2, 1));
        QVERIFY(image.pixelColor(0, 0) != image.pixelColor(1, 0));
    }

    void originalRgbDoesNotRequireScalarData()
    {
        RangeSamples frame = makeRangeFrame();
        frame.rgb = {12U, 34U, 56U, 78U, 90U, 123U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Original;
        options.scalarSource = ScalarFieldSource::Confidence;

        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Confidence, options);
        QCOMPARE(image.pixelColor(0, 0), QColor(12, 34, 56));
        QCOMPARE(image.pixelColor(1, 0), QColor(78, 90, 123));
    }

    void missingRgbImageUsesBlackWhenOriginalIsRequested()
    {
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Original;

        const QImage image = converter.convert(publishedRange(makeRangeFrame()), RangeFrameChannel::Range, options);
        QCOMPARE(image.format(), QImage::Format_RGB888);
        const QColor pixel = image.pixelColor(0, 0);
        QCOMPARE(pixel.red(), 0);
        QCOMPARE(pixel.green(), 0);
        QCOMPARE(pixel.blue(), 0);
    }

    void missingRainbowSourceUsesBlackEvenWhenOtherFieldsExist()
    {
        RangeSamples frame = makeRangeFrame();
        frame.rgb = {12U, 34U, 56U, 78U, 90U, 123U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Confidence;

        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QCOMPARE(image.pixelColor(0, 0), QColor(0, 0, 0));
        QCOMPARE(image.pixelColor(1, 0), QColor(0, 0, 0));
    }

    void invalidSamplesAreBlack()
    {
        RangeSamples frame = makeRangeFrame();
        frame.intensityValidMask = {1U, 0U};
        RangeFrameImageConverter converter;
        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;

        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Intensity, options);
        QCOMPARE(image.pixelColor(1, 0), QColor(0, 0, 0));
    }

    void cancelledPointCloudClearsAllDerivedOutputs()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 2; frame.height = 2;
        frame.zValues = {1, 2, 3, 4};
        std::vector<std::size_t> starts{99, 99};
        std::atomic<bool> cancelled{true};
        GraphicsFrameContext context = GraphicsFrameContext::local();
        const auto cancelledRes = RangeFrameGeometryBuilder::buildPointCloud(
            context, publishedRange(frame), true, &starts, &cancelled);
        QVERIFY(!cancelledRes.hasValue());
        QCOMPARE(cancelledRes.error(), GraphicsFrameError::InvalidInput);
        QVERIFY(starts.empty());
        QCOMPARE(frame.zValues, std::vector<float>({1,2,3,4}));
        cancelled.store(false);
        auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
            context, publishedRange(frame), true, &starts, &cancelled).value();
        QCOMPARE(pointSamples(cloud).xyz.size(), std::size_t(12));
        QCOMPARE(starts, std::vector<std::size_t>({0,2,4}));
        frame.validMask = {1,0,1,1};
        cloud = RangeFrameGeometryBuilder::buildPointCloud(
            context, publishedRange(frame), true, &starts, &cancelled).value();
        QCOMPARE(pointSamples(cloud).xyz.size(), std::size_t(9));
        QCOMPARE(starts, std::vector<std::size_t>({0,1,3}));
    }

    void rangePointCloudPreservesScalarFields()
    {
        GraphicsFrameContext context = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(context, publishedRange(makeRangeFrame())).value();
        QVERIFY(cloud.isValid());
        const auto samples = pointSamples(cloud);
        QVERIFY(samples.rgb.empty());
        QCOMPARE(samples.scalarFields.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(samples.scalarFields.front().name), QStringLiteral("Intensity"));
        QCOMPARE(samples.scalarFields.front().descriptor.sampleKind, MeasurementSampleKind::Point);
        QCOMPARE(samples.scalarFields.front().values, (std::vector<float>{10.0F, 20.0F}));
    }

    void rangePointCloudCanSkipScalarFields()
    {
        RangeSamples frame = makeRangeFrame();
        frame.rgb = {1U, 2U, 3U, 4U, 5U, 6U};
        GraphicsFrameContext context = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(
            context, publishedRange(frame), true, nullptr, nullptr, false).value();
        QVERIFY(cloud.isValid());
        const auto samples = pointSamples(cloud);
        QCOMPARE(samples.xyz.size(), std::size_t(6));
        QCOMPARE(samples.rgb, (std::vector<std::uint8_t>{1U, 2U, 3U, 4U, 5U, 6U}));
        QVERIFY(samples.scalarFields.empty());
    }

    void range2dAndPointCloudShareCanonicalHeight()
    {
        RangeSamples frame = makeRangeFrame();
        frame.z.scale = 2.0;
        frame.z.offset = 10.0;

        RangeImageDisplayOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.at(RainbowRangeKey::Height) = {10.0, 20.0};

        RangeFrameImageConverter converter;
        const QImage image = converter.convert(publishedRange(frame), RangeFrameChannel::Range, options);
        QVERIFY(matchesRainbow(image.pixelColor(0, 0), 0.2));

        GraphicsFrameContext context = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(context, publishedRange(frame)).value();
        QVERIFY(cloud.isValid());
        const auto frameHandle = publishedRange(frame);
        QCOMPARE(*GraphicsRangeReader(frameHandle).value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Millimeter), 12.0);
        const auto samples = pointSamples(cloud);
        QCOMPARE(samples.xyz.at(2), 12.0F);
        QCOMPARE(samples.xyz.at(5), 14.0F);
    }

    void physicalUnitsConvertForAnalysisDisplay()
    {
        RangeSamples frame = makeRangeFrame();
        frame.lengthUnit = GraphicsLengthUnit::Micrometer;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.xScale = 2.0;
        frame.xOffset = 100.0;
        frame.zValues = {1000.0F, 2000.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 1, 0);

        const AnalysisDataset millimeters = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(millimeters.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(millimeters.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(millimeters.series.front().y.front(), 1.0);
        QCOMPARE(millimeters.series.front().y.back(), 2.0);
        QVERIFY(std::abs(millimeters.series.front().x.front() - 0.0) < 0.000001);
        QVERIFY(std::abs(millimeters.series.front().x.back() - 0.002) < 0.000001);

        const AnalysisDataset micrometers = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(micrometers.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(micrometers.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(micrometers.series.front().y.front(), 1000.0);
        QCOMPARE(micrometers.series.front().y.back(), 2000.0);

        const AnalysisDataset nanometers = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Nanometer);
        QCOMPARE(nanometers.yUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Nanometer));
        QCOMPARE(nanometers.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Nanometer));
        QCOMPARE(nanometers.series.front().y.front(), 1000000.0);
        QCOMPARE(nanometers.series.front().x.back(), 2000.0);
        QVERIFY(std::abs(micrometers.series.front().x.front() - 0.0) < 0.000001);
        QVERIFY(std::abs(micrometers.series.front().x.back() - 2.0) < 0.000001);

        request.mode = AnalysisMode::Histogram;
        request.bins = 2;
        const AnalysisDataset histogramMicrometers = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(histogramMicrometers.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(histogramMicrometers.statisticsUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(histogramMicrometers.minX, 1000.0);
        QCOMPARE(histogramMicrometers.maxX, 2000.0);
        QCOMPARE(histogramMicrometers.series.front().x.front(), 1250.0);
        QCOMPARE(histogramMicrometers.series.front().x.back(), 1750.0);

        const AnalysisDataset histogramMillimeters = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Millimeter);
        QCOMPARE(histogramMillimeters.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(histogramMillimeters.statisticsUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(histogramMillimeters.minX, 1.0);
        QCOMPARE(histogramMillimeters.maxX, 2.0);
        QCOMPARE(histogramMillimeters.series.front().x.front(), 1.25);
        QCOMPARE(histogramMillimeters.series.front().x.back(), 1.75);
    }

    void unitlessRangeAnalysisKeepsBareNumbers()
    {
        RangeSamples frame = makeRangeFrame();
        frame.lengthUnit = GraphicsLengthUnit::Unspecified;
        frame.zValues = {10.0F, 20.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 1, 0);

        for (const auto display : {GraphicsLengthDisplayUnit::Automatic,
                                   GraphicsLengthDisplayUnit::Millimeter,
                                   GraphicsLengthDisplayUnit::Micrometer})
        {
            const AnalysisDataset data = AnalysisCalculator::fromRangeFrame(
                publishedRange(frame), RangeFrameChannel::Range, request, display);
            QCOMPARE(data.yUnit,
                     std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Unspecified));
            QCOMPARE(data.statisticsUnit,
                     std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Unspecified));
            QVERIFY(data.yField.unitSymbol.empty());
            QCOMPARE(data.series.front().y.front(), 10.0);
            QCOMPARE(data.series.front().y.back(), 20.0);
        }

        request.mode = AnalysisMode::Histogram;
        request.bins = 2;
        const AnalysisDataset histogram = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(histogram.xUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Unspecified));
        QCOMPARE(histogram.statisticsUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Unspecified));
        QCOMPARE(histogram.minX, 10.0);
        QCOMPARE(histogram.maxX, 20.0);
    }

    void unitlessRangeHistogramKeepsDeclaredBinWidth()
    {
        RangeSamples frame = makeRangeFrame();
        frame.lengthUnit = GraphicsLengthUnit::Unspecified;
        frame.zValues = {10.0F, 20.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.histogramBinMode = HistogramBinMode::Width;
        request.histogramBinWidth = 5.0;
        request.histogramBinUnit = GraphicsLengthUnit::Micrometer;
        setRectangle(request.region, QRect(0, 0, 2, 1));

        const AnalysisDataset data = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY(!data.series.isEmpty());
        const auto& edges = data.series.front().binEdges;
        QVERIFY(edges.size() >= 2);
        QCOMPARE(edges.front(), 10.0);
        for (int index = 1; index < edges.size(); ++index)
            QCOMPARE(edges[index] - edges[index - 1], 5.0);
    }

    void histogramAxisLabelsUseSourceFieldAndSampleCount()
    {
        QImage image(QSize(2, 1), QImage::Format_Grayscale8);
        image.fill(42);

        AnalysisRequest request;
        setRectangle(request.region, image.rect());
        request.bins = 4;
        request.mode = AnalysisMode::Histogram;
        const AnalysisDataset imageHistogram = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(imageHistogram.xLabel, QStringLiteral("Gray value"));
        QCOMPARE(imageHistogram.yLabel, QStringLiteral("Pixel count"));
        QCOMPARE(imageHistogram.xField.displayName, std::string("Gray value"));
        QCOMPARE(imageHistogram.yField.displayName, std::string("Pixel count"));

        RangeSamples frame = makeRangeFrame();
        setRectangle(request.region, QRect(0, 0, frame.width, frame.height));
        const AnalysisDataset rangeHistogram = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(rangeHistogram.xLabel, QStringLiteral("Range"));
        QCOMPARE(rangeHistogram.yLabel, QStringLiteral("Sample count"));
        QCOMPARE(rangeHistogram.xField.displayName, std::string("Range"));
        QCOMPARE(rangeHistogram.yField.displayName, std::string("Sample count"));
    }

    // GE-29/D6: a float field inside [0, 1] keeps the declared bins and must
    // not inherit the integral `+1` code span.
    void floatImageHistogramUsesDeclaredDomain()
    {
        const QImage image = makeFloatRedRamp({});
        const AnalysisDataset histogram = AnalysisCalculator::fromImage(image, floatHistogramRequest(image));
        QVERIFY(!histogram.series.isEmpty());
        const AnalysisSeries& red = histogram.series.front();
        QCOMPARE(red.binEdges.front(), 0.0);
        QCOMPARE(red.binEdges.back(), 1.0);
        QVERIFY(!red.hasObservedDomain);
        QCOMPARE(binTotal(red), std::uint64_t(16U));
    }

    // GE-29/D6: a finite sample outside [0, 1] switches to the observed range,
    // marked as observed, instead of folding into the last declared bin.
    void floatImageHistogramUsesObservedDomainOutsideUnitRange()
    {
        const QImage image = makeFloatRedRamp({{0, 4.0F}});
        const AnalysisDataset histogram = AnalysisCalculator::fromImage(image, floatHistogramRequest(image));
        QVERIFY(!histogram.series.isEmpty());
        const AnalysisSeries& red = histogram.series.front();
        QVERIFY(red.hasObservedDomain);
        QCOMPARE(red.binEdges.front(), static_cast<double>(rampValue(1)));
        QCOMPARE(red.binEdges.back(), 4.0);
        QCOMPARE(binTotal(red), std::uint64_t(16U));
        QCOMPARE(red.binCounts.back(), std::uint64_t(1U)); // only the 4.0 sample
        // The ramp keeps its own bins below 0.75 instead of sharing one edge bin.
        const double rampTop = static_cast<double>(rampValue(15));
        std::uint64_t rampCount = 0U;
        int occupiedRampBins = 0;
        for (int bin = 0; bin < red.binCounts.size(); ++bin)
        {
            if (red.binEdges[bin] <= rampTop)
            {
                rampCount += red.binCounts[bin];
                occupiedRampBins += red.binCounts[bin] > 0U ? 1 : 0;
            }
        }
        QCOMPARE(rampCount, std::uint64_t(15U));
        QVERIFY(occupiedRampBins > 1);

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(QStringLiteral("float"), 1, image);
        const AnalysisResult result = AnalysisResultFactory::fromDataset(
            histogram, floatHistogramRequest(image), snapshot);
        QVERIFY(result.dataset != nullptr);
        QVERIFY(result.dataset->series.front().hasObservedDomain);
    }

    // GE-29/D6: components are read from storage, not through QColor, so a
    // value above the half-float range stays finite and small values keep
    // their float precision.
    void floatImageAnalysisReadsStoredComponents()
    {
        const QImage image = makeFloatRedRamp({{0, 1.0e30F}, {1, 0.1F}});
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView.model = ColorLayerModel::RGB;
        request.colorView.mask = 0x01U;
        setRectangle(request.region, image.rect());
        const AnalysisDataset measure = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(measure.statistics.size(), 1);
        const AnalysisStatistics& red = measure.statistics.front();
        QCOMPARE(red.count, std::uint64_t(16U));
        QCOMPARE(red.total, std::uint64_t(16U));
        QCOMPARE(red.maximum, static_cast<double>(1.0e30F));
        QCOMPARE(red.minimum, static_cast<double>(0.1F));

        // Gray of a float image is the weighted component mean, not 8-bit qGray().
        QImage gray(QSize(1, 1), QImage::Format_RGBA32FPx4);
        auto* pixel = reinterpret_cast<float*>(gray.scanLine(0));
        pixel[0] = pixel[1] = pixel[2] = 12.5F;
        pixel[3] = 1.0F;
        request.colorView.model = ColorLayerModel::Grayscale;
        setRectangle(request.region, gray.rect());
        const AnalysisDataset grayMeasure = AnalysisCalculator::fromImage(gray, request);
        QCOMPARE(grayMeasure.statistics.size(), 1);
        QCOMPARE(grayMeasure.statistics.front().mean, 12.5);
        QCOMPARE(grayMeasure.statistics.front().field.bitsPerSample, std::uint8_t(32U));

        // Premultiplied storage reads back as straight alpha, like pixelColor().
        QImage premultiplied(QSize(1, 1), QImage::Format_RGBA32FPx4_Premultiplied);
        auto* stored = reinterpret_cast<float*>(premultiplied.scanLine(0));
        stored[0] = 0.25F; // red 0.5 at alpha 0.5
        stored[1] = stored[2] = 0.0F;
        stored[3] = 0.5F;
        request.colorView.model = ColorLayerModel::RGB;
        setRectangle(request.region, premultiplied.rect());
        const AnalysisDataset straight = AnalysisCalculator::fromImage(premultiplied, request);
        QCOMPARE(straight.statistics.front().mean, 0.5);
    }

    // Gray is a derived analysis field; display models follow the source format.
    void analysisGrayKeepsSourceModelDisplay_data()
    {
        QTest::addColumn<int>("format");
        QTest::newRow("rgb888") << int(QImage::Format_RGB888);
        QTest::newRow("argb32") << int(QImage::Format_ARGB32);
        QTest::newRow("rgba8888") << int(QImage::Format_RGBA8888);
    }

    void analysisGrayKeepsSourceModelDisplay()
    {
        QFETCH(int, format);
        const std::array<QRgb, 8> colors{
            qRgb(255, 0, 0), qRgb(0, 255, 0), qRgb(0, 0, 255),
            qRgb(0, 0, 0), qRgb(255, 255, 255), qRgb(127, 127, 127),
            qRgba(12, 89, 213, 123), qRgb(1, 0, 0)};
        const std::array<double, 8> luma{76.245, 149.685, 29.07, 0.0, 255.0, 127.0, 80.113, 0.299};
        QImage source(int(colors.size()), 1, QImage::Format_ARGB32);
        for (int x = 0; x < source.width(); ++x) source.setPixel(x, 0, colors[x]);
        source = source.convertToFormat(QImage::Format(format));

        ImageColorView view;
        view.model = ColorLayerModel::Grayscale;
        ImageDisplayTransform transform;
        transform.setSourceImage(source);
        transform.setView(view);
        QCOMPARE(transform.view().model, ColorLayerModel::RGB);
        QCOMPARE(transform.view().mask, quint8(0x07U));
        const QImage displayed = transform.displayImage();
        QVERIFY(sameColors(displayed, source));
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView = view;
        for (int x = 0; x < source.width(); ++x)
        {
            setRectangle(request.region, QRect(x, 0, 1, 1));
            const AnalysisDataset analysis = AnalysisCalculator::fromImage(source, request);
            QCOMPARE(analysis.statistics.size(), 1);
            QCOMPARE(analysis.statistics.front().mean, luma[x]);
            QCOMPARE(displayed.pixel(x, 0), source.pixel(x, 0));
        }
    }

    // W1.5: decoded and native Gray use the same BT.601 weights at each
    // source's own component scale.
    void grayUsesBt601LumaAcrossSources()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView.model = ColorLayerModel::Grayscale;
        setRectangle(request.region, QRect(0, 0, 1, 1));

        QImage rgb8(QSize(1, 1), QImage::Format_RGB888);
        rgb8.setPixel(0, 0, qRgb(255, 0, 0));
        const AnalysisDataset gray8 = AnalysisCalculator::fromImage(rgb8, request);
        QCOMPARE(gray8.statistics.front().mean, 76.245);
        QCOMPARE(gray8.statistics.front().field.bitsPerSample, std::uint8_t(8));

        QImage rgb16(QSize(1, 1), QImage::Format_RGBA64);
        rgb16.setPixelColor(0, 0, QColor::fromRgba64(65535, 0, 0));
        const AnalysisDataset gray16 = AnalysisCalculator::fromImage(rgb16, request);
        QCOMPARE(gray16.statistics.front().mean, 19594.965);
        QCOMPARE(gray16.statistics.front().field.bitsPerSample, std::uint8_t(16));

        QImage rgbFloat(QSize(1, 1), QImage::Format_RGBA32FPx4);
        auto* pixel = reinterpret_cast<float*>(rgbFloat.scanLine(0));
        pixel[0] = 1.0F;
        pixel[1] = 0.0F;
        pixel[2] = 0.0F;
        pixel[3] = 1.0F;
        const AnalysisDataset grayFloat = AnalysisCalculator::fromImage(rgbFloat, request);
        QCOMPARE(grayFloat.statistics.front().mean, 0.299);
        QCOMPARE(grayFloat.statistics.front().field.bitsPerSample, std::uint8_t(32));

        std::vector<std::uint8_t> bytes;
        appendLittleEndian16(bytes, 65535U);
        appendLittleEndian16(bytes, 0U);
        appendLittleEndian16(bytes, 0U);
        const GraphicsImageHandle native = makeNativeImage(
            GraphicsPixelFormat::RGB16, 1, 1, 6, bytes);
        const AnalysisDataset grayNative = AnalysisCalculator::fromGraphicsImage(native, request);
        QCOMPARE(grayNative.statistics.front().mean, 19594.965);
        QCOMPARE(grayNative.statistics.front().field.bitsPerSample, std::uint8_t(16));
    }

    // GE-29/D6: NaN and infinity are invalid observations: counted in the
    // total, excluded from bins and statistics, and reported by the result.
    void floatImageHistogramCountsNonFiniteAsInvalid()
    {
        const QImage image = makeFloatRedRamp({{2, std::numeric_limits<float>::quiet_NaN()},
                                               {5, std::numeric_limits<float>::infinity()}});
        const AnalysisRequest request = floatHistogramRequest(image);
        const AnalysisDataset histogram = AnalysisCalculator::fromImage(image, request);
        QVERIFY(!histogram.series.isEmpty());
        QVERIFY(!histogram.series.front().hasObservedDomain);
        QCOMPARE(binTotal(histogram.series.front()), std::uint64_t(14U));
        const AnalysisStatistics& red = histogram.statistics.front();
        QCOMPARE(red.count, std::uint64_t(14U));
        QCOMPARE(red.total, std::uint64_t(16U));

        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromImage(QStringLiteral("float"), 1, image);
        const AnalysisResult result = AnalysisResultFactory::fromDataset(histogram, request, snapshot);
        QCOMPARE(result.sampleCounts.total, std::uint64_t(16U));
        QCOMPARE(result.sampleCounts.valid, std::uint64_t(14U));
        QCOMPARE(result.sampleCounts.invalid, std::uint64_t(2U));

        // An ROI with no finite sample still reports its invalid observations.
        QImage invalid(QSize(4, 1), QImage::Format_RGBA32FPx4);
        invalid.fill(Qt::black);
        for (int x = 0; x < invalid.width(); ++x)
        {
            reinterpret_cast<float*>(invalid.scanLine(0))[x * 4] = std::numeric_limits<float>::quiet_NaN();
        }
        const AnalysisDataset empty = AnalysisCalculator::fromImage(invalid, floatHistogramRequest(invalid));
        QVERIFY(empty.series.isEmpty());
        QCOMPARE(empty.statistics.size(), 1);
        QCOMPARE(empty.statistics.front().count, std::uint64_t(0U));
        QCOMPARE(empty.statistics.front().total, std::uint64_t(4U));
    }

    void rectangleProjectionUsesMeanValues()
    {
        QImage image(QSize(2, 2), QImage::Format_Grayscale8);
        image.setPixelColor(0, 0, QColor(10, 10, 10));
        image.setPixelColor(1, 0, QColor(20, 20, 20));
        image.setPixelColor(0, 1, QColor(30, 30, 30));
        image.setPixelColor(1, 1, QColor(40, 40, 40));

        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        request.region.id = 7;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, image.rect());
        const AnalysisDataset projection = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(projection.title, QStringLiteral("Projection"));
        QCOMPARE(projection.region.id, std::uint64_t(7));
        QCOMPARE(projection.series.size(), 2);
        for (const AnalysisSeries& series : projection.series)
        {
            if (series.role == AnalysisSeriesRole::ProjectionX)
            {
                QCOMPARE(series.y, QVector<double>({20.0, 30.0}));
            }
            else if (series.role == AnalysisSeriesRole::ProjectionY)
            {
                QCOMPARE(series.y, QVector<double>({15.0, 35.0}));
            }
        }
    }

    void unsupportedRegionShapesNeverFallBackToRectangleSampling()
    {
        QImage image(QSize(3, 3), QImage::Format_Grayscale8);
        image.fill(7);
        const auto rejects = [&image](const AnalysisRequest& candidate)
        {
            const QString reason = AnalysisCalculator::unsupportedReason(candidate);
            const AnalysisDataset result = AnalysisCalculator::fromImage(image, candidate);
            return !reason.isEmpty() && result.series.isEmpty() && result.statistics.isEmpty();
        };

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.shape = AnalysisRegionShape::Polygon;
        QVERIFY(rejects(request));

        request.region.shape = AnalysisRegionShape::Ellipse;
        QVERIFY(rejects(request));

        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 2, 2);
        QVERIFY(rejects(request));

        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, image.rect());
        QVERIFY(rejects(request));
    }

    void projectionTracksSourceValidityCounts()
    {
        QImage image(QSize(3, 2), QImage::Format_Grayscale8);
        image.fill(0);
        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        setRectangle(request.region, image.rect());
        const AnalysisDataset imageProjection = AnalysisCalculator::fromImage(image, request);

        QVERIFY(imageProjection.hasExactSourceSampleCounts);
        QCOMPARE(imageProjection.sourceSampleTotal, std::uint64_t{6});
        QCOMPARE(imageProjection.sourceSampleValid, std::uint64_t{6});

        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 3;
        frame.height = 2;
        frame.zValues = std::vector<float>(6, std::numeric_limits<float>::quiet_NaN());
        const AnalysisDataset rangeProjection = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);

        QVERIFY(rangeProjection.hasExactSourceSampleCounts);
        QCOMPARE(rangeProjection.sourceSampleTotal, std::uint64_t{6});
        QCOMPARE(rangeProjection.sourceSampleValid, std::uint64_t{0});
    }

    void projectionRetainsZeroSupportBinsAndPerBinCounts()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 3;
        frame.height = 1;
        frame.zValues = {1.0F, std::numeric_limits<float>::quiet_NaN(), 3.0F};

        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        setRectangle(request.region, QRect(0, 0, 3, 1));
        const AnalysisDataset projection = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);

        QCOMPARE(projection.series.size(), 2);
        const AnalysisSeries& horizontal = projection.series.front();
        QCOMPARE(horizontal.role, AnalysisSeriesRole::ProjectionX);
        QCOMPARE(horizontal.x, QVector<double>({0.5, 1.5, 2.5}));
        QCOMPARE(horizontal.y.size(), 3);
        QCOMPARE(horizontal.y.front(), 1.0);
        QVERIFY(std::isnan(horizontal.y[1]));
        QCOMPARE(horizontal.y.back(), 3.0);
        QCOMPARE(horizontal.sampleCounts, QVector<std::uint64_t>({1U, 0U, 1U}));
        QCOMPARE(horizontal.totalSampleCounts, QVector<std::uint64_t>({1U, 1U, 1U}));

        const AnalysisSeries& vertical = projection.series.back();
        QCOMPARE(vertical.role, AnalysisSeriesRole::ProjectionY);
        QCOMPARE(vertical.y, QVector<double>({2.0}));
        QCOMPARE(vertical.sampleCounts, QVector<std::uint64_t>({2U}));
        QCOMPARE(vertical.totalSampleCounts, QVector<std::uint64_t>({3U}));
    }

    void rectangleStatisticsUseSelectedRegion()
    {
        QImage image(QSize(3, 2), QImage::Format_Grayscale8);
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const int value = y * image.width() + x + 1;
                image.setPixelColor(x, y, QColor(value, value, value));
            }
        }

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.id = 11;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, QRect(1, 0, 2, 2));
        const AnalysisDataset statistics = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(statistics.title, QStringLiteral("Measure"));
        QCOMPARE(statistics.region.id, std::uint64_t(11));
        QCOMPARE(statistics.statistics.size(), 1);
        const AnalysisStatistics& result = statistics.statistics.front();
        QCOMPARE(result.count, std::uint64_t(4));
        QCOMPARE(result.minimum, 2.0);
        QCOMPARE(result.maximum, 6.0);
        QCOMPARE(result.mean, 4.0);
    }

    void nativeMeasureClipsPaddedRotatedRectangle()
    {
        const GraphicsImageHandle image = makeNativeImage(GraphicsPixelFormat::Mono8, 4, 3, 7,
            {1, 2, 3, 4, 0xFE, 0xFE, 0xFE,
             5, 6, 7, 8, 0xFE, 0xFE, 0xFE,
             9, 10, 11, 12, 0xFE, 0xFE, 0xFE});
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.id = 42U;
        request.region.sourceId = QStringLiteral("image-page");
        request.region.center = QPointF(0.0, 1.0);
        request.region.width = 3.0;
        request.region.height = 1.5;
        request.region.angle = 45.0;

        // The clipped, rotated ROI visits logical source values 1, 5, 6, 9, 10.
        const AnalysisDataset rotated = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(rotated.mode, AnalysisMode::Measure);
        QCOMPARE(rotated.region.id, std::uint64_t(42));
        QCOMPARE(rotated.region.sourceId, QStringLiteral("image-page"));
        QVERIFY(rotated.series.isEmpty());
        QCOMPARE(rotated.statistics.size(), 1);
        const auto& rotatedStats = rotated.statistics.front();
        QCOMPARE(rotatedStats.field.id, std::string("image.gray"));
        QCOMPARE(rotatedStats.total, std::uint64_t(5));
        QCOMPARE(rotatedStats.count, std::uint64_t(5));
        QCOMPARE(rotatedStats.minimum, 1.0);
        QCOMPARE(rotatedStats.maximum, 10.0);
        QCOMPARE(rotatedStats.mean, 6.2);

        // At an exact half-extent boundary, the edge pixel centers are included.
        request.region.center = QPointF(0.0, 0.0);
        request.region.width = request.region.height = 2.0;
        request.region.angle = 0.0;
        const AnalysisDataset boundary = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(boundary.statistics.size(), 1);
        const auto& boundaryStats = boundary.statistics.front();
        QCOMPARE(boundaryStats.total, std::uint64_t(4));
        QCOMPARE(boundaryStats.count, std::uint64_t(4));
        QCOMPARE(boundaryStats.minimum, 1.0);
        QCOMPARE(boundaryStats.maximum, 6.0);
        QCOMPARE(boundaryStats.mean, 3.5);
    }

    void nativeMeasureReadsPaddedLittleEndianMono16()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian16(bytes, 0x0102U);
        appendLittleEndian16(bytes, 0x1020U);
        bytes.insert(bytes.end(), 3, 0xFEU);
        appendLittleEndian16(bytes, 0x0201U);
        appendLittleEndian16(bytes, 0x2010U);
        bytes.insert(bytes.end(), 3, 0xFEU);
        const GraphicsImageHandle image = makeNativeImage(GraphicsPixelFormat::Mono16, 2, 2, 7, bytes);
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const AnalysisDataset measured = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(measured.statistics.size(), 1);
        const auto& stats = measured.statistics.front();
        QCOMPARE(stats.field.bitsPerSample, std::uint8_t(16));
        QCOMPARE(stats.field.domain, MeasurementValueDomain::Native);
        QCOMPARE(stats.total, std::uint64_t(4));
        QCOMPARE(stats.count, std::uint64_t(4));
        QCOMPARE(stats.minimum, 258.0);
        QCOMPARE(stats.maximum, 8208.0);
        QCOMPARE(stats.mean, 3276.75);
    }

    void nativeMeasureKeepsAdjacentMono32CodesDistinct()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian32(bytes, 16777216U);
        appendLittleEndian32(bytes, 16777217U);
        const GraphicsImageHandle image = makeNativeImage(GraphicsPixelFormat::Mono32, 2, 1, 8, bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset measured = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(measured.statistics.size(), 1);
        const auto& stats = measured.statistics.front();
        QCOMPARE(stats.field.bitsPerSample, std::uint8_t(32));
        QCOMPARE(stats.total, std::uint64_t(2));
        QCOMPARE(stats.count, std::uint64_t(2));
        QCOMPARE(stats.minimum, 16777216.0);
        QCOMPARE(stats.maximum, 16777217.0);
        QCOMPARE(stats.mean, 16777216.5);
        QCOMPARE(stats.stddev, 0.5);
    }

    void nativeFloatMeasurePreservesNonFiniteSampleCounts()
    {
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        const auto infinity = std::numeric_limits<float>::infinity();
        const auto makeFloatMono = [](const std::array<float, 4>& values)
        {
            std::vector<std::uint8_t> bytes;
            for (std::size_t index = 0; index < values.size(); ++index)
            {
                std::uint32_t bits = 0;
                static_assert(sizeof(bits) == sizeof(float));
                std::memcpy(&bits, &values[index], sizeof(bits));
                appendLittleEndian32(bytes, bits);
                if (index % 2 == 1)
                    bytes.insert(bytes.end(), 5, 0xFEU);
            }
            return makeNativeImage(GraphicsPixelFormat::Mono32f, 2, 2, 13, bytes);
        };
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const GraphicsImageHandle mixed = makeFloatMono({-2.0F, nan, infinity, 5.0F});
        QVERIFY(mixed.isValid());
        const AnalysisDataset measured = AnalysisCalculator::fromGraphicsImage(mixed, request);
        QCOMPARE(measured.statistics.size(), 1);
        const auto& stats = measured.statistics.front();
        QCOMPARE(stats.field.id, std::string("image.gray"));
        QCOMPARE(stats.total, std::uint64_t(4));
        QCOMPARE(stats.count, std::uint64_t(2));
        QCOMPARE(stats.minimum, -2.0);
        QCOMPARE(stats.maximum, 5.0);
        QCOMPARE(stats.mean, 1.5);
        QCOMPARE(stats.stddev, 3.5);

        const GraphicsImageHandle invalid = makeFloatMono({nan, infinity, -infinity, nan});
        QVERIFY(invalid.isValid());
        const AnalysisDataset noFinite = AnalysisCalculator::fromGraphicsImage(invalid, request);
        QCOMPARE(noFinite.statistics.size(), 1);
        QCOMPARE(noFinite.statistics.front().total, std::uint64_t(4));
        QCOMPARE(noFinite.statistics.front().count, std::uint64_t(0));
        QVERIFY(noFinite.series.isEmpty());

        request.region.center = QPointF(-10.0, -10.0);
        const AnalysisDataset outside = AnalysisCalculator::fromGraphicsImage(mixed, request);
        QCOMPARE(outside.statistics.size(), 1);
        QCOMPARE(outside.statistics.front().total, std::uint64_t(0));
        QCOMPARE(outside.statistics.front().count, std::uint64_t(0));
    }

    void rangeMeasureKeepsCalibrationAndIndependentAuxiliaryMasks()
    {
        RangeSamples frame;
        frame.width = frame.height = 2;
        frame.lengthUnit = GraphicsLengthUnit::Micrometer;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.xScale = 250.0;
        frame.yScale = 500.0;
        frame.z.scale = 2.0;
        frame.z.offset = -50.0;
        frame.zValues = {100.0F, std::numeric_limits<float>::quiet_NaN(), 300.0F, 400.0F};
        frame.validMask = {1U, 1U, 0U, 1U};
        frame.intensityValues = {10.0F, 20.0F, 30.0F, 40.0F};
        frame.intensityValidMask = {0U, 1U, 1U, 0U};
        frame.confidenceValues = {1.0F, 2.0F, 3.0F, 4.0F};
        frame.confidenceValidMask = {0U, 0U, 1U, 0U};
        frame.scalarValues = {{"Reflectance", {5.0F, 6.0F, 7.0F, 8.0F}, {"r", "Reflectance", "%"}}};
        QVERIFY(publishedRange(frame).isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const auto measure = [&](RangeFrameChannel channel)
        {
            return AnalysisCalculator::fromRangeFrame(publishedRange(frame), channel, request, GraphicsLengthDisplayUnit::Millimeter);
        };
        const AnalysisDataset depth = measure(RangeFrameChannel::Range);
        QCOMPARE(depth.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(depth.statistics.size(), 1);
        const auto& depthStats = depth.statistics.front();
        QCOMPARE(depthStats.field.id, std::string("range"));
        QCOMPARE(depthStats.field.domain, MeasurementValueDomain::Calibrated);
        QCOMPARE(depthStats.total, std::uint64_t(4));
        QCOMPARE(depthStats.count, std::uint64_t(2));
        QVERIFY(std::abs(depthStats.minimum - 0.15) < 1e-7);
        QVERIFY(std::abs(depthStats.maximum - 0.75) < 1e-7);
        QVERIFY(std::abs(depthStats.mean - 0.45) < 1e-7);
        QVERIFY(std::abs(depthStats.stddev - 0.30) < 1e-7);

        // These masks admit pixels whose depth is invalid, and vice versa.
        const AnalysisDataset intensity = measure(RangeFrameChannel::Intensity);
        QVERIFY(!intensity.statisticsUnit.has_value());
        QCOMPARE(intensity.statistics.size(), 1);
        QCOMPARE(intensity.statistics.front().field.id, std::string("intensity"));
        QCOMPARE(intensity.statistics.front().total, std::uint64_t(4));
        QCOMPARE(intensity.statistics.front().count, std::uint64_t(2));
        QCOMPARE(intensity.statistics.front().minimum, 20.0);
        QCOMPARE(intensity.statistics.front().maximum, 30.0);
        QCOMPARE(intensity.statistics.front().mean, 25.0);
        const AnalysisDataset confidence = measure(RangeFrameChannel::Confidence);
        QVERIFY(!confidence.statisticsUnit.has_value());
        QCOMPARE(confidence.statistics.size(), 1);
        QCOMPARE(confidence.statistics.front().field.id, std::string("confidence"));
        QCOMPARE(confidence.statistics.front().total, std::uint64_t(4));
        QCOMPARE(confidence.statistics.front().count, std::uint64_t(1));
        QCOMPARE(confidence.statistics.front().mean, 3.0);
        const AnalysisDataset reflectance = measure(RangeFrameChannel::scalar("Reflectance"));
        QVERIFY(!reflectance.statisticsUnit.has_value());
        QCOMPARE(reflectance.statistics.size(), 1);
        QCOMPARE(reflectance.statistics.front().field.id, std::string("r"));
        QCOMPARE(reflectance.statistics.front().field.unitSymbol, std::string("%"));
        QCOMPARE(reflectance.statistics.front().count, std::uint64_t(4));
        QCOMPARE(reflectance.statistics.front().mean, 6.5);
    }

    void measureUsesSharedReducerAndKeepsMeasureMode()
    {
        QImage image(QSize(3, 1), QImage::Format_Grayscale8);
        image.setPixelColor(0, 0, QColor(2, 2, 2));
        image.setPixelColor(1, 0, QColor(4, 4, 4));
        image.setPixelColor(2, 0, QColor(6, 6, 6));

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, QRect(0, 0, 3, 1));
        const AnalysisDataset measure = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(measure.mode, AnalysisMode::Measure);
        QCOMPARE(measure.title, QStringLiteral("Measure"));
        QCOMPARE(measure.statistics.size(), 1);
        QCOMPARE(measure.statistics.front().count, std::uint64_t(3));
        QCOMPARE(measure.statistics.front().minimum, 2.0);
        QCOMPARE(measure.statistics.front().maximum, 6.0);
        QCOMPARE(measure.statistics.front().mean, 4.0);
    }

    void flatMono16StatisticsRetainOneCodeDifference()
    {
        constexpr int width = 2048;
        constexpr int height = 2048;
        QImage image(QSize(width, height), QImage::Format_Grayscale16);
        QVERIFY(!image.isNull());
        for (int y = 0; y < image.height(); ++y)
        {
            auto* const row = reinterpret_cast<quint16*>(image.scanLine(y));
            std::fill(row, row + image.width(), std::numeric_limits<quint16>::max());
        }
        auto* const finalRow = reinterpret_cast<quint16*>(image.scanLine(image.height() - 1));
        finalRow[image.width() - 1] = std::numeric_limits<quint16>::max() - 1U;

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, image.rect());
        const AnalysisDataset statistics = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(statistics.statistics.size(), 1);
        const AnalysisStatistics& result = statistics.statistics.front();
        const std::uint64_t sampleCount = static_cast<std::uint64_t>(width)
            * static_cast<std::uint64_t>(height);
        const double expectedPopulationStdDev = std::sqrt(
            static_cast<double>(sampleCount - 1U)) / static_cast<double>(sampleCount);
        QCOMPARE(result.count, sampleCount);
        QVERIFY(std::abs(result.mean
                         - (65535.0 - 1.0 / static_cast<double>(sampleCount)))
                < 1.0e-9);
        QVERIFY(std::abs(result.stddev - expectedPopulationStdDev) < 1.0e-12);
    }

    void zeroMono16StatisticsAndHistogramRemainExact()
    {
        QImage image(QSize(32, 32), QImage::Format_Grayscale16);
        QVERIFY(!image.isNull());
        image.fill(0);

        AnalysisRequest request;
        request.region.shape = AnalysisRegionShape::Rectangle;
        setRectangle(request.region, image.rect());
        request.mode = AnalysisMode::Measure;
        const AnalysisDataset statistics = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(statistics.statistics.size(), 1);
        const AnalysisStatistics& result = statistics.statistics.front();
        QCOMPARE(result.count, std::uint64_t(1024));
        QCOMPARE(result.total, std::uint64_t(1024));
        QCOMPARE(result.minimum, 0.0);
        QCOMPARE(result.maximum, 0.0);
        QCOMPARE(result.mean, 0.0);
        QCOMPARE(result.stddev, 0.0);

        request.mode = AnalysisMode::Histogram;
        request.bins = 256;
        const AnalysisDataset histogram = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(histogram.statistics.size(), 1);
        QCOMPARE(histogram.statistics.front().count, std::uint64_t(1024));
        QCOMPARE(histogram.statistics.front().total, std::uint64_t(1024));
        QCOMPARE(histogram.series.size(), 1);
        QVERIFY(histogram.series.front().hasExactBins);
        QVERIFY(histogram.series.front().hasIntegralSourceValues);
        QVERIFY(histogram.series.front().hasDiscreteUnitBins);
        QCOMPARE(histogram.series.front().binEdges.size(), 65537);
        QCOMPARE(histogram.series.front().binCounts.size(), 65536);
        QCOMPARE(histogram.series.front().x.front(),
                 (histogram.series.front().binEdges[0]
                  + histogram.series.front().binEdges[1]) * 0.5);
        QCOMPARE(histogram.series.front().x.back(),
                 (histogram.series.front().binEdges[65535]
                  + histogram.series.front().binEdges[65536]) * 0.5);
        QCOMPARE(histogram.series.front().binCounts.front(), std::uint64_t(1024));
        QCOMPARE(histogram.series.front().binCounts.mid(1).count(0U), 65535);
        double histogramSampleCount = 0.0;
        for (const double count : histogram.series.front().y)
        {
            histogramSampleCount += count;
        }
        QCOMPARE(histogramSampleCount, 1024.0);
    }

    void zeroNativeAndFloatImagesRemainReady()
    {
        struct NativeZeroCase
        {
            GraphicsPixelFormat format;
            int bytesPerSample;
            int expectedBinCount;
        };
        const std::array cases{
            NativeZeroCase{GraphicsPixelFormat::Mono8, 1, 256},
            NativeZeroCase{GraphicsPixelFormat::Mono16, 2, 65536},
            NativeZeroCase{GraphicsPixelFormat::Mono32, 4, 1}};

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.bins = 8;
        setRectangle(request.region, QRect(0, 0, 3, 2));
        for (const NativeZeroCase& testCase : cases)
        {
            const int stride = 3 * testCase.bytesPerSample;
            const GraphicsImageHandle image = makeNativeImage(
                testCase.format, 3, 2, stride, std::vector<std::uint8_t>(stride * 2, 0U));
            QVERIFY(image.isValid());
            const AnalysisDataset histogram = AnalysisCalculator::fromGraphicsImage(image, request);

            QCOMPARE(histogram.statistics.size(), 1);
            QCOMPARE(histogram.statistics.front().count, std::uint64_t{6});
            QCOMPARE(histogram.statistics.front().total, std::uint64_t{6});
            QCOMPARE(histogram.statistics.front().mean, 0.0);
            QCOMPARE(histogram.series.size(), 1);
            QCOMPARE(histogram.series.front().binCounts.size(), testCase.expectedBinCount);
            QCOMPARE(histogram.series.front().binCounts.front(), std::uint64_t{6});
            QCOMPARE(histogram.series.front().binCounts.mid(1).count(0U),
                     testCase.expectedBinCount - 1);

            const MeasurementSnapshot snapshot = MeasurementSnapshot::fromGraphicsImage(
                QStringLiteral("native-zero"), 1, image);
            const AnalysisResult result = AnalysisResultFactory::fromDataset(
                histogram, request, snapshot);
            QCOMPARE(result.state, AnalysisResultState::Ready);
            QCOMPARE(result.errorCode, AnalysisErrorCode::None);
        }

        QImage floatImage(QSize(3, 2), QImage::Format_RGBX32FPx4);
        QVERIFY(!floatImage.isNull());
        floatImage.fill(QColor::fromRgbF(0.0, 0.0, 0.0, 1.0));
        const AnalysisDataset floatHistogram = AnalysisCalculator::fromImage(floatImage, request);
        QVERIFY(!floatHistogram.series.isEmpty());
        for (const AnalysisStatistics& statistics : floatHistogram.statistics)
        {
            QCOMPARE(statistics.count, std::uint64_t{6});
            QCOMPARE(statistics.total, std::uint64_t{6});
            QCOMPARE(statistics.mean, 0.0);
        }
        for (const AnalysisSeries& series : floatHistogram.series)
        {
            QCOMPARE(series.binCounts.front(), std::uint64_t{6});
            QCOMPARE(series.binCounts.mid(1).count(0U), series.binCounts.size() - 1);
        }
        const MeasurementSnapshot floatSnapshot = MeasurementSnapshot::fromImage(
            QStringLiteral("float-zero"), 1, floatImage);
        const AnalysisResult floatResult = AnalysisResultFactory::fromDataset(
            floatHistogram, request, floatSnapshot);
        QCOMPARE(floatResult.state, AnalysisResultState::Ready);
        QCOMPARE(floatResult.errorCode, AnalysisErrorCode::None);
    }

    void grayRgbAndIndexedStorageKeepDecodedRgbFields()
    {
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView.model = ColorLayerModel::RGB;
        request.colorView.mask = 0x07U;
        setRectangle(request.region, QRect(0, 0, 1, 1));

        QImage rgb(QSize(1, 1), QImage::Format_RGB32);
        rgb.setPixelColor(0, 0, QColor(42, 42, 42));
        QVERIFY(rgb.isGrayscale());
        const AnalysisDataset rgbResult = AnalysisCalculator::fromImage(rgb, request);
        QCOMPARE(rgbResult.statistics.size(), 3);
        QCOMPARE(rgbResult.statistics.at(0).field.displayName, std::string("Red value"));
        QCOMPARE(rgbResult.statistics.at(1).field.displayName, std::string("Green value"));
        QCOMPARE(rgbResult.statistics.at(2).field.displayName, std::string("Blue value"));
        for (const AnalysisStatistics& statistics : rgbResult.statistics)
        {
            QCOMPARE(statistics.mean, 42.0);
        }

        QImage indexed(QSize(1, 1), QImage::Format_Indexed8);
        indexed.setColorTable({qRgb(0, 0, 0), qRgb(12, 34, 56)});
        indexed.setPixel(0, 0, 1U);
        const AnalysisDataset indexedResult = AnalysisCalculator::fromImage(indexed, request);
        QCOMPARE(indexedResult.statistics.size(), 3);
        QCOMPARE(indexedResult.statistics.at(0).mean, 12.0);
        QCOMPARE(indexedResult.statistics.at(1).mean, 34.0);
        QCOMPARE(indexedResult.statistics.at(2).mean, 56.0);
    }

    void nativeYcbcrAnalysisHonorsTheSelectedChannelMask()
    {
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::YCbCr422_8,
            2,
            1,
            4,
            {10U, 20U, 30U, 40U});
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView.model = ColorLayerModel::YUV;
        request.colorView.mask = 0x02U;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.statistics.size(), 1);
        QCOMPARE(result.statistics.front().field.id, std::string("image.cb"));
        QCOMPARE(result.statistics.front().field.displayName, std::string("Chroma Cb"));
        QCOMPARE(result.statistics.front().count, std::uint64_t{2});
        QCOMPARE(result.statistics.front().mean, 20.0);
    }

    void alphaOnlyImageUsesItsAlphaField()
    {
        QImage image(QSize(1, 1), QImage::Format_Alpha8);
        QVERIFY(!image.isNull());
        image.scanLine(0)[0] = 77U;

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        request.colorView.model = ColorLayerModel::Alpha;
        request.colorView.mask = 0x01U;
        setRectangle(request.region, image.rect());
        const AnalysisDataset result = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(result.statistics.size(), 1);
        QCOMPARE(result.statistics.front().field.id, std::string("image.a"));
        QCOMPARE(result.statistics.front().field.displayName, std::string("Alpha value"));
        QCOMPARE(result.statistics.front().field.bitsPerSample, std::uint8_t{8});
        QCOMPARE(result.statistics.front().mean, 77.0);
    }

    void invalidRangeMaskTerminatesEveryAnalysisModeAsEmpty()
    {
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 3;
        frame.height = 2;
        frame.zValues = std::vector<float>(6, 0.0F);
        frame.validMask = std::vector<std::uint8_t>(6, 0U);
        const MeasurementSnapshot snapshot = MeasurementSnapshot::fromRangeFrame(
            QStringLiteral("invalid-range"),
            1,
            publishedRange(frame),
            RangeFrameChannel::Range);

        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, 3, 2));
        request.region.line = QLine(0, 0, 2, 0);
        const std::array modes{AnalysisMode::Histogram,
                               AnalysisMode::LineProfile,
                               AnalysisMode::ProjectionProfile,
                               AnalysisMode::Measure};
        for (const AnalysisMode mode : modes)
        {
            request.mode = mode;
            request.region.shape = mode == AnalysisMode::LineProfile
                ? AnalysisRegionShape::Line
                : AnalysisRegionShape::Rectangle;
            const AnalysisDataset data = AnalysisCalculator::fromRangeFrame(
                publishedRange(frame), RangeFrameChannel::Range, request);
            const AnalysisResult result = AnalysisResultFactory::fromDataset(
                data, request, snapshot);
            const std::uint64_t expectedTotal = mode == AnalysisMode::LineProfile ? 3U : 6U;

            QCOMPARE(result.state, AnalysisResultState::Empty);
            QCOMPARE(result.errorCode, AnalysisErrorCode::NoValidSamples);
            QCOMPARE(result.sampleCounts.total, expectedTotal);
            QCOMPARE(result.sampleCounts.valid, std::uint64_t{0});
            QCOMPARE(result.sampleCounts.invalid, expectedTotal);
            QVERIFY(result.sampleCounts.exact);
            QVERIFY(result.diagnostic.contains(QStringLiteral("validity/null rule")));
        }
    }

    void nativePackedMonoKeepsSourceCodesAndMetadata()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian16(bytes, 0x0123U);
        appendLittleEndian16(bytes, 0x0ABCU);
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::Mono12,
            2,
            1,
            4,
            bytes,
            12U);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.statistics.size(), 1);
        const AnalysisStatistics& statistics = result.statistics.front();
        QCOMPARE(statistics.field.displayName, std::string("Gray value"));
        QCOMPARE(statistics.field.domain, MeasurementValueDomain::Native);
        QCOMPARE(statistics.field.bitsPerSample, std::uint8_t(12));
        QCOMPARE(statistics.count, std::uint64_t(2));
        QCOMPARE(statistics.minimum, 0x0123);
        QCOMPARE(statistics.maximum, 0x0ABC);
        QCOMPARE(statistics.mean, (0x0123 + 0x0ABCU) / 2.0);
    }

    void nativeMono32KeepsWideMeasurementValues()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian32(bytes, 0x01020304U);
        appendLittleEndian32(bytes, 0xF1020304U);
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::Mono32,
            2,
            1,
            8,
            bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.statistics.size(), 1);
        const AnalysisStatistics& statistics = result.statistics.front();
        QCOMPARE(statistics.field.domain, MeasurementValueDomain::Native);
        QCOMPARE(statistics.field.bitsPerSample, std::uint8_t(32));
        QCOMPARE(statistics.minimum, static_cast<double>(0x01020304U));
        QCOMPARE(statistics.maximum, static_cast<double>(0xF1020304U));
    }

    void nativeMono32UsesObservedExactBinsWhenTheSpanIsMaterializable()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian32(bytes, 100U);
        appendLittleEndian32(bytes, 102U);
        appendLittleEndian32(bytes, 100U);
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::Mono32,
            3,
            1,
            12,
            bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        setRectangle(request.region, QRect(0, 0, 3, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.series.size(), 1);
        const AnalysisSeries& series = result.series.front();
        QVERIFY(series.hasExactBins);
        QVERIFY(series.hasIntegralSourceValues);
        QVERIFY(series.hasDiscreteUnitBins);
        QCOMPARE(series.binEdges, QVector<double>({99.5, 100.5, 101.5, 102.5}));
        QCOMPARE(series.binCounts,
                 QVector<std::uint64_t>({2U, 0U, 1U}));
        QCOMPARE(series.x, QVector<double>({100.0, 101.0, 102.0}));
    }

    void nativeMono32AggregatesAnUnmaterializableObservedSpan()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian32(bytes, 0U);
        appendLittleEndian32(bytes, std::numeric_limits<std::uint32_t>::max());
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::Mono32,
            2,
            1,
            8,
            bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.series.size(), 1);
        const AnalysisSeries& series = result.series.front();
        QVERIFY(series.hasExactBins);
        QVERIFY(series.hasIntegralSourceValues);
        QVERIFY(!series.hasDiscreteUnitBins);
        QCOMPARE(series.binCounts.size(), 256);
        std::uint64_t sampleCount = 0U;
        for (const std::uint64_t count : series.binCounts)
        {
            sampleCount += count;
        }
        QCOMPARE(sampleCount, std::uint64_t(2));
        QCOMPARE(series.binEdges.front(), 0.0);
        QCOMPARE(series.binEdges.back(), static_cast<double>(std::numeric_limits<std::uint32_t>::max()) + 1.0);
    }

    void nativeRgb48KeepsPerComponentExactBins()
    {
        std::vector<std::uint8_t> bytes;
        appendLittleEndian16(bytes, 1U);
        appendLittleEndian16(bytes, 65535U);
        appendLittleEndian16(bytes, 42U);
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::RGB16,
            1,
            1,
            6,
            bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        setRectangle(request.region, QRect(0, 0, 1, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.series.size(), 3);
        for (const AnalysisSeries& series : result.series)
        {
            QVERIFY(series.hasIntegralSourceValues);
            QVERIFY(series.hasDiscreteUnitBins);
            QCOMPARE(series.binEdges.size(), 65537);
            QCOMPARE(series.binCounts.size(), 65536);
        }
        QCOMPARE(result.series.at(0).binCounts.at(1), std::uint64_t(1));
        QCOMPARE(result.series.at(1).binCounts.at(65535), std::uint64_t(1));
        QCOMPARE(result.series.at(2).binCounts.at(42), std::uint64_t(1));
    }

    void decodedRgba64KeepsPerComponentValues()
    {
        QImage image(QSize(1, 1), QImage::Format_RGBA64);
        QVERIFY(!image.isNull());
        image.setPixelColor(0, 0, QColor::fromRgba64(1U, 32768U, 65535U, 4660U));

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, image.rect());
        const AnalysisDataset result = AnalysisCalculator::fromImage(image, request);

        QCOMPARE(result.statistics.size(), 3);
        QCOMPARE(result.statistics.at(0).field.displayName, std::string("Red value"));
        QCOMPARE(result.statistics.at(0).field.bitsPerSample, std::uint8_t(16));
        QCOMPARE(result.statistics.at(0).mean, 1.0);
        QCOMPARE(result.statistics.at(1).mean, 32768.0);
        QCOMPARE(result.statistics.at(2).mean, 65535.0);
    }

    void nativePackedColorChannelsUseTheirOwnBits()
    {
        // RGB565p and BGR565p store R and B in 5 bits and G in 6 bits.
        std::vector<std::uint8_t> bytes;
        appendLittleEndian16(bytes, 0xFFFFU);
        appendLittleEndian16(bytes, 0x1841U); // BGR order below: B=3, G=2, R=1.
        const GraphicsImageHandle rgb = makeNativeImage(
            GraphicsPixelFormat::RGB565p, 2, 1, 4, bytes);
        QVERIFY(rgb.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const AnalysisDataset histogram = AnalysisCalculator::fromGraphicsImage(rgb, request);
        QCOMPARE(histogram.series.size(), 3);
        const std::array<int, 3> bins{32, 64, 32};
        const std::array<std::uint8_t, 3> bits{5, 6, 5};
        const std::array<const char*, 3> ids{"image.r", "image.g", "image.b"};
        for (int channel = 0; channel < 3; ++channel)
        {
            QCOMPARE(histogram.series[channel].binCounts.size(), bins[channel]);
            QCOMPARE(histogram.series[channel].field.id, std::string(ids[channel]));
            QCOMPARE(histogram.series[channel].field.bitsPerSample, bits[channel]);
            QVERIFY(histogram.series[channel].hasDiscreteUnitBins);
        }
        QCOMPARE(histogram.series[0].binCounts[31], std::uint64_t(1));
        QCOMPARE(histogram.series[0].binCounts[1], std::uint64_t(1));
        QCOMPARE(histogram.series[1].binCounts[63], std::uint64_t(1));
        QCOMPARE(histogram.series[1].binCounts[2], std::uint64_t(1));
        QCOMPARE(histogram.series[2].binCounts[31], std::uint64_t(1));
        QCOMPARE(histogram.series[2].binCounts[3], std::uint64_t(1));

        // The same 16-bit sample in BGR order gives B=3, G=2, R=1 in the
        // second pixel, but the field and bin sizes stay per component.
        std::vector<std::uint8_t> bgrBytes;
        appendLittleEndian16(bgrBytes, 0xFFFFU);
        const std::uint32_t bgr = 3U | (2U << 5U) | (1U << 11U);
        appendLittleEndian16(bgrBytes, static_cast<std::uint16_t>(bgr));
        const GraphicsImageHandle bgrImage = makeNativeImage(
            GraphicsPixelFormat::BGR565p, 2, 1, 4, bgrBytes);
        QVERIFY(bgrImage.isValid());
        const AnalysisDataset bgrHistogram = AnalysisCalculator::fromGraphicsImage(bgrImage, request);
        QCOMPARE(bgrHistogram.series.size(), 3);
        QCOMPARE(bgrHistogram.series[0].field.id, std::string("image.r"));
        QCOMPARE(bgrHistogram.series[0].field.bitsPerSample, std::uint8_t(5));
        QCOMPARE(bgrHistogram.series[0].binCounts.size(), 32);
        QCOMPARE(bgrHistogram.series[0].binCounts[31], std::uint64_t(1));
        QCOMPARE(bgrHistogram.series[0].binCounts[1], std::uint64_t(1));
        QCOMPARE(bgrHistogram.series[1].field.bitsPerSample, std::uint8_t(6));
        QCOMPARE(bgrHistogram.series[1].binCounts[2], std::uint64_t(1));
        QCOMPARE(bgrHistogram.series[2].field.id, std::string("image.b"));
        QCOMPARE(bgrHistogram.series[2].field.bitsPerSample, std::uint8_t(5));
        QCOMPARE(bgrHistogram.series[2].binCounts[3], std::uint64_t(1));
    }

    void singleDiagnosticChannelKeepsItsMeaning()
    {
        using namespace GraphicsStandardConfidenceSourceFixture;
        const auto& confidenceCase = cases[0];
        auto confidenceBuilder = GraphicsFrameBuilder(GraphicsFrameContext::local());
        const auto confidenceComponent = confidenceBuilder.addSourceComponent(
            "confidence", layout(confidenceCase), {{confidenceCase.bytes.data(), confidenceCase.bytes.size()}});
        confidenceBuilder.addImage("image", confidenceComponent);
        const auto confidenceFrame = confidenceBuilder.publish();
        QVERIFY(confidenceFrame);
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, GraphicsStandardConfidenceSourceFixture::width,
            GraphicsStandardConfidenceSourceFixture::height));
        const AnalysisDataset confidence = AnalysisCalculator::fromGraphicsImage(
            GraphicsImageHandle(confidenceFrame.value(), confidenceFrame.value().images().front()), request);
        QCOMPARE(confidence.statistics.size(), 1);
        QCOMPARE(confidence.statistics.front().field.displayName, std::string("Confidence"));
        QCOMPARE(confidence.statistics.front().field.id, std::string("image.confidence"));
        QCOMPARE(confidence.statistics.front().field.bitsPerSample, std::uint8_t(8));
        QCOMPARE(confidence.statistics.front().total, std::uint64_t(6));

        using namespace GraphicsStandardC16DiagnosticSourceFixture;
        auto disparityBuilder = GraphicsFrameBuilder(GraphicsFrameContext::local());
        const auto disparityComponent = disparityBuilder.addSourceComponent(
            "coordinate", layout(), {{bytes.data(), bytes.size()}});
        const auto disparityImage = disparityBuilder.addImage("image", disparityComponent);
        disparityImage.descriptor().capture.content = GraphicsContentKind::DisparityError;
        const auto disparityFrame = disparityBuilder.publish();
        QVERIFY(disparityFrame);
        setRectangle(request.region, QRect(0, 0, GraphicsStandardC16DiagnosticSourceFixture::width,
            GraphicsStandardC16DiagnosticSourceFixture::height));
        const AnalysisDataset disparity = AnalysisCalculator::fromGraphicsImage(
            GraphicsImageHandle(disparityFrame.value(), disparityFrame.value().images().front()), request);
        QCOMPARE(disparity.statistics.size(), 1);
        QCOMPARE(disparity.statistics.front().field.displayName, std::string("Disparity error code"));
        QCOMPARE(disparity.statistics.front().field.id, std::string("image.disparity-error"));
        QCOMPARE(disparity.statistics.front().field.bitsPerSample, std::uint8_t(16));
        QCOMPARE(disparity.statistics.front().total, std::uint64_t(6));
    }

    void nativePackedColorKeepsComponentValues()
    {
        // RGB10 packed stores R, G, and B at bit offsets 0, 10, and 20.
        const std::uint32_t packed = 1023U | (512U << 10U) | (1U << 20U);
        std::vector<std::uint8_t> bytes;
        appendLittleEndian32(bytes, packed);
        const GraphicsImageHandle image = makeNativeImage(
            GraphicsPixelFormat::RGB10p,
            1,
            1,
            4,
            bytes);
        QVERIFY(image.isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 1, 1));
        const AnalysisDataset result = AnalysisCalculator::fromGraphicsImage(image, request);

        QCOMPARE(result.statistics.size(), 3);
        QCOMPARE(result.statistics.at(0).field.displayName, std::string("Red value"));
        QCOMPARE(result.statistics.at(0).field.domain, MeasurementValueDomain::Native);
        QCOMPARE(result.statistics.at(0).field.bitsPerSample, std::uint8_t(10));
        QCOMPARE(result.statistics.at(0).mean, 1023.0);
        QCOMPARE(result.statistics.at(1).mean, 512.0);
        QCOMPARE(result.statistics.at(2).mean, 1.0);
    }

    void rotatedRectangleUsesPixelCenterSamplesAndLocalAxes()
    {
        QImage image(QSize(5, 5), QImage::Format_Grayscale8);
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const int value = y * 10 + x;
                image.setPixelColor(x, y, QColor(value, value, value));
            }
        }

        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        request.region.id = 12;
        request.region.shape = AnalysisRegionShape::Rectangle;
        request.region.center = QPointF(2.0, 2.0);
        request.region.width = 3.0;
        request.region.height = 1.0;
        request.region.angle = 90.0;
        const AnalysisDataset projection = AnalysisCalculator::fromImage(image, request);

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
        QCOMPARE(projectionX->x, QVector<double>({0.5, 1.5, 2.5}));
        QCOMPARE(projectionX->y, QVector<double>({12.0, 22.0, 32.0}));
        QCOMPARE(projectionY->x, QVector<double>({0.5}));
        QCOMPARE(projectionY->y, QVector<double>({22.0}));

        request.mode = AnalysisMode::Measure;
        const AnalysisDataset statistics = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(statistics.statistics.size(), 1);
        QCOMPARE(statistics.statistics.front().count, std::uint64_t(3));
        QCOMPARE(statistics.statistics.front().minimum, 12.0);
        QCOMPARE(statistics.statistics.front().maximum, 32.0);
    }

    void nativeScalarLineProfileKeepsClampedOrderAndDefault()
    {
        std::vector<std::uint8_t> bytes;
        for (std::int32_t y = 0; y < 3; ++y)
        {
            for (std::int32_t x = 0; x < 5; ++x)
                appendLittleEndian32(bytes, static_cast<std::uint32_t>(y * 5 + x - 7));
            bytes.insert(bytes.end(), 3, 0xFEU);
        }
        const auto image = makeNativeImage(GraphicsPixelFormat::Data32s, 5, 3, 23, bytes);
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.id = 34U;
        request.region.sourceId = QStringLiteral("native-image");
        request.region.line = QLine(8, 6, -3, -4);
        const auto clipped = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(clipped.region.line, QLine(4, 2, 0, 0));
        QCOMPARE(clipped.region.id, std::uint64_t(34));
        QCOMPARE(clipped.region.sourceId, QStringLiteral("native-image"));
        QCOMPARE(clipped.xField.id, std::string("image.path-distance"));
        QCOMPARE(clipped.xField.unitSymbol, std::string("px"));
        QCOMPARE(clipped.yField.id, std::string("image.gray"));
        QCOMPARE(clipped.series.size(), 1);
        // Reversed, clamped and rounded source indices are [14, 13, 7, 6, 0].
        QCOMPARE(clipped.series.front().y, QVector<double>({7.0, 6.0, 0.0, -1.0, -7.0}));
        const double diagonal = std::sqrt(2.0);
        const QVector<double> expected{0.0, 1.0, 1.0 + diagonal, 2.0 + diagonal, 2.0 + 2.0 * diagonal};
        const auto& distance = clipped.series.front().x;
        QCOMPARE(distance.size(), expected.size());
        for (qsizetype i = 0; i < expected.size(); ++i)
            QVERIFY(std::abs(distance[i] - expected[i]) < 1e-12);
        QCOMPARE(clipped.statistics.size(), 1);
        QCOMPARE(clipped.statistics.front().count, std::uint64_t(5));
        QCOMPARE(clipped.statistics.front().mean, 1.0);

        request.region.line = QLine();
        const auto fallback = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(fallback.region.line, QLine(0, 1, 4, 1));
        QCOMPARE(fallback.series.size(), 1);
        QCOMPARE(fallback.series.front().x, QVector<double>({0.0, 1.0, 2.0, 3.0, 4.0}));
        QCOMPARE(fallback.series.front().y, QVector<double>({-2.0, -1.0, 0.0, 1.0, 2.0}));
    }

    void nativeFloatLineProfileKeepsInvalidPositionsAndFiniteCounts()
    {
        const auto infinity = std::numeric_limits<float>::infinity();
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        std::vector<std::uint8_t> bytes;
        for (const float value : {-2.0F, nan, infinity, -infinity, 5.0F})
        {
            std::uint32_t bits = 0;
            static_assert(sizeof(bits) == sizeof(value));
            std::memcpy(&bits, &value, sizeof(bits));
            appendLittleEndian32(bytes, bits);
        }
        const auto image = makeNativeImage(GraphicsPixelFormat::Mono32f, 5, 1, 20, bytes);
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 4, 0);
        const auto profile = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(profile.series.size(), 1);
        const auto& line = profile.series.front();
        QCOMPARE(line.x, QVector<double>({0.0, 1.0, 2.0, 3.0, 4.0}));
        QCOMPARE(line.y.size(), 5);
        QCOMPARE(line.y[0], -2.0);
        QVERIFY(std::isnan(line.y[1]));
        QCOMPARE(line.y[2], std::numeric_limits<double>::infinity());
        QCOMPARE(line.y[3], -std::numeric_limits<double>::infinity());
        QCOMPARE(line.y[4], 5.0);
        QCOMPARE(profile.statistics.size(), 1);
        const auto& stats = profile.statistics.front();
        QCOMPARE(stats.count, std::uint64_t(2));
        QCOMPARE(stats.total, std::uint64_t(5));
        QCOMPARE(stats.mean, 1.5);
        QCOMPARE(stats.stddev, 3.5);
    }

    void nativeFloatRoiHistogramChoosesDomainFromSelectedFiniteSamples()
    {
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        const auto makeImage = [](const std::array<float, 6>& values)
        {
            std::vector<std::uint8_t> bytes;
            for (std::size_t i = 0; i < values.size(); ++i)
            {
                std::uint32_t bits = 0;
                static_assert(sizeof(bits) == sizeof(float));
                std::memcpy(&bits, &values[i], sizeof(bits));
                appendLittleEndian32(bytes, bits);
                if (i % 3 == 2)
                    bytes.push_back(0xFEU);
            }
            return makeNativeImage(GraphicsPixelFormat::Mono32f, 3, 2, 13, bytes);
        };
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.histogramBinMode = HistogramBinMode::FixedCount;
        request.bins = 4;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const auto histogram = [&](const std::array<float, 6>& values)
        {
            return AnalysisCalculator::fromGraphicsImage(makeImage(values), request);
        };

        // Values outside the ROI must not expand the declared float domain.
        const auto declared = histogram({0.125F, 0.75F, 9.0F, nan, 0.375F, -8.0F});
        QCOMPARE(declared.series.size(), 1);
        const auto& fixed = declared.series.front();
        QVERIFY(!fixed.hasObservedDomain);
        QCOMPARE(fixed.binEdges, QVector<double>({0.0, 0.25, 0.5, 0.75, 1.0}));
        QCOMPARE(fixed.binCounts, QVector<std::uint64_t>({1, 1, 0, 1}));
        QCOMPARE(declared.statistics.size(), 1);
        QCOMPARE(declared.statistics.front().count, std::uint64_t(3));
        QCOMPARE(declared.statistics.front().total, std::uint64_t(4));

        // The same outside values now have no influence; a selected value expands it.
        const auto observed = histogram({-0.5F, 0.75F, 9.0F, nan, 0.375F, -8.0F});
        QCOMPARE(observed.series.size(), 1);
        QVERIFY(observed.series.front().hasObservedDomain);
        QCOMPARE(observed.series.front().binEdges, QVector<double>({-0.5, -0.1875, 0.125, 0.4375, 0.75}));
        QCOMPARE(observed.series.front().binCounts, QVector<std::uint64_t>({1, 0, 1, 1}));

        const auto empty = histogram({nan, nan, 9.0F, nan, nan, -8.0F});
        QVERIFY(empty.series.isEmpty());
        QCOMPARE(empty.statistics.size(), 1);
        QCOMPARE(empty.statistics.front().count, std::uint64_t(0));
        QCOMPARE(empty.statistics.front().total, std::uint64_t(4));
    }

    void nativeRoiHistogramKeepsExactCodesAndIndependentRangeMask()
    {
        std::vector<std::uint8_t> bytes;
        for (const std::uint32_t code : {16777216U, 16777217U, 4000000000U})
            appendLittleEndian32(bytes, code);
        const auto image = makeNativeImage(GraphicsPixelFormat::Mono32, 3, 1, 12, bytes);
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const auto exact = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(exact.series.size(), 1);
        QVERIFY(exact.series.front().hasExactBins);
        QCOMPARE(exact.series.front().binEdges, QVector<double>({16777215.5, 16777216.5, 16777217.5}));
        QCOMPARE(exact.series.front().binCounts, QVector<std::uint64_t>({1, 1}));

        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        frame.width = 3;
        frame.height = 2;
        frame.zValues = {1, 2, 3, 4, 5, 6};
        frame.validMask = {1U, 0U, 1U, 0U, 1U, 1U};
        frame.intensityValues = {0, 20, 99, 80, 100, 99};
        frame.intensityValidMask = {0U, 1U, 1U, 1U, 0U, 1U};
        QVERIFY(publishedRange(frame).isValid());
        request.histogramBinMode = HistogramBinMode::FixedCount;
        request.bins = 2;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const auto auxiliary = AnalysisCalculator::fromRangeFrame(publishedRange(frame), RangeFrameChannel::Intensity, request);
        QVERIFY(!auxiliary.xUnit && !auxiliary.statisticsUnit);
        QCOMPARE(auxiliary.series.size(), 1);
        QCOMPARE(auxiliary.series.front().field.id, std::string("intensity"));
        QCOMPARE(auxiliary.series.front().binEdges, QVector<double>({20.0, 50.0, 80.0}));
        QCOMPARE(auxiliary.series.front().binCounts, QVector<std::uint64_t>({1, 1}));
        QCOMPARE(auxiliary.statistics.size(), 1);
        QCOMPARE(auxiliary.statistics.front().total, std::uint64_t(4));
        QCOMPARE(auxiliary.statistics.front().count, std::uint64_t(2));
        QCOMPARE(auxiliary.statistics.front().mean, 50.0);
    }

    void wideHistogramPublishesAuthoritativeEdgesAndCompleteCounts()
    {
        constexpr std::uint64_t offset = std::uint64_t{1} << 53;
        const auto image = publishedImage(paddedImage(GraphicsPixelFormat::Data64, 2, 1, 19,
            std::vector<std::uint64_t>{offset, offset + 2}));
        QVERIFY(image.isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.histogramBinMode = HistogramBinMode::Exact;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        const auto codes = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(codes.series.size(), 1);
        QCOMPARE(codes.statistics.size(), 1);
        const auto& codeSeries = codes.series.front();
        QVERIFY(codeSeries.hasExactBins && codeSeries.hasIntegralSourceValues && !codeSeries.hasDiscreteUnitBins);
        QCOMPARE(codeSeries.binCounts, QVector<std::uint64_t>({2}));
        QCOMPARE(codes.statistics.front().count, std::uint64_t(2));
        QVERIFY(codeSeries.binEdges.front() <= static_cast<double>(offset));
        QVERIFY(codeSeries.binEdges.back() > static_cast<double>(offset + 2));

        RangeFrame range;
        range.width = 2;
        range.height = 1;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        const std::array<double, 2> z{-1e308, 1e308};
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        GraphicsResourceSamples samples(builder, "wide-range", {}, range.width, range.height);
        const auto copied = builder.copy(z.data(), z.size());
        QVERIFY(copied);
        samples.add(copied.value(), GraphicsChannelRole::CoordinateC, range.z.samples);
        builder.addRange("wide-range", std::move(range));
        const auto frame = builder.publish();
        QVERIFY(frame);
        const auto handle = GraphicsRangeHandle(frame.value(), frame.value().ranges().front());
        request.histogramBinMode = HistogramBinMode::FixedCount;
        request.bins = 4;
        const auto heights = AnalysisCalculator::fromRangeFrame(handle, RangeFrameChannel::Range, request);
        QCOMPARE(heights.series.size(), 1);
        QCOMPARE(heights.statistics.size(), 1);
        const auto& heightSeries = heights.series.front();
        QVERIFY(heightSeries.hasExactBins && !heightSeries.hasDiscreteUnitBins);
        QCOMPARE(heightSeries.binCounts, QVector<std::uint64_t>({1, 0, 0, 1}));
        QCOMPARE(heights.statistics.front().count, std::uint64_t(2));
        QCOMPARE(heightSeries.binEdges.size(), 5);
        QVERIFY(heightSeries.binEdges.front() <= z.front() && heightSeries.binEdges.back() >= z.back());
        QVERIFY(std::adjacent_find(heightSeries.binEdges.cbegin(), heightSeries.binEdges.cend(),
            [](double low, double high) { return !std::isfinite(high) || !(low < high); }) == heightSeries.binEdges.cend());
    }

    void singleLumaAnalysisKeepsItsActualChannel_data()
    {
        QTest::addColumn<bool>("bigEndian");
        QTest::addColumn<bool>("luma");
        QTest::newRow("luma-direct") << false << true;
        QTest::newRow("luma-generic") << true << true;
        QTest::newRow("mono-direct") << false << false;
        QTest::newRow("mono-generic") << true << false;
    }

    void singleLumaAnalysisKeepsItsActualChannel()
    {
        QFETCH(bool, bigEndian);
        QFETCH(bool, luma);
        using Role = GraphicsChannelRole;
        ImageSamples source;
        source.width = 2;
        source.height = 1;
        source.stride = 4;
        source.arrangement = SampleArrangement{{luma ? Role::Luma : Role::Mono}, 16};
        source.bytes = bigEndian ? std::vector<std::uint8_t>{0, 10, 0, 20}
                                 : std::vector<std::uint8_t>{10, 0, 20, 0};
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        source.addTo(builder);
        builder.content().sourceComponents.front().payload.layout.channels.front().position->byteOrder =
            bigEndian ? GraphicsSampleByteOrder::BigEndian : GraphicsSampleByteOrder::LittleEndian;
        const auto frame = builder.publish();
        QVERIFY(frame);
        const auto image = GraphicsImageHandle(frame.value(), frame.value().images().front());
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid() && reader.info.scalar);
        QCOMPARE(reader.channelCount(), std::size_t(1));
        const QString label = luma ? QStringLiteral("Luma Y") : QStringLiteral("Mono");
        const std::string id = luma ? "image.y" : "image.gray";
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, 2, 1));
        request.mode = AnalysisMode::Measure;
        const auto measured = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(measured.statistics.size(), 1);
        QCOMPARE(measured.statistics.front().field.id, id);
        QCOMPARE(measured.statistics.front().count, std::uint64_t(2));
        QCOMPARE(measured.statistics.front().minimum, 10.0);
        QCOMPARE(measured.statistics.front().maximum, 20.0);
        QCOMPARE(measured.statistics.front().mean, 15.0);
        request.mode = AnalysisMode::Histogram;
        const auto histogram = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(histogram.series.size(), 1);
        QCOMPARE(histogram.series.front().field.id, id);
        QCOMPARE(histogram.series.front().binCounts[10], std::uint64_t(1));
        QCOMPARE(histogram.series.front().binCounts[20], std::uint64_t(1));
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 1, 0);
        const auto profile = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(profile.series.size(), 1);
        QCOMPARE(profile.series.front().field.id, id);
        QCOMPARE(profile.series.front().y, QVector<double>({10.0, 20.0}));
        QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(0, 0))
            .startsWith(QStringLiteral("X0 Y0 | %1 10").arg(label)));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(1, 0)), QStringLiteral("20"));
    }

    void continuousChannelIgnoresUnusedRowStep_data()
    {
        QTest::addColumn<bool>("continuous");
        QTest::addColumn<int>("rowStep");
        QTest::newRow("continuous-zero") << true << 0;
        QTest::newRow("continuous-nonzero") << true << 24;
        QTest::newRow("line-padded-control") << false << 24;
    }

    void continuousChannelIgnoresUnusedRowStep()
    {
        QFETCH(bool, continuous);
        QFETCH(int, rowStep);
        ImageSamples source;
        source.width = 2;
        source.height = 2;
        source.stride = 3;
        source.arrangement = SampleArrangement{{GraphicsChannelRole::Mono}, 8};
        source.bytes = {1, 2, 3, 4, 5};
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        source.addTo(builder);
        auto& layout = builder.content().sourceComponents.front().payload.layout;
        auto& position = *layout.channels.front().position;
        position.continuousRows = continuous;
        position.rowStepBits = rowStep;
        if (continuous)
            layout.parts.front().raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
        const auto frame = builder.publish();
        QVERIFY(frame);
        const auto image = GraphicsImageHandle(frame.value(), frame.value().images().front());
        const GraphicsImageReader reader(image);
        QVERIFY(reader.isValid());
        const GraphicsImageReader display(NativeImageConversion::displayableImage(image));
        QImage buffer;
        const auto raster = NativeImageConversion::convertGraphicsImageToQImage(display, buffer, {}, 1);
        QCOMPARE(raster.size(), QSize(2, 2));
        const std::array<int, 4> expected = continuous ? std::array<int, 4>{1, 2, 3, 4}
                                                      : std::array<int, 4>{1, 2, 4, 5};
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
            {
                QCOMPARE(reader.stored(0, x, y), double(expected[y * 2 + x]));
                QCOMPARE(raster.pixelColor(x, y).red(), expected[y * 2 + x]);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                         QString::number(expected[y * 2 + x]));
            }
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const auto measured = AnalysisCalculator::fromGraphicsImage(image, request);
        QCOMPARE(measured.statistics.size(), 1);
        QCOMPARE(measured.statistics.front().count, std::uint64_t(4));
        QCOMPARE(measured.statistics.front().mean, continuous ? 2.5 : 3.0);
    }

    void biColorReceivedSamplesKeepMeasurementAndPresentation_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("redFirst");
        QTest::addColumn<bool>("packed");
        for (const int bits : {8, 10, 12})
            for (const bool redFirst : {true, false})
                for (const bool packed : {true, false})
                {
                    if (bits == 8 && !packed) continue;
                    QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3").arg(redFirst ? "RGBG" : "BGRG")
                        .arg(bits).arg(packed ? "packed" : "word"))) << bits << redFirst << packed;
                }
    }

    void biColorReceivedSamplesKeepMeasurementAndPresentation()
    {
        QFETCH(int, bits);
        QFETCH(bool, redFirst);
        QFETCH(bool, packed);
        using Format = GraphicsPixelFormat;
        constexpr int width = 4, height = 2;
        const int stored = packed ? bits : 16;
        const int active = width * 2 * stored / 8, stride = active + 2;
        const Format format = bits == 8 ? (redFirst ? Format::BiColorRGBG8 : Format::BiColorBGRG8)
            : bits == 10 ? (packed ? (redFirst ? Format::BiColorRGBG10p : Format::BiColorBGRG10p)
                                    : (redFirst ? Format::BiColorRGBG10 : Format::BiColorBGRG10))
                         : (packed ? (redFirst ? Format::BiColorRGBG12p : Format::BiColorBGRG12p)
                                    : (redFirst ? Format::BiColorRGBG12 : Format::BiColorBGRG12));
        const std::array<unsigned, width> alternating{20, 40, 100, 120};
        const auto code = [&](int x, bool green) { return (green ? 10U : alternating[x]) << (bits - 8); };
        std::vector<std::uint8_t> full(stride * height, 0);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                for (int component = 0; component < 2; ++component)
                    for (int bit = 0; bit < bits; ++bit)
                        if (code(x, component == 1) & (1U << bit))
                        {
                            const int first = (2 * x + component) * stored + bit;
                            full[y * stride + first / 8] |= std::uint8_t(1U << (first % 8));
                        }
        auto received = full;
        // A valid device observation retains a complete first row and the
        // received samples of the second; its final green code did not arrive.
        received.resize(stride + active - 1);
        const auto complete = makeNativeImage(format, width, height, stride, full);
        const auto partial = makeNativeImage(format, width, height, stride, received);
        QVERIFY(complete.isValid() && partial.isValid());
        const GraphicsImageReader direct(complete), generic(partial);
        QVERIFY(direct.isValid() && generic.isValid());
        QCOMPARE(direct.info.family, GraphicsImagePixelFamily::BiColor);
        QCOMPARE(generic.info.family, GraphicsImagePixelFamily::Channels);
        const auto directPlan = ImageDisplayPlan::resolve(direct, {});
        const auto genericPlan = ImageDisplayPlan::resolve(generic, {});
        QImage directBuffer, genericBuffer;
        const auto directRaster = NativeImageConversion::convertGraphicsImageToQImage(direct, directBuffer, {}, 1);
        const GraphicsImageReader displayed(NativeImageConversion::displayableImage(partial));
        const auto genericRaster = NativeImageConversion::convertGraphicsImageToQImage(displayed, genericBuffer, {}, 1);
        QCOMPARE(directRaster.pixelColor(1, 0), redFirst ? QColor(60, 10, 40) : QColor(40, 10, 60));
        QCOMPARE(genericRaster.size(), directRaster.size());
        for (int x = 0; x < width; ++x)
            QCOMPARE(genericRaster.pixelColor(x, 0), directRaster.pixelColor(x, 0));
        for (int x = 0; x < width; ++x)
        {
            const QPoint pixel(x, 0);
            QCOMPARE(ImageHoverSampler::nativeHoverText(generic, genericPlan, pixel),
                     ImageHoverSampler::nativeHoverText(direct, directPlan, pixel));
            QCOMPARE(ImageHoverSampler::nativePixelValueText(generic, genericPlan, pixel),
                     ImageHoverSampler::nativePixelValueText(direct, directPlan, pixel));
        }
        QCOMPARE(ImageHoverSampler::nativeHoverText(generic, genericPlan, QPoint(3, 1)),
            QStringLiteral("X3 Y1 | Raw G -- %1 %2").arg(redFirst ? QStringLiteral("B") : QStringLiteral("R"))
                .arg(code(3, false)));
        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, width, height));
        request.mode = AnalysisMode::Measure;
        const auto completeMeasure = AnalysisCalculator::fromGraphicsImage(complete, request);
        const auto partialMeasure = AnalysisCalculator::fromGraphicsImage(partial, request);
        QCOMPARE(completeMeasure.statistics.size(), 2);
        QCOMPARE(partialMeasure.statistics.size(), 2);
        for (int channel = 0; channel < 2; ++channel)
        {
            QCOMPARE(partialMeasure.statistics[channel].field.id, completeMeasure.statistics[channel].field.id);
            QCOMPARE(completeMeasure.statistics[channel].count, std::uint64_t(8));
        }
        QCOMPARE(partialMeasure.statistics[0].count, std::uint64_t(7));
        QCOMPARE(partialMeasure.statistics[1].count, std::uint64_t(8));
        request.mode = AnalysisMode::Histogram;
        const auto completeHistogram = AnalysisCalculator::fromGraphicsImage(complete, request);
        const auto partialHistogram = AnalysisCalculator::fromGraphicsImage(partial, request);
        QCOMPARE(completeHistogram.series.size(), 2);
        QCOMPARE(partialHistogram.series.size(), 2);
        for (int channel = 0; channel < 2; ++channel)
        {
            QCOMPARE(partialHistogram.series[channel].field.id, completeHistogram.series[channel].field.id);
            auto expectedCounts = completeHistogram.series[channel].binCounts;
            if (channel == 0) --expectedCounts[code(3, true)];
            QCOMPARE(partialHistogram.series[channel].binCounts, expectedCounts);
        }
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 3, 0);
        const auto completeProfile = AnalysisCalculator::fromGraphicsImage(complete, request);
        const auto partialProfile = AnalysisCalculator::fromGraphicsImage(partial, request);
        QCOMPARE(partialProfile.series.size(), 2);
        for (int channel = 0; channel < 2; ++channel)
            QCOMPARE(partialProfile.series[channel].y, completeProfile.series[channel].y);
        const auto& retained = partial.frame().sourceComponents().front().payload.partBytes.front();
        QCOMPARE(retained.size(), received.size());
        QVERIFY(std::equal(received.cbegin(), received.cend(), retained.begin()));
    }

    void lineHistogramAndStatisticsUseSampledLineValues()
    {
        QImage image(QSize(5, 1), QImage::Format_Grayscale8);
        for (int x = 0; x < image.width(); ++x)
        {
            image.setPixelColor(x, 0, QColor(x + 1, x + 1, x + 1));
        }

        AnalysisRequest request;
        request.region.id = 13;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(1, 0, 3, 0);
        request.mode = AnalysisMode::Histogram;
        request.bins = 8;
        const AnalysisDataset histogram = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(histogram.statistics.size(), 1);
        QCOMPARE(histogram.statistics.front().count, std::uint64_t(3));
        double histogramCount = 0.0;
        for (const double count : histogram.series.front().y)
        {
            histogramCount += count;
        }
        QCOMPARE(histogramCount, 3.0);

        request.mode = AnalysisMode::Measure;
        const AnalysisDataset statistics = AnalysisCalculator::fromImage(image, request);
        QCOMPARE(statistics.statistics.size(), 1);
        QCOMPARE(statistics.statistics.front().count, std::uint64_t(3));
        QCOMPARE(statistics.statistics.front().minimum, 2.0);
        QCOMPARE(statistics.statistics.front().maximum, 4.0);
        QCOMPARE(statistics.statistics.front().mean, 3.0);
    }

    void rangeLineHistogramPreservesCalibratedValuesAndInvalidSamples()
    {
        RangeSamples frame = makeBentRangeLineFrame();
        frame.rangeField = {"measured-height", "Measured height", "um", MeasurementValueDomain::Native,
                            MeasurementSampleKind::GridSample, 12};
        QVERIFY(publishedRange(frame).isValid());

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        request.region.id = 18;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 4, 2);
        request.histogramBinMode = HistogramBinMode::Width;
        request.histogramBinWidth = 500.0;
        request.histogramBinUnit = GraphicsLengthUnit::Micrometer;
        const auto display = GraphicsLengthDisplayUnit::Millimeter;

        // Of the five line positions, one has finite masked depth, one has
        // unmasked NaN, and the remaining calibrated values are 1, 2, 4 mm.
        const auto depth = AnalysisCalculator::fromRangeFrame(publishedRange(frame), RangeFrameChannel::Range, request, display);
        QCOMPARE(depth.series.size(), 1);
        QCOMPARE(depth.statistics.size(), 1);
        const auto& series = depth.series.front();
        const auto& statistics = depth.statistics.front();
        QCOMPARE(series.binEdges, QVector<double>({1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0}));
        QCOMPARE(series.x, QVector<double>({1.25, 1.75, 2.25, 2.75, 3.25, 3.75}));
        QCOMPARE(series.binCounts, QVector<std::uint64_t>({1, 0, 1, 0, 0, 1}));
        QCOMPARE(series.y, QVector<double>({1.0, 0.0, 1.0, 0.0, 0.0, 1.0}));
        QVERIFY(series.hasExactBins && series.hasObservedDomain);
        QVERIFY(!series.hasIntegralSourceValues && !series.hasDiscreteUnitBins);
        QVERIFY(depth.hasXRange);
        QCOMPARE(depth.minX, 1.0);
        QCOMPARE(depth.maxX, 4.0);
        QCOMPARE(statistics.total, std::uint64_t{5});
        QCOMPARE(statistics.count, std::uint64_t{3});
        QCOMPARE(statistics.minimum, 1.0);
        QCOMPARE(statistics.maximum, 4.0);
        QCOMPARE(statistics.mean, 7.0 / 3.0);
        QCOMPARE(statistics.stddev, std::sqrt(14.0) / 3.0);

        QCOMPARE(depth.xLabel, QStringLiteral("Measured height"));
        QCOMPARE(depth.yLabel, QStringLiteral("Sample count"));
        QCOMPARE(statistics.name, depth.xLabel);
        const MeasurementFieldDescriptor expected{"measured-height", "Measured height", "mm",
            MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 12};
        for (const auto* field : {&depth.xField, &series.field, &statistics.field})
        {
            QVERIFY(sameMeasurementNumericIdentity(*field, expected));
            QCOMPARE(field->bitsPerSample, expected.bitsPerSample);
        }
        QCOMPARE(depth.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(depth.statisticsUnit, depth.xUnit);
        QVERIFY(!depth.yUnit && !depth.lineCoordinateUnit && !depth.lineStartCoordinate && !depth.lineEndCoordinate);
        QCOMPARE(depth.region.line, request.region.line); // Histogram bins are depths, not distances along the line.

        // An absent auxiliary plane still offers five locations, but no finite values or plotted bins.
        const auto absent = AnalysisCalculator::fromRangeFrame(publishedRange(frame), RangeFrameChannel::Confidence, request, display);
        QVERIFY(absent.series.isEmpty() && !absent.hasXRange);
        QCOMPARE(absent.statistics.size(), 1);
        QCOMPARE(absent.statistics.front().total, std::uint64_t{5});
        QCOMPARE(absent.statistics.front().count, std::uint64_t{0});
        QVERIFY(!absent.xUnit && !absent.statisticsUnit);
    }

    void heightsWithoutUnitKeepTheDomainOfTheProducer()
    {
        RangeSamples frame = makePhysicalRangeFrame();
        frame.lengthUnit = GraphicsLengthUnit::Unspecified;
        AnalysisRequest request;
        request.mode = AnalysisMode::Measure;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        const auto domain = [&]
        {
            const auto depth = AnalysisCalculator::fromRangeFrame(
                publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Automatic);
            return depth.statistics.empty() ? MeasurementValueDomain::Displayed : depth.statistics.front().field.domain;
        };
        // Nobody described these heights, so they are not called calibrated.
        QCOMPARE(domain(), MeasurementValueDomain::Native);
        frame.rangeField.domain = MeasurementValueDomain::Calibrated;
        QCOMPARE(domain(), MeasurementValueDomain::Calibrated);
    }

    void physicalUnitsApplyToAllRangeProfiles()
    {
        const RangeSamples frame = makePhysicalRangeFrame();

        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        request.region.line = QLine(0, 0, 1, 0);

        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        const AnalysisDataset line = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(line.xLabel, QStringLiteral("Distance from start"));
        QCOMPARE(line.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.statisticsUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(line.lineCoordinateUnit,
                 std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QVERIFY(line.lineStartCoordinate.has_value());
        QVERIFY(line.lineEndCoordinate.has_value());
        QCOMPARE(*line.lineStartCoordinate, QPointF(100.0, 50.0));
        QCOMPARE(*line.lineEndCoordinate, QPointF(102.0, 50.0));
        QVERIFY(std::abs(line.series.front().x.front() - 0.0) < 0.000001);
        QVERIFY(std::abs(line.series.front().x.back() - 2.0) < 0.000001);

        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        const AnalysisDataset projection = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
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
        QCOMPARE(projectionX->x, QVector<double>({1.0, 3.0}));
        QCOMPARE(projectionY->x, QVector<double>({1.5, 4.5}));

        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        const AnalysisDataset intensityLine = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Intensity,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(intensityLine.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QVERIFY(!intensityLine.yUnit.has_value());
        QVERIFY(!intensityLine.statisticsUnit.has_value());
        QCOMPARE(intensityLine.series.front().x, QVector<double>({0.0, 2.0}));
    }

    void uncalibratedRangeProfilesUsePixelAxes()
    {
        const RangeSamples frame = makePixelGridRangeFrame();

        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        request.region.line = QLine(0, 0, 1, 0);
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        const AnalysisDataset line = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QCOMPARE(line.xLabel, QStringLiteral("Distance from start"));
        QVERIFY(!line.xUnit.has_value());
        QVERIFY(!line.lineCoordinateUnit.has_value());
        QVERIFY(!line.lineStartCoordinate.has_value());
        QVERIFY(!line.lineEndCoordinate.has_value());
        QCOMPARE(line.series.front().x, QVector<double>({0.0, 1.0}));

        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        const AnalysisDataset projection = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Micrometer);
        QVERIFY(!projection.xUnit.has_value());
        QCOMPARE(projection.series.size(), 2);
        QCOMPARE(projection.series.front().x, QVector<double>({0.5, 1.5}));
        QCOMPARE(projection.series.back().x, QVector<double>({0.5, 1.5}));
    }

    void rangeLineProfileKeepsBentDistancesAndInvalidPositions()
    {
        const RangeSamples frame = makeBentRangeLineFrame();
        QVERIFY(publishedRange(frame).isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.sourceId = QStringLiteral("range-page");
        request.region.id = 27U;
        request.region.line = QLine(0, 0, 4, 2);
        const auto measure = [&](RangeFrameChannel channel)
        {
            return AnalysisCalculator::fromRangeFrame(publishedRange(frame), channel, request, GraphicsLengthDisplayUnit::Millimeter);
        };
        const AnalysisDataset depth = measure(RangeFrameChannel::Range);
        const auto mm = std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter);
        QCOMPARE(depth.region.id, std::uint64_t(27));
        QCOMPARE(depth.region.sourceId, QStringLiteral("range-page"));
        QCOMPARE(depth.region.line, request.region.line);
        QCOMPARE(depth.xUnit, mm);
        QCOMPARE(depth.yUnit, mm);
        QCOMPARE(depth.statisticsUnit, mm);
        QCOMPARE(depth.lineCoordinateUnit, mm);
        QVERIFY(depth.lineStartCoordinate.has_value());
        QVERIFY(depth.lineEndCoordinate.has_value());
        QCOMPARE(*depth.lineStartCoordinate, QPointF(0.0, 0.0));
        QCOMPARE(*depth.lineEndCoordinate, QPointF(0.0, 0.0));
        QCOMPARE(depth.xField.id, std::string("range.path-distance"));
        QCOMPARE(depth.xField.domain, MeasurementValueDomain::Calibrated);
        QCOMPARE(depth.yField.id, std::string("range"));
        QCOMPARE(depth.series.size(), 1);
        QCOMPARE(depth.series.front().x, QVector<double>({0.0, 5.0, 5.0, 8.0, 12.0}));
        const auto& values = depth.series.front().y;
        QCOMPARE(values.size(), 5);
        QCOMPARE(values[0], 1.0);
        QVERIFY(std::isnan(values[1]));
        QCOMPARE(values[2], 2.0);
        QVERIFY(std::isnan(values[3]));
        QCOMPARE(values[4], 4.0);
        QCOMPARE(depth.statistics.size(), 1);
        QCOMPARE(depth.statistics.front().total, std::uint64_t(5));
        QCOMPARE(depth.statistics.front().count, std::uint64_t(3));

        // Intensity admits the two exact positions that have no valid depth.
        const AnalysisDataset auxiliary = measure(RangeFrameChannel::Intensity);
        QCOMPARE(auxiliary.xUnit, mm);
        QVERIFY(!auxiliary.yUnit.has_value() && !auxiliary.statisticsUnit.has_value());
        QCOMPARE(auxiliary.yField.id, std::string("intensity"));
        QCOMPARE(auxiliary.series.size(), 1);
        QCOMPARE(auxiliary.series.front().x, depth.series.front().x);
        const auto& intensity = auxiliary.series.front().y;
        QCOMPARE(intensity.size(), 5);
        QVERIFY(std::isnan(intensity[0]) && std::isnan(intensity[2]) && std::isnan(intensity[4]));
        QCOMPARE(intensity[1], 20.0);
        QCOMPARE(intensity[3], 80.0);
        QCOMPARE(auxiliary.statistics.size(), 1);
        QCOMPARE(auxiliary.statistics.front().total, std::uint64_t(5));
        QCOMPARE(auxiliary.statistics.front().count, std::uint64_t(2));

        request.region.line = QLine(4, 2, 0, 0);
        const AnalysisDataset reversed = measure(RangeFrameChannel::Range);
        QCOMPARE(reversed.region.line, request.region.line);
        QCOMPARE(reversed.series.size(), 1);
        QCOMPARE(reversed.series.front().x, QVector<double>({0.0, 4.0, 7.0, 7.0, 12.0}));
        const auto& reverseValues = reversed.series.front().y;
        QCOMPARE(reverseValues.size(), 5);
        QCOMPARE(reverseValues[0], 4.0);
        QVERIFY(std::isnan(reverseValues[1]));
        QCOMPARE(reverseValues[2], 2.0);
        QVERIFY(std::isnan(reverseValues[3]));
        QCOMPARE(reverseValues[4], 1.0);
    }

    void rangeLineProfileUsesOnlyPixelDistancesWhenOneXyIsMissing()
    {
        RangeSamples frame = makeBentRangeLineFrame();
        auto x = frame.xValues;
        x[6] = std::numeric_limits<float>::quiet_NaN();
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        frame.xValues = std::move(x);
        QVERIFY(publishedRange(frame).isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        request.region.line = QLine(0, 0, 4, 2);
        const AnalysisDataset fallback = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Millimeter);
        QVERIFY(!fallback.xUnit && !fallback.lineCoordinateUnit && !fallback.lineStartCoordinate && !fallback.lineEndCoordinate);
        QCOMPARE(fallback.yUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Millimeter));
        QCOMPARE(fallback.xField.id, std::string("range.path-distance"));
        QCOMPARE(fallback.xField.domain, MeasurementValueDomain::Derived);
        QCOMPARE(fallback.xField.unitSymbol, std::string("px"));
        QCOMPARE(fallback.series.size(), 1);
        const double diagonal = std::sqrt(2.0);
        const QVector<double> expected{0.0, diagonal, diagonal + 1.0, 2.0 * diagonal + 1.0, 2.0 * diagonal + 2.0};
        const auto& series = fallback.series.front();
        QCOMPARE(series.x.size(), expected.size());
        for (qsizetype index = 0; index < expected.size(); ++index)
            QVERIFY(std::abs(series.x[index] - expected[index]) < 1e-12);
        QCOMPARE(series.y.size(), 5);
        QCOMPARE(series.y[0], 1.0);
        QVERIFY(std::isnan(series.y[1]) && std::isnan(series.y[3]));
        QCOMPARE(series.y[2], 2.0);
        QCOMPARE(series.y[4], 4.0);
    }

    void explicitXyRangeProfilesUsePhysicalAxes()
    {
        RangeSamples frame = makePhysicalRangeFrame();
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        frame.xValues = {100.0F, 102.0F, 100.0F, 102.0F};
        frame.yValues = {50.0F, 50.0F, 53.0F, 53.0F};
        // A stored pitch must not reach any result in this mode.
        frame.xScale = 0.0;
        frame.yScale = -1.0e6;
        frame.xOffset = 1.0e9;
        frame.yOffset = -1.0e9;

        AnalysisRequest request;
        setRectangle(request.region, QRect(0, 0, 2, 2));
        request.region.line = QLine(0, 0, 1, 0);
        request.mode = AnalysisMode::LineProfile;
        request.region.shape = AnalysisRegionShape::Line;
        const AnalysisDataset line = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(line.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(*line.lineStartCoordinate, QPointF(100.0, 50.0));
        QCOMPARE(*line.lineEndCoordinate, QPointF(102.0, 50.0));
        QVERIFY(std::abs(line.series.front().x.back() - 2.0) < 0.000001);

        request.mode = AnalysisMode::ProjectionProfile;
        request.region.shape = AnalysisRegionShape::Rectangle;
        const AnalysisDataset projection = AnalysisCalculator::fromRangeFrame(
            publishedRange(frame),
            RangeFrameChannel::Range,
            request,
            GraphicsLengthDisplayUnit::Automatic);
        QCOMPARE(projection.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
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
        QCOMPARE(projectionX->x, QVector<double>({1.0, 3.0}));
        QCOMPARE(projectionY->x, QVector<double>({1.5, 4.5}));
    }

    void irregularRangeProjectionRetainsMaskedCoordinateSupport()
    {
        RangeSamples frame;
        frame.width = frame.height = 3;
        frame.lengthUnit = GraphicsLengthUnit::Micrometer;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        frame.xValues = {0, 2, 8, 0, 2, 8, 0, 2, 11};
        frame.yValues = {0, 0, 0, 3, 3, 3, 9, 9, 12};
        frame.zValues = {1, 2, 3, 4, 5, 6, 7, 8, 9};
        frame.validMask = {1U, 0U, 1U, 1U, 0U, 1U, 1U, 0U, 0U};
        QVERIFY(publishedRange(frame).isValid());
        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        setRectangle(request.region, QRect(0, 0, 3, 3));
        const auto project = [&]
        {
            return AnalysisCalculator::fromRangeFrame(
                publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Micrometer);
        };

        const auto physical = project();
        const auto micrometers = std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer);
        QCOMPARE(physical.xUnit, micrometers);
        QCOMPARE(physical.yUnit, micrometers);
        QVERIFY(physical.hasExactSourceSampleCounts);
        QCOMPARE(physical.sourceSampleTotal, std::uint64_t(9));
        QCOMPARE(physical.sourceSampleValid, std::uint64_t(5));
        QCOMPARE(physical.series.size(), 2);
        const auto& x = physical.series.front();
        const auto& y = physical.series.back();
        QCOMPARE(x.role, AnalysisSeriesRole::ProjectionX);
        QCOMPARE(y.role, AnalysisSeriesRole::ProjectionY);
        // The last masked sample contributes (11, 12) to the physical axes,
        // so the unshifted bin coordinates are [0,2,9] and [0,3,10].
        QCOMPARE(x.x, QVector<double>({1.0, 3.0, 10.0}));
        QCOMPARE(y.x, QVector<double>({1.5, 4.5, 11.5}));
        QCOMPARE(x.sampleCounts, QVector<std::uint64_t>({3, 0, 2}));
        QCOMPARE(y.sampleCounts, QVector<std::uint64_t>({2, 2, 1}));
        QCOMPARE(x.totalSampleCounts, QVector<std::uint64_t>({3, 3, 3}));
        QCOMPARE(y.totalSampleCounts, QVector<std::uint64_t>({3, 3, 3}));
        QCOMPARE(x.y.size(), 3);
        QCOMPARE(x.y[0], 4.0);
        QVERIFY(std::isnan(x.y[1]));
        QCOMPARE(x.y[2], 4.5);
        QCOMPARE(y.y, QVector<double>({2.0, 5.0, 7.0}));

        // Even a depth-masked sample with missing XY invalidates both axes;
        // support, measurement means and measurement unit must be unchanged.
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        frame.xValues = {0, 2, 8, 0, 2, 8, 0, 2, nan};
        const auto pixels = project();
        QVERIFY(!pixels.xUnit.has_value());
        QCOMPARE(pixels.yUnit, micrometers);
        QVERIFY(pixels.hasExactSourceSampleCounts);
        QCOMPARE(pixels.sourceSampleTotal, physical.sourceSampleTotal);
        QCOMPARE(pixels.sourceSampleValid, physical.sourceSampleValid);
        QCOMPARE(pixels.series.size(), 2);
        QCOMPARE(pixels.series.front().x, QVector<double>({0.5, 1.5, 2.5}));
        QCOMPARE(pixels.series.back().x, pixels.series.front().x);
        QCOMPARE(pixels.series.front().sampleCounts, x.sampleCounts);
        QCOMPARE(pixels.series.back().sampleCounts, y.sampleCounts);
        QCOMPARE(pixels.series.front().totalSampleCounts, x.totalSampleCounts);
        QCOMPARE(pixels.series.back().totalSampleCounts, y.totalSampleCounts);
        const auto& pixelMeans = pixels.series.front().y;
        QCOMPARE(pixelMeans.size(), 3);
        QCOMPARE(pixelMeans[0], x.y[0]);
        QVERIFY(std::isnan(pixelMeans[1]));
        QCOMPARE(pixelMeans[2], x.y[2]);
        QCOMPARE(pixels.series.back().y, y.y);
    }

    void rotatedRangeProjectionSeparatesAxisAndMeasurementSupport()
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        RangeSamples frame;
        frame.width = frame.height = 3;
        frame.lengthUnit = GraphicsLengthUnit::Micrometer;
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        // A column advances (3, 4), a row (-8, 6). At 90 degrees local X follows
        // rows (pitch 10) and local Y follows columns in reverse (pitch 5).
        frame.xValues = {100, 103, 106, 92, 95, 98, 84, 87, 90};
        frame.yValues = {50, 54, 58, 56, 60, 64, 62, 66, 70};
        frame.zValues = {nan, 2, 3, 4, 5, 6, 7, 8, 9};

        AnalysisRequest request;
        request.mode = AnalysisMode::ProjectionProfile;
        setRectangle(request.region, QRect(0, 0, 3, 3), 90.0);
        const auto project = [&]
        {
            return AnalysisCalculator::fromRangeFrame(
                publishedRange(frame), RangeFrameChannel::Range, request, GraphicsLengthDisplayUnit::Automatic);
        };

        const auto physical = project();
        QCOMPARE(physical.xUnit, std::optional<GraphicsLengthUnit>(GraphicsLengthUnit::Micrometer));
        QCOMPARE(physical.series.size(), 2);
        QCOMPARE(physical.series.front().x, QVector<double>({5.0, 15.0, 25.0}));
        QCOMPARE(physical.series.back().x, QVector<double>({2.5, 7.5, 12.5}));
        QCOMPARE(physical.series.front().y, QVector<double>({2.5, 5.0, 8.0}));
        QCOMPARE(physical.series.back().y, QVector<double>({6.0, 5.0, 5.5}));
        QCOMPARE(physical.sourceSampleValid, std::uint64_t{8});
        QCOMPARE(physical.sourceSampleTotal, std::uint64_t{9});

        // A missing coordinate invalidates both axes, but not the valid Z at that pixel.
        frame.xValues = {100, 103, 106, 92, 95, 98, 84, 87, nan};
        const auto pixels = project();
        QVERIFY(!pixels.xUnit.has_value());
        QCOMPARE(pixels.series.size(), 2);
        QCOMPARE(pixels.series.front().x, QVector<double>({0.5, 1.5, 2.5}));
        QCOMPARE(pixels.series.back().x, pixels.series.front().x);
        QCOMPARE(pixels.series.front().y, physical.series.front().y);
        QCOMPARE(pixels.series.back().y, physical.series.back().y);

        setRectangle(request.region, QRect(8, 8, 3, 3), 90.0);
        QVERIFY(project().series.isEmpty());
    }

    void pixelGridHasNoDistancesAndKeepsPhysicalZ()
    {
        RangeSamples frame = makePixelGridRangeFrame();
        const auto handle = publishedRange(frame);
        QVERIFY(handle.isValid());
        QVERIFY(frame.usesPixelGridXY());
        QVERIFY(!frame.hasUniformPhysicalXY());
        QVERIFY(!frame.hasPhysicalXY());
        QVERIFY(handle->canDeriveSurface());
        QVERIFY(!handle->canDerivePointCloud());
        const GraphicsRangeReader reader(handle);
        QVERIFY(!reader.hasPhysicalXY());
        QCOMPARE(reader.position(1, 0).x, 1.0);
        QCOMPARE(reader.position(0, 1).y, 1.0);
        QCOMPARE(*reader.value(RangeFrameChannel::Range, 0, 0, GraphicsLengthUnit::Millimeter), 1.0);

        // A pitch without its mode is a mistake of the producer, and still reaches no result.
        frame.xScale = 2.0;
        frame.yScale = 3.0;
        QVERIFY(!publishedRange(frame));
        QVERIFY(!frame.hasPhysicalXY());
        QVERIFY(!frame.canDerivePointCloud());
        QVERIFY(!frame.canDeriveSurface());

        RangeSamples physical = makePhysicalRangeFrame();
        const auto physicalHandle = publishedRange(physical);
        QVERIFY(physicalHandle.isValid());
        QVERIFY(physical.hasPhysicalXY());
        QVERIFY(physical.hasUniformPhysicalXY());
        QVERIFY(!physical.usesPixelGridXY());
        QVERIFY(physicalHandle->canDerivePointCloud());
        QVERIFY(physicalHandle->canDeriveSurface());
        const GraphicsRangeReader physicalReader(physicalHandle);
        QCOMPARE(physicalReader.physicalXY(1, 1, GraphicsLengthUnit::Millimeter).x, 0.102);
        QCOMPARE(physicalReader.physicalXY(1, 1, GraphicsLengthUnit::Millimeter).y, 0.053);
        QCOMPARE(physicalReader.position(1, 1).x, 0.102);
    }

    void pointScalarFieldNamesUseTheRangeRule()
    {
        CloudSamples duplicate;
        duplicate.xyz = {0, 0, 0, 1, 0, 0};
        duplicate.scalarFields = {{"Width", {1, 2}, {}}, {"Width", {3, 4}, {}}};
        GraphicsFrameAssembler cloudBuilder;
        duplicate.addTo(cloudBuilder, "cloud");
        const auto cloud = std::move(cloudBuilder).publish();
        QVERIFY(!cloud);
        QVERIFY(cloud.reason().find("cloud") != std::string::npos);
        QVERIFY(cloud.reason().find("two scalar fields have the same name") != std::string::npos);

        CloudSamples unnamed;
        unnamed.xyz = {0, 0, 0, 1, 0, 0};
        unnamed.scalarFields = {{"", {1, 2}, {}}};
        GraphicsFrameAssembler unnamedBuilder;
        unnamed.addTo(unnamedBuilder, "cloud");
        const auto unnamedFrame = std::move(unnamedBuilder).publish();
        QVERIFY(!unnamedFrame);
        QVERIFY(unnamedFrame.reason().find("cloud") != std::string::npos);
        QVERIFY(unnamedFrame.reason().find("a scalar field needs a name") != std::string::npos);

        SurfaceSamples duplicateSurface;
        duplicateSurface.xyz = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        duplicateSurface.triangles = {0, 1, 2};
        duplicateSurface.scalarFields = {{"Echo", {1, 2, 3}, {}}, {"Echo", {4, 5, 6}, {}}};
        GraphicsFrameAssembler surfaceBuilder;
        duplicateSurface.addTo(surfaceBuilder, "mesh");
        const auto surface = std::move(surfaceBuilder).publish();
        QVERIFY(!surface);
        QVERIFY(surface.reason().find("mesh") != std::string::npos);
        QVERIFY(surface.reason().find("two scalar fields have the same name") != std::string::npos);

        CloudSamples named;
        named.xyz = {0, 0, 0, 1, 0, 0};
        named.scalarFields = {{"Height", {1, 2}, {}}, {"Intensity", {3, 4}, {}},
                              {"Confidence", {5, 6}, {}}};
        GraphicsFrameAssembler namedBuilder;
        named.addTo(namedBuilder, "named");
        const auto allowed = std::move(namedBuilder).publish();
        QVERIFY(allowed && allowed.value().isValid());
    }

    void micrometerUsesSiSymbol()
    {
        QCOMPARE(QString::fromUtf8(graphicsLengthUnitSymbol(GraphicsLengthUnit::Micrometer)),
                 QStringLiteral("µm"));
    }
};

QTEST_APPLESS_MAIN(GraphicsRenderOptionsTests)

#include "GraphicsRenderOptionsTests.moc"
