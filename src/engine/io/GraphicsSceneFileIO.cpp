#include "GraphicsSceneFileIO.h"

#include "engine/GraphicsImageQtAdapter.h"
#include "engine/range/RangeFramePointCloudBuilder.h"

#include <QBuffer>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTextStream>

#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkDataSet.h>
#include <vtkDoubleArray.h>
#include <vtkFieldData.h>
#include <vtkFloatArray.h>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStringArray.h>
#include <vtkStructuredGrid.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedCharArray.h>
#include <vtkUnsignedShortArray.h>
#include <vtkXMLImageDataReader.h>
#include <vtkXMLImageDataWriter.h>
#include <vtkXMLPolyDataWriter.h>
#include <vtkXMLStructuredGridReader.h>
#include <vtkXMLStructuredGridWriter.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace
{
constexpr char kMagic[] = "PG3D\0";
constexpr quint16 kVersion = 3;
constexpr quint8 kImageFlag = 1U << 0U;
constexpr quint8 kRangeFlag = 1U << 1U;
constexpr quint8 kPointCloudFlag = 1U << 2U;
constexpr quint8 kSurfaceMeshFlag = 1U << 3U;
constexpr quint8 kKnownFlags = kImageFlag | kRangeFlag | kPointCloudFlag | kSurfaceMeshFlag;
constexpr std::size_t kMaxElements = 50U * 1000U * 1000U;
constexpr quint64 kMaxBlobBytes = 1024ULL * 1024ULL * 1024ULL;
constexpr quint64 kMaxStringBytes = 1024ULL * 1024ULL;

GraphicsSceneFileIO::SaveResult failure(const QString& error)
{
    GraphicsSceneFileIO::SaveResult result;
    result.error = error;
    return result;
}

GraphicsFrameFileLoadResult loadFailure(const GraphicsSceneFileError error,
                                        const QString& diagnostic,
                                        const GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown)
{
    GraphicsFrameFileLoadResult result;
    result.error = error;
    result.kind = kind;
    result.diagnostic = diagnostic;
    return result;
}

QString withExtension(const QString& filePath, const QString& extension)
{
    return QFileInfo(filePath).suffix().isEmpty()
        ? filePath + QStringLiteral(".") + extension
        : filePath;
}

bool writeBlob(QDataStream& stream, const QByteArray& data, const quint64 maxBytes)
{
    if (static_cast<quint64>(data.size()) > maxBytes)
    {
        return false;
    }
    stream << static_cast<quint64>(data.size());
    return data.isEmpty()
        || stream.writeRawData(data.constData(), data.size()) == data.size();
}

bool readBlob(QDataStream& stream, QByteArray& data, const quint64 maxBytes)
{
    quint64 size = 0;
    stream >> size;
    if (stream.status() != QDataStream::Ok || size > maxBytes
        || size > static_cast<quint64>((std::numeric_limits<int>::max)()))
    {
        return false;
    }

    data.resize(static_cast<qsizetype>(size));
    return data.isEmpty()
        || stream.readRawData(data.data(), static_cast<int>(size)) == static_cast<int>(size);
}

bool writeString(QDataStream& stream, const std::string& value)
{
    return writeBlob(stream, QByteArray::fromStdString(value), kMaxStringBytes);
}

bool readString(QDataStream& stream, std::string& value)
{
    QByteArray data;
    if (!readBlob(stream, data, kMaxStringBytes))
    {
        return false;
    }
    value = data.toStdString();
    return true;
}

template <typename T>
bool writeVector(QDataStream& stream, const std::vector<T>& values)
{
    if (values.size() > kMaxElements
        || values.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()) / sizeof(T))
    {
        return false;
    }
    stream << static_cast<quint64>(values.size());
    const int bytes = static_cast<int>(values.size() * sizeof(T));
    return bytes == 0
        || stream.writeRawData(reinterpret_cast<const char*>(values.data()), bytes) == bytes;
}

template <typename T>
bool readVector(QDataStream& stream, std::vector<T>& values, const std::size_t maxElements)
{
    quint64 count = 0;
    stream >> count;
    if (stream.status() != QDataStream::Ok
        || count > maxElements
        || count > static_cast<quint64>((std::numeric_limits<int>::max)()) / sizeof(T))
    {
        return false;
    }

    values.resize(static_cast<std::size_t>(count));
    const int bytes = static_cast<int>(count * sizeof(T));
    return bytes == 0
        || stream.readRawData(reinterpret_cast<char*>(values.data()), bytes) == bytes;
}

bool writeDescriptor(QDataStream& stream, const MeasurementFieldDescriptor& descriptor)
{
    return writeString(stream, descriptor.id)
        && writeString(stream, descriptor.displayName)
        && writeString(stream, descriptor.unitSymbol)
        && (stream << static_cast<quint8>(descriptor.domain),
            stream << static_cast<quint8>(descriptor.sampleKind),
            stream << descriptor.bitsPerSample,
            stream.status() == QDataStream::Ok);
}

bool readDescriptor(QDataStream& stream, MeasurementFieldDescriptor& descriptor)
{
    quint8 domain = 0;
    quint8 sampleKind = 0;
    if (!readString(stream, descriptor.id)
        || !readString(stream, descriptor.displayName)
        || !readString(stream, descriptor.unitSymbol))
    {
        return false;
    }
    stream >> domain >> sampleKind >> descriptor.bitsPerSample;
    if (stream.status() != QDataStream::Ok
        || domain > static_cast<quint8>(MeasurementValueDomain::Displayed)
        || sampleKind > static_cast<quint8>(MeasurementSampleKind::Scalar))
    {
        return false;
    }
    descriptor.domain = static_cast<MeasurementValueDomain>(domain);
    descriptor.sampleKind = static_cast<MeasurementSampleKind>(sampleKind);
    return true;
}

bool writeRangeFrame(QDataStream& stream, const RangeFrame& frame)
{
    if (!frame.isValid())
    {
        return false;
    }

    stream << static_cast<qint32>(frame.width)
           << static_cast<qint32>(frame.height)
           << static_cast<quint8>(frame.lengthUnit)
           << frame.xScale << frame.yScale << frame.zScale
           << frame.xOffset << frame.yOffset << frame.zOffset
           << static_cast<quint8>(frame.xyCoordinateMode);
    if (stream.status() != QDataStream::Ok
        || !writeVector(stream, frame.zValues)
        || !writeVector(stream, frame.xValues)
        || !writeVector(stream, frame.yValues)
        || !writeVector(stream, frame.validMask)
        || !writeVector(stream, frame.intensityValidMask)
        || !writeVector(stream, frame.confidenceValidMask)
        || !writeVector(stream, frame.intensity)
        || !writeVector(stream, frame.confidence)
        || !writeVector(stream, frame.rangeRaw)
        || !writeVector(stream, frame.intensityRaw)
        || !writeVector(stream, frame.confidenceRaw)
        || !writeVector(stream, frame.rgb))
    {
        return false;
    }
    stream << frame.rangeBits << frame.intensityBits << frame.confidenceBits;
    return writeDescriptor(stream, frame.rangeField)
        && writeDescriptor(stream, frame.intensityField)
        && writeDescriptor(stream, frame.confidenceField)
        && writeString(stream, frame.sensorType)
        && writeString(stream, frame.frameId);
}

bool readRangeFrame(QDataStream& stream, RangeFrame& frame)
{
    qint32 width = 0;
    qint32 height = 0;
    quint8 lengthUnit = 0;
    quint8 coordinateMode = 0;
    stream >> width >> height >> lengthUnit
           >> frame.xScale >> frame.yScale >> frame.zScale
           >> frame.xOffset >> frame.yOffset >> frame.zOffset
           >> coordinateMode;
    if (stream.status() != QDataStream::Ok || width <= 0 || height <= 0
        || lengthUnit > static_cast<quint8>(GraphicsLengthUnit::Nanometer)
        || coordinateMode > static_cast<quint8>(RangeFrameXYCoordinateMode::ExplicitXY))
    {
        return false;
    }
    const std::size_t unsignedWidth = static_cast<std::size_t>(width);
    const std::size_t unsignedHeight = static_cast<std::size_t>(height);
    if (unsignedHeight > (std::numeric_limits<std::size_t>::max)() / unsignedWidth)
    {
        return false;
    }
    const std::size_t expected = unsignedWidth * unsignedHeight;
    if (expected > kMaxElements
        || !readVector(stream, frame.zValues, expected)
        || !readVector(stream, frame.xValues, expected)
        || !readVector(stream, frame.yValues, expected)
        || !readVector(stream, frame.validMask, expected)
        || !readVector(stream, frame.intensityValidMask, expected)
        || !readVector(stream, frame.confidenceValidMask, expected)
        || !readVector(stream, frame.intensity, expected)
        || !readVector(stream, frame.confidence, expected)
        || !readVector(stream, frame.rangeRaw, expected)
        || !readVector(stream, frame.intensityRaw, expected)
        || !readVector(stream, frame.confidenceRaw, expected)
        || !readVector(stream, frame.rgb, expected * 3U))
    {
        return false;
    }
    stream >> frame.rangeBits >> frame.intensityBits >> frame.confidenceBits;
    if (!readDescriptor(stream, frame.rangeField)
        || !readDescriptor(stream, frame.intensityField)
        || !readDescriptor(stream, frame.confidenceField)
        || !readString(stream, frame.sensorType)
        || !readString(stream, frame.frameId))
    {
        return false;
    }
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = static_cast<GraphicsLengthUnit>(lengthUnit);
    frame.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(coordinateMode);
    return frame.isValid();
}

bool writePointCloud(QDataStream& stream, const PointCloudData& cloud)
{
    if (!cloud.isValid() || !writeVector(stream, cloud.xyz) || !writeVector(stream, cloud.rgb)
        || cloud.scalarFields.size() > 64U)
    {
        return false;
    }
    stream << static_cast<quint32>(cloud.scalarFields.size());
    for (const ScalarField& field : cloud.scalarFields)
    {
        if (!writeString(stream, field.name)
            || !writeVector(stream, field.values)
            || !writeDescriptor(stream, field.descriptor))
        {
            return false;
        }
    }
    return stream.status() == QDataStream::Ok;
}

bool readPointCloud(QDataStream& stream, PointCloudData& cloud)
{
    if (!readVector(stream, cloud.xyz, kMaxElements * 3U)
        || !readVector(stream, cloud.rgb, kMaxElements * 3U))
    {
        return false;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok || fieldCount > 64U)
    {
        return false;
    }
    cloud.scalarFields.resize(fieldCount);
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    for (ScalarField& field : cloud.scalarFields)
    {
        if (!readString(stream, field.name)
            || !readVector(stream, field.values, pointCount)
            || !readDescriptor(stream, field.descriptor))
        {
            return false;
        }
    }
    return cloud.isValid();
}

bool writeSurfaceMesh(QDataStream& stream, const SurfaceMeshData& mesh)
{
    return mesh.isValid()
        && writeVector(stream, mesh.xyz)
        && writeVector(stream, mesh.triangles)
        && writeVector(stream, mesh.scalars)
        && writeVector(stream, mesh.rgb)
        && mesh.scalarFields.size() <= 64U
        && ([&]()
        {
            stream << static_cast<quint32>(mesh.scalarFields.size());
            for (const ScalarField& field : mesh.scalarFields)
            {
                if (!writeString(stream, field.name)
                    || !writeVector(stream, field.values)
                    || !writeDescriptor(stream, field.descriptor))
                {
                    return false;
                }
            }
            return stream.status() == QDataStream::Ok;
        })();
}

bool readSurfaceMesh(QDataStream& stream, SurfaceMeshData& mesh)
{
    if (!readVector(stream, mesh.xyz, kMaxElements * 3U)
        || !readVector(stream, mesh.triangles, kMaxElements * 3U)
        || !readVector(stream, mesh.scalars, kMaxElements)
        || !readVector(stream, mesh.rgb, kMaxElements * 3U))
    {
        return false;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok || fieldCount > 64U)
    {
        return false;
    }
    mesh.scalarFields.resize(fieldCount);
    const std::size_t pointCount = mesh.xyz.size() / 3U;
    for (ScalarField& field : mesh.scalarFields)
    {
        if (!readString(stream, field.name)
            || !readVector(stream, field.values, pointCount)
            || !readDescriptor(stream, field.descriptor))
        {
            return false;
        }
    }
    return mesh.isValid();
}

bool writeView(QDataStream& stream, const std::optional<InitialView3D>& view)
{
    stream << static_cast<quint8>(view.has_value() ? 1U : 0U);
    if (!view.has_value())
    {
        return stream.status() == QDataStream::Ok;
    }
    for (const double value : view->lookDirection)
    {
        stream << value;
    }
    for (const double value : view->viewUp)
    {
        stream << value;
    }
    stream << view->distanceScale << static_cast<quint8>(view->parallelProjection ? 1U : 0U);
    return stream.status() == QDataStream::Ok;
}

bool readView(QDataStream& stream, std::optional<InitialView3D>& view)
{
    quint8 present = 0;
    stream >> present;
    if (stream.status() != QDataStream::Ok || present > 1U)
    {
        return false;
    }
    if (present == 0U)
    {
        view.reset();
        return true;
    }
    InitialView3D value;
    for (double& component : value.lookDirection)
    {
        stream >> component;
    }
    for (double& component : value.viewUp)
    {
        stream >> component;
    }
    quint8 parallel = 0;
    stream >> value.distanceScale >> parallel;
    if (stream.status() != QDataStream::Ok || parallel > 1U)
    {
        return false;
    }
    value.parallelProjection = parallel != 0U;
    view = value;
    return true;
}

struct FileMetadata
{
    GraphicsFrameMetadata frame;
    bool retainSurfaceMesh = false;
    std::optional<GraphicsDisplayMode> savedDisplayMode;
    quint8 derivedContent = 0U;
};

bool writeMeta(QDataStream& stream, const FileMetadata& meta)
{
    const bool hasSavedDisplayMode = meta.savedDisplayMode.has_value();
    return writeString(stream, meta.frame.sourceName)
        && writeString(stream, meta.frame.cohortId)
        && writeString(stream, meta.frame.frameId)
        && (stream << meta.frame.frameIndex,
            stream << static_cast<quint8>(meta.retainSurfaceMesh ? 1U : 0U),
            stream << static_cast<quint8>(meta.frame.colorRegistration),
            stream << static_cast<quint8>(hasSavedDisplayMode ? 1U : 0U),
            stream << static_cast<quint8>(hasSavedDisplayMode
                                              ? *meta.savedDisplayMode
                                              : GraphicsDisplayMode::Image2D),
            stream << meta.derivedContent,
            stream.status() == QDataStream::Ok);
}

bool readMeta(QDataStream& stream, FileMetadata& meta)
{
    quint8 retainSurfaceMesh = 0;
    quint8 colorRegistration = 0;
    quint8 hasSavedDisplayMode = 0;
    quint8 savedDisplayMode = 0;
    quint8 derivedContent = 0;
    if (!readString(stream, meta.frame.sourceName)
        || !readString(stream, meta.frame.cohortId)
        || !readString(stream, meta.frame.frameId))
    {
        return false;
    }
    stream >> meta.frame.frameIndex >> retainSurfaceMesh >> colorRegistration
           >> hasSavedDisplayMode >> savedDisplayMode >> derivedContent;
    if (stream.status() != QDataStream::Ok || retainSurfaceMesh > 1U
        || colorRegistration > static_cast<quint8>(GraphicsImageRegistration::RangeRegisteredToImage)
        || hasSavedDisplayMode > 1U
        || savedDisplayMode > static_cast<quint8>(GraphicsDisplayMode::PointCloud3D)
        || (derivedContent & ~static_cast<quint8>(GraphicsFrameComponent::All)) != 0U)
    {
        return false;
    }
    meta.retainSurfaceMesh = retainSurfaceMesh != 0U;
    meta.frame.colorRegistration = static_cast<GraphicsImageRegistration>(colorRegistration);
    meta.savedDisplayMode = hasSavedDisplayMode
        ? std::optional<GraphicsDisplayMode>(static_cast<GraphicsDisplayMode>(savedDisplayMode))
        : std::nullopt;
    meta.derivedContent = derivedContent;
    return true;
}

std::optional<SurfaceMeshData> buildSurfaceMesh(const RangeFrame& frame)
{
    if (!RangeFramePointCloudBuilder::canBuild(frame))
    {
        return std::nullopt;
    }

    const std::size_t width = static_cast<std::size_t>(frame.width);
    const std::size_t height = static_cast<std::size_t>(frame.height);
    const std::size_t pointCount = width * height;
    const bool hasRgb = frame.rgb.size() == pointCount * 3U;
    std::vector<std::int64_t> pointIds(pointCount, -1);
    SurfaceMeshData mesh;
    mesh.xyz.reserve(pointCount * 3U);
    mesh.scalars.reserve(pointCount);
    if (hasRgb)
    {
        mesh.rgb.reserve(pointCount * 3U);
    }

    for (int y = 0; y < frame.height; ++y)
    {
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * width
                + static_cast<std::size_t>(x);
            if (!frame.validMask.empty() && frame.validMask[index] == 0U)
            {
                continue;
            }
            const float worldX = frame.worldXAt(index, x, GraphicsLengthUnit::Millimeter);
            const float worldY = frame.worldYAt(index, y, GraphicsLengthUnit::Millimeter);
            const float worldZ = frame.worldZAt(index, GraphicsLengthUnit::Millimeter);
            if (!std::isfinite(worldX) || !std::isfinite(worldY) || !std::isfinite(worldZ))
            {
                continue;
            }

            pointIds[index] = static_cast<std::int64_t>(mesh.xyz.size() / 3U);
            mesh.xyz.insert(mesh.xyz.end(), {worldX, worldY, worldZ});
            mesh.scalars.push_back(worldZ);
            if (hasRgb)
            {
                const std::size_t colorOffset = index * 3U;
                mesh.rgb.insert(mesh.rgb.end(), frame.rgb.begin() + static_cast<std::ptrdiff_t>(colorOffset),
                                frame.rgb.begin() + static_cast<std::ptrdiff_t>(colorOffset + 3U));
            }
        }
    }

    for (std::size_t y = 0; y + 1U < height; ++y)
    {
        for (std::size_t x = 0; x + 1U < width; ++x)
        {
            const std::size_t p00Index = y * width + x;
            const std::size_t p10Index = p00Index + 1U;
            const std::size_t p01Index = p00Index + width;
            const std::size_t p11Index = p01Index + 1U;
            const std::int64_t p00 = pointIds[p00Index];
            const std::int64_t p10 = pointIds[p10Index];
            const std::int64_t p01 = pointIds[p01Index];
            const std::int64_t p11 = pointIds[p11Index];
            if (p00 >= 0 && p10 >= 0 && p11 >= 0)
            {
                mesh.triangles.insert(mesh.triangles.end(), {
                    static_cast<std::uint32_t>(p00),
                    static_cast<std::uint32_t>(p10),
                    static_cast<std::uint32_t>(p11)});
            }
            if (p00 >= 0 && p11 >= 0 && p01 >= 0)
            {
                mesh.triangles.insert(mesh.triangles.end(), {
                    static_cast<std::uint32_t>(p00),
                    static_cast<std::uint32_t>(p11),
                    static_cast<std::uint32_t>(p01)});
            }
        }
    }

    return mesh.isValid() ? std::optional<SurfaceMeshData>(std::move(mesh)) : std::nullopt;
}

constexpr char kVtkFormatField[] = "PlaygroundFormat";
constexpr char kVtkLengthUnitField[] = "PlaygroundLengthUnit";
constexpr char kVtkCoordinateModeField[] = "PlaygroundCoordinateMode";
constexpr char kVtkExplicitCoordinatesField[] = "PlaygroundExplicitCoordinates";
constexpr char kVtkValidMaskModeField[] = "PlaygroundValidMaskMode";
constexpr char kVtkSensorTypeField[] = "PlaygroundSensorType";
constexpr char kVtkFrameIdField[] = "PlaygroundFrameId";
constexpr char kVtkRangeFieldName[] = "PlaygroundRangeFieldName";
constexpr char kVtkRangeFieldUnit[] = "PlaygroundRangeFieldUnit";
constexpr char kVtkIntensityFieldName[] = "PlaygroundIntensityFieldName";
constexpr char kVtkIntensityFieldUnit[] = "PlaygroundIntensityFieldUnit";
constexpr char kVtkConfidenceFieldName[] = "PlaygroundConfidenceFieldName";
constexpr char kVtkConfidenceFieldUnit[] = "PlaygroundConfidenceFieldUnit";

void addVtkStringField(vtkFieldData* fieldData, const char* name, const std::string& value)
{
    if (!fieldData || value.empty())
    {
        return;
    }
    auto field = vtkSmartPointer<vtkStringArray>::New();
    field->SetName(name);
    field->InsertNextValue(value);
    fieldData->AddArray(field);
}

void addVtkDoubleField(vtkFieldData* fieldData, const char* name, const double value)
{
    if (!fieldData)
    {
        return;
    }
    auto field = vtkSmartPointer<vtkDoubleArray>::New();
    field->SetName(name);
    field->InsertNextValue(value);
    fieldData->AddArray(field);
}

void addRangeMetadata(vtkFieldData* fieldData, const RangeFrame& frame)
{
    addVtkStringField(fieldData, kVtkFormatField, "RangeFrame");
    addVtkStringField(fieldData, kVtkLengthUnitField,
                      std::to_string(static_cast<int>(frame.lengthUnit)));
    addVtkStringField(fieldData, kVtkCoordinateModeField,
                      std::to_string(static_cast<int>(frame.xyCoordinateMode)));
    addVtkStringField(fieldData, kVtkExplicitCoordinatesField,
                      frame.xValues.empty() && frame.yValues.empty() ? "0" : "1");
    addVtkStringField(fieldData, kVtkValidMaskModeField,
                      frame.validMask.empty() ? "implicit-all" : "explicit");
    addVtkStringField(fieldData, kVtkSensorTypeField, frame.sensorType);
    addVtkStringField(fieldData, kVtkFrameIdField, frame.frameId);
    addVtkStringField(fieldData, kVtkRangeFieldName, frame.rangeField.displayName);
    addVtkStringField(fieldData, kVtkRangeFieldUnit, frame.rangeField.unitSymbol);
    addVtkStringField(fieldData, kVtkIntensityFieldName, frame.intensityField.displayName);
    addVtkStringField(fieldData, kVtkIntensityFieldUnit, frame.intensityField.unitSymbol);
    addVtkStringField(fieldData, kVtkConfidenceFieldName, frame.confidenceField.displayName);
    addVtkStringField(fieldData, kVtkConfidenceFieldUnit, frame.confidenceField.unitSymbol);
    addVtkDoubleField(fieldData, "PlaygroundXScale", frame.xScale);
    addVtkDoubleField(fieldData, "PlaygroundYScale", frame.yScale);
    addVtkDoubleField(fieldData, "PlaygroundZScale", frame.zScale);
    addVtkDoubleField(fieldData, "PlaygroundXOffset", frame.xOffset);
    addVtkDoubleField(fieldData, "PlaygroundYOffset", frame.yOffset);
    addVtkDoubleField(fieldData, "PlaygroundZOffset", frame.zOffset);
}

void addFloatArray(vtkPointData* pointData,
                   const char* name,
                   const std::vector<float>& values)
{
    if (!pointData || values.empty())
    {
        return;
    }
    auto array = vtkSmartPointer<vtkFloatArray>::New();
    array->SetName(name);
    array->SetNumberOfComponents(1);
    array->SetNumberOfTuples(static_cast<vtkIdType>(values.size()));
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        array->SetValue(static_cast<vtkIdType>(index), values[index]);
    }
    pointData->AddArray(array);
}

void addByteArray(vtkPointData* pointData,
                  const char* name,
                  const std::vector<std::uint8_t>& values)
{
    if (!pointData || values.empty())
    {
        return;
    }
    auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
    array->SetName(name);
    array->SetNumberOfComponents(1);
    array->SetNumberOfTuples(static_cast<vtkIdType>(values.size()));
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        array->SetValue(static_cast<vtkIdType>(index), values[index]);
    }
    pointData->AddArray(array);
}

void addUShortArray(vtkPointData* pointData,
                    const char* name,
                    const std::vector<std::uint16_t>& values)
{
    if (!pointData || values.empty())
    {
        return;
    }
    auto array = vtkSmartPointer<vtkUnsignedShortArray>::New();
    array->SetName(name);
    array->SetNumberOfComponents(1);
    array->SetNumberOfTuples(static_cast<vtkIdType>(values.size()));
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        array->SetValue(static_cast<vtkIdType>(index), values[index]);
    }
    pointData->AddArray(array);
}

void addRgbArray(vtkPointData* pointData, const std::vector<std::uint8_t>& values)
{
    if (!pointData || values.empty() || values.size() % 3U != 0U)
    {
        return;
    }
    auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
    array->SetName("RGB");
    array->SetNumberOfComponents(3);
    array->SetNumberOfTuples(static_cast<vtkIdType>(values.size() / 3U));
    for (std::size_t index = 0; index < values.size() / 3U; ++index)
    {
        array->SetTuple3(static_cast<vtkIdType>(index),
                         values[index * 3U],
                         values[index * 3U + 1U],
                         values[index * 3U + 2U]);
    }
    pointData->AddArray(array);
}

void addScalarFields(vtkPointData* pointData, const std::vector<ScalarField>& fields)
{
    for (std::size_t index = 0; index < fields.size(); ++index)
    {
        const ScalarField& field = fields[index];
        if (field.values.empty())
        {
            continue;
        }
        const std::string name = field.name.empty()
            ? (field.descriptor.id.empty() ? "ScalarField" : field.descriptor.id)
            : field.name;
        addFloatArray(pointData, name.c_str(), field.values);
    }
}

void addRangePointData(vtkPointData* pointData,
                       vtkFieldData* fieldData,
                       const RangeFrame& frame)
{
    const std::size_t count = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    std::vector<float> worldZ(count, std::numeric_limits<float>::quiet_NaN());
    for (std::size_t index = 0; index < count; ++index)
    {
        worldZ[index] = frame.worldZAt(index, GraphicsLengthUnit::Millimeter);
    }
    addFloatArray(pointData, "Range", frame.zValues);
    addFloatArray(pointData, "Z", worldZ);
    addByteArray(pointData, "ValidMask", frame.validMask);
    addFloatArray(pointData, "Intensity", frame.intensity);
    addFloatArray(pointData, "Confidence", frame.confidence);
    addByteArray(pointData, "IntensityValidMask", frame.intensityValidMask);
    addByteArray(pointData, "ConfidenceValidMask", frame.confidenceValidMask);
    addUShortArray(pointData, "RangeRaw", frame.rangeRaw);
    addUShortArray(pointData, "IntensityRaw", frame.intensityRaw);
    addUShortArray(pointData, "ConfidenceRaw", frame.confidenceRaw);
    addRgbArray(pointData, frame.rgb);
    addRangeMetadata(fieldData, frame);
}

template <typename Writer, typename DataSet>
GraphicsSceneFileIO::SaveResult writeVtkData(Writer* writer,
                                             DataSet* data,
                                             const QString& requestedFilePath,
                                             const QString& extension)
{
    if (requestedFilePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }
    const QString filePath = withExtension(requestedFilePath, extension);
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        return failure(file.errorString().isEmpty()
                           ? QStringLiteral("Could not open the VTK XML destination.")
                           : file.errorString());
    }
    QTemporaryFile staging(filePath + QStringLiteral(".XXXXXX"));
    staging.setAutoRemove(true);
    if (!staging.open())
    {
        return failure(QStringLiteral("Could not create a temporary VTK XML file."));
    }
    const QString stagingPath = staging.fileName();
    staging.close();
    const QByteArray encodedPath = QFile::encodeName(stagingPath);
    writer->SetFileName(encodedPath.constData());
    writer->SetInputData(data);
    writer->SetDataModeToAppended();
    writer->SetCompressorTypeToZLib();
    if (writer->Write() == 0)
    {
        return failure(QStringLiteral("Could not write the VTK XML file."));
    }
    QFile staged(stagingPath);
    if (!staged.open(QIODevice::ReadOnly))
    {
        return failure(QStringLiteral("Could not read the temporary VTK XML file."));
    }
    while (!staged.atEnd())
    {
        const QByteArray chunk = staged.read(1 << 20);
        if (file.write(chunk) != static_cast<qint64>(chunk.size()))
        {
            return failure(QStringLiteral("Could not write the VTK XML file."));
        }
    }
    if (staged.error() != QFileDevice::NoError)
    {
        return failure(QStringLiteral("Could not read the temporary VTK XML file."));
    }
    if (!file.commit())
    {
        return failure(file.errorString().isEmpty()
                           ? QStringLiteral("Could not commit the VTK XML file.")
                           : file.errorString());
    }
    GraphicsSceneFileIO::SaveResult result;
    result.success = true;
    result.filePath = filePath;
    return result;
}

std::optional<PointCloudData> pointCloudForExport(
    const GraphicsFrame& frame,
    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (displayMode == GraphicsDisplayMode::Surface3D)
    {
        return std::nullopt;
    }
    if (frame.pointCloud.has_value() && frame.pointCloud->isValid())
    {
        return frame.pointCloud;
    }
    if (frame.rangeFrame.has_value() && frame.rangeFrame->isValid())
    {
        PointCloudData cloud = RangeFramePointCloudBuilder::build(*frame.rangeFrame);
        if (cloud.isValid())
        {
            return cloud;
        }
    }
    if (frame.surfaceMesh.has_value() && frame.surfaceMesh->isValid())
    {
        PointCloudData cloud;
        cloud.xyz = frame.surfaceMesh->xyz;
        cloud.rgb = frame.surfaceMesh->rgb;
        cloud.scalarFields = frame.surfaceMesh->scalarFields;
        if (cloud.isValid())
        {
            return cloud;
        }
    }
    return std::nullopt;
}

std::optional<SurfaceMeshData> surfaceForExport(
    const GraphicsFrame& frame,
    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        return std::nullopt;
    }
    if (frame.surfaceMesh.has_value() && frame.surfaceMesh->isValid())
    {
        return frame.surfaceMesh;
    }
    if (frame.rangeFrame.has_value() && frame.rangeFrame->isValid())
    {
        return buildSurfaceMesh(*frame.rangeFrame);
    }
    return std::nullopt;
}

std::optional<QString> vtkStringField(vtkFieldData* fieldData, const char* name)
{
    if (!fieldData)
    {
        return std::nullopt;
    }
    const auto* field = vtkStringArray::SafeDownCast(fieldData->GetAbstractArray(name));
    if (!field || field->GetNumberOfValues() == 0)
    {
        return std::nullopt;
    }
    return QString::fromStdString(field->GetValue(0));
}

std::optional<double> vtkDoubleField(vtkFieldData* fieldData, const char* name)
{
    if (!fieldData)
    {
        return std::nullopt;
    }
    auto* field = vtkDataArray::SafeDownCast(fieldData->GetAbstractArray(name));
    if (!field || field->GetNumberOfTuples() == 0 || field->GetNumberOfComponents() != 1)
    {
        return std::nullopt;
    }
    return field->GetComponent(0, 0);
}

std::vector<float> vtkFloatValues(vtkPointData* pointData,
                                  const char* name,
                                  const vtkIdType count)
{
    std::vector<float> values;
    if (!pointData)
    {
        return values;
    }
    vtkDataArray* array = pointData->GetArray(name);
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 1)
    {
        return values;
    }
    values.resize(static_cast<std::size_t>(count));
    for (vtkIdType index = 0; index < count; ++index)
    {
        const double value = array->GetComponent(index, 0);
        if (value < static_cast<double>(std::numeric_limits<float>::lowest())
            || value > static_cast<double>(std::numeric_limits<float>::max()))
        {
            return {};
        }
        values[static_cast<std::size_t>(index)] = static_cast<float>(value);
    }
    return values;
}

std::vector<std::uint8_t> vtkByteValues(vtkPointData* pointData,
                                        const char* name,
                                        const vtkIdType count)
{
    std::vector<std::uint8_t> values;
    if (!pointData)
    {
        return values;
    }
    vtkDataArray* array = pointData->GetArray(name);
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 1)
    {
        return values;
    }
    values.resize(static_cast<std::size_t>(count));
    for (vtkIdType index = 0; index < count; ++index)
    {
        values[static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(
            std::clamp(array->GetComponent(index, 0), 0.0, 255.0));
    }
    return values;
}

std::vector<std::uint16_t> vtkUShortValues(vtkPointData* pointData,
                                           const char* name,
                                           const vtkIdType count)
{
    std::vector<std::uint16_t> values;
    if (!pointData)
    {
        return values;
    }
    vtkDataArray* array = pointData->GetArray(name);
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 1)
    {
        return values;
    }
    values.resize(static_cast<std::size_t>(count));
    for (vtkIdType index = 0; index < count; ++index)
    {
        values[static_cast<std::size_t>(index)] = static_cast<std::uint16_t>(
            std::clamp(array->GetComponent(index, 0), 0.0, 65535.0));
    }
    return values;
}

std::vector<std::uint8_t> vtkRgbValues(vtkPointData* pointData,
                                       const vtkIdType count)
{
    std::vector<std::uint8_t> values;
    if (!pointData)
    {
        return values;
    }
    vtkDataArray* array = pointData->GetArray("RGB");
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 3)
    {
        return values;
    }
    values.resize(static_cast<std::size_t>(count) * 3U);
    for (vtkIdType index = 0; index < count; ++index)
    {
        const std::size_t base = static_cast<std::size_t>(index) * 3U;
        for (int component = 0; component < 3; ++component)
        {
            values[base + static_cast<std::size_t>(component)] = static_cast<std::uint8_t>(
                std::clamp(array->GetComponent(index, component), 0.0, 255.0));
        }
    }
    return values;
}

GraphicsFrameFileLoadResult loadStructuredRange(vtkDataSet* data,
                                                const int width,
                                                const int height,
                                                const double fallbackXScale,
                                                const double fallbackYScale,
                                                const double fallbackXOffset,
                                                const double fallbackYOffset,
                                                const bool readCoordinates,
                                                const QString& filePath)
{
    if (!data || width <= 0 || height <= 0)
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data dimensions are invalid."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    const vtkIdType count = static_cast<vtkIdType>(width) * static_cast<vtkIdType>(height);
    vtkPointData* pointData = data->GetPointData();
    const std::vector<float> range = vtkFloatValues(pointData, "Range", count);
    const std::vector<float> worldZ = vtkFloatValues(pointData, "Z", count);
    if (range.empty() && worldZ.empty())
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data has no Range or Z array."),
                           GraphicsSceneFileKind::DepthRaster);
    }

    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = static_cast<GraphicsLengthUnit>(static_cast<int>(
        vtkStringField(data->GetFieldData(), kVtkLengthUnitField).value_or(QStringLiteral("0")).toInt()));
    if (static_cast<int>(frame.lengthUnit) < static_cast<int>(GraphicsLengthUnit::Millimeter)
        || static_cast<int>(frame.lengthUnit) > static_cast<int>(GraphicsLengthUnit::Nanometer))
    {
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    }
    frame.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(static_cast<int>(
        vtkStringField(data->GetFieldData(), kVtkCoordinateModeField).value_or(QStringLiteral("0")).toInt()));
    if (static_cast<int>(frame.xyCoordinateMode) > static_cast<int>(RangeFrameXYCoordinateMode::ExplicitXY))
    {
        frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    }
    frame.xScale = vtkDoubleField(data->GetFieldData(), "PlaygroundXScale").value_or(fallbackXScale);
    frame.yScale = vtkDoubleField(data->GetFieldData(), "PlaygroundYScale").value_or(fallbackYScale);
    frame.zScale = vtkDoubleField(data->GetFieldData(), "PlaygroundZScale").value_or(1.0);
    frame.xOffset = vtkDoubleField(data->GetFieldData(), "PlaygroundXOffset").value_or(fallbackXOffset);
    frame.yOffset = vtkDoubleField(data->GetFieldData(), "PlaygroundYOffset").value_or(fallbackYOffset);
    frame.zOffset = vtkDoubleField(data->GetFieldData(), "PlaygroundZOffset").value_or(0.0);
    frame.zValues = range.empty() ? worldZ : range;
    frame.validMask = vtkByteValues(pointData, "ValidMask", count);
    const QString validMaskMode = vtkStringField(
        data->GetFieldData(), kVtkValidMaskModeField).value_or(QString());
    if (frame.validMask.empty() && validMaskMode != QStringLiteral("implicit-all"))
    {
        frame.validMask.resize(static_cast<std::size_t>(count), 0U);
        for (vtkIdType index = 0; index < count; ++index)
        {
            frame.validMask[static_cast<std::size_t>(index)] = std::isfinite(
                static_cast<double>(frame.zValues[static_cast<std::size_t>(index)])) ? 1U : 0U;
        }
    }
    frame.intensity = vtkFloatValues(pointData, "Intensity", count);
    frame.confidence = vtkFloatValues(pointData, "Confidence", count);
    frame.intensityValidMask = vtkByteValues(pointData, "IntensityValidMask", count);
    frame.confidenceValidMask = vtkByteValues(pointData, "ConfidenceValidMask", count);
    frame.rangeRaw = vtkUShortValues(pointData, "RangeRaw", count);
    frame.intensityRaw = vtkUShortValues(pointData, "IntensityRaw", count);
    frame.confidenceRaw = vtkUShortValues(pointData, "ConfidenceRaw", count);
    frame.rgb = vtkRgbValues(pointData, count);
    frame.rangeField.displayName = vtkStringField(data->GetFieldData(), kVtkRangeFieldName)
        .value_or(QStringLiteral("Range")).toStdString();
    frame.rangeField.unitSymbol = vtkStringField(data->GetFieldData(), kVtkRangeFieldUnit)
        .value_or(QStringLiteral("mm")).toStdString();
    frame.intensityField.displayName = vtkStringField(data->GetFieldData(), kVtkIntensityFieldName)
        .value_or(QStringLiteral("Intensity")).toStdString();
    frame.intensityField.unitSymbol = vtkStringField(data->GetFieldData(), kVtkIntensityFieldUnit)
        .value_or(QString()).toStdString();
    frame.confidenceField.displayName = vtkStringField(data->GetFieldData(), kVtkConfidenceFieldName)
        .value_or(QStringLiteral("Confidence")).toStdString();
    frame.confidenceField.unitSymbol = vtkStringField(data->GetFieldData(), kVtkConfidenceFieldUnit)
        .value_or(QString()).toStdString();
    frame.sensorType = vtkStringField(data->GetFieldData(), kVtkSensorTypeField)
        .value_or(QFileInfo(filePath).fileName()).toStdString();
    frame.frameId = vtkStringField(data->GetFieldData(), kVtkFrameIdField)
        .value_or(QFileInfo(filePath).baseName()).toStdString();

    if (readCoordinates)
    {
        frame.xValues.resize(static_cast<std::size_t>(count));
        frame.yValues.resize(static_cast<std::size_t>(count));
        for (vtkIdType index = 0; index < count; ++index)
        {
            double coordinates[3]{};
            data->GetPoint(index, coordinates);
            frame.xValues[static_cast<std::size_t>(index)] = static_cast<float>(
                convertGraphicsLength(coordinates[0], GraphicsLengthUnit::Millimeter, frame.lengthUnit));
            frame.yValues[static_cast<std::size_t>(index)] = static_cast<float>(
                convertGraphicsLength(coordinates[1], GraphicsLengthUnit::Millimeter, frame.lengthUnit));
        }
        const QString explicitCoordinates = vtkStringField(
            data->GetFieldData(), kVtkExplicitCoordinatesField).value_or(QStringLiteral("1"));
        if (explicitCoordinates == QStringLiteral("0"))
        {
            frame.xValues.clear();
            frame.yValues.clear();
        }
    }
    if (!frame.isValid())
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data does not contain a valid RangeFrame."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    result.frame.rangeFrame = std::move(frame);
    result.frame.metadata.sourceName = QFileInfo(filePath).absoluteFilePath().toStdString();
    result.frame.metadata.cohortId = result.frame.metadata.sourceName;
    result.frame.metadata.frameId = result.frame.rangeFrame->frameId;
    return result;
}

bool writePlyHeader(QTextStream& stream, const std::size_t pointCount,
                    const bool hasRgb, const std::size_t triangleCount)
{
    stream << "ply\nformat ascii 1.0\n";
    stream << (triangleCount == 0U ? "obj_info is_mesh 0\n" : "obj_info is_mesh 1\n");
    stream << "element vertex " << pointCount << "\n"
           << "property float x\nproperty float y\nproperty float z\n";
    if (hasRgb)
    {
        stream << "property uchar red\nproperty uchar green\nproperty uchar blue\n";
    }
    if (triangleCount > 0U)
    {
        stream << "element face " << triangleCount << "\n"
               << "property list uchar uint vertex_indices\n";
    }
    stream << "end_header\n";
    return stream.status() == QTextStream::Status::Ok;
}

GraphicsSceneFileIO::SaveResult savePointCloudPly(const PointCloudData& cloud,
                                                  const QString& filePath)
{
    if (!cloud.isValid())
    {
        return failure(QStringLiteral("No valid point cloud is available."));
    }
    QSaveFile file(withExtension(filePath, QStringLiteral("ply")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return failure(file.errorString());
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    stream.setRealNumberNotation(QTextStream::FixedNotation);
    stream.setRealNumberPrecision(9);
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    if (!writePlyHeader(stream, pointCount, !cloud.rgb.empty(), 0U))
    {
        return failure(QStringLiteral("Could not write the PLY header."));
    }
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        const std::size_t base = point * 3U;
        stream << static_cast<double>(cloud.xyz[base]) << ' '
               << static_cast<double>(cloud.xyz[base + 1U]) << ' '
               << static_cast<double>(cloud.xyz[base + 2U]);
        if (!cloud.rgb.empty())
        {
            stream << ' ' << static_cast<unsigned int>(cloud.rgb[base])
                   << ' ' << static_cast<unsigned int>(cloud.rgb[base + 1U])
                   << ' ' << static_cast<unsigned int>(cloud.rgb[base + 2U]);
        }
        stream << '\n';
    }
    stream.flush();
    if (stream.status() != QTextStream::Status::Ok || !file.commit())
    {
        return failure(file.errorString());
    }
    GraphicsSceneFileIO::SaveResult result;
    result.success = true;
    result.filePath = file.fileName();
    return result;
}

GraphicsSceneFileIO::SaveResult saveSurfacePly(const SurfaceMeshData& mesh,
                                               const QString& filePath)
{
    if (!mesh.isValid())
    {
        return failure(QStringLiteral("No valid surface mesh is available."));
    }
    QSaveFile file(withExtension(filePath, QStringLiteral("ply")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return failure(file.errorString());
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    stream.setRealNumberNotation(QTextStream::FixedNotation);
    stream.setRealNumberPrecision(9);
    const std::size_t pointCount = mesh.xyz.size() / 3U;
    const std::size_t triangleCount = mesh.triangles.size() / 3U;
    if (!writePlyHeader(stream, pointCount, !mesh.rgb.empty(), triangleCount))
    {
        return failure(QStringLiteral("Could not write the PLY header."));
    }
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        const std::size_t base = point * 3U;
        stream << static_cast<double>(mesh.xyz[base]) << ' '
               << static_cast<double>(mesh.xyz[base + 1U]) << ' '
               << static_cast<double>(mesh.xyz[base + 2U]);
        if (!mesh.rgb.empty())
        {
            stream << ' ' << static_cast<unsigned int>(mesh.rgb[base])
                   << ' ' << static_cast<unsigned int>(mesh.rgb[base + 1U])
                   << ' ' << static_cast<unsigned int>(mesh.rgb[base + 2U]);
        }
        stream << '\n';
    }
    for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
    {
        const std::size_t base = triangle * 3U;
        stream << "3 " << mesh.triangles[base] << ' '
               << mesh.triangles[base + 1U] << ' ' << mesh.triangles[base + 2U] << '\n';
    }
    stream.flush();
    if (stream.status() != QTextStream::Status::Ok || !file.commit())
    {
        return failure(file.errorString());
    }
    GraphicsSceneFileIO::SaveResult result;
    result.success = true;
    result.filePath = file.fileName();
    return result;
}
} // namespace

namespace GraphicsSceneFileIO
{
SaveResult savePG3D(const GraphicsFrame& frame, const QImage& colorImage,
                    const QString& requestedFilePath,
                    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (requestedFilePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }

    const bool hasRange = frame.rangeFrame.has_value();
    const bool hasPointCloud = frame.pointCloud.has_value();
    const bool hasSurfaceMesh = frame.surfaceMesh.has_value();
    std::optional<PointCloudData> derivedPointCloud;
    std::optional<SurfaceMeshData> derivedSurfaceMesh;
    if (!hasPointCloud && displayMode == GraphicsDisplayMode::PointCloud3D
        && hasRange && RangeFramePointCloudBuilder::canBuild(*frame.rangeFrame))
    {
        PointCloudData cloud = RangeFramePointCloudBuilder::build(*frame.rangeFrame);
        if (cloud.isValid())
        {
            derivedPointCloud = std::move(cloud);
        }
    }
    if (!hasSurfaceMesh && displayMode == GraphicsDisplayMode::Surface3D
        && hasRange)
    {
        derivedSurfaceMesh = buildSurfaceMesh(*frame.rangeFrame);
    }
    const bool writesPointCloud = hasPointCloud || derivedPointCloud.has_value();
    const bool writesSurfaceMesh = hasSurfaceMesh || derivedSurfaceMesh.has_value();
    FileMetadata meta;
    meta.frame = frame.metadata;
    meta.savedDisplayMode = displayMode;
    meta.derivedContent = (derivedPointCloud.has_value() ? kPointCloudFlag : 0U)
        | (derivedSurfaceMesh.has_value() ? kSurfaceMeshFlag : 0U);
    if ((hasRange && !frame.rangeFrame->isValid())
        || (hasPointCloud && !frame.pointCloud->isValid())
        || (hasSurfaceMesh && !frame.surfaceMesh->isValid())
        || (!hasRange && !writesPointCloud && !writesSurfaceMesh && colorImage.isNull()))
    {
        return failure(QStringLiteral("The scene contains no valid data to save."));
    }

    QByteArray imageData;
    if (!colorImage.isNull())
    {
        QBuffer buffer(&imageData);
        if (!buffer.open(QIODevice::WriteOnly) || !colorImage.save(&buffer, "PNG"))
        {
            return failure(QStringLiteral("Could not encode the accompanying image."));
        }
    }

    const QString filePath = withExtension(requestedFilePath, QStringLiteral("pg3d"));
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        return failure(file.errorString());
    }
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    if (stream.writeRawData(kMagic, static_cast<int>(sizeof(kMagic) - 1U)) != static_cast<int>(sizeof(kMagic) - 1U))
    {
        return failure(QStringLiteral("Could not write the PG3D header."));
    }
    const quint8 flags = (colorImage.isNull() ? 0U : kImageFlag)
        | (hasRange ? kRangeFlag : 0U)
        | (writesPointCloud ? kPointCloudFlag : 0U)
        | (writesSurfaceMesh ? kSurfaceMeshFlag : 0U);
    stream << kVersion << flags;
    if (!writeMeta(stream, meta)
        || !writeView(stream, frame.surfaceInitialView)
        || !writeView(stream, frame.pointCloudInitialView)
        || !writeBlob(stream, imageData, kMaxBlobBytes)
        || (hasRange && !writeRangeFrame(stream, *frame.rangeFrame))
        || (writesPointCloud && !writePointCloud(stream, hasPointCloud
                                                     ? *frame.pointCloud
                                                     : *derivedPointCloud))
        || (writesSurfaceMesh && !writeSurfaceMesh(stream, hasSurfaceMesh
                                                       ? *frame.surfaceMesh
                                                       : *derivedSurfaceMesh))
        || stream.status() != QDataStream::Ok
        || !file.commit())
    {
        return failure(file.errorString().isEmpty()
                           ? QStringLiteral("Could not write the PG3D scene.")
                           : file.errorString());
    }
    SaveResult result;
    result.success = true;
    result.filePath = filePath;
    return result;
}

SaveResult savePly(const GraphicsFrame& frame,
                   const QString& filePath,
                   const std::optional<GraphicsDisplayMode> displayMode)
{
    if (filePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }
    if (frame.surfaceMesh.has_value() && frame.surfaceMesh->isValid())
    {
        return saveSurfacePly(*frame.surfaceMesh, filePath);
    }
    if (displayMode == GraphicsDisplayMode::Surface3D
        && frame.rangeFrame.has_value()
        && frame.rangeFrame->isValid())
    {
        if (const auto mesh = buildSurfaceMesh(*frame.rangeFrame); mesh.has_value())
        {
            return saveSurfacePly(*mesh, filePath);
        }
    }
    if (displayMode == GraphicsDisplayMode::PointCloud3D
        && frame.rangeFrame.has_value()
        && frame.rangeFrame->isValid()
        && !frame.pointCloud.has_value())
    {
        const PointCloudData cloud = RangeFramePointCloudBuilder::build(*frame.rangeFrame);
        return savePointCloudPly(cloud, filePath);
    }
    if (frame.pointCloud.has_value() && frame.pointCloud->isValid())
    {
        return savePointCloudPly(*frame.pointCloud, filePath);
    }
    if (frame.rangeFrame.has_value() && frame.rangeFrame->isValid())
    {
        const PointCloudData cloud = RangeFramePointCloudBuilder::build(*frame.rangeFrame);
        return savePointCloudPly(cloud, filePath);
    }
    return failure(QStringLiteral("No exportable 3D geometry is available."));
}

SaveResult saveVtp(const GraphicsFrame& frame,
                   const QString& filePath,
                   const std::optional<GraphicsDisplayMode> displayMode)
{
    const auto mesh = surfaceForExport(frame, displayMode);
    const auto cloud = pointCloudForExport(frame, displayMode);
    if (!mesh.has_value() && !cloud.has_value())
    {
        return failure(QStringLiteral("No exportable 3D geometry is available."));
    }

    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    auto points = vtkSmartPointer<vtkPoints>::New();
    const std::vector<float>& coordinates = mesh.has_value() ? mesh->xyz : cloud->xyz;
    const std::size_t pointCount = coordinates.size() / 3U;
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        const std::size_t base = point * 3U;
        points->SetPoint(static_cast<vtkIdType>(point),
                         coordinates[base], coordinates[base + 1U], coordinates[base + 2U]);
    }
    polyData->SetPoints(points);

    if (mesh.has_value())
    {
        auto polys = vtkSmartPointer<vtkCellArray>::New();
        for (std::size_t triangle = 0; triangle < mesh->triangles.size(); triangle += 3U)
        {
            vtkIdType ids[3]{
                static_cast<vtkIdType>(mesh->triangles[triangle]),
                static_cast<vtkIdType>(mesh->triangles[triangle + 1U]),
                static_cast<vtkIdType>(mesh->triangles[triangle + 2U])};
            polys->InsertNextCell(3, ids);
        }
        polyData->SetPolys(polys);
        addRgbArray(polyData->GetPointData(), mesh->rgb);
        addFloatArray(polyData->GetPointData(), "Height", mesh->scalars);
        addScalarFields(polyData->GetPointData(), mesh->scalarFields);
        addVtkStringField(polyData->GetFieldData(), kVtkFormatField, "SurfaceMesh");
    }
    else
    {
        addRgbArray(polyData->GetPointData(), cloud->rgb);
        addScalarFields(polyData->GetPointData(), cloud->scalarFields);
        addVtkStringField(polyData->GetFieldData(), kVtkFormatField, "PointCloud");
    }
    addVtkStringField(polyData->GetFieldData(), "PlaygroundCoordinateUnit", "mm");

    auto writer = vtkSmartPointer<vtkXMLPolyDataWriter>::New();
    return writeVtkData(writer.GetPointer(), polyData.GetPointer(), filePath,
                        QStringLiteral("vtp"));
}

SaveResult saveVti(const GraphicsFrame& sourceFrame, const QString& filePath)
{
    if (!sourceFrame.rangeFrame.has_value() || !sourceFrame.rangeFrame->isValid()
        || !RangeFramePointCloudBuilder::canBuild(*sourceFrame.rangeFrame))
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTI export."));
    }
    const RangeFrame& frame = *sourceFrame.rangeFrame;
    if (!frame.xValues.empty() || !frame.yValues.empty()
        || !std::isfinite(frame.xScale) || !std::isfinite(frame.yScale)
        || frame.xScale <= 0.0 || frame.yScale <= 0.0)
    {
        return failure(QStringLiteral("VTI export requires a regular RangeFrame grid."));
    }

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(frame.width, frame.height, 1);
    const double originX = frame.worldXAt(0U, 0, GraphicsLengthUnit::Millimeter);
    const double originY = frame.worldYAt(0U, 0, GraphicsLengthUnit::Millimeter);
    const double spacingX = convertGraphicsLength(
        frame.xScale, frame.lengthUnit, GraphicsLengthUnit::Millimeter);
    const double spacingY = convertGraphicsLength(
        frame.yScale, frame.lengthUnit, GraphicsLengthUnit::Millimeter);
    if (!std::isfinite(originX) || !std::isfinite(originY)
        || !std::isfinite(spacingX) || !std::isfinite(spacingY)
        || spacingX <= 0.0 || spacingY <= 0.0)
    {
        return failure(QStringLiteral("The RangeFrame grid geometry is invalid."));
    }
    image->SetOrigin(originX, originY, 0.0);
    image->SetSpacing(spacingX, spacingY, 1.0);
    addRangePointData(image->GetPointData(), image->GetFieldData(), frame);

    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    return writeVtkData(writer.GetPointer(), image.GetPointer(), filePath,
                        QStringLiteral("vti"));
}

SaveResult saveVts(const GraphicsFrame& sourceFrame, const QString& filePath)
{
    if (!sourceFrame.rangeFrame.has_value() || !sourceFrame.rangeFrame->isValid()
        || !RangeFramePointCloudBuilder::canBuild(*sourceFrame.rangeFrame))
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTS export."));
    }
    const RangeFrame& frame = *sourceFrame.rangeFrame;
    const std::size_t count = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    auto grid = vtkSmartPointer<vtkStructuredGrid>::New();
    grid->SetDimensions(frame.width, frame.height, 1);
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetNumberOfPoints(static_cast<vtkIdType>(count));
    for (int y = 0; y < frame.height; ++y)
    {
        for (int x = 0; x < frame.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y)
                * static_cast<std::size_t>(frame.width) + static_cast<std::size_t>(x);
            const double worldX = frame.worldXAt(index, x, GraphicsLengthUnit::Millimeter);
            const double worldY = frame.worldYAt(index, y, GraphicsLengthUnit::Millimeter);
            const double worldZ = frame.worldZAt(index, GraphicsLengthUnit::Millimeter);
            const bool finite = std::isfinite(worldX) && std::isfinite(worldY)
                && std::isfinite(worldZ);
            points->SetPoint(static_cast<vtkIdType>(index),
                             finite ? worldX : std::numeric_limits<double>::quiet_NaN(),
                             finite ? worldY : std::numeric_limits<double>::quiet_NaN(),
                             finite ? worldZ : std::numeric_limits<double>::quiet_NaN());
        }
    }
    grid->SetPoints(points);
    addRangePointData(grid->GetPointData(), grid->GetFieldData(), frame);

    auto writer = vtkSmartPointer<vtkXMLStructuredGridWriter>::New();
    return writeVtkData(writer.GetPointer(), grid.GetPointer(), filePath,
                        QStringLiteral("vts"));
}

GraphicsFrameFileLoadResult loadVti(const QString& filePath)
{
    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    reader->Update();
    vtkImageData* image = reader->GetOutput();
    if (!image)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTI file could not be decoded."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    int dimensions[3]{};
    image->GetDimensions(dimensions);
    if (dimensions[2] != 1)
    {
        return loadFailure(GraphicsSceneFileError::UnsupportedDimensions,
                           QStringLiteral("Only a single 2D VTI plane is supported."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    double origin[3]{};
    double spacing[3]{};
    image->GetOrigin(origin);
    image->GetSpacing(spacing);
    return loadStructuredRange(image, dimensions[0], dimensions[1],
                               spacing[0], spacing[1], origin[0], origin[1], false, filePath);
}

GraphicsFrameFileLoadResult loadVts(const QString& filePath)
{
    auto reader = vtkSmartPointer<vtkXMLStructuredGridReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    reader->Update();
    vtkStructuredGrid* grid = reader->GetOutput();
    if (!grid)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTS file could not be decoded."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    int dimensions[3]{};
    grid->GetDimensions(dimensions);
    if (dimensions[2] != 1 || !grid->GetPoints())
    {
        return loadFailure(GraphicsSceneFileError::UnsupportedDimensions,
                           QStringLiteral("The VTS file must contain a single organized plane."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    return loadStructuredRange(grid, dimensions[0], dimensions[1],
                               1.0, 1.0, 0.0, 0.0, true, filePath);
}

GraphicsFrameFileLoadResult loadPG3D(const QString& filePath)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return loadFailure(GraphicsSceneFileError::FileNotFound,
                           QStringLiteral("The selected PG3D file does not exist."));
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return loadFailure(GraphicsSceneFileError::OpenFailed, file.errorString());
    }
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    char magic[sizeof(kMagic) - 1U]{};
    if (stream.readRawData(magic, static_cast<int>(sizeof(magic))) != static_cast<int>(sizeof(magic))
        || std::equal(std::begin(magic), std::end(magic), std::begin(kMagic)) == false)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The file is not a PG3D scene."));
    }
    quint16 version = 0;
    quint8 flags = 0;
    stream >> version >> flags;
    if (stream.status() != QDataStream::Ok || version != kVersion || (flags & ~kKnownFlags) != 0U)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The PG3D version or flags are unsupported."));
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::PG3D;
    FileMetadata meta;
    QByteArray imageData;
    if (!readMeta(stream, meta)
        || !readView(stream, result.frame.surfaceInitialView)
        || !readView(stream, result.frame.pointCloudInitialView)
        || !readBlob(stream, imageData, kMaxBlobBytes))
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The PG3D metadata is invalid."));
    }
    if ((flags & kImageFlag) != 0U)
    {
        if (imageData.isEmpty())
        {
            return loadFailure(GraphicsSceneFileError::DecodeFailed,
                               QStringLiteral("The PG3D image payload is empty."));
        }
        const QImage image = QImage::fromData(imageData, "PNG");
        if (image.isNull())
        {
            return loadFailure(GraphicsSceneFileError::DecodeFailed,
                               QStringLiteral("The PG3D image payload could not be decoded."));
        }
        result.frame.image = graphicsImageFromQImage(image);
        if (!result.frame.image->isValid())
        {
            return loadFailure(GraphicsSceneFileError::InvalidData,
                               QStringLiteral("The PG3D image payload is invalid."),
                               GraphicsSceneFileKind::PG3D);
        }
    }
    if ((flags & kRangeFlag) != 0U)
    {
        RangeFrame frame;
        if (!readRangeFrame(stream, frame))
        {
            return loadFailure(GraphicsSceneFileError::InvalidData,
                               QStringLiteral("The PG3D RangeFrame payload is invalid."),
                               GraphicsSceneFileKind::PG3D);
        }
        result.frame.rangeFrame = std::move(frame);
    }
    if ((flags & kPointCloudFlag) != 0U)
    {
        PointCloudData cloud;
        if (!readPointCloud(stream, cloud))
        {
            return loadFailure(GraphicsSceneFileError::InvalidData,
                               QStringLiteral("The PG3D point-cloud payload is invalid."),
                               GraphicsSceneFileKind::PG3D);
        }
        result.frame.pointCloud = std::move(cloud);
    }
    if ((flags & kSurfaceMeshFlag) != 0U)
    {
        SurfaceMeshData mesh;
        if (!readSurfaceMesh(stream, mesh))
        {
            return loadFailure(GraphicsSceneFileError::InvalidData,
                               QStringLiteral("The PG3D surface-mesh payload is invalid."),
                               GraphicsSceneFileKind::PG3D);
        }
        result.frame.surfaceMesh = std::move(mesh);
    }
    result.frame.metadata = std::move(meta.frame);
    result.suggestedDisplayMode = meta.savedDisplayMode;
    if (stream.status() != QDataStream::Ok || !result.frame.isValid())
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The PG3D scene contains no valid resources."),
                           GraphicsSceneFileKind::PG3D);
    }
    return result;
}
} // namespace GraphicsSceneFileIO
