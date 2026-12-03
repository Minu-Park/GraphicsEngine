#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImage.h"

#include <QtTest/QtTest>

namespace
{
GraphicsImage makeImage(
    const GraphicsImagePixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t size)
{
    GraphicsImage image;
    if (size > 0U)
    {
        GraphicsFrameBuilder builder;
        auto region = builder.reserve<std::uint8_t>(size);
        if (region)
        {
            image.pixels = builder.seal(std::move(region).value());
        }
    }
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = format;
    return image;
}
}

class GraphicsImageValidationTests final : public QObject
{
    Q_OBJECT

private slots:
    void acceptsPaddedMono8()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Mono8,
            3,
            2,
            4,
            8);
        QVERIFY(image.isValid());
    }

    void rejectsUndersizedStorage()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Mono8,
            4,
            2,
            4,
            7);
        QVERIFY(!image.isValid());
    }

    void rejectsShortFormatRow()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::RGB24,
            4,
            1,
            11,
            11);
        QVERIFY(!image.isValid());
    }

    void rejectsOddYcbcrWidth()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::YCbCr422_8,
            3,
            1,
            6,
            6);
        QVERIFY(!image.isValid());
    }

    void rejectsShortPackedRow()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Mono10Packed,
            5,
            1,
            6,
            6);
        QVERIFY(!image.isValid());
    }

    void acceptsWordAlignedPackedRow()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Mono10Packed,
            5,
            1,
            10,
            10);
        QVERIFY(image.isValid());
    }

    void acceptsJpegPayloadWithoutRows()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Jpeg,
            640,
            480,
            1024,
            128);
        QVERIFY(image.isValid());
    }

    void rejectsUnknownFormat()
    {
        const GraphicsImage image = makeImage(
            GraphicsImagePixelFormat::Unknown,
            1,
            1,
            1,
            1);
        QVERIFY(!image.isValid());
    }

    // GE-48: one format table serves validation, decoding, tiling, hover, and
    // analysis. Pin its layout for every format.
    void formatTableDescribesEveryFormat()
    {
        using Family = GraphicsImagePixelFamily;
        QSet<QString> names;
        for (int value = 0; value <= static_cast<int>(GraphicsImagePixelFormat::Mono32Float); ++value)
        {
            const auto format = static_cast<GraphicsImagePixelFormat>(value);
            const GraphicsImagePixelFormatInfo& info = graphicsImagePixelFormatInfo(format);
            QCOMPARE(static_cast<int>(info.format), value);
            QVERIFY2(!names.contains(QString::fromLatin1(info.name)), info.name);
            names.insert(QString::fromLatin1(info.name));
            QCOMPARE(GraphicsImageValidation::packedBitsPerPixel(format), info.packedBitsPerPixel());

            const bool opaque = info.family == Family::Unknown
                || info.family == Family::Raw
                || info.family == Family::Jpeg;
            QCOMPARE(info.componentBits == 0U, opaque);
            QCOMPARE(info.cfa != GraphicsImageCfaPattern::None,
                     info.family == Family::Bayer || info.family == Family::BiColor);
            QVERIFY(!info.alpha || info.componentCount == 4U);
            QVERIFY(!info.cbFirst || info.family == Family::YCbCr422);
            QCOMPARE(GraphicsImageValidation::requiresEvenWidth(format),
                     info.family == Family::YCbCr422);
        }

        const auto packed = [](const GraphicsImagePixelFormat format)
        {
            return GraphicsImageValidation::packedBitsPerPixel(format);
        };
        QCOMPARE(packed(GraphicsImagePixelFormat::Binary), 1);
        QCOMPARE(packed(GraphicsImagePixelFormat::YCbCr422_8), 16);
        QCOMPARE(packed(GraphicsImagePixelFormat::RGB30), 30); // packed 10-bit RGB, not Qt's RGB30
        QCOMPARE(packed(GraphicsImagePixelFormat::RGBX12Packed), 48);
        QCOMPARE(packed(GraphicsImagePixelFormat::BayerBG14), 14);
        QCOMPARE(packed(GraphicsImagePixelFormat::Jpeg), 0);
        QCOMPARE(QString::fromLatin1(graphicsImagePixelFormatInfo(
                     GraphicsImagePixelFormat::YCbCr422_8_CbYCrY).name),
                 QStringLiteral("YCbCr 422 CbYCrY 8"));
        QVERIFY(graphicsImagePixelFormatInfo(GraphicsImagePixelFormat::YCbCr422_8_CbYCrY).cbFirst);
        QVERIFY(graphicsImagePixelFormatInfo(GraphicsImagePixelFormat::BGRA64).bgr);
        QVERIFY(!graphicsImagePixelFormatInfo(GraphicsImagePixelFormat::RGBX64).alpha);
        QCOMPARE(graphicsImagePixelFormatInfo(GraphicsImagePixelFormat::BiColorGBGR10).cfa,
                 GraphicsImageCfaPattern::GBGR);
        int direct = 0;
        for (const GraphicsImagePixelFormatInfo& info : GraphicsImagePixelFormatTable::kFormats)
        {
            direct += info.directQImageView ? 1 : 0;
        }
        QCOMPARE(direct, 5); // Mono8, Mono16, RGB24, BGR24, RGBA32
        // Out-of-range values describe Unknown instead of reading past the table.
        QCOMPARE(graphicsImagePixelFormatInfo(static_cast<GraphicsImagePixelFormat>(250)).format,
                 GraphicsImagePixelFormat::Unknown);
    }
};

QTEST_APPLESS_MAIN(GraphicsImageValidationTests)

#include "GraphicsImageValidationTests.moc"
