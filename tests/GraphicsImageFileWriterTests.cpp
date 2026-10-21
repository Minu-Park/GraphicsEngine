#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsInputFileLoader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace
{
QImage makeRgbImage()
{
    QImage image(7, 5, QImage::Format_RGB888);
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            image.setPixelColor(
                x,
                y,
                QColor((x * 31 + y * 7) & 0xff,
                       (x * 11 + y * 19) & 0xff,
                       (x * 23 + y * 13) & 0xff));
        }
    }
    return image;
}

QImage makeGray16Image()
{
    QImage image(4, 3, QImage::Format_Grayscale16);
    const quint16 values[] = {
        0U, 1U, 1023U, 65535U,
        4095U, 16384U, 32768U, 49152U,
        7U, 255U, 50000U, 60000U};
    for (int y = 0; y < image.height(); ++y)
    {
        auto* row = reinterpret_cast<quint16*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
        {
            row[x] = values[y * image.width() + x];
        }
    }
    return image;
}

void compareGray16Images(const QImage& expected, const QImage& actual)
{
    QCOMPARE(actual.size(), expected.size());
    for (int y = 0; y < expected.height(); ++y)
    {
        const auto* expectedRow = reinterpret_cast<const quint16*>(expected.constScanLine(y));
        const auto* actualRow = reinterpret_cast<const quint16*>(actual.constScanLine(y));
        for (int x = 0; x < expected.width(); ++x)
        {
            QCOMPARE(actualRow[x], expectedRow[x]);
        }
    }
}
}

class GraphicsImageFileWriterTests final : public QObject
{
    Q_OBJECT

private slots:
    void savesCommonFormats()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QImage image = makeRgbImage();

        for (const QString& extension : {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("bmp")})
        {
            if (!GraphicsImageFileWriter::isSupportedExtension(extension))
            {
                QSKIP(qPrintable(QStringLiteral("The runtime has no %1 writer.").arg(extension)));
            }

            const QString path = directory.filePath(QStringLiteral("sample.%1").arg(extension));
            const GraphicsImageFileWriter::SaveResult result =
                GraphicsImageFileWriter::saveImage(image, path);
            QVERIFY2(result.success, qPrintable(result.error));
            QVERIFY(QFileInfo::exists(result.filePath));
            QVERIFY(QFileInfo(result.filePath).size() > 0);

            const QImage loaded = GraphicsInputFileLoader::loadImage(result.filePath);
            QVERIFY(!loaded.isNull());
            QCOMPARE(loaded.size(), image.size());
        }
    }

    // W1.1: .pnm maps to PGM or PPM from the image color model. Capability
    // must follow that concrete writer, not the union of both.
    void pnmCapabilityMatchesImageColorModel()
    {
        const QList<QByteArray> supported = QImageWriter::supportedImageFormats();
        const bool hasPgm = supported.contains(QByteArrayLiteral("pgm"));
        const bool hasPpm = supported.contains(QByteArrayLiteral("ppm"));

        QCOMPARE(GraphicsImageFileWriter::isSupportedExtension(
                     QStringLiteral("pnm"), makeGray16Image()), hasPgm);
        QCOMPARE(GraphicsImageFileWriter::isSupportedExtension(
                     QStringLiteral("pnm"), makeRgbImage()), hasPpm);
        // The Save dialog keeps offering PNM when either concrete writer exists.
        QCOMPARE(GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("pnm")),
                 hasPgm || hasPpm);

        if (hasPgm != hasPpm)
        {
            QTemporaryDir directory;
            QVERIFY(directory.isValid());
            // Color needs PPM; grayscale needs PGM. The missing half must fail
            // before staging a file.
            const QImage unsupported = hasPgm ? makeRgbImage() : makeGray16Image();
            const QString path = directory.filePath(QStringLiteral("unsupported.pnm"));
            const GraphicsImageFileWriter::SaveResult result =
                GraphicsImageFileWriter::saveImage(unsupported, path);
            QVERIFY(!result.success);
            QVERIFY(!QFileInfo::exists(path));
        }
    }

    void preservesGray16ForLosslessFormats()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QImage image = makeGray16Image();

        for (const QString& extension : {QStringLiteral("png"), QStringLiteral("tiff")})
        {
            if (!GraphicsImageFileWriter::isSupportedExtension(extension))
            {
                QSKIP(qPrintable(QStringLiteral("The runtime has no %1 writer.").arg(extension)));
            }

            const QString path = directory.filePath(QStringLiteral("gray.%1").arg(extension));
            const GraphicsImageFileWriter::SaveResult result =
                GraphicsImageFileWriter::saveImage(image, path);
            QVERIFY2(result.success, qPrintable(result.error));

            const QImage loaded = GraphicsInputFileLoader::loadImage(result.filePath);
            QVERIFY(!loaded.isNull());
            QCOMPARE(loaded.format(), QImage::Format_Grayscale16);
            compareGray16Images(image, loaded);
        }
    }

    void writesSixteenBitColorTiff()
    {
        if (!GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("tiff")))
        {
            QSKIP("The runtime has no TIFF writer.");
        }

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(2, 1, QImage::Format_RGBA64);
        image.setPixelColor(0, 0, QColor::fromRgba64(0x1234U, 0x5678U, 0x9ABCU, 0xDEF0U));
        image.setPixelColor(1, 0, QColor::fromRgba64(0xFFFFU, 0x1111U, 0x2222U, 0x3333U));

        const GraphicsImageFileWriter::SaveResult result =
            GraphicsImageFileWriter::saveImage(image, directory.filePath(QStringLiteral("color.tiff")));
        QVERIFY2(result.success, qPrintable(result.error));

        const QImage loaded = GraphicsInputFileLoader::loadImage(result.filePath);
        QVERIFY(!loaded.isNull());
        QCOMPARE(loaded.size(), image.size());
    }

    void defaultsMissingExtensionToPng()
    {
        if (!GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("png")))
        {
            QSKIP("The runtime has no PNG writer.");
        }

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString requestedPath = directory.filePath(QStringLiteral("without-extension"));
        const GraphicsImageFileWriter::SaveResult result =
            GraphicsImageFileWriter::saveImage(makeRgbImage(), requestedPath);

        QVERIFY2(result.success, qPrintable(result.error));
        QCOMPARE(result.filePath, requestedPath + QStringLiteral(".png"));
        QVERIFY(QFileInfo::exists(result.filePath));
    }

    void rejectsUnknownExtension()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("sample.unknown"));
        const GraphicsImageFileWriter::SaveResult result =
            GraphicsImageFileWriter::saveImage(makeRgbImage(), path);

        QVERIFY(!result.success);
        QVERIFY(result.error.contains(QStringLiteral("Unsupported image extension")));
        QVERIFY(!QFileInfo::exists(path));
    }

    // GE-44: saves are staged and committed, so replacing a file leaves no
    // temporary siblings and a save that cannot stage keeps the old file.
    void savesAtomicallyOverExistingFile()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (const QString& extension : {QStringLiteral("png"), QStringLiteral("tiff")})
        {
            if (!GraphicsImageFileWriter::isSupportedExtension(extension))
            {
                continue;
            }
            const QString path = directory.filePath(QStringLiteral("atomic.%1").arg(extension));
            QVERIFY(GraphicsImageFileWriter::saveImage(makeGray16Image(), path).success);
            const GraphicsImageFileWriter::SaveResult replaced =
                GraphicsImageFileWriter::saveImage(makeRgbImage(), path);
            QVERIFY2(replaced.success, qPrintable(replaced.error));
            QCOMPARE(GraphicsInputFileLoader::loadImage(path).size(), makeRgbImage().size());
        }
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(),
                 static_cast<qsizetype>(
                     (GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("png")) ? 1 : 0)
                     + (GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("tiff")) ? 1 : 0)));
    }

    void failedSavePreservesExistingFile()
    {
#ifdef Q_OS_WIN
        QSKIP("Directory write permissions are not enforced through QFile::setPermissions on Windows.");
#else
        if (!GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("png")))
        {
            QSKIP("The runtime has no PNG writer.");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("keep.png"));
        QVERIFY(GraphicsImageFileWriter::saveImage(makeGray16Image(), path).success);
        QFile original(path);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray before = original.readAll();
        original.close();

        // The file stays writable, but staging beside it is impossible. A
        // direct in-place writer would succeed and replace the content.
        if (::geteuid() == 0)
        {
            QSKIP("Root bypasses directory write permissions.");
        }
        const QFileDevice::Permissions directoryPermissions =
            QFile::permissions(directory.path());
        QVERIFY(QFile::setPermissions(
            directory.path(),
            QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const GraphicsImageFileWriter::SaveResult result =
            GraphicsImageFileWriter::saveImage(makeRgbImage(), path);
        QVERIFY(QFile::setPermissions(directory.path(), directoryPermissions));

        QVERIFY(!result.success);
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), before);
#endif
    }

    void exposesAvailableSaveFilters()
    {
        const QString filter = GraphicsImageFileWriter::saveFileFilter();
        QVERIFY(filter.contains(QStringLiteral("All Files (*)")));
        QVERIFY(filter.contains(QStringLiteral("PNG"))
                || !GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("png")));
        QVERIFY(filter.contains(QStringLiteral("JPEG"))
                || !GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("jpg")));
        QVERIFY(filter.contains(QStringLiteral("BMP"))
                || !GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("bmp")));
        QVERIFY(filter.contains(QStringLiteral("TIFF"))
                || !GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("tiff")));
    }
};

QTEST_GUILESS_MAIN(GraphicsImageFileWriterTests)

#include "GraphicsImageFileWriterTests.moc"
