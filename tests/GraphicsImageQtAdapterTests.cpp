#include "engine/GraphicsImageQtAdapter.h"

#include <QTest>
#include "engine/GraphicsImageScalar.h"
#include <QRgbaFloat>
#include <limits>

class GraphicsImageQtAdapterTests final : public QObject
{
    Q_OBJECT

private slots:
    void preservesScalarFloatQImageAndRejectsFloatColor()
    {
        QImage source(3,1,QImage::Format_RGBX32FPx4);
        auto* row=reinterpret_cast<QRgbaFloat32*>(source.scanLine(0));
        row[0]=QRgbaFloat32{-10,-10,-10,1}; row[1]=QRgbaFloat32{1e30F,1e30F,1e30F,1};
        const float nan=std::numeric_limits<float>::quiet_NaN(); row[2]=QRgbaFloat32{nan,nan,nan,1};
        const auto image=graphicsImageFromQImage(source); QVERIFY(image.isValid()); QCOMPARE(image.pixelFormat,GraphicsImagePixelFormat::Mono32Float);
        QCOMPARE(graphicsImageScalarAt(image,0,0),-10.0); QCOMPARE(graphicsImageScalarAt(image,1,0),static_cast<double>(1e30F));
        QVERIFY(std::isnan(graphicsImageScalarAt(image,2,0))); row[0]=QRgbaFloat32{1,2,3,1};
        QVERIFY(!graphicsImageFromQImage(source).isValid());
    }

    void preservesMono16AndPadding()
    {
        QImage source(3, 2, QImage::Format_Grayscale16);
        source.fill(0x1234);
        const GraphicsImage image = graphicsImageFromQImage(source);
        QVERIFY(image.isValid());
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.bitsPerPixel, 16);
        QCOMPARE(image.stride, source.bytesPerLine());
        QCOMPARE(image.pixels.size(), static_cast<std::size_t>(source.bytesPerLine() * source.height()));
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
