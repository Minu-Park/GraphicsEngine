#include "GraphicsImageFixture.h"
#include "engine/io/GraphicsImageFileWriter.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsInputFileLoader.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/GraphicsImagePreview.h"
#include "engine/GraphicsImageQtAdapter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QRegularExpression>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif
#include <QScopeGuard>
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

GraphicsImageHandle storedImageHandle(const GraphicsStoredImage& stored)
{
    ImageSamples samples;
    samples.width = stored.width;
    samples.height = stored.height;
    samples.format = stored.format;
    samples.stride = static_cast<int>(stored.stride);
    samples.bytes.assign(stored.samples.begin(), stored.samples.end());
    return publishedImage(samples);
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
    void snapshotImagesKeepNativePixelsUnlessScalingIsExplicit()
    {
        QTemporaryDir directory; QVERIFY(directory.isValid());
        for (const auto format : {QImage::Format_Grayscale8, QImage::Format_Grayscale16}) {
            QImage source(1280, 1024, format);
            for (int y = 0; y < source.height(); ++y) for (int x = 0; x < source.width(); ++x) {
                if (format == QImage::Format_Grayscale16)
                    reinterpret_cast<quint16*>(source.scanLine(y))[x] = quint16((y * 1280 + x) & 0xffff);
                else source.scanLine(y)[x] = uchar((x + y * 17) & 0xff);
            }
            GraphicsFrameAssembler adapterBuilder(GraphicsFrameContext::local());
            const auto image = graphicsImageFromQImage(adapterBuilder, source).value();
            const auto original = makeGraphicsImagePreview(storedImageHandle(image), source.rect());
            QVERIFY2(original.error.isEmpty(), qPrintable(original.error));
            QCOMPARE(original.image.size(), source.size());
            QCOMPARE(original.image, source);
            const auto path = directory.filePath(format == QImage::Format_Grayscale16 ? "native16.png" : "native8.png");
            QVERIFY(GraphicsImageFileWriter::saveImage(original.image, path).success);
            const QImage reopened(path);
            QCOMPARE(reopened.depth(), source.depth());
            QCOMPARE(reopened.convertToFormat(format), source);
            const auto scaled = makeGraphicsImagePreview(storedImageHandle(image), source.rect(), 1024);
            QCOMPARE(scaled.image.size(), QSize(1024, 819));
            const QRect rect(13, 17, 127, 63);
            QCOMPARE(makeGraphicsImagePreview(storedImageHandle(image), rect).image, source.copy(rect));
        }
        GraphicsFrameAssembler previewBuilder(GraphicsFrameContext::local());
        QImage wide(3001, 64, QImage::Format_Grayscale8); wide.fill(71);
        QCOMPARE(makeGraphicsImagePreview(storedImageHandle(graphicsImageFromQImage(previewBuilder, wide).value()), wide.rect()).image, wide);
        QImage oversized(4097, 4096, QImage::Format_Grayscale8); oversized.fill(0);
        const auto rejected = makeGraphicsImagePreview(storedImageHandle(graphicsImageFromQImage(previewBuilder, oversized).value()), oversized.rect());
        QVERIFY(rejected.image.isNull()); QVERIFY(rejected.error.contains("64 MiB"));
    }
    /** The preview needs the samples, not their usual place in memory. */
    void previewsDependOnTheSamplesNotOnTheirStorage()
    {
        using Format = GraphicsPixelFormat;
        using Role = GraphicsChannelRole;
        const auto preview = [](const GraphicsImageHandle& image) {
            return makeGraphicsImagePreview(image, QRect(0, 0, image->width, image->height));
        };
        const auto grays = [](const QImage& image) {
            std::vector<int> values;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    values.push_back(image.format() == QImage::Format_Grayscale16
                        ? reinterpret_cast<const quint16*>(image.constScanLine(y))[x] : image.constScanLine(y)[x]);
            return values;
        };

        // The last samples did not arrive. They are zero here and stay missing in the frame.
        const auto mono8 = publishedImage({3, 2, Format::Mono8, {1, 2, 3, 4}});
        const auto small = preview(mono8);
        QVERIFY2(small.error.isEmpty(), qPrintable(small.error));
        QCOMPARE(small.image.format(), QImage::Format_Grayscale8);
        QCOMPARE(grays(small.image), std::vector<int>({1, 2, 3, 4, 0, 0}));
        QCOMPARE(imageBytes(mono8).size(), std::size_t(4));
        QVERIFY(std::isnan(imageCodes(mono8).back()));
        QCOMPARE(grays(makeGraphicsImagePreview(mono8, QRect(0, 1, 2, 1)).image), std::vector<int>({4, 0}));
        const auto words = preview(publishedImage({3, 1, Format::Mono16, bytesOf<std::uint16_t>({258, 65535})}));
        QCOMPARE(words.image.format(), QImage::Format_Grayscale16);
        QCOMPARE(grays(words.image), std::vector<int>({258, 65535, 0}));
        const auto colors = preview(publishedImage({2, 1, Format::BGR8, {30, 20, 10, 60}}));
        QCOMPARE(colors.image.pixelColor(0, 0), QColor(10, 20, 30));
        QCOMPARE(colors.image.pixelColor(1, 0), QColor(0, 0, 60));

        // Another byte order, and another order of the channels.
        const std::array<std::uint8_t, 4> big{0x01, 0x02, 0xA0, 0x0B};
        GraphicsImageSource source{big.data(), 2, 1, Format::Mono16, 0, big.size()};
        source.byteOrder = GraphicsSampleByteOrder::BigEndian;
        const auto frame = GraphicsFrame::fromImage(source);
        QVERIFY(frame);
        QCOMPARE(grays(preview(imageHandle(frame.value())).image), std::vector<int>({0x0102, 0xA00B}));
        ImageSamples mixed{1, 1, Format::Unknown, {1, 2, 3, 4}};
        mixed.arrangement = SampleArrangement{{Role::Blue, Role::Alpha, Role::Red, Role::Green}};
        const auto alpha = preview(publishedImage(mixed));
        QCOMPARE(alpha.image.format(), QImage::Format_RGBA8888);
        QCOMPARE(alpha.image.pixelColor(0, 0), QColor(3, 4, 1, 2));

        // Samples that a PNG file cannot hold as they are.
        for (const auto& other : {ImageSamples{2, 1, Format::Mono12, {1, 0, 2, 0}}, ImageSamples{2, 1, Format::Mono8s, {1, 2}},
                                  ImageSamples{2, 2, Format::BayerRG8, {1, 2, 3, 4}}, ImageSamples{2, 1, Format::YCbCr422_8, {1, 2, 3, 4}},
                                  ImageSamples{1, 1, Format::RGB16, {1, 0, 2, 0, 3, 0}}, ImageSamples{1, 1, Format::Mono32f, bytesOf({1.0F})}})
        {
            const auto refused = preview(publishedImage(other));
            QVERIFY(refused.image.isNull() && refused.error.startsWith("Preview supports"));
        }
    }
    void nativeTiffKeepsDeclaredIntegerContainer()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        using Type = GraphicsSampleType;
        struct Case
        {
            unsigned bits;
            Type type;
        };
        const std::array<Case, 8> cases{{
            {8U, Type::Signed}, {16U, Type::Signed}, {33U, Type::Unsigned}, {40U, Type::Unsigned},
            {53U, Type::Unsigned}, {33U, Type::Signed}, {40U, Type::Signed}, {53U, Type::Signed}}};
        for (const Case& item : cases)
        {
            std::vector<std::uint64_t> stored;
            const unsigned shift = item.bits - 1U;
            if (item.type == Type::Unsigned)
                stored = {0U, 1U, (std::uint64_t{1U} << item.bits) - 1U};
            else
                stored = {static_cast<std::uint64_t>(-(std::int64_t{1} << shift)), 1U,
                          static_cast<std::uint64_t>((std::int64_t{1} << shift) - 1)};
            ImageSamples image;
            image.width = 3;
            image.height = 1;
            image.format = GraphicsPixelFormat::Unknown;
            SampleArrangement arrangement;
            arrangement.slotRoles = {GraphicsChannelRole::Mono};
            arrangement.bits = item.bits;
            arrangement.slotBits = 64U;
            arrangement.type = item.type;
            image.arrangement = arrangement;
            image.bytes = bytesOf(stored);
            const GraphicsImageHandle original = publishedImage(image);
            QVERIFY(original);
            const QString path = directory.filePath(
                QStringLiteral("%1-%2.tif").arg(item.type == Type::Signed ? QStringLiteral("s") : QStringLiteral("u"))
                    .arg(item.bits));
            const auto saved = GraphicsImageFileWriter::saveImage(original, path);
            QVERIFY2(saved.success, qPrintable(saved.error));
            const auto reopened = GraphicsInputFileLoader::loadFrame(saved.filePath, GraphicsFrameContext::local());
            QVERIFY2(reopened.succeeded(), qPrintable(reopened.diagnostic));
            const GraphicsImageHandle imageAfter = imageHandle(reopened.frame);
            const GraphicsPixelFormat expectedFormat = item.type == Type::Signed
                ? (item.bits <= 8U ? GraphicsPixelFormat::Data8s
                   : item.bits <= 16U ? GraphicsPixelFormat::Data16s : GraphicsPixelFormat::Data64s)
                : (item.bits <= 8U ? GraphicsPixelFormat::Data8
                   : item.bits <= 16U ? GraphicsPixelFormat::Data16
                   : item.bits <= 32U ? GraphicsPixelFormat::Data32 : GraphicsPixelFormat::Data64);
            QCOMPARE(imageFormat(imageAfter), expectedFormat);
            const GraphicsChannelReader values = reopened.frame.read(imageAfter->channels.front());
            QVERIFY(values);
            QCOMPARE(values.channel().type, item.type);
            QCOMPARE(values.channel().bits, item.bits <= 8U ? 8U : item.bits <= 16U ? 16U
                                                : item.bits <= 32U ? 32U : 64U);
            for (int x = 0; x < 3; ++x)
            {
                const auto expected = item.type == Type::Signed
                    ? GraphicsNumber(static_cast<std::int64_t>(stored[static_cast<std::size_t>(x)]))
                    : GraphicsNumber(stored[static_cast<std::size_t>(x)]);
                QVERIFY(values.exactValue(x, 0) == expected);
            }
        }
    }

    void nativeTiffRefusesMissingAndUncoveredSamples()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto bytes = bytesOf<std::uint32_t>({7U, 0U, 9U, 11U});
        const GraphicsImageHandle missing = publishedImage(ImageSamples{3, 2, GraphicsPixelFormat::Mono32, bytes});
        QVERIFY(missing);
        const QString missingPath = directory.filePath(QStringLiteral("missing.tif"));
        const auto refused = GraphicsImageFileWriter::saveImage(missing, missingPath);
        QVERIFY(!refused.success);
        QVERIFY2(refused.error.contains(QStringLiteral("GFD")), qPrintable(refused.error));
        QVERIFY(!QFileInfo::exists(missingPath));

        const auto publishedWithCoverage = [](const GraphicsRasterCoverageReport& report)
        {
            ImageSamples image{2, 2, GraphicsPixelFormat::Mono32, bytesOf<std::uint32_t>({1U, 2U, 3U, 4U})};
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            image.addTo(builder);
            builder.content().images.front().descriptor.rasterCoverage = report;
            auto published = std::move(builder).publish();
            if (!published) return GraphicsImageHandle{};
            return GraphicsImageHandle(published.value(), published.value().images().front());
        };
        using State = GraphicsRasterSampleCoverage;
        const std::array<GraphicsRasterCoverageReport, 2> blocked{{
            GraphicsRasterCoverageReport{std::nullopt,
                std::vector<GraphicsRasterCoverageRegion>{{0U, 0U, 1U, 2U, State::Measured},
                                                          {1U, 0U, 1U, 2U, State::Unavailable}}},
            GraphicsRasterCoverageReport{std::nullopt,
                std::vector<GraphicsRasterCoverageRegion>{{0U, 0U, 1U, 2U, State::Measured}}}}};
        for (std::size_t index = 0; index < blocked.size(); ++index)
        {
            const GraphicsImageHandle image = publishedWithCoverage(blocked[index]);
            QVERIFY(image);
            const QString path = directory.filePath(QStringLiteral("covered-%1.tif").arg(index));
            const auto result = GraphicsImageFileWriter::saveImage(image, path);
            QVERIFY(!result.success);
            QVERIFY2(result.error.contains(QStringLiteral("GFD")), qPrintable(result.error));
            QVERIFY(!QFileInfo::exists(path));
        }
        const GraphicsRasterCoverageReport measured{std::nullopt,
            std::vector<GraphicsRasterCoverageRegion>{{0U, 0U, 2U, 2U, State::Measured}}};
        const GraphicsImageHandle covered = publishedWithCoverage(measured);
        QVERIFY(covered);
        const auto saved = GraphicsImageFileWriter::saveImage(covered, directory.filePath(QStringLiteral("measured.tif")));
        QVERIFY2(saved.success, qPrintable(saved.error));

        // A measured zero is an ordinary sample.
        const GraphicsImageHandle withZero = publishedImage(
            ImageSamples{2, 1, GraphicsPixelFormat::Mono32, bytesOf<std::uint32_t>({0U, 4294967295U})});
        const auto zeroSaved = GraphicsImageFileWriter::saveImage(
            withZero, directory.filePath(QStringLiteral("zero.tif")));
        QVERIFY2(zeroSaved.success, qPrintable(zeroSaved.error));
        const auto zeroLoaded = GraphicsInputFileLoader::loadFrame(zeroSaved.filePath, GraphicsFrameContext::local());
        QVERIFY2(zeroLoaded.succeeded(), qPrintable(zeroLoaded.diagnostic));
        QCOMPARE(imageCodes(imageHandle(zeroLoaded.frame)),
                 std::vector<double>({0.0, 4294967295.0}));
    }

    void nativeTiffKeepsDoubles()
    {
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const std::vector<double> values{16777216.0, 16777217.0, -0.1, std::numeric_limits<double>::infinity()};
        const auto saved = GraphicsImageFileWriter::saveImage(
            publishedImage(paddedImage(GraphicsPixelFormat::Data64f, 2, 2, 19, values)), directory.filePath("doubles.tif"));
        QVERIFY2(saved.success, qPrintable(saved.error));
        const auto loaded = GraphicsInputFileLoader::loadFrame(saved.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(imageFormat(imageHandle(loaded.frame)), GraphicsPixelFormat::Data64f);
        QCOMPARE(imageCodes(imageHandle(loaded.frame)), values);
        QVERIFY(!GraphicsImageFileWriter::saveImage(imageHandle(loaded.frame), directory.filePath("doubles.png")).success);
    }
    void advertisedImageAliasesMatchConcreteWriters()
    {
        const QRegularExpression pattern(QStringLiteral(R"(\*\.([A-Za-z0-9]+))"));
        for (const QImage& image : {makeRgbImage(), makeGray16Image()})
        {
            QStringList advertised;
            for (const auto& filter : GraphicsImageFileWriter::saveFileFilterEntries(image))
            {
                auto matches = pattern.globalMatch(filter);
                while (matches.hasNext()) advertised << matches.next().captured(1);
            }
            const QList<QByteArray> writers = QImageWriter::supportedImageFormats();
            for (const QString& alias : {"png", "jpg", "jpeg", "bmp", "tif", "tiff", "pgm", "ppm", "pnm", "webp", "gif"})
            {
                QByteArray writer = alias.toLatin1();
                if (alias == "jpg") writer = "jpeg";
                if (alias == "pnm") writer = image.isGrayscale() ? "pgm" : "ppm";
                const bool available = alias == "tif" || alias == "tiff"
                    ? GraphicsImageFileWriter::isSupportedExtension(alias, image) // bundled libtiff may supply it
                    : writers.contains(writer);
                QCOMPARE(advertised.contains(alias), available);
                QCOMPARE(GraphicsImageFileWriter::isSupportedExtension(QStringLiteral(" ..") + alias.toUpper(), image),
                         available);
            }
        }
        QVERIFY(GraphicsImageFileWriter::saveFileFilterEntries(QImage{}).isEmpty());
        QVERIFY(!GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("unknown")));
    }

    void saveProfilerRecordsQtWriterStages()
    {
        if (!GraphicsImageFileWriter::isSupportedExtension(QStringLiteral("png")))
        {
            QSKIP("The runtime has no PNG writer.");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("profile.png"));
        QVector<GraphicsSaveProfiler::Report> reports;
        GraphicsSaveProfiler::setSink([&reports](const GraphicsSaveProfiler::Report& report)
        {
            reports.push_back(report);
        });
        const auto reset = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });
        {
            GraphicsSaveProfiler::Session session(QStringLiteral("writer-test"), path);
            const auto result = GraphicsImageFileWriter::saveImage(makeGray16Image(), path);
            QVERIFY2(result.success, qPrintable(result.error));
        }
        QCOMPARE(reports.size(), 1);
        QCOMPARE(reports.front().operation, QStringLiteral("writer-test"));
        QCOMPARE(reports.front().destination, path);
        QVERIFY(reports.front().totalMilliseconds > 0.0);
        QStringList stages;
        for (const auto& stage : reports.front().stages)
        {
            stages << stage.name;
        }
        for (const QString& expected : {QStringLiteral("writer.qt.prepare"),
                                        QStringLiteral("writer.qt.encode"),
                                        QStringLiteral("writer.qt.write"),
                                        QStringLiteral("writer.qt.commit"),
                                        QStringLiteral("writer.qt.total")})
        {
            QVERIFY2(stages.contains(expected), qPrintable(stages.join(QStringLiteral(", "))));
        }
        const auto total = std::find_if(reports.front().stages.begin(), reports.front().stages.end(),
            [](const GraphicsSaveProfiler::Stage& stage) { return stage.name == QStringLiteral("writer.qt.total"); });
        QVERIFY(total != reports.front().stages.end());
        QVERIFY(total->bytes > 0);
    }

    void stagedPublishReplacesCompleteFileAndPreservesOnFailure()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString destination = directory.filePath(QStringLiteral("saved.bin"));
        const QString staging = directory.filePath(QStringLiteral("staged.bin"));
        const auto write = [](const QString& path, const QByteArray& bytes)
        {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        QVERIFY(write(destination, "original"));
        const QByteArray payload(2 * 1024 * 1024 + 17, char(0x5a));
        QVERIFY(write(staging, payload));
        QString error;
        QVERIFY2(GraphicsFileIO::publishStagedFile(staging, destination, error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QFile file(destination);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), payload);
        file.close();
        QVERIFY(QFileInfo::exists(staging)); // caller owns staging lifetime
        QVERIFY(!GraphicsFileIO::publishStagedFile(
            directory.filePath(QStringLiteral("missing.bin")), destination, error));
        QVERIFY(!error.isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), payload);
        file.close();
        QVERIFY(!GraphicsFileIO::publishStagedFile(staging, directory.path(), error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(), qsizetype(2));
    }

    void decodedAndNativeTiffSupportUnicodeDirectory()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString folder = directory.filePath(QStringLiteral("\uac80\uc99d-\u00e9"));
        QVERIFY(QDir().mkpath(folder));
        const QString decodedPath = QDir(folder).filePath(QStringLiteral("decoded.tiff"));
        const QImage decoded = makeGray16Image();
        const auto decodedResult = GraphicsImageFileWriter::saveImage(decoded, decodedPath);
        QVERIFY2(decodedResult.success, qPrintable(decodedResult.error));
        compareGray16Images(decoded, GraphicsInputFileLoader::loadImage(decodedPath));

        const std::array<std::uint32_t, 4> samples{0U, 16777217U, 4294967294U, 4294967295U};
        ImageSamples native;
        native.width = native.height = 2;
        native.stride = 2 * sizeof(std::uint32_t);
        native.format = GraphicsPixelFormat::Mono32;
        native.bytes = bytesOf(std::vector<std::uint32_t>(samples.begin(), samples.end()));
        const QString nativePath = QDir(folder).filePath(QStringLiteral("native"));
        const auto nativeResult = GraphicsImageFileWriter::saveImage(publishedImage(native), nativePath);
        QVERIFY2(nativeResult.success, qPrintable(nativeResult.error));
        QVERIFY(nativeResult.filePath.endsWith(QStringLiteral(".tif")));
        const auto loaded = GraphicsInputFileLoader::loadFrame(nativeResult.filePath, GraphicsFrameContext::local());
        QVERIFY2(loaded.succeeded(), qPrintable(loaded.diagnostic));
        QCOMPARE(loaded.frame.images().size(), std::size_t(1));
        const GraphicsImageReader reader(GraphicsImageHandle(loaded.frame, loaded.frame.images().front()));
        for (int index = 0; index < 4; ++index)
            QCOMPARE(graphicsImageScalarAt(reader, index % 2, index / 2), double(samples[index]));
        QCOMPARE(QDir(folder).entryList(QDir::Files).size(), qsizetype(2));
    }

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
            const GraphicsFileSaveResult result =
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
            const GraphicsFileSaveResult result =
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
            const GraphicsFileSaveResult result =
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

        const GraphicsFileSaveResult result =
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
        const GraphicsFileSaveResult result =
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
        const GraphicsFileSaveResult result =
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
            const GraphicsFileSaveResult replaced =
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
        const GraphicsFileSaveResult result =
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
