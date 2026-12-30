#include "engine/io/GraphicsSaveFormatPlan.h"
#include "backend/GraphicsEngine.h"
#include "GraphicsImageFixture.h"
#include "GraphicsResourceFixture.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImagePreview.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/io/GraphicsSceneFileLoader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

#ifndef Q_OS_WIN
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace
{
GraphicsSaveFormatPlan::Request imageRequest(const QImage& image,
                                             const QString& path,
                                             const QString& filter)
{
    GraphicsSaveSnapshot snapshot;
    snapshot.image.kind = GraphicsSaveImageKind::QImageSource;
    snapshot.image.sourceImage = image;
    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, snapshot);
    request.snapshot = snapshot;
    request.destination = path;
    request.selectedFilter = filter;
    return request;
}

GraphicsSaveSnapshot frameSnapshot(const GraphicsFrame& frame, const std::string& rangeId)
{
    GraphicsSaveSnapshot snapshot;
    snapshot.frame = std::make_shared<const GraphicsFrame>(frame);
    if (!rangeId.empty())
    {
        const auto it = std::find_if(snapshot.frame->ranges().cbegin(), snapshot.frame->ranges().cend(),
            [&rangeId](const auto& resource) { return resource.descriptor.id == rangeId; });
        if (it != snapshot.frame->ranges().cend())
        {
            snapshot.selected.rangeId = rangeId;
            snapshot.selected.rangeView = it->initialView;
        }
    }
    return snapshot;
}

/** Two by two heights on a grid with a step of one. */
RangeSamples smallRange(std::vector<float> heights)
{
    RangeSamples range(2, 2, std::move(heights));
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    return range;
}

std::vector<float> heightsOf(const GraphicsFrame& frame, const std::size_t range = 0U)
{
    return storedSamples(frame, frame.ranges()[range].payload.z.samples);
}
} // namespace

class GraphicsSaveFormatPlanTests final : public QObject
{
    Q_OBJECT

private slots:
    void twoDDefaultsToPngAndKeepsGfdLater();
    void threeDDefaultsToGfdThenInterchange();
    void twoDWithoutImageFallsBackToGfd();
    void threeDRejectsTypedImage();
    void wideNumbersAreSavedInTheirType_data();
    void wideNumbersAreSavedInTheirType();
    void resolvesSelectedFilterExtension();
    void imageDestinationFollowsSelection_data();
    void imageDestinationFollowsSelection();
    void sceneWritersPreserveFrameScope_data();
    void sceneWritersPreserveFrameScope();
    void saveSnapshotMaterializesOnlyActiveOverrides();
    void gfdSaveWritesEverySourceOfTheScene();
    void sceneWriterFailurePreservesExistingFile_data();
    void sceneWriterFailurePreservesExistingFile();
    void diskFullFailurePreservesExistingFile();
    void rejectsUnofferedFormatsWithoutReplacingFiles();
    void saveSnapshotRetainsManagedFrameWithoutCopiesAcrossEngineTeardown();
    void saveScratchCopyCountsPerFormat();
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
    QVERIFY(!filters.contains(QStringLiteral("PNG (lossless) (*.png)")));
}

void GraphicsSaveFormatPlanTests::threeDRejectsTypedImage()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    GraphicsSaveSnapshot snapshot;
    snapshot.image.kind = GraphicsSaveImageKind::QImageSource;
    snapshot.image.sourceImage = QImage(2, 2, QImage::Format_RGB32);
    for (const auto mode : {GraphicsDisplayMode::Surface3D, GraphicsDisplayMode::PointCloud3D})
    {
        GraphicsSaveFormatPlan::Request request;
        request.snapshot = snapshot;
        request.plan = GraphicsSaveFormatPlan::prepare(
            mode, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
        QVERIFY(!request.plan.offer.hasImage);
        request.destination = directory.filePath(QStringLiteral("rejected.png"));
        const auto result = GraphicsSaveFormatPlan::execute(request);
        QVERIFY(!result.success);
        QCOMPARE(result.error, QStringLiteral("Image export is unavailable in 3D mode."));
        QVERIFY(!QFile::exists(request.destination));
    }
}

void GraphicsSaveFormatPlanTests::wideNumbersAreSavedInTheirType_data()
{
    QTest::addColumn<quint32>("format");
    QTest::addColumn<QByteArray>("samples");
    QTest::addColumn<QString>("filter");
    const auto bytes = [](const auto& values) { return QByteArray(reinterpret_cast<const char*>(values.data()), sizeof(values)); };
    QTest::newRow("float") << quint32(GraphicsPixelFormat::Mono32f) << bytes(std::array<float, 2>{-0.5F, 2.25F})
                           << QStringLiteral("TIFF (native 32-bit) (*.tif *.tiff)");
    QTest::newRow("double") << quint32(GraphicsPixelFormat::Data64f) << bytes(std::array<double, 2>{16777216.0, 16777217.0})
                            << QStringLiteral("TIFF (native 64-bit) (*.tif *.tiff)");
}

void GraphicsSaveFormatPlanTests::wideNumbersAreSavedInTheirType()
{
    QFETCH(quint32, format);
    QFETCH(QByteArray, samples);
    QFETCH(QString, filter);
    ImageSamples image{2, 1, static_cast<GraphicsPixelFormat>(format), {samples.begin(), samples.end()}};
    GraphicsSaveFormatPlan::Request request;
    request.snapshot.image.kind = GraphicsSaveImageKind::NativeImage;
    request.snapshot.image.nativeImage = publishedImage(image);
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D, GraphicsSaveFormatPlan::Action::CurrentImage, request.snapshot);
    QCOMPARE(request.plan.filters, QStringList{filter});
    QCOMPARE(request.plan.defaultExtension, QStringLiteral("tif"));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    request.destination = directory.filePath(QStringLiteral("numbers.tif"));
    request.selectedFilter = filter;
    const auto saved = GraphicsSaveFormatPlan::execute(request);
    QVERIFY2(saved.success, qPrintable(saved.error));
    const auto loaded = GraphicsSceneFileLoader::load(saved.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(quint32(imageFormat(imageHandle(loaded.frame))), format);
    QCOMPARE(imageCodes(imageHandle(loaded.frame)), imageCodes(request.snapshot.image.nativeImage));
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
    const auto request = imageRequest(image, directory.filePath(path), filter);
    // The Save action asks about this path before the write, so it must be the written one.
    QCOMPARE(GraphicsSaveFormatPlan::resolvedDestination(request.plan, request.destination, filter),
             directory.filePath(expectedPath));
    const auto result = GraphicsSaveFormatPlan::execute(request);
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
    GraphicsFrameAssembler builder;
    smallRange({1.F, 2.F, 3.F, 4.F}).addTo(builder, "first");
    smallRange({10.F, 20.F, 30.F, 40.F}).addTo(builder, "selected");
    const GraphicsFrame frame = std::move(builder).publish().value();
    const GraphicsSaveSnapshot snapshot = frameSnapshot(frame, "selected");
    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::PointCloud3D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    request.snapshot = snapshot;
    request.destination = directory.filePath(QStringLiteral("scene"));
    const auto filter = std::find_if(request.plan.filters.begin(), request.plan.filters.end(),
        [&](const QString& item)
        {
            return GraphicsSaveFormatPlan::extensionForFilter(item) == extension;
        });
    QVERIFY(filter != request.plan.filters.end());
    request.selectedFilter = *filter;
    const auto result = GraphicsSaveFormatPlan::execute(request);
    QVERIFY2(result.success, qPrintable(result.error));
    QCOMPARE(result.filePath, directory.filePath(QStringLiteral("scene.") + extension));
    const auto loaded = GraphicsSceneFileLoader::load(result.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    if (extension == QStringLiteral("gfd"))
    {
        QCOMPARE(loaded.frame.ranges().size(), std::size_t(2));
        QCOMPARE(heightsOf(loaded.frame, 0U).front(), 1.F);
        QCOMPARE(heightsOf(loaded.frame, 1U).front(), 10.F);
    }
    else if (extension == QStringLiteral("vts") || extension == QStringLiteral("vti"))
    {
        QCOMPARE(loaded.frame.ranges().size(), std::size_t(1));
        const GraphicsRangeReader range(GraphicsRangeHandle(loaded.frame, loaded.frame.ranges().front()));
        for (int index = 0; index < 4; ++index)
            QCOMPARE(range.value(RangeFrameChannel::Range, index % 2, index / 2, range.lengthUnit()),
                     std::optional<double>(10.0 * (index + 1)));
    }
    else
    {
        QCOMPARE(loaded.frame.pointClouds().size(), std::size_t(1));
        const CloudSamples samples = cloudSamples(loaded.frame, 0U);
        QCOMPARE(samples.xyz.size(), std::size_t(12));
        QCOMPARE(samples.xyz[2], 10.F);
    }
}

void GraphicsSaveFormatPlanTests::gfdSaveWritesEverySourceOfTheScene()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // Two sources with equal resource IDs and different samples.
    const auto makeRoot = [](const std::vector<float>& values, const char* frameId)
    {
        GraphicsFrameAssembler builder;
        smallRange(values).addTo(builder);
        builder.content().metadata.frameId = frameId;
        return std::make_shared<const GraphicsFrame>(std::move(builder).publish().value());
    };
    GraphicsSaveSnapshot snapshot;
    GraphicsSourceSnapshot first;
    first.descriptor = GraphicsSourceDescriptor{0U, "first", "First"};
    first.root = makeRoot({1.F, 2.F, 3.F, 4.F}, "frame-first");
    GraphicsSourceSnapshot second;
    second.descriptor = GraphicsSourceDescriptor{1U, "second", "Second"};
    second.root = makeRoot({10.F, 20.F, 30.F, 40.F}, "frame-second");
    snapshot.scene.sources = {first, second};
    // The active selection belongs to the second source; Save still writes the whole scene.
    snapshot.frame = second.root;

    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::PointCloud3D, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    request.snapshot = snapshot;
    request.destination = directory.filePath(QStringLiteral("scene"));
    const auto filter = std::find_if(request.plan.filters.begin(), request.plan.filters.end(),
        [](const QString& item)
        {
            return GraphicsSaveFormatPlan::extensionForFilter(item) == QStringLiteral("gfd");
        });
    QVERIFY(filter != request.plan.filters.end());
    request.selectedFilter = *filter;
    const auto result = GraphicsSaveFormatPlan::execute(request);
    QVERIFY2(result.success, qPrintable(result.error));

    const auto loaded = GraphicsSceneFileIO::loadGraphicsScene(result.filePath, GraphicsFrameContext::local());
    QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
    QCOMPARE(loaded.sources.size(), std::size_t(2));
    QCOMPARE(loaded.sources[0].descriptor.id, std::string("first"));
    QCOMPARE(loaded.sources[1].descriptor.id, std::string("second"));
    QCOMPARE(loaded.sources[0].root->metadata().frameId, std::string("frame-first"));
    QCOMPARE(loaded.sources[1].root->metadata().frameId, std::string("frame-second"));
    QCOMPARE(loaded.sources[0].root->ranges().front().descriptor.id, std::string("range"));
    QCOMPARE(loaded.sources[1].root->ranges().front().descriptor.id, std::string("range"));
    QCOMPARE(heightsOf(*loaded.sources[0].root).front(), 1.F);
    QCOMPARE(heightsOf(*loaded.sources[1].root).front(), 10.F);
}

void GraphicsSaveFormatPlanTests::saveSnapshotMaterializesOnlyActiveOverrides()
{
    GraphicsFrameAssembler baseBuilder;
    smallRange({1.F, 2.F, 3.F, 4.F}).addTo(baseBuilder, "first");
    smallRange({5.F, 6.F, 7.F, 8.F}).addTo(baseBuilder, "second");
    const auto shared = std::make_shared<const GraphicsFrame>(std::move(baseBuilder).publish().value());
    const auto samplesOfRange = [](const GraphicsFrame& frame, const std::size_t range) {
        return samplesOf(frame, frame.ranges()[range].payload.z.samples).data();
    };

    GraphicsSaveSnapshot selected;
    selected.frame = shared;
    selected.selected.rangeId = "second";
    selected.selected.rangeView = shared->ranges().back().initialView;
    QVERIFY(selected.selectedRange() == GraphicsRangeHandle(*shared, shared->ranges().back()));
    QVERIFY(!selected.hasFrameOverrides());
    QCOMPARE(&selected.materializeFrame().ranges().front(), &shared->ranges().front());

    // The view is the only part of a Range that a Save can replace. Samples stay those of the frame.
    InitialView3D view;
    view.distanceScale = 2.0;
    selected.selected.rangeView = view;
    QVERIFY(selected.hasFrameOverrides());
    const GraphicsFrame materialized = selected.materializeFrame();
    QCOMPARE(materialized.ranges().size(), std::size_t(2));
    QCOMPARE(samplesOfRange(materialized, 0U), samplesOfRange(*shared, 0U));
    QCOMPARE(samplesOfRange(materialized, 1U), samplesOfRange(*shared, 1U));
    QVERIFY(!materialized.ranges().front().initialView.has_value());
    QVERIFY(materialized.ranges().back().initialView.has_value());
    QCOMPARE(materialized.ranges().back().initialView->distanceScale, 2.0);
    QVERIFY(!shared->ranges().back().initialView.has_value());
    const GraphicsFrame selection = selected.materializeSelection();
    QCOMPARE(selection.ranges().size(), std::size_t(1));
    QCOMPARE(selection.sourceComponents().size(), std::size_t(1));
    QCOMPARE(samplesOfRange(selection, 0U), samplesOfRange(*shared, 1U));
    QCOMPARE(QString::fromStdString(selection.ranges().front().descriptor.id),
             QStringLiteral("second"));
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

    GraphicsFrameAssembler builder;
    smallRange({1.F, 2.F, 3.F, 4.F}).addTo(builder);
    const GraphicsFrame frame = std::move(builder).publish().value();
    const GraphicsSaveSnapshot snapshot = frameSnapshot(frame, "range");
    GraphicsSaveFormatPlan::Request request;
    request.plan = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::PointCloud3D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
    request.snapshot = snapshot;
    request.destination = path;
    request.selectedFilter = QStringLiteral("All Files (*)");

    const QFileDevice::Permissions directoryPermissions = QFile::permissions(directory.path());
    QVERIFY(QFile::setPermissions(directory.path(),
        QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const auto result = GraphicsSaveFormatPlan::execute(request);
    QVERIFY(QFile::setPermissions(directory.path(), directoryPermissions));

    QVERIFY(!result.success);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(existing.open(QIODevice::ReadOnly));
    QCOMPARE(existing.readAll(), QByteArray("original"));
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files),
             QStringList{QStringLiteral("existing.") + extension});
#endif
}

void GraphicsSaveFormatPlanTests::diskFullFailurePreservesExistingFile()
{
#ifdef Q_OS_WIN
    QSKIP("RLIMIT_FSIZE is POSIX-only.");
#else
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("existing.png"));
    QFile existing(path);
    QVERIFY(existing.open(QIODevice::WriteOnly));
    QCOMPARE(existing.write("original"), qint64(8));
    existing.close();

    struct rlimit originalLimit{};
    QVERIFY(::getrlimit(RLIMIT_FSIZE, &originalLimit) == 0);
    struct sigaction originalAction{};
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    ignore.sa_flags = 0;
    QVERIFY(::sigaction(SIGXFSZ, &ignore, &originalAction) == 0);
    struct rlimit limited = originalLimit;
    limited.rlim_cur = std::min<rlim_t>(originalLimit.rlim_max,
                                        static_cast<rlim_t>(1U << 20));
    QVERIFY(::setrlimit(RLIMIT_FSIZE, &limited) == 0);
    const auto restore = qScopeGuard([&]()
    {
        ::setrlimit(RLIMIT_FSIZE, &originalLimit);
        ::sigaction(SIGXFSZ, &originalAction, nullptr);
    });

    // Deterministic pseudo-random bytes defeat PNG filtering and compression,
    // so the encoded output cannot fit the cap regardless of encoder settings.
    QImage image(2048, 2048, QImage::Format_RGB888);
    std::uint32_t state = 0x428u;
    const auto nextByte = [&state]()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<uchar>(state & 0xFF);
    };
    for (int y = 0; y < image.height(); ++y)
    {
        uchar* row = image.scanLine(y);
        for (int x = 0; x < image.width() * 3; ++x)
        {
            row[x] = nextByte();
        }
    }
    const auto result = GraphicsSaveFormatPlan::execute(
        imageRequest(image, path, QStringLiteral("PNG (lossless) (*.png)")));

    QVERIFY(!result.success);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(existing.open(QIODevice::ReadOnly));
    QCOMPARE(existing.readAll(), QByteArray("original"));
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden),
             QStringList{QStringLiteral("existing.png")});
#endif
}

void GraphicsSaveFormatPlanTests::rejectsUnofferedFormatsWithoutReplacingFiles()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const GraphicsSaveSnapshot emptySnapshot;
    const auto prepared = GraphicsSaveFormatPlan::prepare(
        GraphicsDisplayMode::Image2D,
        GraphicsSaveFormatPlan::Action::FrameOrImage2D, emptySnapshot);
    for (const QString& extension : {"gfd", "ply", "vtp", "vts", "vti", "png", "unknown"})
    {
        const QString path = directory.filePath(QStringLiteral("existing.") + extension);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("original"), qint64(8));
        file.close();
        GraphicsSaveFormatPlan::Request request;
        request.plan = prepared;
        request.snapshot = emptySnapshot;
        request.destination = path;
        const auto result = GraphicsSaveFormatPlan::execute(request);
        QVERIFY(!result.success);
        QVERIFY(!result.error.isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("original"));
    }
    GraphicsSaveFormatPlan::Request emptyRequest;
    emptyRequest.plan = prepared;
    emptyRequest.snapshot = emptySnapshot;
    QVERIFY(!GraphicsSaveFormatPlan::execute(emptyRequest).success);
}

void GraphicsSaveFormatPlanTests::saveSnapshotRetainsManagedFrameWithoutCopiesAcrossEngineTeardown()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsSaveSnapshot snapshot;
    const void* expectedZAlloc = nullptr;
    const std::uint8_t* expectedZData = nullptr;
    const void* expectedXyzAlloc = nullptr;
    const std::uint8_t* expectedXyzData = nullptr;

    {
        GraphicsEngine engine({1024U * 1024U});
        auto producerRes = engine.registerProducer({"save-test", 0U, 1024U * 1024U});
        QVERIFY(producerRes.hasValue());
        GraphicsProducer producer = std::move(producerRes).value();

        GraphicsFrameAssembler builder(producer.context());
        smallRange({1.0F, 2.0F, 3.0F, 4.0F}).addTo(builder, "range", "Range", "group");

        SurfaceSamples mesh;
        mesh.lengthUnit = GraphicsLengthUnit::Millimeter;
        mesh.xyz = {0.0F, 0.0F, 1.0F,
                    1.0F, 0.0F, 2.0F,
                    0.0F, 1.0F, 3.0F};
        mesh.triangles = {0U, 1U, 2U};
        mesh.addTo(builder, "surface", "Surface", "group");
        const GraphicsFrame published = std::move(builder).publish().value();

        expectedZAlloc = samplesOf(published, published.ranges().front().payload.z.samples).allocation().get();
        expectedZData = samplesOf(published, published.ranges().front().payload.z.samples).data();
        expectedXyzAlloc = samplesOf(published, published.surfaces().front().payload.x.samples).allocation().get();
        expectedXyzData = samplesOf(published, published.surfaces().front().payload.x.samples).data();

        snapshot.frame = std::make_shared<const GraphicsFrame>(published);
        snapshot.selected.rangeId = "range";
        snapshot.selected.rangeView = snapshot.frame->ranges().front().initialView;
        snapshot.selected.surfaceId = "surface";
        snapshot.selected.surfaceView = snapshot.frame->surfaces().front().initialView;
        QVERIFY(!snapshot.hasFrameOverrides());

        const auto statsBeforeTeardown = engine.stats();
        QVERIFY(statsBeforeTeardown.publishedBytes > 0U);
    }

    // Engine and producer are gone; snapshot and materialized views must remain immutable,
    // retain exact backing pointers without sample copies, and export byte-identically.
    const GraphicsFrame materialized = snapshot.materializeFrame();
    QCOMPARE(samplesOf(materialized, materialized.ranges().front().payload.z.samples).allocation().get(), expectedZAlloc);
    QCOMPARE(samplesOf(materialized, materialized.ranges().front().payload.z.samples).data(), expectedZData);
    QCOMPARE(samplesOf(materialized, materialized.surfaces().front().payload.x.samples).allocation().get(), expectedXyzAlloc);
    QCOMPARE(samplesOf(materialized, materialized.surfaces().front().payload.x.samples).data(), expectedXyzData);

    const GraphicsFrame selection = snapshot.materializeSelection();
    QCOMPARE(samplesOf(selection, selection.ranges().front().payload.z.samples).allocation().get(), expectedZAlloc);
    QCOMPARE(samplesOf(selection, selection.ranges().front().payload.z.samples).data(), expectedZData);
    QCOMPARE(samplesOf(selection, selection.surfaces().front().payload.x.samples).allocation().get(), expectedXyzAlloc);
    QCOMPARE(samplesOf(selection, selection.surfaces().front().payload.x.samples).data(), expectedXyzData);

    for (const QString& ext : {"gfd", "vti", "vtp", "ply"})
    {
        GraphicsSaveFormatPlan::Request req;
        req.plan = GraphicsSaveFormatPlan::prepare(
            GraphicsDisplayMode::Surface3D,
            GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
        req.snapshot = snapshot;
        req.destination = directory.filePath(QStringLiteral("retained.") + ext);
        const auto filter = std::find_if(req.plan.filters.begin(), req.plan.filters.end(),
            [&](const QString& item)
            {
                return GraphicsSaveFormatPlan::extensionForFilter(item) == ext;
            });
        QVERIFY(filter != req.plan.filters.end());
        req.selectedFilter = *filter;
        const auto res = GraphicsSaveFormatPlan::execute(req);
        QVERIFY2(res.success, qPrintable(res.error));
        const auto reloaded = GraphicsSceneFileLoader::load(res.filePath, GraphicsFrameContext::local());
        QVERIFY2(reloaded.succeeded(), qPrintable(reloaded.diagnostic));
    }
}

void GraphicsSaveFormatPlanTests::saveScratchCopyCountsPerFormat()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());

    GraphicsFrameAssembler builder;
    RangeSamples range = smallRange({1.F, 2.F, 3.F, 4.F});
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.addTo(builder, "range", "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    GraphicsSaveSnapshot snapshot = frameSnapshot(frame, "range");

    const auto run = [&](const QString& extension, const GraphicsDisplayMode mode, GraphicsSaveScratchTotals* totals) {
        resetGraphicsSaveScratchTotals();
        GraphicsSaveFormatPlan::Request request;
        request.plan = GraphicsSaveFormatPlan::prepare(
            mode, GraphicsSaveFormatPlan::Action::FrameOrImage2D, snapshot);
        request.snapshot = snapshot;
        request.destination = directory.filePath(QStringLiteral("scratch.") + extension);
        const auto saved = GraphicsSaveFormatPlan::execute(request);
        if (!saved.success)
        {
            qWarning("%s", qPrintable(extension + QStringLiteral(": ") + saved.error));
            return false;
        }
        *totals = graphicsSaveScratchTotals();
        qInfo("scratch format=%s fileBytes=%lld materializeFrame=%llu/%llu/%llu "
              "materializeSelection=%llu/%llu/%llu pointCloud=%llu/%llu/%llu surface=%llu/%llu/%llu",
              qPrintable(extension), QFileInfo(saved.filePath).size(),
              totals->materializeFrame.calls, totals->materializeFrame.copies, totals->materializeFrame.bytes,
              totals->materializeSelection.calls, totals->materializeSelection.copies, totals->materializeSelection.bytes,
              totals->pointCloudExport.calls, totals->pointCloudExport.copies, totals->pointCloudExport.bytes,
              totals->surfaceExport.calls, totals->surfaceExport.copies, totals->surfaceExport.bytes);
        return true;
    };

    GraphicsSaveScratchTotals gfd;
    QVERIFY(run(QStringLiteral("gfd"), GraphicsDisplayMode::Range2D, &gfd));
    QCOMPARE(gfd.materializeFrame.calls, std::uint64_t(0));
    QCOMPARE(gfd.materializeSelection.calls, std::uint64_t(0));
    QCOMPARE(gfd.pointCloudExport.calls, std::uint64_t(0));
    QCOMPARE(gfd.surfaceExport.calls, std::uint64_t(0));

    snapshot.selected.rangeView = InitialView3D{};
    GraphicsSaveScratchTotals overridden;
    QVERIFY(run(QStringLiteral("gfd"), GraphicsDisplayMode::Range2D, &overridden));
    QCOMPARE(overridden.materializeFrame.calls, std::uint64_t(1));
    QCOMPARE(overridden.materializeFrame.copies, std::uint64_t(0));
    QCOMPARE(overridden.materializeFrame.bytes, std::uint64_t(0));
    snapshot.selected.rangeView.reset();

    GraphicsSaveScratchTotals ply;
    QVERIFY(run(QStringLiteral("ply"), GraphicsDisplayMode::Range2D, &ply));
    QCOMPARE(ply.materializeSelection.calls, std::uint64_t(1));
    QCOMPARE(ply.materializeSelection.copies, std::uint64_t(0));
    QCOMPARE(ply.materializeSelection.bytes, std::uint64_t(0));
    QCOMPARE(ply.pointCloudExport.calls, std::uint64_t(1));
    QCOMPARE(ply.pointCloudExport.copies, std::uint64_t(1));
    // Geometry derived from a Range stores double coordinates: 4 points x 3 x 8 bytes.
    QCOMPARE(ply.pointCloudExport.bytes, std::uint64_t(96));
    QCOMPARE(ply.surfaceExport.calls, std::uint64_t(0));

    GraphicsSaveScratchTotals vtp;
    QVERIFY(run(QStringLiteral("vtp"), GraphicsDisplayMode::Range2D, &vtp));
    QCOMPARE(vtp.materializeSelection.calls, std::uint64_t(1));
    QCOMPARE(vtp.materializeSelection.copies, std::uint64_t(0));
    QCOMPARE(vtp.surfaceExport.calls, std::uint64_t(1));
    // Double coordinates (4 points x 3 x 8 bytes) and triangle indices (2 x 3 x 4 bytes); the
    // Height field shares the Z samples, so it adds no allocation.
    QCOMPARE(vtp.surfaceExport.copies, std::uint64_t(2));
    QCOMPARE(vtp.surfaceExport.bytes, std::uint64_t(120));
    QCOMPARE(vtp.pointCloudExport.calls, std::uint64_t(0));

    for (const QString extension : {QStringLiteral("vti"), QStringLiteral("vts")})
    {
        GraphicsSaveScratchTotals raster;
        QVERIFY(run(extension, GraphicsDisplayMode::Range2D, &raster));
        QCOMPARE(raster.materializeSelection.calls, std::uint64_t(1));
        QCOMPARE(raster.materializeSelection.copies, std::uint64_t(0));
        QCOMPARE(raster.materializeSelection.bytes, std::uint64_t(0));
        QCOMPARE(raster.pointCloudExport.calls, std::uint64_t(0));
        QCOMPARE(raster.surfaceExport.calls, std::uint64_t(0));
    }

    resetGraphicsSaveScratchTotals();
    QImage image(2, 2, QImage::Format_RGB888);
    image.fill(Qt::red);
    const auto png = GraphicsSaveFormatPlan::execute(imageRequest(
        image, directory.filePath(QStringLiteral("scratch.png")),
        QStringLiteral("PNG (lossless) (*.png)")));
    QVERIFY2(png.success, qPrintable(png.error));
    const GraphicsSaveScratchTotals pngTotals = graphicsSaveScratchTotals();
    qInfo("scratch format=png fileBytes=%lld", QFileInfo(png.filePath).size());
    QCOMPARE(pngTotals.materializeFrame.calls, std::uint64_t(0));
    QCOMPARE(pngTotals.materializeSelection.calls, std::uint64_t(0));
    QCOMPARE(pngTotals.pointCloudExport.calls, std::uint64_t(0));
    QCOMPARE(pngTotals.surfaceExport.calls, std::uint64_t(0));
    QCOMPARE(pngTotals.geometryPreview.calls, std::uint64_t(0));

    resetGraphicsSaveScratchTotals();
    CloudSamples cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.xyz = {0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F, 1.F, 1.F, 1.F};
    GraphicsGeometryPreviewOptions options;
    options.spacing = 1.0;
    const GraphicsGeometryPreview preview = makeGraphicsGeometryPreview(publishedPoints(cloud), options);
    QVERIFY2(preview.failure == GraphicsGeometryPreviewError::None, qPrintable(preview.preview.error));
    const GraphicsSaveScratchTotals previewTotals = graphicsSaveScratchTotals();
    qInfo("scratch format=geometry-preview copies=%llu bytes=%llu",
          previewTotals.geometryPreview.copies, previewTotals.geometryPreview.bytes);
    QCOMPARE(previewTotals.geometryPreview.calls, std::uint64_t(1));
    // The heights of a grid of 2 x 2. A missing one is NaN, so there is no mask.
    QCOMPARE(previewTotals.geometryPreview.copies, std::uint64_t(1));
    QCOMPARE(previewTotals.geometryPreview.bytes, std::uint64_t(16));
}

QTEST_GUILESS_MAIN(GraphicsSaveFormatPlanTests)
#include "GraphicsSaveFormatPlanTests.moc"
