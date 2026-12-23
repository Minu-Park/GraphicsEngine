#include "GraphicsSceneFileLoaderDetail.h"
#include "GraphicsLoadFormatPlan.h"
#include "PlyGeometryReader.h"
#include "VtkPolyDataGeometry.h"
#include "VtkXmlValidator.h"
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>

#include <vtkCellArray.h>
#include <vtkFieldData.h>
#include <vtkImageData.h>
#include <vtkOBJReader.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkSTLReader.h>
#include <vtkStringArray.h>
#include <vtkType.h>
#include <vtkXMLPolyDataReader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace GraphicsSceneFileLoaderDetail
{
using GraphicsLoadFormatPlan::Context;
using GraphicsLoadFormatPlan::Route;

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
        try
        {
            if (!GraphicsPlyGeometryReader::readPlyGeometry(filePath, error, diagnostic, output))
            {
                return nullptr;
            }
        }
        catch (const std::exception&)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY geometry reader failed.");
            return nullptr;
        }
    }
    else if (route == Route::Stl)
    {
        try
        {
            auto reader = vtkSmartPointer<vtkSTLReader>::New();
            reader->SetFileName(encodedPath.constData());
            reader->Update();
            output = reader->GetOutput();
        }
        catch (const std::exception&)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The STL geometry reader failed.");
            return nullptr;
        }
    }
    else if (route == Route::Obj)
    {
        try
        {
            auto reader = vtkSmartPointer<vtkOBJReader>::New();
            reader->SetFileName(encodedPath.constData());
            reader->Update();
            output = reader->GetOutput();
        }
        catch (const std::exception&)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The OBJ geometry reader failed.");
            return nullptr;
        }
    }
    else if (route == Route::Vtp)
    {
        try
        {
            const GraphicsVtkXmlValidation::Result validation =
                GraphicsVtkXmlValidation::validate(filePath, QStringLiteral("PolyData"));
            if (!validation.ok)
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = validation.diagnostic;
                return nullptr;
            }
            auto reader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
            reader->SetFileName(encodedPath.constData());
            reader->Update();
            output = reader->GetOutput();
        }
        catch (const std::exception&)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The VTP geometry reader failed.");
            return nullptr;
        }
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
    GraphicsFrameAssembler builder(context);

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

/** @brief PNG header fields and validated grayscale precision metadata. */
struct PngHeaderInfo
{
    int width = 0;
    int height = 0;
    int bitDepth = 0;
    int colorType = 0;
    int significantBits = 0;
    int interlace = 0;
    qint64 compressedBytes = 0;
};

quint32 pngReadBigEndian32(const unsigned char* bytes) noexcept
{
    return (static_cast<quint32>(bytes[0]) << 24U) | (static_cast<quint32>(bytes[1]) << 16U)
        | (static_cast<quint32>(bytes[2]) << 8U) | static_cast<quint32>(bytes[3]);
}

quint32 pngCrc(const quint32 crc, const unsigned char* data, const std::size_t size) noexcept
{
    static const auto table = [] {
        std::array<quint32, 256> values{};
        for (quint32 index = 0; index < 256U; ++index)
        {
            quint32 value = index;
            for (int bit = 0; bit < 8; ++bit)
            {
                value = (value & 1U) != 0U ? (0xEDB88320U ^ (value >> 1U)) : (value >> 1U);
            }
            values[index] = value;
        }
        return values;
    }();
    quint32 result = crc;
    for (std::size_t index = 0; index < size; ++index)
    {
        result = table[(result ^ data[index]) & 0xFFU] ^ (result >> 8U);
    }
    return result;
}

/** @brief Validates the PNG chunk container and reads IHDR, sBIT and interlace fields. */
bool parseDepthPng(const QString& filePath, PngHeaderInfo& info, QString& diagnostic)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        diagnostic = QStringLiteral("The PNG file could not be opened.");
        return false;
    }
    const qint64 fileSize = file.size();
    const QByteArray signature = file.read(8);
    static const QByteArray pngSignature = QByteArray("\x89PNG\r\n\x1a\n", 8);
    if (signature != pngSignature)
    {
        diagnostic = QStringLiteral("The PNG signature is invalid.");
        return false;
    }
    bool sawHeader = false;
    bool sawData = false;
    bool sawSbit = false;
    bool sawEnd = false;
    qint64 compressedBytes = 0;
    while (!sawEnd)
    {
        const QByteArray chunkHeader = file.read(8);
        if (chunkHeader.size() != 8)
        {
            diagnostic = QStringLiteral("The PNG chunk header is truncated.");
            return false;
        }
        const auto* headerBytes = reinterpret_cast<const unsigned char*>(chunkHeader.constData());
        const quint32 length = pngReadBigEndian32(headerBytes);
        const QByteArray type = chunkHeader.mid(4, 4);
        if (type.size() != 4)
        {
            diagnostic = QStringLiteral("The PNG chunk type is invalid.");
            return false;
        }
        for (const char character : type)
        {
            const unsigned char value = static_cast<unsigned char>(character);
            if (!((value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z')))
            {
                diagnostic = QStringLiteral("The PNG chunk type is invalid.");
                return false;
            }
        }
        const qint64 remaining = fileSize - file.pos();
        if (remaining < 4 || static_cast<quint64>(length) > static_cast<quint64>(remaining - 4))
        {
            diagnostic = QStringLiteral("The PNG chunk extends past the file.");
            return false;
        }
        if (!sawHeader && (type != "IHDR" || length != 13U))
        {
            diagnostic = QStringLiteral("The PNG header chunk is invalid.");
            return false;
        }
        if (type == "IHDR")
        {
            if (sawHeader || length != 13U)
            {
                diagnostic = QStringLiteral("The PNG has an unexpected header chunk.");
                return false;
            }
            const QByteArray data = file.read(13);
            if (data.size() != 13)
            {
                diagnostic = QStringLiteral("The PNG header chunk is truncated.");
                return false;
            }
            const auto* bytes = reinterpret_cast<const unsigned char*>(data.constData());
            const quint32 width = pngReadBigEndian32(bytes);
            const quint32 height = pngReadBigEndian32(bytes + 4);
            if (width == 0U || height == 0U
                || width > static_cast<quint32>((std::numeric_limits<int>::max)())
                || height > static_cast<quint32>((std::numeric_limits<int>::max)()))
            {
                diagnostic = QStringLiteral("The PNG dimensions are invalid.");
                return false;
            }
            info.width = static_cast<int>(width);
            info.height = static_cast<int>(height);
            info.bitDepth = bytes[8];
            info.colorType = bytes[9];
            const int compression = bytes[10];
            const int filter = bytes[11];
            info.interlace = bytes[12];
            if (info.bitDepth != 1 && info.bitDepth != 2 && info.bitDepth != 4
                && info.bitDepth != 8 && info.bitDepth != 16)
            {
                diagnostic = QStringLiteral("The PNG bit depth is invalid.");
                return false;
            }
            if (info.colorType != 0 && info.colorType != 2 && info.colorType != 3
                && info.colorType != 4 && info.colorType != 6)
            {
                diagnostic = QStringLiteral("The PNG color type is invalid.");
                return false;
            }
            if (compression != 0 || filter != 0 || (info.interlace != 0 && info.interlace != 1))
            {
                diagnostic = QStringLiteral("The PNG compression, filter or interlace mode is invalid.");
                return false;
            }
            const quint32 typeCrc = pngCrc(0xFFFFFFFFU, reinterpret_cast<const unsigned char*>(type.constData()), 4);
            const quint32 dataCrc = pngCrc(typeCrc, bytes, 13);
            const QByteArray crcBytes = file.read(4);
            if (crcBytes.size() != 4
                || (dataCrc ^ 0xFFFFFFFFU)
                    != pngReadBigEndian32(reinterpret_cast<const unsigned char*>(crcBytes.constData())))
            {
                diagnostic = QStringLiteral("The PNG header chunk checksum is invalid.");
                return false;
            }
            sawHeader = true;
            continue;
        }
        if (!sawHeader)
        {
            diagnostic = QStringLiteral("The PNG chunk order is invalid.");
            return false;
        }
        if (type.size() == 4 && type[0] >= 'A' && type[0] <= 'Z'
            && type != "PLTE" && type != "IDAT" && type != "IEND")
        {
            diagnostic = QStringLiteral("The PNG contains an unknown critical chunk.");
            return false;
        }
        if (type == "sBIT" && !sawData && !sawSbit)
        {
            sawSbit = true;
            const quint32 typeCrc = pngCrc(0xFFFFFFFFU, reinterpret_cast<const unsigned char*>(type.constData()), 4);
            quint32 running = typeCrc;
            QByteArray firstByte;
            quint64 left = length;
            unsigned char buffer[4096];
            while (left > 0)
            {
                const auto part = static_cast<qint64>((std::min<quint64>)(left, sizeof(buffer)));
                if (file.read(reinterpret_cast<char*>(buffer), part) != part)
                {
                    diagnostic = QStringLiteral("The PNG sBIT chunk is truncated.");
                    return false;
                }
                if (firstByte.isEmpty() && part > 0)
                {
                    firstByte.append(static_cast<char>(buffer[0]));
                }
                running = pngCrc(running, buffer, static_cast<std::size_t>(part));
                left -= static_cast<quint64>(part);
            }
            const QByteArray crcBytes = file.read(4);
            if (crcBytes.size() != 4
                || (running ^ 0xFFFFFFFFU)
                    != pngReadBigEndian32(reinterpret_cast<const unsigned char*>(crcBytes.constData())))
            {
                diagnostic = QStringLiteral("The PNG sBIT chunk checksum is invalid.");
                return false;
            }
            if (length == 1U && info.colorType == 0 && !firstByte.isEmpty())
            {
                const int value = static_cast<unsigned char>(firstByte.at(0));
                if (value >= 1 && value <= info.bitDepth)
                {
                    info.significantBits = value;
                }
            }
            continue;
        }
        if (type == "IDAT")
        {
            sawData = true;
            compressedBytes += static_cast<qint64>(length);
        }
        if (type == "IEND")
        {
            if (length != 0U || !sawData)
            {
                diagnostic = QStringLiteral("The PNG end chunk is invalid.");
                return false;
            }
            const QByteArray crcBytes = file.read(4);
            if (crcBytes.size() != 4)
            {
                diagnostic = QStringLiteral("The PNG end chunk is truncated.");
                return false;
            }
            const quint32 typeCrc = pngCrc(0xFFFFFFFFU, reinterpret_cast<const unsigned char*>(type.constData()), 4);
            if ((typeCrc ^ 0xFFFFFFFFU)
                != pngReadBigEndian32(reinterpret_cast<const unsigned char*>(crcBytes.constData())))
            {
                diagnostic = QStringLiteral("The PNG end chunk checksum is invalid.");
                return false;
            }
            sawEnd = true;
            break;
        }
        // Verify the CRC while skipping the payload in bounded chunks.
        quint32 running = pngCrc(0xFFFFFFFFU, reinterpret_cast<const unsigned char*>(type.constData()), 4);
        quint64 left = length;
        unsigned char buffer[65536];
        while (left > 0)
        {
            const auto part = static_cast<qint64>((std::min<quint64>)(left, sizeof(buffer)));
            if (file.read(reinterpret_cast<char*>(buffer), part) != part)
            {
                diagnostic = QStringLiteral("The PNG chunk data is truncated.");
                return false;
            }
            running = pngCrc(running, buffer, static_cast<std::size_t>(part));
            left -= static_cast<quint64>(part);
        }
        const QByteArray crcBytes = file.read(4);
        if (crcBytes.size() != 4
            || (running ^ 0xFFFFFFFFU)
                != pngReadBigEndian32(reinterpret_cast<const unsigned char*>(crcBytes.constData())))
        {
            diagnostic = QStringLiteral("The PNG chunk checksum is invalid.");
            return false;
        }
    }
    if (!sawHeader || !sawData || !sawEnd)
    {
        diagnostic = QStringLiteral("The PNG file is incomplete.");
        return false;
    }
    info.compressedBytes = compressedBytes;
    return true;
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

GraphicsFrameFileLoadResult loadVtkDepthPng(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options)
{
    if (!validDepthImportOptions(options))
    {
        return invalidDepthImportOptions();
    }

    PngHeaderInfo png;
    QString diagnostic;
    if (!parseDepthPng(filePath, png, diagnostic))
    {
        return depthPayloadIncomplete(diagnostic);
    }
    if (png.colorType != 0 || (png.bitDepth != 8 && png.bitDepth != 16))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedChannels,
                        QStringLiteral("Depth PNG input must be 8- or 16-bit grayscale."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    const int width = png.width;
    const int height = png.height;
    const std::size_t sampleCount = checkedDepthSampleCount(width, height);
    if (sampleCount == 0U)
    {
        return unaddressableDepthRaster();
    }
    // PNG is deflate-compressed, so the file size alone does not bound the decoded size.
    // Deflate cannot expand data by more than about 1032:1, and the inflated stream holds
    // at least samples * bitDepth / 8 bytes. A header that needs a longer stream than the
    // stored bytes can produce is rejected without decoding.
    constexpr std::uint64_t kDeflateMaximumRatio = 1032U;
    const std::uint64_t streamBytes =
        static_cast<std::uint64_t>(sampleCount) * static_cast<std::uint64_t>(png.bitDepth / 8);
    const auto compressedBytes = png.compressedBytes > 0
        ? static_cast<std::uint64_t>(png.compressedBytes) : 0U;
    if (streamBytes / kDeflateMaximumRatio > compressedBytes)
    {
        return depthPayloadIncomplete(
            QStringLiteral("The PNG header declares more data than the file can contain."));
    }

    // Reserve destination storage before Qt decodes the PNG so capacity/disconnect
    // refusal never triggers an unmanaged decoder allocation.
    GraphicsFrameAssembler builder(context);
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

    const std::uint8_t rangeBits = png.significantBits > 0
        ? static_cast<std::uint8_t>(png.significantBits)
        : static_cast<std::uint8_t>(png.bitDepth);
    float* const zData = zRegion.data();
    std::uint8_t* const maskData = maskRegion.data();
    std::uint16_t* const rawData = rawRegion.data();
    const std::size_t bytesPerPixel = static_cast<std::size_t>(png.bitDepth / 8);
    if (static_cast<std::size_t>(width) > ((std::numeric_limits<std::size_t>::max)() - 3U) / bytesPerPixel)
    {
        return unaddressableDepthRaster();
    }
    const std::size_t rowBytes = ((static_cast<std::size_t>(width) * bytesPerPixel + 3U) / 4U) * 4U;
    if (rowBytes == 0U || static_cast<std::size_t>(height) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
    {
        return unaddressableDepthRaster();
    }
    {
        auto decodeRegionResult = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(height), alignof(std::uint32_t));
        if (!decodeRegionResult)
        {
            return GraphicsFrameFileLoadResult::frameFailure(
                decodeRegionResult.error(), QStringLiteral("Could not allocate depth raster decoder storage."),
                GraphicsSceneFileKind::DepthRaster, GraphicsSceneFileError::DecodeFailed);
        }
        GraphicsWriteRegion<std::uint8_t> decodeRegion = std::move(decodeRegionResult).value();
        QImageReader reader(filePath, "png");
        reader.setAutoTransform(false);
        const QSize declaredSize = reader.size();
        if (!declaredSize.isValid() || declaredSize.width() != width || declaredSize.height() != height)
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The depth PNG header could not be read consistently."),
                           GraphicsSceneFileKind::DepthRaster);
        }
        const QImage::Format format = png.bitDepth == 8 ? QImage::Format_Grayscale8 : QImage::Format_Grayscale16;
        QImage target(decodeRegion.data(), width, height, static_cast<qsizetype>(rowBytes), format);
        if (!reader.read(&target) || target.isNull())
        {
            diagnostic = reader.errorString();
            if (diagnostic.isEmpty()) diagnostic = QStringLiteral("The depth PNG could not be decoded.");
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           diagnostic, GraphicsSceneFileKind::DepthRaster);
        }
        if (target.width() != width || target.height() != height)
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The decoded depth PNG dimensions are invalid."),
                           GraphicsSceneFileKind::DepthRaster);
        }
        if (target.format() != format)
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedChannels,
                           QStringLiteral("Depth PNG input must be 8- or 16-bit grayscale."),
                           GraphicsSceneFileKind::DepthRaster);
        }
        for (int y = 0; y < height; ++y)
        {
            const int sourceRow = height - 1 - y;
            const auto* line = target.constScanLine(sourceRow);
            const std::size_t rowBase = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
            if (png.bitDepth == 8)
            {
                for (int x = 0; x < width; ++x)
                {
                    writeDepthSample(rowBase + static_cast<std::size_t>(x), static_cast<double>(line[x]),
                                     options, true, zData, maskData, rawData);
                }
            }
            else
            {
                for (int x = 0; x < width; ++x)
                {
                    std::uint16_t sample = 0;
                    std::memcpy(&sample, line + static_cast<std::size_t>(x) * 2U, sizeof(sample));
                    writeDepthSample(rowBase + static_cast<std::size_t>(x), static_cast<double>(sample),
                                     options, true, zData, maskData, rawData);
                }
            }
        }
    }
    return finishDepthRaster(builder, filePath, width, height, rangeBits, true, options,
                             std::move(zRegion), std::move(maskRegion), std::move(rawRegion));
}

} // namespace GraphicsSceneFileLoaderDetail
