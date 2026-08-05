#include "engine/GraphicsImage.h"

#include <QtTest/QtTest>

#include <memory>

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
        image.storage = std::shared_ptr<const std::uint8_t>(
            new std::uint8_t[size],
            std::default_delete<std::uint8_t[]>());
    }
    image.size = size;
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
};

QTEST_APPLESS_MAIN(GraphicsImageValidationTests)

#include "GraphicsImageValidationTests.moc"
