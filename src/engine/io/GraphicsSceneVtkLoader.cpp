#include "GraphicsSceneFileLoaderDetail.h"
#include "GraphicsLoadFormatPlan.h"
#include "VtkPolyDataGeometry.h"
#include <QFile>
#include <QFileInfo>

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

GraphicsFrameFileLoadResult loadVtkDepthPng(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options)
{
    if (!validDepthImportOptions(options))
    {
        return invalidDepthImportOptions();
    }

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

} // namespace GraphicsSceneFileLoaderDetail
