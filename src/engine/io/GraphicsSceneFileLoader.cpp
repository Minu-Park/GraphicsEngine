#include "GraphicsSceneFileLoader.h"
#include "GraphicsInputFileLoader.h"
#include "GraphicsLoadFormatPlan.h"
#include "GraphicsFileIOUtilities.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/range/GeometryRangeBuilder.h"

#include "engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h"
#include "GraphicsSceneFileIO.h"
#include "VtkPolyDataGeometry.h"

#include "engine/VtkOutputRouting.h"

#include <QFile>
#include <QFileInfo>
#include <QList>

#include <vtkFieldData.h>
#include <vtkImageData.h>
#include <vtkOBJReader.h>
#include <vtkPLYReader.h>
#include <vtkPNGReader.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkSTLReader.h>
#include <vtkStringArray.h>
#include <vtkType.h>
#include <vtkXMLPolyDataReader.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace
{
using GraphicsLoadFormatPlan::Context;
using GraphicsLoadFormatPlan::Route;

using GraphicsFileIO::kImportedGeometryGroup;

void setFrameMetadata(GraphicsFrameBuilder& builder, const QString& path)
{
    builder.setMetadata(GraphicsFileIO::metadataForPath(path));
}

bool isPointOnly(vtkPolyData* polyData) noexcept
{
    return polyData != nullptr
        && polyData->GetNumberOfPoints() > 0
        && polyData->GetNumberOfPolys() == 0
        && polyData->GetNumberOfStrips() == 0
        && polyData->GetNumberOfLines() == 0;
}

GraphicsLengthUnit coordinateUnit(vtkPolyData* const data)
{
    auto* const unit = vtkStringArray::SafeDownCast(
        data->GetFieldData()->GetAbstractArray("PlaygroundCoordinateUnit"));
    if (!unit || unit->GetNumberOfValues() != 1) return GraphicsLengthUnit::Unspecified;
    const auto& symbol = unit->GetValue(0);
    if (symbol == "mm") return GraphicsLengthUnit::Millimeter;
    if (symbol == "um" || symbol == "\xC2\xB5m") return GraphicsLengthUnit::Micrometer;
    if (symbol == "nm") return GraphicsLengthUnit::Nanometer;
    return GraphicsLengthUnit::Unspecified;
}

template <typename Geometry>
GraphicsFrameError tryAddOrganizedRange(
    GraphicsFrameBuilder& builder,
    const Geometry& geometry)
{
    auto range = GeometryRangeBuilder::restoreGrid(builder, geometry);
    if (!range)
    {
        return range.error() == GraphicsFrameError::InvalidInput
            ? GraphicsFrameError::None
            : range.error();
    }
    builder.addRange("range", std::move(range).value(), "Range", kImportedGeometryGroup);
    return GraphicsFrameError::None;
}

GraphicsFrameFileLoadResult finishPointCloudLoad(
    GraphicsFrameBuilder& builder,
    const QString& path,
    PointCloudData cloud)
{
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::PointCloud;
    if (const auto err = tryAddOrganizedRange(builder, cloud); err != GraphicsFrameError::None)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            err,
            QStringLiteral("Could not admit the restored range storage."),
            GraphicsSceneFileKind::PointCloud);
    }
    builder.addPointCloud("point-cloud", std::move(cloud), "Point Cloud", kImportedGeometryGroup);
    if (!builder.content().ranges.empty())
        builder.content().pointClouds.back().descriptor.sourceGridResourceId = builder.content().ranges.back().descriptor.id;
    setFrameMetadata(builder, path);
    builder.content().metadata.primaryFileComponent = GraphicsFrameComponent::PointCloud;
    auto published = std::move(builder).publish();
    if (!published)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            published.error(),
            QStringLiteral("The point cloud frame is invalid."),
            GraphicsSceneFileKind::PointCloud);
    }
    result.frame = std::move(published).value();
    return result;
}

GraphicsFrameFileLoadResult loadXyz(const QString& path, GraphicsFrameContext& context)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::OpenFailed, file.errorString());

    std::vector<float> xyz;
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
            const float value = coordinate.toFloat(&ok);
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
    GraphicsFrameBuilder builder(context);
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
    cloud.coordinateUnit = GraphicsLengthUnit::Unspecified;
    cloud.xyz = std::move(adopted).value();
    if (!cloud.isValid())
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
            QStringLiteral("The XYZ file did not contain any points."));
    return finishPointCloudLoad(builder, path, std::move(cloud));
}

vtkSmartPointer<vtkPolyData> readGeometry(
    const QString& filePath,
    GraphicsSceneFileError& error,
    QString& diagnostic)
{
    const Route route = GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene);
    const QByteArray encodedPath = QFile::encodeName(filePath);
    vtkSmartPointer<vtkPolyData> output;

    if (route == Route::Ply)
    {
        auto reader = vtkSmartPointer<vtkPLYReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (route == Route::Stl)
    {
        auto reader = vtkSmartPointer<vtkSTLReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (route == Route::Obj)
    {
        auto reader = vtkSmartPointer<vtkOBJReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (route == Route::Vtp)
    {
        auto reader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else
    {
        error = GraphicsSceneFileError::UnsupportedExtension;
        diagnostic = QStringLiteral("Unsupported geometry extension.");
        return nullptr;
    }

    if (!output || output->GetNumberOfPoints() <= 0)
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The geometry file did not contain points.");
        return nullptr;
    }

    return output;
}

GraphicsFrameFileLoadResult loadGeometry(const QString& filePath, GraphicsFrameContext& context)
{
    GraphicsSceneFileError readError = GraphicsSceneFileError::None;
    QString diagnostic;
    vtkSmartPointer<vtkPolyData> polyData = readGeometry(filePath, readError, diagnostic);
    if (!polyData)
    {
        return GraphicsFrameFileLoadResult::failure(readError, diagnostic);
    }

    const bool forcePointCloud = GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene) == Route::Ply
        && VtkPolyDataGeometry::plyHeaderDeclaresPointCloud(filePath);
    const bool pointOnly = forcePointCloud || isPointOnly(polyData);
    GraphicsFrameBuilder builder(context);

    if (pointOnly)
    {
        auto cloud = VtkPolyDataGeometry::pointCloudFrom(builder, polyData);
        if (!cloud)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                cloud.error(),
                QStringLiteral("The point cloud contains invalid point data."),
                GraphicsSceneFileKind::PointCloud,
                GraphicsSceneFileError::InvalidData);
        }

        cloud.value().coordinateUnit = coordinateUnit(polyData);
        return finishPointCloudLoad(builder, filePath, std::move(cloud).value());
    }

    auto mesh = VtkPolyDataGeometry::surfaceMeshFrom(builder, polyData);
    if (!mesh)
    {
        const GraphicsSceneFileError fallbackError =
            (mesh.error() == GraphicsFrameError::InvalidInput
             && polyData->GetNumberOfPolys() == 0 && polyData->GetNumberOfStrips() == 0)
            ? GraphicsSceneFileError::UnsupportedTopology
            : GraphicsSceneFileError::InvalidData;
        return GraphicsFrameFileLoadResult::frameFailure(
            mesh.error(),
            fallbackError == GraphicsSceneFileError::UnsupportedTopology
                ? QStringLiteral("Line-only geometry is not supported as a surface.")
                : QStringLiteral("The surface mesh contains invalid point or triangle data."),
            GraphicsSceneFileKind::SurfaceMesh,
            fallbackError);
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::SurfaceMesh;
    mesh.value().coordinateUnit = coordinateUnit(polyData);
    if (const auto err = tryAddOrganizedRange(builder, mesh.value()); err != GraphicsFrameError::None)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            err,
            QStringLiteral("Could not admit the restored range storage."),
            GraphicsSceneFileKind::SurfaceMesh);
    }
    builder.addSurface("surface", std::move(mesh).value(), "Surface", kImportedGeometryGroup);
    if (!builder.content().ranges.empty())
        builder.content().surfaces.back().descriptor.sourceGridResourceId = builder.content().ranges.back().descriptor.id;
    setFrameMetadata(builder, filePath);
    builder.content().metadata.primaryFileComponent = GraphicsFrameComponent::Surface;
    auto published = std::move(builder).publish();
    if (!published)
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            published.error(),
            QStringLiteral("The surface mesh frame is invalid."),
            GraphicsSceneFileKind::SurfaceMesh);
    }
    result.frame = std::move(published).value();
    return result;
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

bool reserveDepthBuffers(
    GraphicsFrameBuilder& builder,
    const std::size_t sampleCount,
    const bool retainRaw,
    GraphicsWriteRegion<float>& zRegion,
    GraphicsWriteRegion<std::uint8_t>& maskRegion,
    GraphicsWriteRegion<std::uint16_t>& rawRegion,
    GraphicsFrameError& frameError,
    QString& diagnostic)
{
    auto zRegionRes = builder.reserve<float>(sampleCount);
    if (!zRegionRes)
    {
        frameError = zRegionRes.error();
        diagnostic = QStringLiteral("Could not allocate depth raster storage.");
        return false;
    }
    auto maskRegionRes = builder.reserve<std::uint8_t>(sampleCount);
    if (!maskRegionRes)
    {
        frameError = maskRegionRes.error();
        diagnostic = QStringLiteral("Could not allocate depth raster storage.");
        return false;
    }
    zRegion = std::move(zRegionRes).value();
    maskRegion = std::move(maskRegionRes).value();
    std::fill(zRegion.begin(), zRegion.end(), std::numeric_limits<float>::quiet_NaN());
    std::fill(maskRegion.begin(), maskRegion.end(), std::uint8_t{0});
    if (retainRaw)
    {
        auto rawRes = builder.reserve<std::uint16_t>(sampleCount);
        if (!rawRes)
        {
            frameError = rawRes.error();
            diagnostic = QStringLiteral("Could not allocate depth raw storage.");
            return false;
        }
        rawRegion = std::move(rawRes).value();
        std::fill(rawRegion.begin(), rawRegion.end(), std::uint16_t{0});
    }
    return true;
}

void writeDepthSample(
    const std::size_t index,
    const double raw,
    const DepthRasterImportOptions& options,
    const bool retainRaw,
    float* const zData,
    std::uint8_t* const maskData,
    std::uint16_t* const rawData) noexcept
{
    if (!std::isfinite(raw)
        || (options.hasInvalidRawValue && raw == options.invalidRawValue))
    {
        return;
    }
    const double value = raw * options.zScaleMmPerUnit + options.zOffsetMm;
    if (!std::isfinite(value)
        || value < static_cast<double>(std::numeric_limits<float>::lowest())
        || value > static_cast<double>(std::numeric_limits<float>::max()))
    {
        return;
    }
    zData[index] = static_cast<float>(value);
    maskData[index] = 1U;
    if (retainRaw)
    {
        rawData[index] = static_cast<std::uint16_t>(std::clamp(
            raw, 0.0, static_cast<double>((std::numeric_limits<std::uint16_t>::max)())));
    }
}

GraphicsFrameFileLoadResult finishDepthRaster(
    GraphicsFrameBuilder& builder,
    const QString& filePath,
    const int width,
    const int height,
    const std::uint8_t rangeBits,
    const bool retainRaw,
    const DepthRasterImportOptions& options,
    GraphicsWriteRegion<float>&& zRegion,
    GraphicsWriteRegion<std::uint8_t>&& maskRegion,
    GraphicsWriteRegion<std::uint16_t>&& rawRegion)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xScale = options.xPitchMm;
    frame.yScale = options.yPitchMm;
    frame.zScale = 1.0;
    frame.zOffset = 0.0;
    frame.rangeBits = rangeBits;
    frame.rangeField = {
        "file.depth", "Depth", "mm",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        rangeBits};
    frame.sensorType = "Depth raster";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();
    frame.zValues = builder.seal(std::move(zRegion));
    frame.validMask = builder.seal(std::move(maskRegion));
    if (retainRaw) frame.rangeRaw = builder.seal(std::move(rawRegion));
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    builder.addRange("range", std::move(frame), "Range");
    setFrameMetadata(builder, filePath);
    builder.content().metadata.primaryFileComponent = GraphicsFrameComponent::Range;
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

    GraphicsFrameBuilder builder(context);
    GraphicsWriteRegion<float> zRegion;
    GraphicsWriteRegion<std::uint8_t> maskRegion;
    GraphicsWriteRegion<std::uint16_t> rawRegion;
    GraphicsFrameError frameError = GraphicsFrameError::None;
    QString allocError;
    if (!reserveDepthBuffers(builder, sampleCount, true, zRegion, maskRegion, rawRegion, frameError, allocError))
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            frameError, allocError, GraphicsSceneFileKind::DepthRaster, GraphicsSceneFileError::DecodeFailed);
    }

    float* const zData = zRegion.data();
    std::uint8_t* const maskData = maskRegion.data();
    std::uint16_t* const rawData = rawRegion.data();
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
            writeDepthSample(index, static_cast<double>(value), options, true, zData, maskData, rawData);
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
                const double raw = bytesPerSample == 1
                    ? static_cast<double>(rowBuffer[static_cast<std::size_t>(x)])
                    : static_cast<double>(
                        (static_cast<unsigned>(rowBuffer[static_cast<std::size_t>(x) * 2U]) << 8U)
                        | rowBuffer[static_cast<std::size_t>(x) * 2U + 1U]);
                writeDepthSample(rowBase + static_cast<std::size_t>(x), raw, options, true, zData, maskData, rawData);
            }
        }
    }

    return finishDepthRaster(builder, filePath, width, height, bitsForMaximumSample(maximum), true, options,
                             std::move(zRegion), std::move(maskRegion), std::move(rawRegion));
}

/** @brief PNG IHDR bit depth plus a valid grayscale sBIT declaration when present. */
struct PngHeaderInfo
{
    int bitDepth = 0;
    int significantBits = 0;
};

/**
 * @brief Reads the IHDR bit depth and grayscale sBIT of a PNG file.
 * @details `significantBits` stays 0 when the header is not PNG, sBIT is absent,
 *          or sBIT is not a single valid grayscale precision byte.
 */
PngHeaderInfo pngHeaderInfo(const QString& filePath)
{
    PngHeaderInfo info;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return info;
    // Signature (8), chunk length (4), "IHDR" (4), width (4), height (4), bit depth (1).
    const QByteArray header = file.read(25);
    if (header.size() != 25 || header.mid(12, 4) != "IHDR") return info;
    const int bitDepth = static_cast<unsigned char>(header.at(24));
    if (bitDepth != 1 && bitDepth != 2 && bitDepth != 4 && bitDepth != 8 && bitDepth != 16)
    {
        return info;
    }
    info.bitDepth = bitDepth;

    const auto readBigEndian32 = [](const char* bytes) {
        return (static_cast<quint32>(static_cast<unsigned char>(bytes[0])) << 24U)
            | (static_cast<quint32>(static_cast<unsigned char>(bytes[1])) << 16U)
            | (static_cast<quint32>(static_cast<unsigned char>(bytes[2])) << 8U)
            | static_cast<quint32>(static_cast<unsigned char>(bytes[3]));
    };

    // sBIT must precede the image data. Walk chunk headers without allocating their payloads.
    const qint64 fileSize = file.size();
    qint64 offset = 8;
    while (offset + 12 <= fileSize)
    {
        if (!file.seek(offset)) break;
        const QByteArray chunkHeader = file.read(8);
        if (chunkHeader.size() != 8) break;
        const quint32 length = readBigEndian32(chunkHeader.constData());
        const QByteArray type = chunkHeader.mid(4, 4);
        if (type == "IDAT" || type == "IEND") break;
        if (type == "sBIT")
        {
            // Grayscale sBIT is one byte; palette and color layouts use other lengths.
            if (length == 1U)
            {
                const QByteArray significant = file.read(1);
                if (significant.size() == 1)
                {
                    const int value = static_cast<unsigned char>(significant.at(0));
                    if (value >= 1 && value <= bitDepth) info.significantBits = value;
                }
            }
            break;
        }
        const qint64 dataOffset = offset + 8;
        const qint64 next = dataOffset + static_cast<qint64>(length) + 4;
        if (next <= offset || next > fileSize) break;
        offset = next;
    }
    return info;
}

std::uint8_t bitsForScalarType(const int scalarType) noexcept
{
    switch (scalarType)
    {
    case VTK_UNSIGNED_CHAR:
    case VTK_CHAR:
        return 8U;
    case VTK_UNSIGNED_SHORT:
    case VTK_SHORT:
        return 16U;
    case VTK_UNSIGNED_INT:
    case VTK_INT:
        return 32U;
    default:
        return 0U;
    }
}

GraphicsFrameFileLoadResult loadDepthRaster(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options)
{
    if (GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene) == Route::DepthPgm)
    {
        return loadPgmRaster(filePath, context, options);
    }

    if (!validDepthImportOptions(options))
    {
        return invalidDepthImportOptions();
    }

    // Only PNG reaches this path; PGM/PNM is parsed above and TIFF remains image input.
    auto reader = vtkSmartPointer<vtkPNGReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    if (!reader->CanReadFile(encodedPath.constData()))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The depth raster reader rejected the file."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    // Read only the PNG header first, so shape and size are proven before VTK allocates
    // the decoded image.
    reader->UpdateInformation();
    const int* extent = reader->GetDataExtent();
    const int width = extent[1] - extent[0] + 1;
    const int height = extent[3] - extent[2] + 1;
    if (width <= 0 || height <= 0 || extent[5] != extent[4])
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedDimensions,
                        QStringLiteral("Only a single 2D depth plane is supported."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    if (reader->GetNumberOfScalarComponents() != 1)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedChannels,
                        QStringLiteral("Depth rasters must contain exactly one scalar channel."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    const int scalarType = reader->GetDataScalarType();
    const std::size_t sampleCount = checkedDepthSampleCount(width, height);
    if (sampleCount == 0U)
    {
        return unaddressableDepthRaster();
    }
    // Depth PNG is 8- or 16-bit grayscale; 12-bit data is stored in a 16-bit container.
    // 1/2/4-bit gray carries no usable depth resolution and is rejected.
    const PngHeaderInfo png = pngHeaderInfo(filePath);
    const int bitDepth = png.bitDepth;
    if (bitDepth <= 0)
    {
        return depthPayloadIncomplete(QStringLiteral("The PNG header could not be read."));
    }
    if (bitDepth != 8 && bitDepth != 16)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedChannels,
                        QStringLiteral("Depth PNG input must be 8- or 16-bit grayscale."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    // PNG is deflate-compressed, so the file size alone does not bound the decoded size.
    // Deflate cannot expand data by more than about 1032:1, and the inflated stream holds
    // at least samples * bitDepth / 8 bytes. A header that needs a longer stream than the
    // stored bytes can produce is rejected without decoding.
    constexpr std::uint64_t kDeflateMaximumRatio = 1032U;
    const std::uint64_t streamBytes =
        static_cast<std::uint64_t>(sampleCount) * static_cast<std::uint64_t>(bitDepth / 8);
    const auto fileBytes = static_cast<std::uint64_t>((std::max<qint64>)(0, QFileInfo(filePath).size()));
    if (streamBytes / kDeflateMaximumRatio > fileBytes)
    {
        return depthPayloadIncomplete(
            QStringLiteral("The PNG header declares more data than the file can contain."));
    }

    const bool retainRaw = scalarType == VTK_UNSIGNED_CHAR || scalarType == VTK_UNSIGNED_SHORT;
    // Reserve destination storage before VTK decodes the PNG so capacity/disconnect
    // refusal never triggers an unmanaged decoder allocation.
    GraphicsFrameBuilder builder(context);
    GraphicsWriteRegion<float> zRegion;
    GraphicsWriteRegion<std::uint8_t> maskRegion;
    GraphicsWriteRegion<std::uint16_t> rawRegion;
    GraphicsFrameError frameError = GraphicsFrameError::None;
    QString allocError;
    if (!reserveDepthBuffers(builder, sampleCount, retainRaw, zRegion, maskRegion, rawRegion, frameError, allocError))
    {
        return GraphicsFrameFileLoadResult::frameFailure(
            frameError, allocError, GraphicsSceneFileKind::DepthRaster, GraphicsSceneFileError::DecodeFailed);
    }

    reader->Update();
    vtkImageData* image = reader->GetOutput();
    int dimensions[3]{};
    if (image) image->GetDimensions(dimensions);
    if (!image || dimensions[0] != width || dimensions[1] != height || dimensions[2] != 1
        || image->GetNumberOfScalarComponents() != 1 || image->GetScalarType() != scalarType)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The depth raster could not be decoded."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    // sBIT describes significant sample precision; the fallback is the decoded container width.
    const std::uint8_t rangeBits = png.significantBits > 0
        ? static_cast<std::uint8_t>(png.significantBits)
        : bitsForScalarType(scalarType);
    float* const zData = zRegion.data();
    std::uint8_t* const maskData = maskRegion.data();
    std::uint16_t* const rawData = rawRegion.data();
    for (int y = 0; y < height; ++y)
    {
        const std::size_t rowBase = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x)
        {
            writeDepthSample(rowBase + static_cast<std::size_t>(x),
                             image->GetScalarComponentAsDouble(x, y, 0, 0),
                             options, retainRaw, zData, maskData, rawData);
        }
    }
    return finishDepthRaster(builder, filePath, width, height, rangeBits, retainRaw, options,
                             std::move(zRegion), std::move(maskRegion), std::move(rawRegion));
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
    const DepthRasterImportOptions& options)
{
    try
    {
        return loadDepthRaster(filePath, context, options);
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("Not enough memory to decode the depth raster."),
                        GraphicsSceneFileKind::DepthRaster);
    }
}
}

QStringList GraphicsSceneFileLoader::supportedExtensions()
{
    return GraphicsLoadFormatPlan::patterns(Context::Scene);
}

bool GraphicsSceneFileLoader::supportsFile(const QString& filePath)
{
    return GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene) != Route::Unsupported;
}

GraphicsFrameFileLoadResult GraphicsSceneFileLoader::load(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& depthOptions)
{
    VtkOutputRouting::installQtLogging();

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::FileNotFound,
                        QStringLiteral("The selected file does not exist."));
    }

    switch (GraphicsLoadFormatPlan::routeForPath(filePath, Context::Scene))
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
        GraphicsFrameBuilder builder(context);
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
        builder.addRange("range", std::move(range).value(), "Range");
        result.diagnostic = std::move(diagnostic);
        setFrameMetadata(builder, filePath);
        builder.content().metadata.primaryFileComponent = GraphicsFrameComponent::Range;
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
    case Route::Vti:
        return GraphicsSceneFileIO::loadVti(filePath, context);
    case Route::Vts:
        return GraphicsSceneFileIO::loadVts(filePath, context);
    case Route::Xyz:
        return loadXyz(filePath, context);
    case Route::Image:
    case Route::Tiff:
        return GraphicsInputFileLoader::loadFrame(filePath, context);
    case Route::DepthPng:
    case Route::DepthPgm:
        return loadDepthRasterChecked(filePath, context, depthOptions);
    case Route::Ply:
    case Route::Stl:
    case Route::Obj:
    case Route::Vtp:
        return loadGeometry(filePath, context);
    case Route::Unsupported:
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
