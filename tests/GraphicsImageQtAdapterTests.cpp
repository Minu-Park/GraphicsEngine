#include "engine/GraphicsImageQtAdapter.h"

#include <QTest>

class GraphicsImageQtAdapterTests final : public QObject
{
    Q_OBJECT

private slots:
    void preservesMono16AndPadding()
    {
        QImage source(3, 2, QImage::Format_Grayscale16);
        source.fill(0x1234);
        const GraphicsImage image = graphicsImageFromQImage(source);
        QVERIFY(image.isValid());
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.bitsPerPixel, 16);
        QCOMPARE(image.stride, source.bytesPerLine());
        QCOMPARE(image.size, static_cast<std::size_t>(source.bytesPerLine() * source.height()));
    }

    void preservesRgbFormats()
    {
        QImage rgb(2, 1, QImage::Format_RGB888);
        QCOMPARE(graphicsImageFromQImage(rgb).pixelFormat, GraphicsImagePixelFormat::RGB24);
        QImage rgba(2, 1, QImage::Format_RGBA8888);
        QCOMPARE(graphicsImageFromQImage(rgba).pixelFormat, GraphicsImagePixelFormat::RGBA32);
    }
};

QTEST_MAIN(GraphicsImageQtAdapterTests)
#include "GraphicsImageQtAdapterTests.moc"
