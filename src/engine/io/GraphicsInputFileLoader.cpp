#include "GraphicsInputFileLoader.h"
#include "GraphicsLoadFormatPlan.h"
#include "GraphicsSceneFileLoaderDetail.h"
#include "GraphicsFileIOUtilities.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageQtAdapter.h"
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSysInfo>
#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <vector>
#ifdef GRAPHICSENGINE_HAS_TIFF
#include <tiffio.h>
#endif

namespace {
#ifdef GRAPHICSENGINE_HAS_TIFF
/**
 * @brief Upper bound of decoded bytes produced by one stored byte of `compression`.
 * @details Deflate cannot exceed about 1032:1; a TIFF LZW code of at least 9 bits
 *          decodes to at most 4096 bytes; PackBits expands 2 bytes to at most 128.
 *          Only codecs with such a proven bound are supported; others return 0.
 */
std::uint64_t maximumTiffExpansion(const uint16_t compression) noexcept
{
    switch (compression) {
    case COMPRESSION_NONE: return 1U;
    case COMPRESSION_PACKBITS: return 64U;
    case COMPRESSION_DEFLATE:
    case COMPRESSION_ADOBE_DEFLATE: return 1032U;
    case COMPRESSION_LZW: return 3641U;
    default: return 0U;
    }
}

/**
 * @brief Proves that the current directory's stored strips/tiles can hold its samples.
 * @details The header is untrusted, so no page buffer is allocated before this check.
 *          Every strip/tile must lie inside the file, the stored bytes of all pages
 *          together cannot exceed the file size, and the declared decoded size must fit the
 *          stored bytes times the codec's maximum expansion. Codecs without a proven
 *          bound are rejected. No fixed size or page cap applies: genuine large files
 *          pass, and page count is bounded by file size.
 */
bool tiffStoredDataCoversPage(TIFF* tiff, const std::uint64_t fileBytes,
                              std::uint64_t& storedTotal, QString& error)
{
    uint16_t compression = COMPRESSION_NONE;
    TIFFGetFieldDefaulted(tiff, TIFFTAG_COMPRESSION, &compression);
    const std::uint64_t expansion = maximumTiffExpansion(compression);
    if (expansion == 0U) {
        // CCITT, JPEG, ZSTD, LZMA and other codecs have no proven expansion bound, so
        // their declared size cannot be checked before allocation.
        error = QStringLiteral("Unsupported TIFF compression %1; use none, LZW, Deflate or PackBits.")
                    .arg(compression);
        return false;
    }
    const bool tiled = TIFFIsTiled(tiff) != 0;
    const uint32_t striles = tiled ? TIFFNumberOfTiles(tiff) : TIFFNumberOfStrips(tiff);
    uint32_t height = 0, rowsPerStrip = 0;
    uint16_t planar = PLANARCONFIG_CONTIG, samples = 1;
    TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_ROWSPERSTRIP, &rowsPerStrip);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &samples);
    const uint32_t planes = planar == PLANARCONFIG_SEPARATE ? samples : 1U;
    if (striles == 0U || height == 0U || planes == 0U || (!tiled && rowsPerStrip == 0U)) {
        error = QStringLiteral("Invalid TIFF strip or tile layout.");
        return false;
    }
    rowsPerStrip = (std::min)(rowsPerStrip, height);
    // Decoding reads strip `plane * stripsPerPlane + row / rowsPerStrip`; libtiff may expose
    // extra (chopped) strips beyond those, which are never read and are not counted.
    const uint32_t stripsPerPlane = tiled ? 0U : (height - 1U) / rowsPerStrip + 1U;
    const std::uint64_t needed = tiled ? striles
                                       : static_cast<std::uint64_t>(stripsPerPlane) * planes;
    if (needed > striles) {
        error = QStringLiteral("TIFF strip layout does not cover the image.");
        return false;
    }
    const uint64_t tileBytes = tiled ? static_cast<uint64_t>((std::max<tmsize_t>)(0, TIFFTileSize(tiff))) : 0U;
    if (tiled && tileBytes == 0U) {
        error = QStringLiteral("Invalid TIFF tile layout.");
        return false;
    }
    std::uint64_t stored = 0U, decoded = 0U;
    for (uint32_t strile = 0; strile < needed; ++strile) {
        int offsetFailed = 0, countFailed = 0;
        const uint64_t offset = TIFFGetStrileOffsetWithErr(tiff, strile, &offsetFailed);
        const uint64_t count = TIFFGetStrileByteCountWithErr(tiff, strile, &countFailed);
        if (offsetFailed || countFailed || offset > fileBytes || count > fileBytes - offset) {
            error = QStringLiteral("TIFF strip or tile data lies outside the file.");
            return false;
        }
        uint64_t strileBytes = tileBytes;
        if (!tiled) {
            const uint32_t firstRow = (strile % stripsPerPlane) * rowsPerStrip;
            strileBytes = TIFFVStripSize64(tiff, (std::min)(rowsPerStrip, height - firstRow));
        }
        stored += count;
        if (strileBytes == 0U || decoded > (std::numeric_limits<std::uint64_t>::max)() - strileBytes) {
            error = QStringLiteral("Invalid TIFF strip or tile size.");
            return false;
        }
        decoded += strileBytes;
    }
    if (stored > fileBytes - (std::min)(storedTotal, fileBytes)) {
        error = QStringLiteral("TIFF pages declare more stored data than the file contains.");
        return false;
    }
    storedTotal += stored;
    if (decoded / expansion > stored) {
        error = QStringLiteral("TIFF page declares more samples than its stored data can contain.");
        return false;
    }
    return true;
}

bool tiffLowBitDecodeCheck(TIFF* tiff, QString& error)
{
    uint32_t width = 0, height = 0;
    uint16_t samples = 1, planar = PLANARCONFIG_CONTIG;
    TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &samples);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planar);
    const uint16_t planes = planar == PLANARCONFIG_SEPARATE ? samples : 1U;
    if (TIFFIsTiled(tiff)) {
        uint32_t tw = 0, th = 0;
        TIFFGetField(tiff, TIFFTAG_TILEWIDTH, &tw);
        TIFFGetField(tiff, TIFFTAG_TILELENGTH, &th);
        const tmsize_t tileBytes = TIFFTileSize(tiff);
        if (!tw || !th || tileBytes <= 0 || static_cast<std::size_t>(tileBytes) > (std::numeric_limits<std::size_t>::max)()) {
            error = QStringLiteral("Invalid TIFF tile layout.");
            return false;
        }
        std::vector<unsigned char> tile(static_cast<std::size_t>(tileBytes));
        for (uint16_t p = 0; p < planes; ++p)
            for (uint32_t y = 0; y < height; y += th)
                for (uint32_t x = 0; x < width; x += tw) {
                    if (TIFFReadEncodedTile(tiff, TIFFComputeTile(tiff, x, y, 0, p), tile.data(), tileBytes) < 0) {
                        error = QStringLiteral("Could not decode TIFF color layout.");
                        return false;
                    }
                }
    } else {
        const tmsize_t scanBytes = TIFFScanlineSize(tiff);
        if (scanBytes <= 0) {
            error = QStringLiteral("Invalid TIFF scanline layout.");
            return false;
        }
        std::vector<unsigned char> line(static_cast<std::size_t>(scanBytes));
        for (uint16_t p = 0; p < planes; ++p)
            for (uint32_t y = 0; y < height; ++y) {
                if (TIFFReadScanline(tiff, line.data(), y, p) < 0) {
                    error = QStringLiteral("Could not decode TIFF color layout.");
                    return false;
                }
            }
    }
    return true;
}

// TIFF scanline and tile reads return stored samples. GE RGBA formats are straight alpha.
template<class Sample>
void straightenTiffAlpha(std::uint8_t* pixels, const std::size_t size) noexcept
{
    constexpr std::uint32_t maximum = (std::numeric_limits<Sample>::max)();
    constexpr std::size_t pixelBytes = 4 * sizeof(Sample);
    for (std::size_t offset = 0; offset < size; offset += pixelBytes) {
        auto* pixel = pixels + offset;
        Sample alpha = 0;
        std::memcpy(&alpha, pixel + 3 * sizeof(Sample), sizeof(Sample));
        if (alpha == maximum)
            continue;
        if (alpha == 0) {
            // Fully transparent associated pixels have no recoverable straight RGB.
            std::memset(pixel, 0, 3 * sizeof(Sample));
            continue;
        }
        for (std::size_t channel = 0; channel < 3; ++channel) {
            auto* bytes = pixel + channel * sizeof(Sample);
            Sample value = 0;
            std::memcpy(&value, bytes, sizeof(Sample));
            // Round to nearest at the original bit depth; 16-bit products and rounding fit uint32_t.
            value = static_cast<Sample>((std::min)(maximum, (value * maximum + alpha / 2U) / alpha));
            std::memcpy(bytes, &value, sizeof(Sample));
        }
    }
}

GraphicsStoredImage loadTiffPage(TIFF* tiff, GraphicsFrameAssembler& builder, const std::uint64_t fileBytes,
                           std::uint64_t& storedTotal, QString& error, GraphicsFrameError& frameError)
{
    frameError = GraphicsFrameError::NoError;
    uint32_t width = 0, height = 0;
    uint16_t bits = 0, samples = 0, sampleFormat = 0, planar = 0, photo = 0, orientation = 0;
    TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_BITSPERSAMPLE, &bits);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &samples);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PHOTOMETRIC, &photo);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_ORIENTATION, &orientation);
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    if (samples == 1 && (photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE)) {
        if (sampleFormat == SAMPLEFORMAT_UINT && bits == 8) format = GraphicsPixelFormat::Mono8;
        if (sampleFormat == SAMPLEFORMAT_UINT && bits == 16) format = GraphicsPixelFormat::Mono16;
        if (sampleFormat == SAMPLEFORMAT_UINT && bits == 32) format = GraphicsPixelFormat::Mono32;
        if (sampleFormat == SAMPLEFORMAT_INT && bits == 8) format = GraphicsPixelFormat::Data8s;
        if (sampleFormat == SAMPLEFORMAT_INT && bits == 16) format = GraphicsPixelFormat::Data16s;
        if (sampleFormat == SAMPLEFORMAT_INT && bits == 32) format = GraphicsPixelFormat::Data32s;
        if (sampleFormat == SAMPLEFORMAT_IEEEFP && bits == 32) format = GraphicsPixelFormat::Mono32f;
        if (sampleFormat == SAMPLEFORMAT_UINT && bits == 64) format = GraphicsPixelFormat::Data64;
        if (sampleFormat == SAMPLEFORMAT_INT && bits == 64) format = GraphicsPixelFormat::Data64s;
        if (sampleFormat == SAMPLEFORMAT_IEEEFP && bits == 64) format = GraphicsPixelFormat::Data64f;
    }
    bool rgbWithUnknown = false;
    if (sampleFormat == SAMPLEFORMAT_UINT && photo == PHOTOMETRIC_RGB && (samples == 3 || samples == 4)) {
        if (samples == 3) {
            if (bits == 8) format = GraphicsPixelFormat::RGB8;
            if (bits == 16) format = GraphicsPixelFormat::RGB16;
        } else {
            uint16_t extraCount = 0;
            uint16_t* extraKinds = nullptr;
            const bool declaredAlpha = TIFFGetField(tiff, TIFFTAG_EXTRASAMPLES, &extraCount, &extraKinds)
                && extraCount == 1 && extraKinds != nullptr
                && (extraKinds[0] == EXTRASAMPLE_ASSOCALPHA || extraKinds[0] == EXTRASAMPLE_UNASSALPHA);
            if (bits == 8) format = declaredAlpha ? GraphicsPixelFormat::RGBa8 : GraphicsPixelFormat::RGB8;
            if (bits == 16) format = declaredAlpha ? GraphicsPixelFormat::RGBa16 : GraphicsPixelFormat::RGB16;
            rgbWithUnknown = !declaredAlpha;
        }
    }
    // Explicit 8-bit MINISBLACK Gray+A is already an RGBA presentation. Decode
    // the two stored channels through the shared native scanline/tile path:
    // libtiff's RGBA convenience reader can reject valid small uncompressed
    // tiles on unmapped reads (libtiff issue 505).
    uint16_t grayExtraCount = 0;
    uint16_t* grayExtraKinds = nullptr;
    const bool grayAlpha = sampleFormat == SAMPLEFORMAT_UINT && photo == PHOTOMETRIC_MINISBLACK
        && bits == 8 && samples == 2 && (planar == PLANARCONFIG_CONTIG || planar == PLANARCONFIG_SEPARATE)
        && orientation >= ORIENTATION_TOPLEFT && orientation <= ORIENTATION_BOTLEFT
        && TIFFGetField(tiff, TIFFTAG_EXTRASAMPLES, &grayExtraCount, &grayExtraKinds)
        && grayExtraCount == 1 && grayExtraKinds
        && (grayExtraKinds[0] == EXTRASAMPLE_ASSOCALPHA || grayExtraKinds[0] == EXTRASAMPLE_UNASSALPHA);
    if (grayAlpha) format = GraphicsPixelFormat::RGBa8;
    if (format == GraphicsPixelFormat::Unknown && sampleFormat==SAMPLEFORMAT_UINT && bits<=8
        && orientation>=1 && orientation<=4 && width && height
        && width<=static_cast<uint32_t>((std::numeric_limits<int>::max)())/4U
        && height<=static_cast<uint32_t>((std::numeric_limits<int>::max)())
        && static_cast<std::uint64_t>(width)*height
            <=(std::numeric_limits<std::size_t>::max)()/sizeof(uint32_t)) {
        if(!tiffStoredDataCoversPage(tiff,fileBytes,storedTotal,error)) return {};
        if(!tiffLowBitDecodeCheck(tiff,error)) return {};
        const auto pixels=static_cast<std::size_t>(width)*height;
        // Reserve destination storage first so capacity/disconnect fails before decoding,
        // and libtiff decodes into it before in-place ABGR->RGBA reordering (zero payload copy).
        auto reserved = builder.reserve<std::uint32_t>(pixels);
        if (!reserved) {
            frameError = reserved.error();
            error = QStringLiteral("Could not allocate TIFF raster storage.");
            return {};
        }
        GraphicsWriteRegion<std::uint32_t> raster = std::move(reserved).value();
        if(!TIFFReadRGBAImageOriented(tiff,width,height,raster.data(),ORIENTATION_TOPLEFT,1)) {error="Could not decode TIFF color layout.";return {};}
        auto* rgba=reinterpret_cast<std::uint8_t*>(raster.data());
        for(std::size_t i=0;i<pixels;++i) {
            const uint32_t packed=raster[i];
            rgba[i*4]=static_cast<std::uint8_t>(TIFFGetR(packed)); rgba[i*4+1]=static_cast<std::uint8_t>(TIFFGetG(packed));
            rgba[i*4+2]=static_cast<std::uint8_t>(TIFFGetB(packed)); rgba[i*4+3]=static_cast<std::uint8_t>(TIFFGetA(packed));
        }
        GraphicsSpan<std::uint32_t> u32Span = builder.seal(std::move(raster));
        return {GraphicsFrameAssembler::asBytes(u32Span), static_cast<int>(width), static_cast<int>(height),
                static_cast<std::size_t>(width) * 4U, GraphicsPixelFormat::RGBa8};
    }
    if (format == GraphicsPixelFormat::Unknown) {
        error = QStringLiteral("Unsupported TIFF sample layout: %1 bits, sample format %2, %3 channels. No lossy conversion was performed.").arg(bits).arg(sampleFormat).arg(samples);
        return {};
    }
    const bool rotated = orientation >= ORIENTATION_LEFTTOP;
    const uint32_t outWidth = rotated ? height : width, outHeight = rotated ? width : height;
    const std::size_t componentBytes = bits / 8U, pixelBytes = grayAlpha ? 4U : componentBytes * samples;
    if (!width || !height || orientation < 1 || orientation > 8
        || (planar != PLANARCONFIG_CONTIG && planar != PLANARCONFIG_SEPARATE)
        || outWidth > static_cast<uint32_t>((std::numeric_limits<int>::max)()) / pixelBytes
        || outHeight > static_cast<uint32_t>((std::numeric_limits<int>::max)())
        || static_cast<std::uint64_t>(outWidth) * pixelBytes
            > (std::numeric_limits<std::size_t>::max)() / outHeight) {
        error = QStringLiteral("Invalid TIFF dimensions or orientation."); return {};
    }
    if (!tiffStoredDataCoversPage(tiff, fileBytes, storedTotal, error)) return {};
    const std::size_t size = static_cast<std::size_t>(outWidth) * pixelBytes * outHeight;
    auto reserved = builder.reserve<std::uint8_t>(size, componentBytes);
    if (!reserved) {
        frameError = reserved.error();
        error = QStringLiteral("Could not allocate TIFF page storage.");
        return {};
    }
    GraphicsWriteRegion<std::uint8_t> storage = std::move(reserved).value();
    // GE frames carry no polarity field and larger samples are brighter, so an unsigned
    // MINISWHITE mono page (stored sample 0 is white) loads as maximum-sample. Signed and
    // float pages have no white point and keep their samples, as do MINISBLACK/color pages.
    // The low-bit RGBA path above already returns min-is-black through libtiff.
    const bool invertMono = photo == PHOTOMETRIC_MINISWHITE
        && (format == GraphicsPixelFormat::Mono8 || format == GraphicsPixelFormat::Mono16
            || format == GraphicsPixelFormat::Mono32 || format == GraphicsPixelFormat::Data64);
    const auto store = [&](uint32_t x, uint32_t y, uint16_t component, const unsigned char* value) {
        uint32_t dx=x, dy=y;
        switch (orientation) {
        case ORIENTATION_TOPRIGHT: dx=width-1-x; break;
        case ORIENTATION_BOTRIGHT: dx=width-1-x; dy=height-1-y; break;
        case ORIENTATION_BOTLEFT: dy=height-1-y; break;
        case ORIENTATION_LEFTTOP: dx=y; dy=x; break;
        case ORIENTATION_RIGHTTOP: dx=height-1-y; dy=x; break;
        case ORIENTATION_RIGHTBOT: dx=height-1-y; dy=width-1-x; break;
        case ORIENTATION_LEFTBOT: dx=y; dy=width-1-x; break;
        default: break;
        }
        unsigned char* destination = storage.data() + (static_cast<std::size_t>(dy)*outWidth+dx)*pixelBytes;
        if (grayAlpha) {
            if (component == 0)
                destination[0] = destination[1] = destination[2] = *value;
            else
                destination[3] = *value;
            return;
        }
        destination += component*componentBytes;
        std::memcpy(destination, value, componentBytes);
        if (invertMono) {
            switch (componentBytes) {
            case 1:
                destination[0] = static_cast<unsigned char>((std::numeric_limits<std::uint8_t>::max)() - destination[0]);
                break;
            case 2: {
                std::uint16_t sample = 0;
                std::memcpy(&sample, destination, sizeof(sample));
                sample = static_cast<std::uint16_t>((std::numeric_limits<std::uint16_t>::max)() - sample);
                std::memcpy(destination, &sample, sizeof(sample));
                break;
            }
            case 4: {
                std::uint32_t sample = 0;
                std::memcpy(&sample, destination, sizeof(sample));
                sample = (std::numeric_limits<std::uint32_t>::max)() - sample;
                std::memcpy(destination, &sample, sizeof(sample));
                break;
            }
            case 8: {
                std::uint64_t sample = 0;
                std::memcpy(&sample, destination, sizeof(sample));
                sample = (std::numeric_limits<std::uint64_t>::max)() - sample;
                std::memcpy(destination, &sample, sizeof(sample));
                break;
            }
            default:
                break;
            }
        }
    };
    const uint16_t planes = planar == PLANARCONFIG_SEPARATE ? samples : 1;
    const uint16_t lineComponents = planar == PLANARCONFIG_SEPARATE ? 1 : samples;
    if (TIFFIsTiled(tiff)) {
        uint32_t tw=0, th=0; TIFFGetField(tiff, TIFFTAG_TILEWIDTH, &tw); TIFFGetField(tiff, TIFFTAG_TILELENGTH, &th);
        const tmsize_t tileBytes=TIFFTileSize(tiff), rowBytes=TIFFTileRowSize(tiff);
        if (!tw || !th || tileBytes <= 0 || rowBytes <= 0 || static_cast<std::size_t>(rowBytes)<static_cast<std::size_t>(tw)*lineComponents*componentBytes
            || static_cast<std::size_t>(rowBytes)*th>static_cast<std::size_t>(tileBytes)) { error="Invalid TIFF tile layout."; return {}; }
        std::vector<unsigned char> tile(static_cast<std::size_t>(tileBytes));
        for (uint16_t p=0;p<planes;++p) for(uint32_t y=0;y<height;y+=th) for(uint32_t x=0;x<width;x+=tw) {
            if (TIFFReadTile(tiff,tile.data(),x,y,0,p)<tileBytes) { error="Could not decode TIFF tile."; return {}; }
            for(uint32_t yy=0; yy<std::min(th,height-y); ++yy) for(uint32_t xx=0; xx<std::min(tw,width-x); ++xx)
                for(uint16_t c=0;c<lineComponents;++c) store(x+xx,y+yy,planes>1?p:c,tile.data()+yy*static_cast<std::size_t>(rowBytes)+(xx*lineComponents+c)*componentBytes);
        }
    } else {
        const tmsize_t scanBytes=TIFFScanlineSize(tiff);
        if(scanBytes<=0
            || static_cast<std::size_t>(scanBytes)<static_cast<std::size_t>(width)*lineComponents*componentBytes) { error="Invalid TIFF scanline layout."; return {}; }
        std::vector<unsigned char> line(static_cast<std::size_t>(scanBytes));
        for(uint16_t p=0;p<planes;++p) for(uint32_t y=0;y<height;++y) {
            if(TIFFReadScanline(tiff,line.data(),y,p)<0) { error="Could not decode TIFF scanline."; return {}; }
            for(uint32_t x=0;x<width;++x) for(uint16_t c=0;c<lineComponents;++c)
                store(x,y,planes>1?p:c,line.data()+(x*lineComponents+c)*componentBytes);
        }
    }
    if (format == GraphicsPixelFormat::RGBa8 || format == GraphicsPixelFormat::RGBa16) {
        uint16_t extraCount = 0;
        uint16_t* extraKinds = nullptr;
        if (TIFFGetField(tiff, TIFFTAG_EXTRASAMPLES, &extraCount, &extraKinds)
            && extraCount == 1 && extraKinds && extraKinds[0] == EXTRASAMPLE_ASSOCALPHA) {
            if (format == GraphicsPixelFormat::RGBa8)
                straightenTiffAlpha<std::uint8_t>(storage.data(), size);
            else
                straightenTiffAlpha<std::uint16_t>(storage.data(), size);
        }
    }
    GraphicsStoredImage stored;
    stored.samples = builder.seal(std::move(storage));
    stored.width = static_cast<int>(outWidth);
    stored.height = static_cast<int>(outHeight);
    stored.stride = static_cast<std::size_t>(outWidth) * pixelBytes;
    stored.format = format;
    stored.rgbWithUnknown = rgbWithUnknown && (format == GraphicsPixelFormat::RGB8 || format == GraphicsPixelFormat::RGB16);
    return stored;
}

GraphicsFrameFileLoadResult loadTiff(const QString& path, GraphicsFrameContext& context)
{
#ifdef _WIN32
    TIFF* handle = TIFFOpenW(reinterpret_cast<const wchar_t*>(path.utf16()), "r");
#else
    const QByteArray encoded = QFile::encodeName(path); TIFF* handle=TIFFOpen(encoded.constData(),"r");
#endif
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(handle, &TIFFClose);
    if (!tiff) return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::OpenFailed, QStringLiteral("Could not open TIFF."));
    GraphicsFrameFileLoadResult result; result.kind=GraphicsSceneFileKind::GraphicsFrameFile;
    GraphicsFrameAssembler builder(context);
    GraphicsFileIO::setFileMetadata(builder, path, GraphicsFrameComponent::Image);
    const std::string group = "file:" + builder.metadata().sourceName;
    const auto fileBytes = static_cast<std::uint64_t>((std::max<qint64>)(0, QFileInfo(path).size()));
    std::uint64_t storedTotal=0;
    std::size_t page=0;
    do {
        QString error;
        GraphicsFrameError frameError = GraphicsFrameError::NoError;
        const auto image=loadTiffPage(tiff.get(),builder,fileBytes,storedTotal,error,frameError);
        if(!image) {
            return GraphicsFrameFileLoadResult::frameFailure(
                frameError, QStringLiteral("TIFF page %1: %2").arg(page+1).arg(error),
                GraphicsSceneFileKind::GraphicsFrameFile, GraphicsSceneFileError::DecodeFailed);
        }
        char* title=nullptr; TIFFGetField(tiff.get(),TIFFTAG_PAGENAME,&title);
        const std::string name=title && *title ? std::string(title) : "Image "+std::to_string(page+1);
        addGraphicsImage(builder,"image."+std::to_string(page),image,name,group);
        ++page;
        if (TIFFLastDirectory(tiff.get())) break;
        if (!TIFFReadDirectory(tiff.get())) return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,QStringLiteral("Could not decode the next TIFF directory."));
    } while(true);
    builder.metadata().cohortId = group;
    auto published = std::move(builder).publish();
    if (!published) {
        return GraphicsFrameFileLoadResult::frameFailure(
            published.error(), QStringLiteral("Invalid TIFF frame."),
            GraphicsSceneFileKind::GraphicsFrameFile, GraphicsSceneFileError::InvalidData);
    }
    result.frame = std::move(published).value();
    return result;
}
#endif

std::uint32_t little32(const unsigned char* data) noexcept
{
    return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U)
        | (static_cast<std::uint32_t>(data[2]) << 16U) | (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint16_t big16(const unsigned char* data) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) | data[1]);
}

std::uint16_t little16(const unsigned char* data) noexcept
{
    return static_cast<std::uint16_t>(data[0] | (static_cast<std::uint16_t>(data[1]) << 8U));
}

bool validateBmpFile(const QString& path, QString& diagnostic)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { diagnostic = QStringLiteral("Could not open the BMP file."); return false; }
    const qint64 fileSize = file.size();
    if (fileSize < 26) { diagnostic = QStringLiteral("The BMP header is incomplete."); return false; }
    unsigned char header[54]{};
    unsigned char prefix[18]{};
    if (file.read(reinterpret_cast<char*>(prefix), 18) != 18) {
        diagnostic = QStringLiteral("The BMP header is incomplete."); return false;
    }
    const std::uint32_t pixelOffset = little32(prefix + 10);
    const std::uint32_t dibSize = little32(prefix + 14);
    // The sizes between the 12-byte core header and the 40-byte header have another field layout.
    if ((dibSize != 12U && dibSize < 40U) || static_cast<qint64>(14U) + dibSize > fileSize) {
        diagnostic = QStringLiteral("The BMP DIB header is invalid."); return false;
    }
    const int headerBytes = dibSize == 12U ? 26 : 54;
    if (fileSize < headerBytes || !file.seek(0)
        || file.read(reinterpret_cast<char*>(header), headerBytes) != headerBytes) {
        diagnostic = QStringLiteral("The BMP header is incomplete."); return false;
    }
    std::int64_t width = 0, heightSigned = 0;
    std::uint16_t planes = 1, bpp = 0;
    std::uint32_t compression = 0;
    std::uint32_t imageSize = 0;
    if (dibSize == 12U) {
        width = little16(header + 18);
        heightSigned = little16(header + 20);
        planes = little16(header + 22);
        bpp = little16(header + 24);
    } else {
        width = static_cast<std::int32_t>(little32(header + 18));
        heightSigned = static_cast<std::int32_t>(little32(header + 22));
        planes = little16(header + 26);
        bpp = little16(header + 28);
        compression = little32(header + 30);
        imageSize = little32(header + 34);
    }
    if (width <= 0 || heightSigned == 0 || heightSigned == (std::numeric_limits<std::int32_t>::min)()
        || width > (std::numeric_limits<int>::max)() || planes != 1) {
        diagnostic = QStringLiteral("The BMP dimensions or plane count are invalid."); return false;
    }
    if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        diagnostic = QStringLiteral("The BMP bit depth is unsupported."); return false;
    }
    const std::int64_t height = heightSigned < 0 ? -heightSigned : heightSigned;
    if (height > (std::numeric_limits<std::int32_t>::max)()) {
        diagnostic = QStringLiteral("The BMP dimensions are unsupported."); return false;
    }
    if (static_cast<qint64>(pixelOffset) < static_cast<qint64>(14U) + dibSize
        || static_cast<qint64>(pixelOffset) > fileSize) {
        diagnostic = QStringLiteral("The BMP pixel data offset is outside the file."); return false;
    }
    if (compression != 0 && compression != 1 && compression != 2 && compression != 3 && compression != 6) {
        diagnostic = QStringLiteral("The BMP compression is unsupported."); return false;
    }
    if ((compression == 1 && bpp != 8) || (compression == 2 && bpp != 4)
        || ((compression == 3 || compression == 6) && bpp != 16 && bpp != 32)) {
        diagnostic = QStringLiteral("The BMP compression does not match its bit depth."); return false;
    }
    const std::uint64_t rowBits = static_cast<std::uint64_t>(width) * bpp;
    if (rowBits > (std::numeric_limits<std::uint64_t>::max)() - 31U) {
        diagnostic = QStringLiteral("The BMP row size overflows."); return false;
    }
    const std::uint64_t rowBytes = ((rowBits + 31U) / 32U) * 4U;
    if (rowBytes != 0 && static_cast<std::uint64_t>(height) > (std::numeric_limits<std::uint64_t>::max)() / rowBytes) {
        diagnostic = QStringLiteral("The BMP pixel size overflows."); return false;
    }
    const std::uint64_t decodedBytes = rowBytes * static_cast<std::uint64_t>(height);
    const std::uint64_t available = static_cast<std::uint64_t>(fileSize - pixelOffset);
    const std::uint64_t fileLimit = static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / 4U;
    if (static_cast<std::uint64_t>(width) > fileLimit / static_cast<std::uint64_t>(height)) {
        diagnostic = QStringLiteral("The BMP dimensions exceed addressable memory."); return false;
    }
    if (compression == 1 || compression == 2) {
        if (imageSize != 0 && imageSize > available) {
            diagnostic = QStringLiteral("The BMP compressed payload is truncated."); return false;
        }
        const std::uint64_t compressed = imageSize != 0 ? imageSize : available;
        if (compressed == 0 || decodedBytes > compressed * 128U) {
            diagnostic = QStringLiteral("The BMP RLE payload is too small for the declared image."); return false;
        }
        return true;
    }
    if (decodedBytes > available) {
        diagnostic = QStringLiteral("The BMP pixel payload is truncated."); return false;
    }
    if (imageSize != 0U
        && (imageSize < decodedBytes || imageSize > decodedBytes + 3U)) {
        diagnostic = QStringLiteral("The BMP image dimensions contradict its stored pixel payload."); return false;
    }
    return true;
}

bool validateJpegFile(const QString& path, QString& diagnostic)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { diagnostic = QStringLiteral("Could not open the JPEG file."); return false; }
    const std::uint64_t fileSize = static_cast<std::uint64_t>((std::max<qint64>)(0, file.size()));
    auto readByte = [&](unsigned char& value) -> bool {
        return file.read(reinterpret_cast<char*>(&value), 1) == 1;
    };
    unsigned char first = 0, second = 0;
    if (!readByte(first) || !readByte(second)) {
        diagnostic = QStringLiteral("The JPEG header is incomplete."); return false;
    }
    bool sawFrame = false;
    while (true) {
        unsigned char marker = 0;
        if (!readByte(marker)) break;
        if (marker == 0xFF) {
            while (marker == 0xFF && readByte(marker)) {}
            if (marker == 0xFF) continue;
        } else {
            continue;
        }
        if (marker == 0xD9 || marker == 0x00) break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (marker >= 0x80 && marker <= 0xBF) continue;
        unsigned char lengthBytes[2]{};
        if (file.read(reinterpret_cast<char*>(lengthBytes), 2) != 2) {
            diagnostic = QStringLiteral("The JPEG segment length is truncated."); return false;
        }
        const std::uint16_t length = big16(lengthBytes);
        if (length < 2) { diagnostic = QStringLiteral("The JPEG segment length is invalid."); return false; }
        const qint64 payloadSize = static_cast<qint64>(length) - 2;
        const qint64 remaining = file.size() - file.pos();
        if (remaining < payloadSize) {
            diagnostic = QStringLiteral("The JPEG segment extends past the file."); return false;
        }
        const bool isFrame = (marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7)
            || (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF);
        if (isFrame) {
            if (payloadSize < 6) { diagnostic = QStringLiteral("The JPEG frame header is invalid."); return false; }
            unsigned char frame[6]{};
            if (file.read(reinterpret_cast<char*>(frame), 6) != 6) {
                diagnostic = QStringLiteral("The JPEG frame header is truncated."); return false;
            }
            const std::uint16_t height = big16(frame + 1);
            const std::uint16_t width = big16(frame + 3);
            if (width == 0 || height == 0) {
                diagnostic = QStringLiteral("The JPEG dimensions are invalid."); return false;
            }
            const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
            const std::uint64_t minimumBytes = (pixels + 511U) / 512U;
            if (minimumBytes > fileSize) {
                diagnostic = QStringLiteral("The JPEG dimensions cannot fit within the stored scan data."); return false;
            }
            if (pixels > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / 4U) {
                diagnostic = QStringLiteral("The JPEG dimensions exceed addressable memory."); return false;
            }
            sawFrame = true;
            if (payloadSize > 6) file.seek(file.pos() + payloadSize - 6);
        } else if (marker == 0xDA) {
            break;
        } else {
            file.seek(file.pos() + payloadSize);
        }
        if (file.pos() > file.size()) break;
    }
    if (!sawFrame) {
        diagnostic = QStringLiteral("The JPEG file has no valid frame header."); return false;
    }
    return true;
}

bool prevalidateImageFile(const QString& path, QString& diagnostic)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return true;
    unsigned char magic[2]{};
    const qint64 got = file.read(reinterpret_cast<char*>(magic), 2);
    file.close();
    if (got < 2) return true;
    if (magic[0] == 'B' && magic[1] == 'M') return validateBmpFile(path, diagnostic);
    if (magic[0] == 0xFF && magic[1] == 0xD8) return validateJpegFile(path, diagnostic);
    return true;
}

struct DirectQtDecodeSpec
{
    GraphicsPixelFormat pixelFormat = GraphicsPixelFormat::Unknown;
    int bitsPerPixel = 0;
    bool inPlaceBgraToRgba = false;
    bool opaqueAlpha = false;
};

bool directQtDecodeSpec(const QImage::Format qFormat, DirectQtDecodeSpec& spec) noexcept
{
    switch (qFormat)
    {
    case QImage::Format_Grayscale8:
        spec = {GraphicsPixelFormat::Mono8, 8, false, false};
        return true;
    case QImage::Format_Grayscale16:
        spec = {GraphicsPixelFormat::Mono16, 16, false, false};
        return true;
    case QImage::Format_RGB888:
        spec = {GraphicsPixelFormat::RGB8, 24, false, false};
        return true;
    case QImage::Format_BGR888:
        spec = {GraphicsPixelFormat::BGR8, 24, false, false};
        return true;
    case QImage::Format_RGBA8888:
        spec = {GraphicsPixelFormat::RGBa8, 32, false, false};
        return true;
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32:
        if (QSysInfo::ByteOrder != QSysInfo::LittleEndian)
        {
            return false;
        }
        spec = {GraphicsPixelFormat::RGBa8, 32, true, qFormat == QImage::Format_RGB32};
        return true;
    default:
        return false;
    }
}

GraphicsStoredImage tryDirectQtDecode(
    QImageReader& reader,
    GraphicsFrameAssembler& builder,
    bool& attempted,
    GraphicsFrameError& frameError,
    QString& diagnostic)
{
    attempted = false;
    frameError = GraphicsFrameError::NoError;
    if (reader.transformation() != QImageIOHandler::TransformationNone)
    {
        return {};
    }
    const QSize size = reader.size();
    const QImage::Format qFormat = reader.imageFormat();
    DirectQtDecodeSpec spec;
    if (!size.isValid() || size.width() <= 0 || size.height() <= 0
        || !directQtDecodeSpec(qFormat, spec))
    {
        return {};
    }

    const auto width = static_cast<std::size_t>(size.width());
    const auto height = static_cast<std::size_t>(size.height());
    const auto bpp = static_cast<std::size_t>(spec.bitsPerPixel);
    if (width > ((std::numeric_limits<std::size_t>::max)() - 31U) / bpp)
    {
        return {};
    }
    const std::size_t stride = ((width * bpp + 31U) / 32U) * 4U;
    if (stride == 0U || stride > static_cast<std::size_t>((std::numeric_limits<int>::max)())
        || height > (std::numeric_limits<std::size_t>::max)() / stride)
    {
        return {};
    }

    attempted = true;
    // The region is wrapped as a QImage, whose scanline code assumes 32-bit aligned data.
    auto reserved = builder.reserve<std::uint8_t>(stride * height, alignof(std::uint32_t));
    if (!reserved)
    {
        frameError = reserved.error();
        diagnostic = QStringLiteral("Could not allocate image storage.");
        return {};
    }
    GraphicsWriteRegion<std::uint8_t> region = std::move(reserved).value();
    QImage target(region.data(), size.width(), size.height(), static_cast<qsizetype>(stride), qFormat);
    if (!reader.read(&target) || target.isNull())
    {
        diagnostic = reader.errorString();
        return {};
    }

    if (target.constBits() == region.data()
        && target.width() == size.width()
        && target.height() == size.height()
        && target.bytesPerLine() == static_cast<qsizetype>(stride)
        && target.format() == qFormat)
    {
        if (spec.inPlaceBgraToRgba)
        {
            for (std::size_t y = 0; y < height; ++y)
            {
                std::uint8_t* row = region.data() + y * stride;
                for (std::size_t x = 0; x < width; ++x)
                {
                    std::swap(row[x * 4U], row[x * 4U + 2U]);
                    if (spec.opaqueAlpha)
                    {
                        row[x * 4U + 3U] = 255U;
                    }
                }
            }
        }
        return {builder.seal(std::move(region)), size.width(), size.height(), stride, spec.pixelFormat};
    }

    // The Qt plugin reallocated target; release the unused write region and convert once.
    region = {};
    auto converted = graphicsImageFromQImage(builder, target);
    if (!converted)
    {
        frameError = converted.error();
        diagnostic = QStringLiteral("Unsupported image pixel format.");
        return {};
    }
    return std::move(converted).value();
}
}

bool GraphicsInputFileLoader::isImageFile(const QString& filePath)
{
    return GraphicsLoadFormatPlan::isImageRoute(
        GraphicsLoadFormatPlan::routeForPath(filePath, GraphicsLoadFormatPlan::Context::File));
}

GraphicsFrameFileLoadResult GraphicsInputFileLoader::loadFrame(
    const QString& filePath,
    GraphicsFrameContext& context)
{
    const auto route = GraphicsLoadFormatPlan::routeForPath(filePath, GraphicsLoadFormatPlan::Context::File);
    if (route == GraphicsLoadFormatPlan::Route::Tiff) {
#ifdef GRAPHICSENGINE_HAS_TIFF
        // Sizes are proven against file content first; this only reports genuine
        // inputs larger than available memory (overcommitting platforms may abort).
        try {
            return loadTiff(filePath, context);
        } catch (const std::bad_alloc&) {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                QStringLiteral("Not enough memory to decode the TIFF file."));
        } catch (const std::exception&) {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                QStringLiteral("The TIFF decoder failed."));
        }
#else
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedExtension,QStringLiteral("TIFF support is unavailable."));
#endif
    }
    if (route == GraphicsLoadFormatPlan::Route::Image && QFileInfo(filePath).suffix().compare(
        QStringLiteral("pnm"), Qt::CaseInsensitive) == 0)
    {
        // Qt's PPM decoder always returns 8-bit color and scales non-255
        // maxval. The newly supported general PNM color path is the exact
        // 8-bit representation our writer emits. Do not silently change codes.
        QFile file(filePath);
        QByteArray token;
        if (!file.open(QIODevice::ReadOnly)
            || !GraphicsSceneFileLoaderDetail::readPnmToken(file, token)
            || (token != "P3" && token != "P6")
            || !GraphicsSceneFileLoaderDetail::readPnmToken(file, token) // width: Qt owns dimension validation
            || !GraphicsSceneFileLoaderDetail::readPnmToken(file, token) // height
            || !GraphicsSceneFileLoaderDetail::readPnmToken(file, token)) // maxval
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                QStringLiteral("Could not read the color PNM sample range."), GraphicsSceneFileKind::GraphicsFrameFile);
        bool maximumRead = false;
        if (token.toInt(&maximumRead) != 255 || !maximumRead)
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                QStringLiteral("Color PNM requires maxval 255. No lossy conversion was performed."),
                GraphicsSceneFileKind::GraphicsFrameFile);
    }
    QString imageDiagnostic;
    if (!prevalidateImageFile(filePath, imageDiagnostic))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
            imageDiagnostic, GraphicsSceneFileKind::GraphicsFrameFile);
    }
    QImageReader reader(filePath); reader.setAutoTransform(true);
    GraphicsFrameAssembler builder(context);
    bool directAttempted = false;
    GraphicsFrameError directFrameError = GraphicsFrameError::NoError;
    QString directError;
    GraphicsStoredImage native = tryDirectQtDecode(reader, builder, directAttempted, directFrameError, directError);
    if (directAttempted)
    {
        if (!native)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                directFrameError, directError,
                GraphicsSceneFileKind::GraphicsFrameFile, GraphicsSceneFileError::DecodeFailed);
        }
    }
    else
    {
        // QImageReader refuses to allocate more than its process-wide limit (256 MiB by default).
        // A matching image that already exists is filled in place, without that limit.
        QImage image;
        if (reader.size().isValid() && reader.imageFormat() != QImage::Format_Invalid)
        {
            image = QImage(reader.size(), reader.imageFormat());
            if (image.isNull())
            {
                return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                    QStringLiteral("Not enough memory to decode the image."));
            }
        }
        if (!reader.read(&image) || image.isNull())
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed, reader.errorString());
        }
        auto converted = graphicsImageFromQImage(builder, image);
        if (!converted)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                converted.error(), QStringLiteral("Unsupported image pixel format."),
                GraphicsSceneFileKind::GraphicsFrameFile, GraphicsSceneFileError::DecodeFailed);
        }
        native = std::move(converted).value();
    }
    GraphicsFrameFileLoadResult result; result.kind=GraphicsSceneFileKind::GraphicsFrameFile;
    addGraphicsImage(builder,"image",native,"Image");
    GraphicsFileIO::setFileMetadata(builder, filePath, GraphicsFrameComponent::Image);
    auto published = std::move(builder).publish();
    if (!published) {
        return GraphicsFrameFileLoadResult::frameFailure(
            published.error(), QStringLiteral("Invalid image frame."),
            GraphicsSceneFileKind::GraphicsFrameFile, GraphicsSceneFileError::InvalidData);
    }
    result.frame = std::move(published).value();
    return result;
}

QImage GraphicsInputFileLoader::loadImage(const QString& filePath)
{
    auto result=loadFrame(filePath, GraphicsFrameContext::local());
    if(!result.succeeded() || result.frame.images().size()!=1) return {};
    const GraphicsImageReader image(GraphicsImageHandle(result.frame,result.frame.images().front()));
    const auto& info=image.info;
    const bool color=info.family==GraphicsImagePixelFamily::Rgb;
    QImage::Format format=QImage::Format_Invalid;
    if(info.mono(8)) format=QImage::Format_Grayscale8;
    else if(info.mono(16)) format=QImage::Format_Grayscale16;
    else if(info.raster()) format=info.bgr ? QImage::Format_BGR888 : QImage::Format_RGB888;
    else if(info.rgba32()) format=QImage::Format_RGBA8888;
    else if(color && info.componentBits==16 && info.alpha) format=QImage::Format_RGBA64;
    else if(color && info.componentBits==16) {
        QImage rgbImage(image.width,image.height,QImage::Format_RGBX64);
        const std::size_t pixelBytes = static_cast<std::size_t>(info.componentCount) * 2U;
        for(int y=0;y<image.height;++y) {
            auto* target=reinterpret_cast<QRgba64*>(rgbImage.scanLine(y));
            const auto* line=image.data()+static_cast<std::size_t>(y)*image.stride;
            for(int x=0;x<image.width;++x) {
                std::uint16_t channels[3]; std::memcpy(channels,line+static_cast<std::size_t>(x)*pixelBytes,6);
                target[x]=QRgba64::fromRgba64(channels[0],channels[1],channels[2],65535);
            }
        }
        return rgbImage;
    }
    else if (color && info.componentBits==8 && !info.alpha && info.componentCount==4) {
        QImage rgbImage(image.width,image.height,QImage::Format_RGB888);
        for(int y=0;y<image.height;++y) {
            const auto* source=image.data()+static_cast<std::size_t>(y)*image.stride;
            auto* target=rgbImage.scanLine(y);
            for(int x=0;x<image.width;++x) std::memcpy(target+static_cast<std::size_t>(x)*3U,
                                                       source+static_cast<std::size_t>(x)*4U,3);
        }
        return rgbImage;
    }
    else return {};
    return QImage(image.data(),image.width,image.height,image.stride,format).copy();
}
