#include "GraphicsImageFileWriter.h"

#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/GraphicsImageScalar.h"
#include <cstring>
#include <vector>
#include <memory>

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QSaveFile>
#include <QStringList>
#include <QTemporaryFile>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#ifdef GRAPHICSENGINE_HAS_TIFF
#include <tiffio.h>
#endif

namespace
{
/** @brief Image format aliases and dialog order shared by capability and writer selection. */
struct ImageFormat
{
    const char* label;
    std::array<const char*, 3> extensions;
    const char* writer;
};

constexpr ImageFormat imageFormats[] = {
    {"PNG (lossless)", {"png"}, "PNG"},
    {"JPEG", {"jpg", "jpeg"}, "JPEG"},
    {"BMP", {"bmp"}, "BMP"},
    {"TIFF (lossless)", {"tif", "tiff"}, "TIFF"},
    {"Portable map (lossless)", {"pgm", "ppm", "pnm"}, nullptr},
    {"WebP", {"webp"}, "WEBP"},
    {"GIF", {"gif"}, "GIF"},
};

/**
 * @brief Normalizes a user-entered file extension for writer selection.
 * @param extension Raw extension text.
 * @return Lowercase extension without leading periods.
 */
QString normalizedExtension(QString extension)
{
    extension = extension.trimmed().toLower();
    while (extension.startsWith('.'))
    {
        extension.remove(0, 1);
    }
    return extension;
}

/**
 * @brief Forwards encoded bytes while separating encoder time from destination writes.
 * @details QImageWriter writes directly into this device. The measured
 *          destination-write interval is reported separately from the remaining
 *          writer interval, which includes compression and encoder work.
 */
class TimedWriteDevice final : public QIODevice
{
public:
    explicit TimedWriteDevice(QIODevice& destination) : m_destination(destination)
    {
        open(QIODevice::WriteOnly);
    }

    // The Qt TIFF fallback seeks to patch strip/IFD offsets; forwarding makes
    // this wrapper random-access even though it only writes encoded bytes.
    // QIODevice::reset() already calls the virtual seek(0).
    [[nodiscard]] bool isSequential() const override { return false; }
    [[nodiscard]] qint64 pos() const override { return m_destination.pos(); }
    [[nodiscard]] qint64 size() const override { return m_destination.size(); }
    [[nodiscard]] qint64 writeNanoseconds() const noexcept { return m_writeNanoseconds; }
    [[nodiscard]] qint64 bytesWritten() const noexcept { return m_bytesWritten; }

    bool seek(const qint64 position) override { return m_destination.seek(position); }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, const qint64 maxSize) override
    {
        QElapsedTimer timer;
        timer.start();
        const qint64 written = m_destination.write(data, maxSize);
        m_writeNanoseconds += timer.nsecsElapsed();
        if (written > 0)
        {
            m_bytesWritten += written;
        }
        return written;
    }

private:
    QIODevice& m_destination;
    qint64 m_writeNanoseconds = 0;
    qint64 m_bytesWritten = 0;
};

/**
 * @brief Checks whether Qt exposes a writer for one format identifier.
 * @param format Qt writer identifier such as `PNG` or `JPEG`.
 * @return `true` when the current Qt runtime can write the format.
 */
bool hasQtWriter(const QByteArray& format)
{
    const QByteArray normalized = format.toLower();
    const QList<QByteArray> supported = QImageWriter::supportedImageFormats();
    return std::any_of(supported.cbegin(), supported.cend(), [&normalized](const QByteArray& candidate)
    {
        return candidate.toLower() == normalized;
    });
}

/**
 * @brief Checks the available TIFF writer implementations.
 * @return `true` when libtiff or a Qt TIFF plugin is available.
 */
bool hasTiffWriter()
{
#ifdef GRAPHICSENGINE_HAS_TIFF
    return true;
#else
    return hasQtWriter("tiff");
#endif
}

/**
 * @brief Maps a normalized extension to a concrete image writer format.
 * @param image Image whose grayscale state disambiguates PNM.
 * @param extension Normalized extension.
 * @return Qt writer identifier.
 */
QByteArray writerFormatFor(const QImage& image, const QString& extension)
{
    for (const auto& format : imageFormats)
    {
        for (const char* alias : format.extensions)
        {
            if (alias == nullptr || extension != QLatin1String(alias)) continue;
            if (format.writer != nullptr) return format.writer;
            if (extension == QStringLiteral("pnm"))
                return image.isGrayscale() ? QByteArrayLiteral("PGM") : QByteArrayLiteral("PPM");
            return extension.toLatin1().toUpper();
        }
    }
    return {};
}

/**
 * @brief Resolves runtime availability for an image or a known source color model.
 * @details A null image with no explicit color model keeps the legacy
 *          PNM-union capability. A known model resolves the concrete PGM/PPM
 *          writer without converting or sampling the source.
 */
bool supportsExtension(const QString& extension,
                       const QImage* image,
                       std::optional<bool> grayscaleSource = std::nullopt)
{
    if (extension == QStringLiteral("pnm"))
    {
        const bool grayscale = image != nullptr ? image->isGrayscale()
            : grayscaleSource.value_or(false);
        if (image == nullptr && !grayscaleSource.has_value())
            return hasQtWriter("PGM") || hasQtWriter("PPM");
        return hasQtWriter(grayscale ? "PGM" : "PPM");
    }
    const QByteArray writer = writerFormatFor(image != nullptr ? *image : QImage{}, extension);
    if (writer.isEmpty()) return false;
    if (writer == QByteArrayLiteral("TIFF")) return hasTiffWriter();
    return hasQtWriter(writer);
}

/** @brief Advertises only aliases backed by an available concrete writer. */
QStringList imageFilterEntries(const QImage* image,
                               std::optional<bool> grayscaleSource = std::nullopt)
{
    QStringList filters;
    for (const auto& format : imageFormats)
    {
        QStringList patterns;
        for (const char* alias : format.extensions)
        {
            if (alias != nullptr
                && supportsExtension(QLatin1String(alias), image, grayscaleSource))
                patterns << QStringLiteral("*.") + QLatin1String(alias);
        }
        if (!patterns.isEmpty())
            filters << QStringLiteral("%1 (%2)").arg(QLatin1String(format.label), patterns.join(' '));
    }
    return filters;
}

/**
 * @brief Converts source data only where a Qt writer requires a narrower form.
 * @param image Source image.
 * @param format Qt writer identifier.
 * @return Image representation accepted by the selected writer.
 */
QImage imageForQtWriter(const QImage& image, const QByteArray& format)
{
    if (format == QByteArrayLiteral("JPEG"))
    {
        if (image.format() == QImage::Format_Grayscale16)
        {
            return image.convertToFormat(QImage::Format_Grayscale8);
        }
        if (image.hasAlphaChannel())
        {
            return image.convertToFormat(QImage::Format_RGB888);
        }
    }

    if (format == QByteArrayLiteral("PGM"))
    {
        if (image.format() == QImage::Format_Grayscale16
            || image.format() == QImage::Format_Grayscale8)
        {
            return image;
        }
        return image.convertToFormat(QImage::Format_Grayscale8);
    }

    if (format == QByteArrayLiteral("PPM"))
    {
        return image.convertToFormat(QImage::Format_RGB888);
    }

    return image;
}

/**
 * @brief Writes a format handled by Qt's image writer registry.
 * @param image Image representation to write.
 * @param filePath Destination path.
 * @param format Qt writer identifier.
 * @return Save result.
 */
GraphicsFileSaveResult saveWithQtWriter(
    const QImage& image,
    const QString& filePath,
    const QByteArray& format)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.qt.total");
    GraphicsFileSaveResult result;
    result.filePath = filePath;

    if (!hasQtWriter(format))
    {
        result.error = QStringLiteral("No Qt image writer is available for %1.").arg(QString::fromLatin1(format));
        return result;
    }

    QImage writableImage;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.qt.prepare");
        writableImage = imageForQtWriter(image, format);
    }
    // Write through QSaveFile so a failed or interrupted save leaves an
    // existing destination untouched.
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        result.error = file.errorString().isEmpty()
            ? QStringLiteral("Could not open the destination image file.")
            : file.errorString();
        return result;
    }
    std::unique_ptr<TimedWriteDevice> timedDevice;
    QIODevice* output = &file;
    if (GraphicsSaveProfiler::enabled())
    {
        // The wrapper preserves seek/pos for Qt's TIFF fallback. Keep the
        // direct QSaveFile path for normal saves with no profiler sink.
        timedDevice = std::make_unique<TimedWriteDevice>(file);
        output = timedDevice.get();
    }
    QImageWriter writer(output, format);
    if (format == QByteArrayLiteral("JPEG"))
    {
        writer.setQuality(95);
    }
    else if (format == QByteArrayLiteral("WEBP"))
    {
        writer.setQuality(100);
    }

    QElapsedTimer writerTimer;
    writerTimer.start();
    const bool written = writer.write(writableImage);
    const qint64 writerNanoseconds = writerTimer.nsecsElapsed();
    if (timedDevice)
    {
        const qint64 writeNanoseconds = timedDevice->writeNanoseconds();
        GraphicsSaveProfiler::recordStage("writer.qt.encode",
            std::max<qint64>(0, writerNanoseconds - writeNanoseconds));
        GraphicsSaveProfiler::recordStage("writer.qt.write", writeNanoseconds,
                                         timedDevice->bytesWritten());
    }
    if (!written)
    {
        result.error = writer.errorString();
        if (result.error.isEmpty())
        {
            result.error = QStringLiteral("The image writer rejected the image.");
        }
        file.cancelWriting();
        return result;
    }

    {
        GraphicsSaveProfiler::StageTimer stage("writer.qt.commit");
        if (!file.commit())
        {
            result.error = file.errorString().isEmpty()
                ? QStringLiteral("Could not commit the destination image file.")
                : file.errorString();
            return result;
        }
    }

    result.success = true;
    totalStage.setBytes(QFileInfo(filePath).size());
    return result;
}

#ifdef GRAPHICSENGINE_HAS_TIFF
/** @brief Opens a TIFF staging path without narrowing Windows Unicode paths. */
TIFF* openTiffForWriting(const QString& path)
{
#ifdef Q_OS_WIN
    return TIFFOpenW(reinterpret_cast<const wchar_t*>(path.utf16()), "w");
#else
    const QByteArray encoded = QFile::encodeName(path);
    return TIFFOpen(encoded.constData(), "w");
#endif
}

/** @brief Scalar layout and encoding choices supplied by the owning TIFF source path. */
struct TiffLayout
{
    int width;
    int height;
    uint16_t samples;
    uint16_t bits;
    uint16_t sampleFormat;
    uint16_t photometric;
    uint16_t compression;
    bool alpha = false;
};

/** @brief Writes decoded or native rows through one checked, atomic TIFF lifecycle. */
template <typename RowAt>
GraphicsFileSaveResult writeTiff(const QString& path, const TiffLayout& layout, const RowAt& rowAt)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.tiff.total");
    GraphicsFileSaveResult result;
    result.filePath = path;
    QTemporaryFile staging(path + QStringLiteral(".XXXXXX"));
    if (!staging.open())
    {
        result.error = staging.errorString();
        return result;
    }
    const QString stagingPath = staging.fileName();
    staging.close();
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(openTiffForWriting(stagingPath), &TIFFClose);
    if (!tiff)
    {
        result.error = QStringLiteral("Could not open the TIFF staging file.");
        return result;
    }
    const auto set = [&tiff](const ttag_t tag, auto... values)
    { return TIFFSetField(tiff.get(), tag, values...) != 0; };
    bool ok = set(TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(layout.width))
        && set(TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(layout.height))
        && set(TIFFTAG_SAMPLESPERPIXEL, layout.samples)
        && set(TIFFTAG_BITSPERSAMPLE, layout.bits)
        && set(TIFFTAG_SAMPLEFORMAT, layout.sampleFormat)
        && set(TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT)
        && set(TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG)
        && set(TIFFTAG_PHOTOMETRIC, layout.photometric)
        && set(TIFFTAG_COMPRESSION, layout.compression)
        && set(TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tiff.get(), 0));
    uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
    if (layout.alpha) ok = ok && set(TIFFTAG_EXTRASAMPLES, 1U, &alpha);
    const std::size_t rowBytes = static_cast<std::size_t>(layout.width) * layout.samples * (layout.bits / 8U);
    const tmsize_t scanline = TIFFScanlineSize(tiff.get());
    if (!ok || scanline < 0 || static_cast<std::size_t>(scanline) < rowBytes)
    {
        result.error = QStringLiteral("Could not configure the TIFF image fields or scanline size.");
        return result;
    }
    // libtiff may modify scanline storage; keep caller-owned pixels immutable.
    std::vector<unsigned char> row(static_cast<std::size_t>(scanline));
    {
        // Compression and buffered file writes are not separable through libtiff.
        GraphicsSaveProfiler::StageTimer stage("writer.tiff.scanlines");
        for (int y = 0; ok && y < layout.height; ++y)
        {
            const auto* const source = rowAt(y);
            if (!source)
            {
                ok = false;
                break;
            }
            std::memcpy(row.data(), source, rowBytes);
            ok = TIFFWriteScanline(tiff.get(), row.data(), static_cast<uint32_t>(y), 0) >= 0;
        }
    }
    {
        GraphicsSaveProfiler::StageTimer stage("writer.tiff.finalize");
        ok = ok && TIFFWriteDirectory(tiff.get()) && TIFFFlush(tiff.get());
        tiff.reset();
    }
    if (!ok)
    {
        result.error = QStringLiteral("Could not write the complete TIFF image.");
        return result;
    }
    {
        GraphicsSaveProfiler::StageTimer stage("writer.tiff.publish");
        result.success = GraphicsFileIO::publishStagedFile(stagingPath, path, result.error);
    }
    if (result.success)
    {
        totalStage.setBytes(QFileInfo(path).size());
    }
    return result;
}
/** @brief Whether a coverage report marks every cell of the TIFF grid as measured. */
bool tiffCanRepresentCoverage(const GraphicsRasterCoverageReport& report, const int width, const int height) noexcept
{
    if (std::holds_alternative<GraphicsCompleteRasterCoverage>(report.coverage)) return true;
    const auto& regions = std::get<std::vector<GraphicsRasterCoverageRegion>>(report.coverage);
    std::uint64_t covered = 0U;
    for (const auto& region : regions)
    {
        if (region.state != GraphicsRasterSampleCoverage::Measured) return false;
        covered += region.width * region.height;
    }
    return covered == static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
}

/** @brief Writes scalar rows as one native integer or floating-point TIFF sample type. */
template <typename T>
GraphicsFileSaveResult writeNativeScalarTiff(const QString& path, const int width, const int height,
                                             const uint16_t bits, const uint16_t sampleFormat,
                                             const GraphicsChannelReader& samples)
{
    std::vector<T> row(static_cast<std::size_t>(width));
    const TiffLayout layout{width, height, 1U, bits, sampleFormat, PHOTOMETRIC_MINISBLACK, COMPRESSION_NONE};
    return writeTiff(path, layout, [&](const int y) -> const unsigned char* {
        if (!samples.readRow(y, 0, row.data(), width, GraphicsSampleConversion::Exact)) return nullptr;
        return reinterpret_cast<const unsigned char*>(row.data());
    });
}

/**
 * @brief Writes an image through libtiff with lossless LZW compression.
 * @param sourceImage Source image to normalize and write.
 * @param filePath Destination path.
 * @return Save result.
 */
GraphicsFileSaveResult saveWithLibTiff(
    const QImage& sourceImage,
    const QString& filePath)
{
    GraphicsFileSaveResult result;
    result.filePath = filePath;

    QImage image;
    bool grayscale = false;
    bool sixteenBit = false;
    bool alpha = false;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.tiff.prepare");
        if (sourceImage.format() == QImage::Format_Grayscale16)
        {
            image = sourceImage;
            grayscale = true;
            sixteenBit = true;
        }
        else if (sourceImage.format() == QImage::Format_RGBA64
                 || sourceImage.format() == QImage::Format_RGBA64_Premultiplied
                 || sourceImage.format() == QImage::Format_RGBX64)
        {
            image = sourceImage.convertToFormat(QImage::Format_RGBA64);
            sixteenBit = true;
            alpha = true;
        }
        else if (sourceImage.format() == QImage::Format_Grayscale8
                 || sourceImage.format() == QImage::Format_Alpha8)
        {
            image = sourceImage.convertToFormat(QImage::Format_Grayscale8);
            grayscale = true;
        }
        else if (sourceImage.hasAlphaChannel())
        {
            image = sourceImage.convertToFormat(QImage::Format_RGBA8888);
            alpha = true;
        }
        else
        {
            image = sourceImage.convertToFormat(QImage::Format_RGB888);
        }
    }

    if (image.isNull() || image.width() <= 0 || image.height() <= 0)
    {
        result.error = QStringLiteral("The image has no writable pixels.");
        return result;
    }

    const TiffLayout layout{image.width(), image.height(),
        uint16_t(grayscale ? 1 : (alpha ? 4 : 3)), uint16_t(sixteenBit ? 16 : 8),
        SAMPLEFORMAT_UINT, uint16_t(grayscale ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB),
        COMPRESSION_LZW, alpha};
    return writeTiff(filePath, layout, [&image](const int y) { return image.constScanLine(y); });
}
#endif

/**
 * @brief Joins file-dialog filters and appends the unrestricted fallback.
 * @param filters Format-specific filters.
 * @return QFileDialog-compatible filter string.
 */
QString joinFilters(const QStringList& filters)
{
    QStringList result = filters;
    result << QStringLiteral("All Files (*)");
    return result.join(QStringLiteral(";;"));
}
}

namespace GraphicsImageFileWriter
{
GraphicsFileSaveResult saveImage(const GraphicsImageHandle& source,const QString& filePath)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.native.total");
    GraphicsFileSaveResult result;
    result.filePath = GraphicsFileIO::withDefaultExtension(filePath, QStringLiteral("tif"));
    const QString suffix=QFileInfo(result.filePath).suffix().toLower();
    const GraphicsImageReader original(source);
    if(!original.isValid() || graphicsImageNativeScalarBits(original.info) == 0) {
        result.error=QStringLiteral("Native 32-bit and 64-bit scalar images require a TIFF destination. No display conversion was saved."); return result;
    }
    const GraphicsChannelReader samples = source.frame().read(source->channels.front());
    if (!samples || !samples.isComplete()) {
        result.error=QStringLiteral("Native TIFF cannot preserve missing samples. Save as GFD instead."); return result;
    }
    if (const auto coverage = source.frame().imageRasterCoverage(source.descriptor().id);
        coverage && coverage->report && !tiffCanRepresentCoverage(*coverage->report, source->width, source->height)) {
        result.error=QStringLiteral("Native TIFF cannot preserve unavailable or unknown coverage. Save as GFD instead."); return result;
    }
    if(suffix!="tif" && suffix!="tiff") {
        result.error=QStringLiteral("Native 32-bit and 64-bit scalar images require a TIFF destination. No display conversion was saved."); return result;
    }
#ifdef GRAPHICSENGINE_HAS_TIFF
    const auto& channel = samples.channel();
    if (channel.type == GraphicsSampleType::Float)
    {
        if (channel.bits > 32U)
            result = writeNativeScalarTiff<double>(result.filePath, source->width, source->height, 64U, SAMPLEFORMAT_IEEEFP, samples);
        else
            result = writeNativeScalarTiff<float>(result.filePath, source->width, source->height, 32U, SAMPLEFORMAT_IEEEFP, samples);
    }
    else if (channel.type == GraphicsSampleType::Signed)
    {
        if (channel.bits > 32U)
            result = writeNativeScalarTiff<std::int64_t>(result.filePath, source->width, source->height, 64U, SAMPLEFORMAT_INT, samples);
        else if (channel.bits > 16U)
            result = writeNativeScalarTiff<std::int32_t>(result.filePath, source->width, source->height, 32U, SAMPLEFORMAT_INT, samples);
        else if (channel.bits > 8U)
            result = writeNativeScalarTiff<std::int16_t>(result.filePath, source->width, source->height, 16U, SAMPLEFORMAT_INT, samples);
        else
            result = writeNativeScalarTiff<std::int8_t>(result.filePath, source->width, source->height, 8U, SAMPLEFORMAT_INT, samples);
    }
    else if (channel.type == GraphicsSampleType::Unsigned)
    {
        if (channel.bits > 32U)
            result = writeNativeScalarTiff<std::uint64_t>(result.filePath, source->width, source->height, 64U, SAMPLEFORMAT_UINT, samples);
        else if (channel.bits > 16U)
            result = writeNativeScalarTiff<std::uint32_t>(result.filePath, source->width, source->height, 32U, SAMPLEFORMAT_UINT, samples);
        else if (channel.bits > 8U)
            result = writeNativeScalarTiff<std::uint16_t>(result.filePath, source->width, source->height, 16U, SAMPLEFORMAT_UINT, samples);
        else
            result = writeNativeScalarTiff<std::uint8_t>(result.filePath, source->width, source->height, 8U, SAMPLEFORMAT_UINT, samples);
    }
    else
        result.error = QStringLiteral("Native TIFF does not support this number type. Save as GFD instead.");
#else
    result.error=QStringLiteral("Native TIFF support is unavailable.");
#endif
    if (result.success)
    {
        totalStage.setBytes(QFileInfo(result.filePath).size());
    }
    return result;
}

QStringList saveFileFilterEntries()
{
    return imageFilterEntries(nullptr);
}

QStringList saveFileFilterEntries(const QImage& image)
{
    return image.isNull() ? QStringList{} : imageFilterEntries(&image);
}

QStringList saveFileFilterEntries(const bool grayscaleSource)
{
    return imageFilterEntries(nullptr, grayscaleSource);
}

QString saveFileFilter()
{
    return joinFilters(saveFileFilterEntries());
}

bool isSupportedExtension(const QString& extension)
{
    return supportsExtension(normalizedExtension(extension), nullptr);
}

bool isSupportedExtension(const QString& extension, const QImage& image)
{
    return supportsExtension(normalizedExtension(extension), &image);
}

bool isSupportedExtension(const QString& extension, const bool grayscaleSource)
{
    return supportsExtension(normalizedExtension(extension), nullptr, grayscaleSource);
}

GraphicsFileSaveResult saveImage(const QImage& image, const QString& requestedFilePath)
{
    GraphicsFileSaveResult result;
    if (image.isNull())
    {
        result.error = QStringLiteral("The image is empty.");
        return result;
    }
    if (requestedFilePath.trimmed().isEmpty())
    {
        result.error = QStringLiteral("The destination path is empty.");
        return result;
    }

    result.filePath = GraphicsFileIO::withDefaultExtension(requestedFilePath, QStringLiteral("png"));
    const QString extension = normalizedExtension(QFileInfo(result.filePath).suffix());
    const QByteArray format = writerFormatFor(image, extension);
    if (!isSupportedExtension(extension, image))
    {
        result.error = QStringLiteral("Unsupported image extension: .%1.").arg(extension);
        return result;
    }

    if (format == QByteArrayLiteral("TIFF"))
    {
#ifdef GRAPHICSENGINE_HAS_TIFF
        const GraphicsFileSaveResult libTiffResult = saveWithLibTiff(image, result.filePath);
        if (libTiffResult.success)
        {
            return libTiffResult;
        }
        result = libTiffResult;
#endif
        if (hasQtWriter(format))
        {
            const GraphicsFileSaveResult qtResult = saveWithQtWriter(image, result.filePath, format);
            if (qtResult.success)
            {
                return qtResult;
            }
            result.error = qtResult.error;
        }
        return result;
    }

    return saveWithQtWriter(image, result.filePath, format);
}
}
