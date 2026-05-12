#include "GraphicsInputFileLoader.h"

#include "engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QStringList>

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

#ifdef GRAPHICSENGINE_HAS_TIFF
#include <tiffio.h>
#endif

namespace
{
#ifdef GRAPHICSENGINE_HAS_TIFF
bool isTiffFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    return suffix == "tif" || suffix == "tiff";
}

QImage loadGrayscaleTiff(TIFF* tiff, const uint32_t width, const uint32_t height)
{
    uint16_t bitsPerSample = 0;
    uint16_t samplesPerPixel = 0;
    uint16_t photometric = PHOTOMETRIC_MINISBLACK;
    uint16_t orientation = ORIENTATION_TOPLEFT;
    uint16_t planarConfig = PLANARCONFIG_CONTIG;
    TIFFGetFieldDefaulted(tiff, TIFFTAG_BITSPERSAMPLE, &bitsPerSample);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &samplesPerPixel);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PHOTOMETRIC, &photometric);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_ORIENTATION, &orientation);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planarConfig);

    if (samplesPerPixel != 1
        || planarConfig != PLANARCONFIG_CONTIG
        || (bitsPerSample != 8 && bitsPerSample != 16))
    {
        return {};
    }

    const tmsize_t scanlineSize = TIFFScanlineSize(tiff);
    if (scanlineSize <= 0)
    {
        return {};
    }

    const int imageWidth = static_cast<int>(width);
    const int imageHeight = static_cast<int>(height);
    const auto requiredLineBytes = static_cast<std::size_t>(imageWidth) * static_cast<std::size_t>(bitsPerSample / 8U);
    if (static_cast<std::size_t>(scanlineSize) < requiredLineBytes)
    {
        return {};
    }

    QImage image(imageWidth,
                 imageHeight,
                 bitsPerSample == 16 ? QImage::Format_Grayscale16 : QImage::Format_Grayscale8);
    if (image.isNull())
    {
        return {};
    }

    std::vector<unsigned char> scanline(static_cast<std::size_t>(scanlineSize));
    const bool invert = photometric == PHOTOMETRIC_MINISWHITE;
    for (uint32_t y = 0; y < height; ++y)
    {
        const uint32_t sourceY = orientation == ORIENTATION_BOTLEFT ? (height - 1U - y) : y;
        if (TIFFReadScanline(tiff, scanline.data(), sourceY) < 0)
        {
            return {};
        }

        if (bitsPerSample == 16)
        {
            auto* target = reinterpret_cast<quint16*>(image.scanLine(static_cast<int>(y)));
            const auto* source = reinterpret_cast<const quint16*>(scanline.data());
            std::memcpy(target, source, static_cast<std::size_t>(imageWidth) * sizeof(quint16));
            if (invert)
            {
                std::transform(target, target + imageWidth, target, [](const quint16 value)
                {
                    return static_cast<quint16>(std::numeric_limits<quint16>::max() - value);
                });
            }
        }
        else
        {
            auto* target = image.scanLine(static_cast<int>(y));
            std::memcpy(target, scanline.data(), static_cast<std::size_t>(imageWidth));
            if (invert)
            {
                std::transform(target, target + imageWidth, target, [](const uchar value)
                {
                    return static_cast<uchar>(std::numeric_limits<uchar>::max() - value);
                });
            }
        }
    }

    return image;
}

QImage loadTiffWithLibTiff(const QString& filePath)
{
    QByteArray encodedPath = QFile::encodeName(filePath);
    TIFF* tiff = TIFFOpen(encodedPath.constData(), "r");
    if (tiff == nullptr)
    {
        return {};
    }

    uint32_t width = 0;
    uint32_t height = 0;
    if (TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width) != 1
        || TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height) != 1
        || width == 0
        || height == 0
        || width > static_cast<uint32_t>(std::numeric_limits<int>::max())
        || height > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    {
        TIFFClose(tiff);
        return {};
    }

    QImage grayscaleImage = loadGrayscaleTiff(tiff, width, height);
    if (!grayscaleImage.isNull())
    {
        TIFFClose(tiff);
        return grayscaleImage;
    }

    std::vector<uint32_t> raster(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    if (TIFFReadRGBAImageOriented(tiff, width, height, raster.data(), ORIENTATION_TOPLEFT, 0) != 1)
    {
        TIFFClose(tiff);
        return {};
    }
    TIFFClose(tiff);

    QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_ARGB32);
    if (image.isNull())
    {
        return {};
    }

    for (uint32_t y = 0; y < height; ++y)
    {
        auto* scanLine = reinterpret_cast<QRgb*>(image.scanLine(static_cast<int>(y)));
        const uint32_t rowOffset = y * width;
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint32_t pixel = raster[static_cast<std::size_t>(rowOffset + x)];
            scanLine[x] = qRgba(TIFFGetR(pixel), TIFFGetG(pixel), TIFFGetB(pixel), TIFFGetA(pixel));
        }
    }

    return image;
}
#endif
}

bool GraphicsInputFileLoader::isImageFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    static const QStringList kImageSuffixes{
        "png", "jpg", "jpeg", "bmp", "webp"
#ifdef GRAPHICSENGINE_HAS_TIFF
        , "tif", "tiff"
#endif
    };
    return kImageSuffixes.contains(suffix);
}

QImage GraphicsInputFileLoader::loadImage(const QString& filePath)
{
    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    if (!image.isNull())
    {
        return image;
    }

#ifdef GRAPHICSENGINE_HAS_TIFF
    if (isTiffFile(filePath))
    {
        return loadTiffWithLibTiff(filePath);
    }
#endif

    return {};
}

bool GraphicsInputFileLoader::isGocatorCsvFile(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::canLoad(filePath);
}

std::optional<RangeFrame> GraphicsInputFileLoader::loadGocatorCsv(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::load(filePath);
}
