#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsSceneFileLoader.h"

#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <algorithm>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

class GraphicsSaveFormatPlanTests final : public QObject
{
    Q_OBJECT

private slots:
    void twoDDefaultsToPngAndKeepsGfdLater();
    void threeDDefaultsToGfdThenInterchange();
    void twoDWithoutImageFallsBackToGfd();
    void resolvesSelectedFilterExtension();
    void imageDestinationFollowsSelection_data();
    void imageDestinationFollowsSelection();
    void sceneWritersPreserveFrameScope_data();
    void sceneWritersPreserveFrameScope();
    void sceneWriterFailurePreservesExistingFile_data();
    void sceneWriterFailurePreservesExistingFile();
    void rejectsUnofferedFormatsWithoutReplacingFiles();
};

void GraphicsSaveFormatPlanTests::twoDDefaultsToPngAndKeepsGfdLater()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    offer.hasImage = true;
    offer.hasPly = true;
    offer.hasVtp = true;
    const QStringList imageFilters{QStringLiteral("PNG (lossless) (*.png)")};

    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Image2D, offer),
             QStringLiteral("png"));
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Range2D, offer),
             QStringLiteral("png"));

    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Image2D, offer, imageFilters);
    QCOMPARE(filters.constFirst(), QStringLiteral("PNG (lossless) (*.png)"));
    QVERIFY(filters.contains(QStringLiteral("GraphicsFrame (*.gfd)")));
    QCOMPARE(filters.indexOf(QStringLiteral("PNG (lossless) (*.png)")), 0);
    QCOMPARE(filters.indexOf(QStringLiteral("GraphicsFrame (*.gfd)")), 1);
    QCOMPARE(filters.indexOf(QStringLiteral("PLY (ASCII 3D) (*.ply)")), 2);
}

void GraphicsSaveFormatPlanTests::threeDDefaultsToGfdThenInterchange()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    offer.hasImage = true;
    offer.hasPly = true;
    offer.hasVtp = true;
    offer.hasVts = true;
    offer.hasVti = true;
    const QStringList imageFilters{QStringLiteral("PNG (lossless) (*.png)")};

    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Surface3D, offer),
             QStringLiteral("gfd"));
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::PointCloud3D, offer),
             QStringLiteral("gfd"));

    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Surface3D, offer, imageFilters);
    QCOMPARE(filters.constFirst(), QStringLiteral("GraphicsFrame (*.gfd)"));
    QCOMPARE(filters.indexOf(QStringLiteral("PLY (ASCII 3D) (*.ply)")), 1);
    QCOMPARE(filters.indexOf(QStringLiteral("VTP (VTK XML PolyData) (*.vtp)")), 2);
    QCOMPARE(filters.indexOf(QStringLiteral("VTS (VTK XML StructuredGrid) (*.vts)")), 3);
    QCOMPARE(filters.indexOf(QStringLiteral("VTI (VTK XML ImageData) (*.vti)")), 4);
    QCOMPARE(filters.indexOf(QStringLiteral("PNG (lossless) (*.png)")), 5);
}

void GraphicsSaveFormatPlanTests::twoDWithoutImageFallsBackToGfd()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Range2D, offer),
             QStringLiteral("gfd"));
    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Range2D, offer, {});
    QCOMPARE(filters.constFirst(), QStringLiteral("GraphicsFrame (*.gfd)"));
}

void GraphicsSaveFormatPlanTests::resolvesSelectedFilterExtension()
{
    QCOMPARE(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("GraphicsFrame (*.gfd)")),
             QStringLiteral("gfd"));
    QCOMPARE(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("JPEG (*.jpg *.jpeg)")),
             QStringLiteral("jpg"));
    QVERIFY(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("All Files (*)")).isEmpty());
}

void GraphicsSaveFormatPlanTests::imageDestinationFollowsSelection_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("filter");
    QTest::addColumn<QString>("expectedPath");
    QTest::addColumn<QByteArray>("expectedFormat");
    QTest::newRow("default") << QStringLiteral("default") << QStringLiteral("All Files (*)")
        << QStringLiteral("default.png") << QByteArray("png");
    QTest::newRow("selected-jpeg") << QStringLiteral("selected") << QStringLiteral("JPEG (*.jpg *.jpeg)")
        << QStringLiteral("selected.jpg") << QByteArray("jpeg");
    QTest::newRow("explicit-alias") << QStringLiteral("alias.JPEG") << QStringLiteral("PNG (lossless) (*.png)")
        << QStringLiteral("alias.JPEG") << QByteArray("jpeg");
    QTest::newRow("explicit-png") << QStringLiteral("explicit.PNG") << QStringLiteral("JPEG (*.jpg *.jpeg)")
        << QStringLiteral("explicit.PNG") << QByteArray("png");
}

void GraphicsSaveFormatPlanTests::imageDestinationFollowsSelection()
{
    QFETCH(QString, path);
    QFETCH(QString, filter);
    QFETCH(QString, expectedPath);
    QFETCH(QByteArray, expectedFormat);
    if (!GraphicsImageFileWriter::isSupportedExtension(expectedFormat)) QSKIP("Writer unavailable.");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasImage = true;
    const auto result = GraphicsSaveFormatPlan::save(
        GraphicsDisplayMode::Image2D, offer, {}, {}, image, directory.filePath(path), filter);
    QVERIFY2(result.success, qPrintable(result.error));
    QCOMPARE(result.filePath, directory.filePath(expectedPath));
    // Detect the actual encoded format, independently of the filename suffix.
    QFile file(result.filePath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QImageReader::imageFormat(&file), expectedFormat);
    QCOMPARE(QImage(result.filePath).size(), image.size());
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(), qsizetype(1));
}

void GraphicsSaveFormatPlanTests::sceneWritersPreserveFrameScope_data()
{
    QTest::addColumn<QString>("extension");
    for (const QString& extension : {"gfd", "ply", "vtp", "vts", "vti"})
        QTest::newRow(qPrintable(extension)) << extension;
}

void GraphicsSaveFormatPlanTests::sceneWritersPreserveFrameScope()
{
    QFETCH(QString, extension);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsFrame frame;
    RangeFrame range;
    range.width = range.height = 2;
    range.zValues = {1.F, 2.F, 3.F, 4.F};
    frame.ranges.push_back({{"first"}, range, {}});
    range.zValues = {10.F, 20.F, 30.F, 40.F};
    frame.ranges.push_back({{"selected"}, range, {}});
    GraphicsFrame selected;
    selected.ranges.push_back(frame.ranges.back());
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = offer.hasPly = offer.hasVtp = offer.hasVts = offer.hasVti = true;
    const auto filters = GraphicsSaveFormatPlan::filters(GraphicsDisplayMode::PointCloud3D, offer, {});
    const auto filter = std::find_if(filters.begin(), filters.end(), [&](const QString& item)
    { return GraphicsSaveFormatPlan::extensionForFilter(item) == extension; });
    QVERIFY(filter != filters.end());
    const auto result = GraphicsSaveFormatPlan::save(
        GraphicsDisplayMode::PointCloud3D, offer, frame, selected, {},
        directory.filePath(QStringLiteral("scene")), *filter);
    QVERIFY2(result.success, qPrintable(result.error));
    QCOMPARE(result.filePath, directory.filePath(QStringLiteral("scene.") + extension));
    const auto loaded = GraphicsSceneFileLoader::load(result.filePath);
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    if (extension == QStringLiteral("gfd"))
    {
        QCOMPARE(loaded.frame.ranges.size(), std::size_t(2));
        QCOMPARE(loaded.frame.ranges.front().payload.zValues.front(), 1.F);
        QCOMPARE(loaded.frame.ranges.back().payload.zValues.front(), 10.F);
    }
    else if (extension == QStringLiteral("vts") || extension == QStringLiteral("vti"))
    {
        QCOMPARE(loaded.frame.ranges.size(), std::size_t(1));
        QCOMPARE(loaded.frame.ranges.front().payload.zValues, range.zValues);
    }
    else
    {
        QCOMPARE(loaded.frame.pointClouds.size(), std::size_t(1));
        QCOMPARE(loaded.frame.pointClouds.front().payload.xyz.size(), std::size_t(12));
        QCOMPARE(loaded.frame.pointClouds.front().payload.xyz[2], 10.F);
    }
}

void GraphicsSaveFormatPlanTests::sceneWriterFailurePreservesExistingFile_data()
{
    QTest::addColumn<QString>("extension");
    for (const QString& extension : {"gfd", "ply", "vtp", "vts", "vti"})
        QTest::newRow(qPrintable(extension)) << extension;
}

void GraphicsSaveFormatPlanTests::sceneWriterFailurePreservesExistingFile()
{
#ifdef Q_OS_WIN
    QSKIP("Directory write permissions are not enforced through QFile::setPermissions on Windows.");
#else
    if (::geteuid() == 0)
    {
        QSKIP("Root bypasses directory write permissions.");
    }
    QFETCH(QString, extension);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("existing.") + extension);
    QFile existing(path);
    QVERIFY(existing.open(QIODevice::WriteOnly));
    QCOMPARE(existing.write("original"), qint64(8));
    existing.close();

    GraphicsFrame frame;
    RangeFrame range;
    range.width = range.height = 2;
    range.zValues = {1.F, 2.F, 3.F, 4.F};
    frame.ranges.push_back({{"range"}, range, {}});
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = offer.hasPly = offer.hasVtp = offer.hasVts = offer.hasVti = true;

    const QFileDevice::Permissions directoryPermissions = QFile::permissions(directory.path());
    QVERIFY(QFile::setPermissions(directory.path(),
        QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const auto result = GraphicsSaveFormatPlan::save(
        GraphicsDisplayMode::PointCloud3D, offer, frame, frame, {},
        path, QStringLiteral("All Files (*)"));
    QVERIFY(QFile::setPermissions(directory.path(), directoryPermissions));

    QVERIFY(!result.success);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(existing.open(QIODevice::ReadOnly));
    QCOMPARE(existing.readAll(), QByteArray("original"));
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files),
             QStringList{QStringLiteral("existing.") + extension});
#endif
}

void GraphicsSaveFormatPlanTests::rejectsUnofferedFormatsWithoutReplacingFiles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    for (const QString& extension : {"gfd", "ply", "vtp", "vts", "vti", "png", "unknown"})
    {
        const QString path = directory.filePath(QStringLiteral("existing.") + extension);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("original"), qint64(8));
        file.close();
        const auto result = GraphicsSaveFormatPlan::save(
            GraphicsDisplayMode::Image2D, {}, {}, {}, image, path);
        QVERIFY(!result.success);
        QVERIFY(!result.error.isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("original"));
    }
    QVERIFY(!GraphicsSaveFormatPlan::save(GraphicsDisplayMode::Image2D, {}, {}, {}, {}, {}).success);
}

QTEST_GUILESS_MAIN(GraphicsSaveFormatPlanTests)
#include "GraphicsSaveFormatPlanTests.moc"
