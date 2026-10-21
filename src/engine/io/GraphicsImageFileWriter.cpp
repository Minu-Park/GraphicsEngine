#include "GraphicsImageFileWriter.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/GraphicsImageScalar.h"
#include <cstring>
#include <vector>

#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QSaveFile>
#include <QStringList>
#include <QTemporaryFile>

#include <algorithm>
#include <array>
#include <cstdint>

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

/** @brief Resolves runtime availability, optionally for a concrete PNM source image. */
bool supportsExtension(const QString& extension, const QImage* image)
{
    const QByteArray writer = writerFormatFor(image != nullptr ? *image : QImage{}, extension);
    if (writer.isEmpty()) return false;
    if (writer == QByteArrayLiteral("TIFF")) return hasTiffWriter();
    if (extension == QStringLiteral("pnm") && image == nullptr)
        return hasQtWriter("PGM") || hasQtWriter("PPM");
    return hasQtWriter(writer);
}

/** @brief Advertises only aliases backed by an available concrete writer. */
QStringList imageFilterEntries(const QImage* image)
{
    QStringList filters;
    for (const auto& format : imageFormats)
    {
        QStringList patterns;
        for (const char* alias : format.extensions)
        {
            if (alias != nullptr && supportsExtension(QLatin1String(alias), image))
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
    GraphicsFileSaveResult result;
    result.filePath = filePath;

    if (!hasQtWriter(format))
    {
        result.error = QStringLiteral("No Qt image writer is available for %1.").arg(QString::fromLatin1(format));
        return result;
    }

    const QImage writableImage = imageForQtWriter(image, format);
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
    QImageWriter writer(&file, format);
    if (format == QByteArrayLiteral("JPEG"))
    {
        writer.setQuality(95);
    }
    else if (format == QByteArrayLiteral("WEBP"))
    {
        writer.setQuality(100);
    }

    if (!writer.write(writableImage))
    {
        result.error = writer.errorString();
        if (result.error.isEmpty())
        {
            result.error = QStringLiteral("The image writer rejected the image.");
        }
        file.cancelWriting();
        return result;
    }

    if (!file.commit())
    {
        result.error = file.errorString().isEmpty()
            ? QStringLiteral("Could not commit the destination image file.")
            : file.errorString();
        return result;
    }

    result.success = true;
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

/**
 * @brief Configures a lossless libtiff scanline image.
 * @param tiff Open TIFF handle.
 * @param image Normalized image representation.
 * @param grayscale Whether the image has one grayscale sample.
 * @param sixteenBit Whether each sample is 16 bits wide.
 * @param alpha Whether the image has an unassociated alpha sample.
 * @param error Receives a configuration error.
 * @return `true` when all required fields were accepted.
 */
bool setTiffFields(
    TIFF* tiff,
    const QImage& image,
    const bool grayscale,
    const bool sixteenBit,
    const bool alpha,
    QString& error)
{
    const uint32_t width = static_cast<uint32_t>(image.width());
    const uint32_t height = static_cast<uint32_t>(image.height());
    const uint16_t samplesPerPixel = grayscale ? 1U : (alpha ? 4U : 3U);
    const uint16_t bitsPerSample = sixteenBit ? 16U : 8U;
    const uint16_t photometric = grayscale ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB;
    const uint16_t orientation = ORIENTATION_TOPLEFT;
    const uint16_t planarConfig = PLANARCONFIG_CONTIG;
    const uint16_t compression = COMPRESSION_LZW;

    const auto setField = [tiff](const ttag_t tag, auto... values)
    {
        return TIFFSetField(tiff, tag, values...) != 0;
    };

    if (!setField(TIFFTAG_IMAGEWIDTH, width)
        || !setField(TIFFTAG_IMAGELENGTH, height)
        || !setField(TIFFTAG_SAMPLESPERPIXEL, samplesPerPixel)
        || !setField(TIFFTAG_BITSPERSAMPLE, bitsPerSample)
        || !setField(TIFFTAG_ORIENTATION, orientation)
        || !setField(TIFFTAG_PLANARCONFIG, planarConfig)
        || !setField(TIFFTAG_PHOTOMETRIC, photometric)
        || !setField(TIFFTAG_COMPRESSION, compression))
    {
        error = QStringLiteral("Could not configure the TIFF image fields.");
        return false;
    }

    if (alpha)
    {
        uint16_t extraSample = EXTRASAMPLE_UNASSALPHA;
        if (!setField(TIFFTAG_EXTRASAMPLES, 1U, &extraSample))
        {
            error = QStringLiteral("Could not configure the TIFF alpha channel.");
            return false;
        }
    }

    return true;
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

    if (image.isNull() || image.width() <= 0 || image.height() <= 0)
    {
        result.error = QStringLiteral("The image has no writable pixels.");
        return result;
    }

    // libtiff writes by path. Stage beside the destination and commit only
    // after every scanline succeeded, so a failure preserves an existing file.
    QTemporaryFile staging(filePath + QStringLiteral(".XXXXXX"));
    staging.setAutoRemove(true);
    if (!staging.open())
    {
        result.error = QStringLiteral("Could not create a temporary TIFF file.");
        return result;
    }
    const QString stagingPath = staging.fileName();
    staging.close();
    TIFF* tiff = openTiffForWriting(stagingPath);
    if (tiff == nullptr)
    {
        result.error = QStringLiteral("Could not open the destination TIFF file.");
        return result;
    }

    QString fieldError;
    if (!setTiffFields(tiff, image, grayscale, sixteenBit, alpha, fieldError))
    {
        TIFFClose(tiff);
        result.error = fieldError;
        return result;
    }

    const tmsize_t scanlineSize = TIFFScanlineSize(tiff);
    const std::size_t bytesPerSample = sixteenBit ? 2U : 1U;
    const std::size_t channelCount = grayscale ? 1U : (alpha ? 4U : 3U);
    const std::size_t requiredBytes = static_cast<std::size_t>(image.width())
        * bytesPerSample
        * channelCount;
    if (scanlineSize < 0 || static_cast<std::size_t>(scanlineSize) < requiredBytes)
    {
        TIFFClose(tiff);
        result.error = QStringLiteral("The TIFF writer returned an invalid scanline size.");
        return result;
    }

    for (int y = 0; y < image.height(); ++y)
    {
        if (TIFFWriteScanline(tiff, image.scanLine(y), static_cast<uint32_t>(y), 0) < 0)
        {
            TIFFClose(tiff);
            result.error = QStringLiteral("The TIFF writer failed while writing a scanline.");
            return result;
        }
    }

    TIFFClose(tiff);
    if (!GraphicsFileIO::publishStagedFile(stagingPath, filePath, result.error))
    {
        return result;
    }
    result.success = true;
    return result;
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
GraphicsFileSaveResult saveImage(const GraphicsImage& image,const QString& filePath)
{
    GraphicsFileSaveResult result;
    result.filePath = GraphicsFileIO::withDefaultExtension(filePath, QStringLiteral("tif"));
    const QString suffix=QFileInfo(result.filePath).suffix().toLower();
    if(!image.isValid() || !graphicsImageHasWideScalar(image.pixelFormat) || (suffix!="tif" && suffix!="tiff")) {
        result.error=QStringLiteral("Native 32-bit scalar images require a TIFF destination. No display conversion was saved."); return result;
    }
#ifdef GRAPHICSENGINE_HAS_TIFF
    QTemporaryFile staging(result.filePath+QStringLiteral(".XXXXXX"));
    if(!staging.open()) { result.error=staging.errorString(); return result; }
    const QString stagePath=staging.fileName(); staging.close();
    TIFF* tiff = openTiffForWriting(stagePath);
    if(!tiff) { result.error=QStringLiteral("Could not open the TIFF staging file."); return result; }
    const uint16_t sampleFormat=image.pixelFormat==GraphicsImagePixelFormat::Mono32Float ? SAMPLEFORMAT_IEEEFP
        : (image.pixelFormat==GraphicsImagePixelFormat::Mono32Signed ? SAMPLEFORMAT_INT : SAMPLEFORMAT_UINT);
    bool ok=TIFFSetField(tiff,TIFFTAG_IMAGEWIDTH,static_cast<uint32_t>(image.width))
        && TIFFSetField(tiff,TIFFTAG_IMAGELENGTH,static_cast<uint32_t>(image.height))
        && TIFFSetField(tiff,TIFFTAG_SAMPLESPERPIXEL,1)
        && TIFFSetField(tiff,TIFFTAG_BITSPERSAMPLE,32)
        && TIFFSetField(tiff,TIFFTAG_SAMPLEFORMAT,sampleFormat)
        && TIFFSetField(tiff,TIFFTAG_PHOTOMETRIC,PHOTOMETRIC_MINISBLACK)
        && TIFFSetField(tiff,TIFFTAG_PLANARCONFIG,PLANARCONFIG_CONTIG)
        && TIFFSetField(tiff,TIFFTAG_ORIENTATION,ORIENTATION_TOPLEFT)
        && TIFFSetField(tiff,TIFFTAG_COMPRESSION,COMPRESSION_NONE)
        && TIFFSetField(tiff,TIFFTAG_ROWSPERSTRIP,TIFFDefaultStripSize(tiff,0));
    std::vector<unsigned char> row(static_cast<std::size_t>(image.width)*4U);
    for(int y=0;ok && y<image.height;++y) {
        std::memcpy(row.data(),image.data()+static_cast<std::size_t>(y)*image.stride,row.size());
        ok=TIFFWriteScanline(tiff,row.data(),static_cast<uint32_t>(y),0)>=0;
    }
    ok=ok && TIFFWriteDirectory(tiff) && TIFFFlush(tiff);
    TIFFClose(tiff);
    if(!ok) { result.error=QStringLiteral("Could not write the complete native TIFF."); return result; }
    result.success=GraphicsFileIO::publishStagedFile(stagePath,result.filePath,result.error);
#else
    result.error=QStringLiteral("Native TIFF support is unavailable.");
#endif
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
