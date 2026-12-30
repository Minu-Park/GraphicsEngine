#include "GraphicsSceneFileLoaderDetail.h"
#include "GraphicsInputFileLoader.h"
#include "GraphicsLoadFormatPlan.h"
#include "GraphicsFileIOUtilities.h"

#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/range/GeometryRangeBuilder.h"

#include "engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h"
#include "GraphicsSceneFileIO.h"
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
#include "engine/VtkOutputRouting.h"
#endif

#include <QFile>
#include <QFileInfo>
#include <QList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace GraphicsSceneFileLoaderDetail
{
using GraphicsLoadFormatPlan::Context;
using GraphicsLoadFormatPlan::Route;

GraphicsFrameFileLoadResult finishGeometryLoad(
    GraphicsFrameContext& context, GraphicsFrameAssembler& builder, const QString& path)
{
    const bool isSurface = !builder.content().surfaces.empty();
    const auto kind = isSurface ? GraphicsSceneFileKind::SurfaceMesh : GraphicsSceneFileKind::PointCloud;
    setFileMetadata(builder, path, isSurface ? GraphicsFrameComponent::Surface : GraphicsFrameComponent::PointCloud);
    const auto refused = [&](const GraphicsFrameError error) {
        return GraphicsFrameFileLoadResult::frameFailure(
            error, isSurface ? QStringLiteral("The surface mesh frame is invalid.")
                             : QStringLiteral("The point cloud frame is invalid."), kind);
    };
    auto geometry = std::move(builder).publish();
    if (!geometry) return refused(geometry.error());
    GraphicsFrameFileLoadResult result;
    result.kind = kind;
    result.frame = std::move(geometry).value();

    GraphicsFrameAssembler organized(context);
    organized.revise(result.frame);
    auto grid = isSurface
        ? GeometryRangeBuilder::restoreGrid(organized, GraphicsSurfaceHandle(result.frame, result.frame.surfaces().front()))
        : GeometryRangeBuilder::restoreGrid(
              organized, GraphicsPointCloudHandle(result.frame, result.frame.pointClouds().front()));
    if (!grid)
    {
        if (grid.error() == GraphicsFrameError::InvalidInput) return result;
        return GraphicsFrameFileLoadResult::frameFailure(
            grid.error(), QStringLiteral("Could not admit the restored range storage."), kind);
    }
    addGraphicsRange(organized, "range", std::move(grid).value(), "Range", kImportedGeometryGroup);
    auto& content = organized.content();
    GraphicsResourceDescriptor& range = content.ranges.back().descriptor;
    // The triangles only tell that the points are a grid.
    if (isSurface) addGraphicsOrigins(range, content.surfaces.front().payload);
    else addGraphicsOrigins(range, content.pointClouds.front().payload);
    (isSurface ? content.surfaces.front().descriptor : content.pointClouds.front().descriptor).sourceGridResourceId = "range";
    auto published = std::move(organized).publish();
    if (!published) return refused(published.error());
    result.frame = std::move(published).value();
    return result;
}

GraphicsFrameFileLoadResult loadXyz(const QString& path, GraphicsFrameContext& context)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::OpenFailed, file.errorString());

    std::vector<double> xyz;
    while (!file.atEnd())
    {
        const QByteArray line = file.readLine().simplified();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const auto coordinates = line.split(' ');
        if (coordinates.size() != 3)
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                QStringLiteral("An XYZ row must contain three coordinates."));
        for (const auto& coordinate : coordinates)
        {
            bool ok = false;
            const double value = coordinate.toDouble(&ok);
            if (!ok || !std::isfinite(value))
                return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                    QStringLiteral("An XYZ coordinate is not a finite number."));
            xyz.push_back(value);
        }
    }
    if (file.error() != QFileDevice::NoError)
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed, file.errorString());
    if (xyz.empty())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
            QStringLiteral("The XYZ file did not contain any points."));
    }
    GraphicsFrameAssembler builder(context);
    auto adopted = builder.adopt(std::move(xyz));
    if (!adopted)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            adopted.error(),
            QStringLiteral("Could not allocate XYZ storage."),
            GraphicsSceneFileKind::PointCloud,
            GraphicsSceneFileError::DecodeFailed);
    }
    PointCloudData cloud;
    cloud.pointCount = adopted.value().size() / 3U;
    GraphicsResourceSamples(builder, "point-cloud", kImportedGeometryGroup, cloud).addXyz(adopted.value(), cloud);
    builder.addPointCloud("point-cloud", std::move(cloud), "Point Cloud", kImportedGeometryGroup);
    return finishGeometryLoad(context, builder, path);
}

bool readPgmToken(QFile& file, QByteArray& token)
{
    token.clear();
    char character = 0;
    while (file.getChar(&character))
    {
        if (character == '#')
        {
            file.readLine();
            continue;
        }
        if (!QChar::fromLatin1(character).isSpace())
        {
            token.append(character);
            break;
        }
    }
    if (token.isEmpty())
    {
        return false;
    }
    while (file.getChar(&character))
    {
        if (character == '#')
        {
            file.readLine();
            break;
        }
        if (QChar::fromLatin1(character).isSpace())
        {
            break;
        }
        token.append(character);
    }
    return true;
}

/** @brief Checks calibration before allocating the common depth-frame buffers. */
bool validDepthImportOptions(const DepthRasterImportOptions& options)
{
    return std::isfinite(options.xPitchMm) && std::isfinite(options.yPitchMm)
        && std::isfinite(options.zScaleMmPerUnit) && std::isfinite(options.zOffsetMm)
        && options.xPitchMm > 0.0 && options.yPitchMm > 0.0;
}

/** @brief Reports the shared calibration failure without changing decoder error ordering. */
GraphicsFrameFileLoadResult invalidDepthImportOptions()
{
    return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                   QStringLiteral("Depth import scale and pitch values must be finite and positive where required."),
                   GraphicsSceneFileKind::DepthRaster);
}

/**
 * @brief Returns `width * height` when every depth-raster buffer can index it, otherwise 0.
 * @details This is an addressability check, not a size policy: no fixed sample or byte
 *          cap applies. Decoders separately prove the declared size against file content.
 */
std::size_t checkedDepthSampleCount(const int width, const int height) noexcept
{
    if (width <= 0 || height <= 0) return 0U;
    const std::uint64_t samples = static_cast<std::uint64_t>(width)
        * static_cast<std::uint64_t>(height);
    // RangeFrame vectors use size_t; a 16-bit PGM payload is one QByteArray of 2 bytes/sample.
    const std::uint64_t limit = (std::min)(
        static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)() / sizeof(float)),
        static_cast<std::uint64_t>((std::numeric_limits<qsizetype>::max)() / 2));
    return samples > limit ? 0U : static_cast<std::size_t>(samples);
}

/** @brief Reports dimensions that no depth-raster buffer can address. */
GraphicsFrameFileLoadResult unaddressableDepthRaster()
{
    return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedDimensions,
                   QStringLiteral("The depth raster dimensions exceed addressable memory."),
                   GraphicsSceneFileKind::DepthRaster);
}

/** @brief Reports a declared size that the file content cannot hold. */
GraphicsFrameFileLoadResult depthPayloadIncomplete(const QString& diagnostic)
{
    return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed, diagnostic,
                                                GraphicsSceneFileKind::DepthRaster);
}

/** @brief Reports the significant bits needed to represent an unscaled sample maximum. */
std::uint8_t bitsForMaximumSample(const int maximum) noexcept
{
    std::uint8_t bits = 0;
    for (unsigned value = static_cast<unsigned>((std::max)(maximum, 0)); value != 0U; value >>= 1U)
    {
        ++bits;
    }
    return bits;
}

GraphicsFrameError DepthRasterSamples::reserve(GraphicsFrameAssembler& builder, const std::size_t count, const bool twoBytes)
{
    const auto open = [&](auto& region, auto reserved) {
        if (!reserved) return reserved.error();
        region = std::move(reserved).value();
        return GraphicsFrameError::NoError;
    };
    return twoBytes ? open(m_words, builder.reserve<std::uint16_t>(count))
                    : open(m_bytes, builder.reserve<std::uint8_t>(count));
}

GraphicsFrameFileLoadResult depthStorageRefused(const GraphicsFrameError error)
{
    return GraphicsFrameFileLoadResult::frameFailure(
        error, QStringLiteral("Could not allocate depth raster storage."),
        GraphicsSceneFileKind::DepthRaster, GraphicsSceneFileError::DecodeFailed);
}

GraphicsFrameFileLoadResult finishDepthRaster(
    GraphicsFrameAssembler& builder,
    const QString& filePath,
    const int width,
    const int height,
    const std::uint8_t significantBits,
    const DepthRasterImportOptions& options,
    DepthRasterSamples&& samples)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = options.xPitchMm;
    frame.yScale = options.yPitchMm;
    frame.z.scale = options.zScaleMmPerUnit;
    frame.z.offset = options.zOffsetMm;
    if (options.hasInvalidRawValue) frame.z.invalidValue = options.invalidRawValue;
    frame.rangeField = {
        "file.depth", "Depth", "mm",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        significantBits};
    frame.sensorType = "Depth raster";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();
    GraphicsResourceSamples added(builder, "range", {}, width, height);
    const auto addHeights = [&](auto& region) {
        added.add(builder.seal(std::move(region)), GraphicsChannelRole::CoordinateC, frame.z.samples);
    };
    if (samples.m_words.isOpen()) addHeights(samples.m_words);
    else addHeights(samples.m_bytes);
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    builder.addRange("range", std::move(frame), "Range");
    setFileMetadata(builder, filePath, GraphicsFrameComponent::Range);
    auto published = std::move(builder).publish();
    if (!published)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            published.error(),
            QStringLiteral("The depth raster frame is invalid."),
            GraphicsSceneFileKind::DepthRaster);
    }
    result.frame = std::move(published).value();
    return result;
}

GraphicsFrameFileLoadResult loadPgmRaster(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::OpenFailed,
                        QStringLiteral("The PGM file could not be opened."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    QByteArray token;
    if (!readPgmToken(file, token))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The PGM header is incomplete."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    const QByteArray magic = token;
    if (magic != "P2" && magic != "P5")
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedChannels,
                        QStringLiteral("Only grayscale PGM/PNM input is supported."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    auto readPositiveInt = [&file](int& value) {
        QByteArray valueToken;
        if (!readPgmToken(file, valueToken)) return false;
        bool ok = false;
        value = valueToken.toInt(&ok);
        return ok && value > 0;
    };
    int width = 0;
    int height = 0;
    int maximum = 0;
    if (!readPositiveInt(width) || !readPositiveInt(height) || !readPositiveInt(maximum)
        || maximum > 65535)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The PGM dimensions or sample range is invalid."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    // P5 reads row-by-row into a single scanline buffer; P2 parses directly into builder storage.
    const bool ascii = magic == "P2";
    const qsizetype bytesPerSample = maximum > 255 ? 2 : 1;
    const std::size_t sampleCount = checkedDepthSampleCount(width, height);
    if (sampleCount == 0U)
    {
        return unaddressableDepthRaster();
    }

    // The header is untrusted: prove that the file holds the declared samples before any
    // sample buffer is allocated. Large genuine files pass; no fixed size cap applies.
    // P5 needs the exact payload; each P2 sample needs a digit and a separator.
    const qint64 remainingBytes = (std::max<qint64>)(0, file.size() - file.pos());
    const std::uint64_t minimumPayload = ascii
        ? static_cast<std::uint64_t>(sampleCount) * 2U - 1U
        : static_cast<std::uint64_t>(sampleCount) * static_cast<std::uint64_t>(bytesPerSample);
    if (minimumPayload > static_cast<std::uint64_t>(remainingBytes))
    {
        return depthPayloadIncomplete(ascii ? QStringLiteral("The ASCII PGM payload is incomplete.")
                                            : QStringLiteral("The binary PGM payload is incomplete."));
    }

    if (!validDepthImportOptions(options))
    {
        return invalidDepthImportOptions();
    }

    GraphicsFrameAssembler builder(context);
    DepthRasterSamples samples;
    if (const auto error = samples.reserve(builder, sampleCount, bytesPerSample == 2); error != GraphicsFrameError::NoError)
        return depthStorageRefused(error);

    if (ascii)
    {
        for (std::size_t index = 0; index < sampleCount; ++index)
        {
            QByteArray valueToken;
            if (!readPgmToken(file, valueToken))
            {
                return depthPayloadIncomplete(QStringLiteral("The ASCII PGM payload is incomplete."));
            }
            bool ok = false;
            const int value = valueToken.toInt(&ok);
            if (!ok || value < 0 || value > maximum)
            {
                return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                                QStringLiteral("The PGM payload contains an invalid sample."),
                                GraphicsSceneFileKind::DepthRaster);
            }
            samples.set(index, static_cast<std::uint16_t>(value));
        }
    }
    else
    {
        const qint64 rowByteCount = static_cast<qint64>(width) * static_cast<qint64>(bytesPerSample);
        std::vector<unsigned char> rowBuffer(static_cast<std::size_t>(rowByteCount));
        for (int y = 0; y < height; ++y)
        {
            if (file.read(reinterpret_cast<char*>(rowBuffer.data()), rowByteCount) != rowByteCount)
            {
                return depthPayloadIncomplete(QStringLiteral("The binary PGM payload is incomplete."));
            }
            const std::size_t rowBase = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            for (int x = 0; x < width; ++x)
            {
                const unsigned code = bytesPerSample == 1
                    ? rowBuffer[static_cast<std::size_t>(x)]
                    : (static_cast<unsigned>(rowBuffer[static_cast<std::size_t>(x) * 2U]) << 8U)
                        | rowBuffer[static_cast<std::size_t>(x) * 2U + 1U];
                samples.set(rowBase + static_cast<std::size_t>(x), static_cast<std::uint16_t>(code));
            }
        }
    }

    return finishDepthRaster(builder, filePath, width, height, bitsForMaximumSample(maximum), options, std::move(samples));
}

/**
 * @brief Decodes a depth raster, reporting memory exhaustion as a stable decode error.
 * @details Declared sizes are proven against file content before allocation, so this
 *          path only applies to genuine inputs larger than the available memory.
 *          Platforms that overcommit memory may terminate the process instead.
 */
GraphicsFrameFileLoadResult loadDepthRasterChecked(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options,
    const Route route)
{
    try
    {
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
        if (route == Route::DepthPng)
            return loadVtkDepthPng(filePath, context, options);
#endif
        if (route == Route::DepthPgm)
            return loadPgmRaster(filePath, context, options);
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedExtension,
                        QStringLiteral("The selected file type is not supported."));
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("Not enough memory to decode the depth raster."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    catch (const std::exception&)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The depth raster decoder failed."),
                        GraphicsSceneFileKind::DepthRaster);
    }
}
} // namespace GraphicsSceneFileLoaderDetail

using namespace GraphicsSceneFileLoaderDetail;

QStringList GraphicsSceneFileLoader::supportedExtensions()
{
    return GraphicsLoadFormatPlan::patterns(Context::Scene);
}

bool GraphicsSceneFileLoader::supportsFile(const QString& filePath)
{
    return GraphicsLoadFormatPlan::supportsPath(filePath, Context::Scene);
}

GraphicsFrameFileLoadResult GraphicsSceneFileLoader::load(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& depthOptions)
{
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    VtkOutputRouting::installQtLogging();
#endif

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::FileNotFound,
                        QStringLiteral("The selected file does not exist."));
    }

    const auto route = GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene);
    if (route != Route::Unsupported && !GraphicsLoadFormatPlan::available(route, info.suffix().toLower()))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedExtension,
                        QStringLiteral("This format requires the VTK file I/O add-on."));
    }
    switch (route)
    {
    case Route::GraphicsFrame:
        return GraphicsSceneFileIO::loadGraphicsFrame(filePath, context);
    case Route::RangeCsv:
    {
        if (!GraphicsThirdPartyRangeCsvAdapter::canLoad(filePath))
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedExtension,
                            QStringLiteral("Only recognized third-party range CSV exports are supported."));
        }
        GraphicsFrameAssembler builder(context);
        QString diagnostic;
        auto range = GraphicsThirdPartyRangeCsvAdapter::load(
            filePath,
            builder,
            GraphicsThirdPartyRangeCsvAdapter::DefaultMaxSamples,
            &diagnostic);
        if (!range)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                range.error(),
                QStringLiteral("The third-party range CSV could not be decoded."),
                GraphicsSceneFileKind::ThirdPartyRangeCsv,
                GraphicsSceneFileError::DecodeFailed);
        }
        GraphicsFrameFileLoadResult result;
        result.kind = GraphicsSceneFileKind::ThirdPartyRangeCsv;
        addGraphicsRange(builder, "range", std::move(range).value(), "Range");
        result.diagnostic = std::move(diagnostic);
        setFileMetadata(builder, filePath, GraphicsFrameComponent::Range);
        auto published = std::move(builder).publish();
        if (!published)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                published.error(),
                QStringLiteral("The third-party range CSV frame is invalid."),
                GraphicsSceneFileKind::ThirdPartyRangeCsv);
        }
        result.frame = std::move(published).value();
        return result;
    }
    case Route::Xyz:
        return loadXyz(filePath, context);
    case Route::Image:
    case Route::Tiff:
        return GraphicsInputFileLoader::loadFrame(filePath, context);
    case Route::DepthPgm:
        return loadDepthRasterChecked(filePath, context, depthOptions, route);
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    case Route::Vti:
        return GraphicsSceneFileIO::loadVti(filePath, context);
    case Route::Vts:
        return GraphicsSceneFileIO::loadVts(filePath, context);
    case Route::DepthPng:
        return loadDepthRasterChecked(filePath, context, depthOptions, route);
    case Route::Ply:
    case Route::Stl:
    case Route::Obj:
    case Route::Vtp:
        return loadGeometry(filePath, context);
#endif
    default:
        break;
    }
    return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedExtension,
                    QStringLiteral("The selected file type is not supported."));
}

GraphicsSceneFileLoadResult GraphicsSceneFileLoader::loadScene(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& depthOptions)
{
    if (GraphicsLoadFormatPlan::routeForPath(filePath, GraphicsLoadFormatPlan::Context::Scene)
        == GraphicsLoadFormatPlan::Route::GraphicsFrame)
    {
        return GraphicsSceneFileIO::loadGraphicsScene(filePath, context);
    }
    GraphicsFrameFileLoadResult single = load(filePath, context, depthOptions);
    GraphicsSceneFileLoadResult scene;
    scene.kind = single.kind;
    scene.error = single.error;
    scene.frameError = single.frameError;
    scene.diagnostic = single.diagnostic;
    if (single.succeeded())
    {
        scene.sources.push_back({GraphicsSourceDescriptor{},
                                 std::make_shared<const GraphicsFrame>(std::move(single.frame))});
    }
    return scene;
}
