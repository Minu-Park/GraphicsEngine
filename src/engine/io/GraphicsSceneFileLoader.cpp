#include "GraphicsSceneFileLoader.h"
#include "GraphicsInputFileLoader.h"

#include "engine/GraphicsImageQtAdapter.h"

#include "engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h"
#include "GraphicsSceneFileIO.h"
#include "VtkPolyDataGeometry.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QList>

#include <vtkImageData.h>
#include <vtkImageReader2.h>
#include <vtkOBJReader.h>
#include <vtkObjectFactory.h>
#include <vtkOutputWindow.h>
#include <vtkPLYReader.h>
#include <vtkPNGReader.h>
#include <vtkPNMReader.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkSTLReader.h>
#include <vtkTIFFReader.h>
#include <vtkType.h>
#include <vtkXMLPolyDataReader.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>

namespace
{
class GraphicsEngineVtkOutputWindow final : public vtkOutputWindow
{
public:
    vtkTypeMacro(GraphicsEngineVtkOutputWindow, vtkOutputWindow);

    static GraphicsEngineVtkOutputWindow* New();

    void DisplayText(const char* text) override
    {
        if (text == nullptr || *text == '\0')
        {
            return;
        }

        const QString message = QString::fromLocal8Bit(text).trimmed();
        if (!message.isEmpty())
        {
            qWarning().noquote() << QStringLiteral("[GraphicsEngine/VTK]") << message;
        }
    }
};

vtkStandardNewMacro(GraphicsEngineVtkOutputWindow);

void installNonInteractiveVtkOutputWindow()
{
    static std::once_flag installOnce;
    std::call_once(installOnce, []()
    {
        auto* outputWindow = GraphicsEngineVtkOutputWindow::New();
        vtkOutputWindow::SetInstance(outputWindow);
        outputWindow->Delete();
    });
}

QString extensionOf(const QString& path)
{
    return QFileInfo(path).suffix().toLower();
}

GraphicsFrameFileLoadResult failure(
    const GraphicsSceneFileError error,
    const QString& diagnostic,
    const GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown)
{
    GraphicsFrameFileLoadResult result;
    result.error = error;
    result.kind = kind;
    result.diagnostic = diagnostic;
    return result;
}

void setFrameMetadata(GraphicsFrame& frame, const QString& path)
{
    const QFileInfo info(path);
    frame.metadata.sourceName = info.absoluteFilePath().toStdString();
    frame.metadata.cohortId = info.absoluteFilePath().toStdString();
    frame.metadata.frameId = info.baseName().toStdString();
}

bool plyHeaderDeclaresPointCloud(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }

    bool hasRangeGrid = false;
    bool declaresNonMesh = false;
    while (!file.atEnd())
    {
        const QByteArray line = file.readLine(4096).trimmed();
        if (line == "end_header")
        {
            break;
        }
        if (line == "element range_grid" || line.startsWith("element range_grid "))
        {
            hasRangeGrid = true;
        }
        else if (line == "obj_info is_mesh 0")
        {
            declaresNonMesh = true;
        }
    }
    return hasRangeGrid || declaresNonMesh;
}

bool isPointOnly(vtkPolyData* polyData) noexcept
{
    return polyData != nullptr
        && polyData->GetNumberOfPoints() > 0
        && polyData->GetNumberOfPolys() == 0
        && polyData->GetNumberOfStrips() == 0
        && polyData->GetNumberOfLines() == 0;
}

vtkSmartPointer<vtkPolyData> readGeometry(
    const QString& filePath,
    GraphicsSceneFileError& error,
    QString& diagnostic)
{
    const QString extension = extensionOf(filePath);
    const QByteArray encodedPath = QFile::encodeName(filePath);
    vtkSmartPointer<vtkPolyData> output;

    if (extension == QStringLiteral("ply"))
    {
        auto reader = vtkSmartPointer<vtkPLYReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (extension == QStringLiteral("stl"))
    {
        auto reader = vtkSmartPointer<vtkSTLReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (extension == QStringLiteral("obj"))
    {
        auto reader = vtkSmartPointer<vtkOBJReader>::New();
        reader->SetFileName(encodedPath.constData());
        reader->Update();
        output = reader->GetOutput();
    }
    else if (extension == QStringLiteral("vtp"))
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

GraphicsFrameFileLoadResult loadGeometry(const QString& filePath)
{
    GraphicsSceneFileError readError = GraphicsSceneFileError::None;
    QString diagnostic;
    vtkSmartPointer<vtkPolyData> polyData = readGeometry(filePath, readError, diagnostic);
    if (!polyData)
    {
        return failure(readError, diagnostic);
    }

    const bool forcePointCloud = extensionOf(filePath) == QStringLiteral("ply")
        && plyHeaderDeclaresPointCloud(filePath);
    const bool pointOnly = forcePointCloud || isPointOnly(polyData);

    if (pointOnly)
    {
        std::optional<PointCloudData> cloud = VtkPolyDataGeometry::pointCloudFrom(polyData);
        if (!cloud.has_value())
        {
            return failure(GraphicsSceneFileError::InvalidData,
                            QStringLiteral("The point cloud contains invalid point data."),
                            GraphicsSceneFileKind::PointCloud);
        }

        GraphicsFrameFileLoadResult result;
        result.kind = GraphicsSceneFileKind::PointCloud;
        result.frame.addPointCloud("point-cloud", std::move(*cloud), "Point Cloud");
        setFrameMetadata(result.frame, filePath);
        return result;
    }

    std::optional<SurfaceMeshData> mesh = VtkPolyDataGeometry::surfaceMeshFrom(polyData);
    if (!mesh.has_value())
    {
        const GraphicsSceneFileError error =
            (polyData->GetNumberOfPolys() == 0 && polyData->GetNumberOfStrips() == 0)
            ? GraphicsSceneFileError::UnsupportedTopology
            : GraphicsSceneFileError::InvalidData;
        return failure(error,
                        error == GraphicsSceneFileError::UnsupportedTopology
                            ? QStringLiteral("Line-only geometry is not supported as a surface.")
                            : QStringLiteral("The surface mesh contains invalid point or triangle data."),
                        GraphicsSceneFileKind::SurfaceMesh);
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::SurfaceMesh;
    result.frame.addSurface("surface", std::move(*mesh), "Surface");
    setFrameMetadata(result.frame, filePath);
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

GraphicsFrameFileLoadResult loadPgmRaster(
    const QString& filePath,
    const DepthRasterImportOptions& options)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return failure(GraphicsSceneFileError::OpenFailed,
                        QStringLiteral("The PGM file could not be opened."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    QByteArray token;
    if (!readPgmToken(file, token))
    {
        return failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The PGM header is incomplete."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    const QByteArray magic = token;
    if (magic != "P2" && magic != "P5")
    {
        return failure(GraphicsSceneFileError::UnsupportedChannels,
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
        return failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The PGM dimensions or sample range is invalid."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    const std::size_t sampleCount = static_cast<std::size_t>(width)
        * static_cast<std::size_t>(height);
    std::vector<double> rawValues(sampleCount, 0.0);
    if (magic == "P2")
    {
        for (std::size_t index = 0; index < sampleCount; ++index)
        {
            QByteArray valueToken;
            if (!readPgmToken(file, valueToken))
            {
                return failure(GraphicsSceneFileError::DecodeFailed,
                                QStringLiteral("The ASCII PGM payload is incomplete."),
                                GraphicsSceneFileKind::DepthRaster);
            }
            bool ok = false;
            const int value = valueToken.toInt(&ok);
            if (!ok || value < 0 || value > maximum)
            {
                return failure(GraphicsSceneFileError::InvalidData,
                                QStringLiteral("The PGM payload contains an invalid sample."),
                                GraphicsSceneFileKind::DepthRaster);
            }
            rawValues[index] = value;
        }
    }
    else
    {
        const int bytesPerSample = maximum > 255 ? 2 : 1;
        const QByteArray payload = file.read(static_cast<qint64>(sampleCount)
                                             * bytesPerSample);
        if (payload.size() != static_cast<qint64>(sampleCount) * bytesPerSample)
        {
            return failure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The binary PGM payload is incomplete."),
                            GraphicsSceneFileKind::DepthRaster);
        }
        for (std::size_t index = 0; index < sampleCount; ++index)
        {
            if (bytesPerSample == 1)
            {
                rawValues[index] = static_cast<unsigned char>(payload.at(static_cast<qsizetype>(index)));
            }
            else
            {
                const int base = static_cast<int>(index * 2U);
                rawValues[index] = (static_cast<unsigned char>(payload.at(base)) << 8)
                    | static_cast<unsigned char>(payload.at(base + 1));
            }
        }
    }

    if (!std::isfinite(options.xPitchMm) || !std::isfinite(options.yPitchMm)
        || !std::isfinite(options.zScaleMmPerUnit) || !std::isfinite(options.zOffsetMm)
        || options.xPitchMm <= 0.0 || options.yPitchMm <= 0.0)
    {
        return failure(GraphicsSceneFileError::InvalidData,
                        QStringLiteral("Depth import scale and pitch values must be finite and positive where required."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xScale = options.xPitchMm;
    frame.yScale = options.yPitchMm;
    frame.zScale = 1.0;
    frame.zOffset = 0.0;
    frame.zValues.resize(sampleCount, std::numeric_limits<float>::quiet_NaN());
    frame.validMask.resize(sampleCount, 0U);
    frame.rangeBits = maximum > 255 ? 16U : 8U;
    frame.rangeField = {
        "file.depth",
        "Depth",
        "mm",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        frame.rangeBits};
    frame.rangeRaw.resize(sampleCount, 0U);
    frame.sensorType = "Depth raster";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();
    for (std::size_t index = 0; index < sampleCount; ++index)
    {
        const double raw = rawValues[index];
        if (options.hasInvalidRawValue && raw == options.invalidRawValue)
        {
            continue;
        }
        const double value = raw * options.zScaleMmPerUnit + options.zOffsetMm;
        if (!std::isfinite(value)
            || value < static_cast<double>(std::numeric_limits<float>::lowest())
            || value > static_cast<double>(std::numeric_limits<float>::max()))
        {
            continue;
        }
        frame.zValues[index] = static_cast<float>(value);
        frame.validMask[index] = 1U;
        frame.rangeRaw[index] = static_cast<std::uint16_t>(raw);
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    result.frame.addRange("range", std::move(frame), "Range");
    setFrameMetadata(result.frame, filePath);
    return result;
}

vtkSmartPointer<vtkImageReader2> createImageReader(const QString& filePath)
{
    const QString extension = extensionOf(filePath);
    if (extension == QStringLiteral("tif") || extension == QStringLiteral("tiff"))
    {
        return vtkSmartPointer<vtkTIFFReader>::New();
    }
    if (extension == QStringLiteral("png"))
    {
        return vtkSmartPointer<vtkPNGReader>::New();
    }
    if (extension == QStringLiteral("pgm") || extension == QStringLiteral("pnm"))
    {
        return vtkSmartPointer<vtkPNMReader>::New();
    }
    return nullptr;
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
    const DepthRasterImportOptions& options)
{
    if (extensionOf(filePath) == QStringLiteral("pgm")
        || extensionOf(filePath) == QStringLiteral("pnm"))
    {
        return loadPgmRaster(filePath, options);
    }

    if (!std::isfinite(options.xPitchMm) || !std::isfinite(options.yPitchMm)
        || !std::isfinite(options.zScaleMmPerUnit) || !std::isfinite(options.zOffsetMm)
        || options.xPitchMm <= 0.0 || options.yPitchMm <= 0.0)
    {
        return failure(GraphicsSceneFileError::InvalidData,
                        QStringLiteral("Depth import scale and pitch values must be finite and positive where required."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    vtkSmartPointer<vtkImageReader2> reader = createImageReader(filePath);
    if (!reader)
    {
        return failure(GraphicsSceneFileError::UnsupportedExtension,
                        QStringLiteral("Unsupported depth raster extension."));
    }
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    if (!reader->CanReadFile(encodedPath.constData()))
    {
        return failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The depth raster reader rejected the file."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    reader->Update();
    vtkImageData* image = reader->GetOutput();
    if (!image)
    {
        return failure(GraphicsSceneFileError::DecodeFailed,
                        QStringLiteral("The depth raster could not be decoded."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    int dimensions[3]{};
    image->GetDimensions(dimensions);
    if (dimensions[0] <= 0 || dimensions[1] <= 0 || dimensions[2] != 1)
    {
        return failure(GraphicsSceneFileError::UnsupportedDimensions,
                        QStringLiteral("Only a single 2D depth plane is supported."),
                        GraphicsSceneFileKind::DepthRaster);
    }
    if (image->GetNumberOfScalarComponents() != 1)
    {
        return failure(GraphicsSceneFileError::UnsupportedChannels,
                        QStringLiteral("Depth rasters must contain exactly one scalar channel."),
                        GraphicsSceneFileKind::DepthRaster);
    }

    const int width = dimensions[0];
    const int height = dimensions[1];
    const std::size_t sampleCount = static_cast<std::size_t>(width)
        * static_cast<std::size_t>(height);
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.xScale = options.xPitchMm;
    frame.yScale = options.yPitchMm;
    frame.zScale = 1.0;
    frame.zOffset = 0.0;
    frame.zValues.resize(sampleCount, std::numeric_limits<float>::quiet_NaN());
    frame.validMask.resize(sampleCount, 0U);
    frame.sensorType = "Depth raster";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();
    frame.rangeBits = bitsForScalarType(image->GetScalarType());
    frame.rangeField = {
        "file.depth",
        "Depth",
        "mm",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        frame.rangeBits};
    if (image->GetScalarType() == VTK_UNSIGNED_CHAR
        || image->GetScalarType() == VTK_UNSIGNED_SHORT)
    {
        frame.rangeRaw.resize(sampleCount, 0U);
    }

    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y)
                * static_cast<std::size_t>(width) + static_cast<std::size_t>(x);
            const double raw = image->GetScalarComponentAsDouble(x, y, 0, 0);
            if (!std::isfinite(raw)
                || (options.hasInvalidRawValue && raw == options.invalidRawValue))
            {
                continue;
            }
            const double value = raw * options.zScaleMmPerUnit + options.zOffsetMm;
            if (!std::isfinite(value)
                || value < static_cast<double>(std::numeric_limits<float>::lowest())
                || value > static_cast<double>(std::numeric_limits<float>::max()))
            {
                continue;
            }
            frame.zValues[index] = static_cast<float>(value);
            frame.validMask[index] = 1U;
            if (!frame.rangeRaw.empty())
            {
                frame.rangeRaw[index] = static_cast<std::uint16_t>(std::clamp(
                    raw,
                    0.0,
                    static_cast<double>((std::numeric_limits<std::uint16_t>::max)())));
            }
        }
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    result.frame.addRange("range", std::move(frame), "Range");
    setFrameMetadata(result.frame, filePath);
    return result;
}
}

QStringList GraphicsSceneFileLoader::supportedExtensions()
{
    return {QStringLiteral("*.gfd"), QStringLiteral("*.csv"), QStringLiteral("*.ply"), QStringLiteral("*.stl"),
            QStringLiteral("*.obj"), QStringLiteral("*.vtp"), QStringLiteral("*.vti"),
            QStringLiteral("*.vts"), QStringLiteral("*.tif"),
            QStringLiteral("*.tiff"), QStringLiteral("*.png"), QStringLiteral("*.pgm"),
            QStringLiteral("*.pnm")};
}

bool GraphicsSceneFileLoader::supportsFile(const QString& filePath)
{
    const QString extension = extensionOf(filePath);
    return extension == QStringLiteral("gfd") || extension == QStringLiteral("csv") || extension == QStringLiteral("ply")
        || extension == QStringLiteral("stl") || extension == QStringLiteral("obj")
        || extension == QStringLiteral("vtp") || extension == QStringLiteral("vti")
        || extension == QStringLiteral("vts") || extension == QStringLiteral("tif")
        || extension == QStringLiteral("tiff") || extension == QStringLiteral("png")
        || extension == QStringLiteral("pgm") || extension == QStringLiteral("pnm");
}

GraphicsFrameFileLoadResult GraphicsSceneFileLoader::load(
    const QString& filePath,
    const DepthRasterImportOptions& depthOptions)
{
    installNonInteractiveVtkOutputWindow();

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return failure(GraphicsSceneFileError::FileNotFound,
                        QStringLiteral("The selected file does not exist."));
    }

    const QString extension = extensionOf(filePath);
    if (extension == QStringLiteral("gfd"))
    {
        return GraphicsSceneFileIO::loadGraphicsFrame(filePath);
    }
    if (extension == QStringLiteral("csv"))
    {
        if (!GraphicsThirdPartyRangeCsvAdapter::canLoad(filePath))
        {
            return failure(GraphicsSceneFileError::UnsupportedExtension,
                            QStringLiteral("Only recognized third-party range CSV exports are supported."));
        }
        QString diagnostic;
        std::optional<RangeFrame> frame = GraphicsThirdPartyRangeCsvAdapter::load(
            filePath,
            GraphicsThirdPartyRangeCsvAdapter::DefaultMaxSamples,
            &diagnostic);
        if (!frame.has_value())
        {
            return failure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The third-party range CSV could not be decoded."),
                            GraphicsSceneFileKind::ThirdPartyRangeCsv);
        }
        GraphicsFrameFileLoadResult result;
        result.kind = GraphicsSceneFileKind::ThirdPartyRangeCsv;
        result.frame.addRange("range", std::move(*frame), "Range");
        result.diagnostic = std::move(diagnostic);
        setFrameMetadata(result.frame, filePath);
        return result;
    }
    if (extension == QStringLiteral("vti"))
    {
        return GraphicsSceneFileIO::loadVti(filePath);
    }
    if (extension == QStringLiteral("vts"))
    {
        return GraphicsSceneFileIO::loadVts(filePath);
    }
    if (extension == QStringLiteral("tif") || extension == QStringLiteral("tiff"))
    {
        return GraphicsInputFileLoader::loadFrame(filePath);
    }
    if (extension == QStringLiteral("png") || extension == QStringLiteral("pgm")
        || extension == QStringLiteral("pnm"))
    {
        return loadDepthRaster(filePath, depthOptions);
    }
    if (extension == QStringLiteral("ply") || extension == QStringLiteral("stl")
        || extension == QStringLiteral("obj") || extension == QStringLiteral("vtp"))
    {
        return loadGeometry(filePath);
    }
    return failure(GraphicsSceneFileError::UnsupportedExtension,
                    QStringLiteral("The selected file type is not supported."));
}
