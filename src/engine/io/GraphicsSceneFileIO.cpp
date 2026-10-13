#include "GraphicsSceneFileIO.h"

#include "engine/range/RangeFrameGeometryBuilder.h"

#include <QDataStream>
#include <QBuffer>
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
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
constexpr char kMagic[] = "GFRM\0";
constexpr quint16 kVersion = 4;
constexpr std::size_t kMaxElements = 50U * 1000U * 1000U;
constexpr quint64 kMaxBlobBytes = 1024ULL * 1024ULL * 1024ULL;
constexpr quint64 kMaxStringBytes = 1024ULL * 1024ULL;
constexpr quint32 kMaxResourcesPerType = 65535U;

/**
 * @brief Reports whether the stream still holds at least `bytes` unread bytes.
 * @note Called before allocating from an untrusted count so a truncated or
 *       crafted file fails without a large allocation. Sequential devices
 *       without a known size are accepted and rely on the short-read check.
 */
bool hasUnreadBytes(const QDataStream& stream, const quint64 bytes)
{
    const QIODevice* device = stream.device();
    if (device == nullptr)
    {
        return false;
    }
    if (device->isSequential())
    {
        return true;
    }
    const qint64 remaining = device->size() - device->pos();
    return remaining >= 0 && static_cast<quint64>(remaining) >= bytes;
}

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
        || size > static_cast<quint64>((std::numeric_limits<int>::max)())
        || !hasUnreadBytes(stream, size))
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
        || count > static_cast<quint64>((std::numeric_limits<int>::max)()) / sizeof(T)
        || !hasUnreadBytes(stream, count * sizeof(T)))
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

bool writeFrameMetadata(QDataStream& stream, const GraphicsFrameMetadata& metadata)
{
    return writeString(stream, metadata.sourceName)
        && writeString(stream, metadata.cohortId)
        && writeString(stream, metadata.frameId)
        && (stream << static_cast<quint64>(metadata.frameIndex), stream.status() == QDataStream::Ok);
}

bool readFrameMetadata(QDataStream& stream, GraphicsFrameMetadata& metadata)
{
    if (!readString(stream, metadata.sourceName)
        || !readString(stream, metadata.cohortId)
        || !readString(stream, metadata.frameId))
    {
        return false;
    }
    // uint64_t is unsigned long on LP64, which does not match QDataStream's
    // quint64 (unsigned long long). The on-disk field stays 64 bits.
    quint64 frameIndex = 0;
    stream >> frameIndex;
    if (stream.status() != QDataStream::Ok)
    {
        return false;
    }
    metadata.frameIndex = static_cast<std::uint64_t>(frameIndex);
    return true;
}

bool writeResourceDescriptor(QDataStream& stream, const GraphicsResourceDescriptor& descriptor)
{
    return writeString(stream, descriptor.id)
        && writeString(stream, descriptor.displayName)
        && writeString(stream, descriptor.groupId)
        && writeString(stream, descriptor.registeredResourceId)
        && (stream << static_cast<quint8>(descriptor.registration), stream.status() == QDataStream::Ok);
}

bool readResourceDescriptor(QDataStream& stream, GraphicsResourceDescriptor& descriptor)
{
    quint8 registration = 0;
    if (!readString(stream, descriptor.id)
        || !readString(stream, descriptor.displayName)
        || !readString(stream, descriptor.groupId)
        || !readString(stream, descriptor.registeredResourceId))
    {
        return false;
    }
    stream >> registration;
    if (stream.status() != QDataStream::Ok
        || registration > static_cast<quint8>(GraphicsImageRegistration::RangeRegisteredToImage))
    {
        return false;
    }
    descriptor.registration = static_cast<GraphicsImageRegistration>(registration);
    return true;
}

bool writeGraphicsImage(QDataStream& stream, const GraphicsImage& image)
{
    if (!image.isValid()
        || image.size > kMaxBlobBytes
        || image.size > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return false;
    }

    // Borrow for this synchronous write only; encoding need not clone the native image.
    const QByteArray payload = QByteArray::fromRawData(
        reinterpret_cast<const char*>(image.data()),
        static_cast<int>(image.size));
    stream << static_cast<qint32>(image.width)
           << static_cast<qint32>(image.height)
           << static_cast<qint32>(image.stride)
           << static_cast<qint32>(image.bitsPerPixel)
           << image.declaredMonoSourceBits
           << static_cast<qint32>(image.sourceFormat)
           << static_cast<quint8>(image.pixelFormat)
           << static_cast<quint8>(image.bitAlignment)
           << static_cast<quint64>(image.frameSequence);
    return stream.status() == QDataStream::Ok && writeBlob(stream, payload, kMaxBlobBytes);
}

bool readGraphicsImage(QDataStream& stream, GraphicsImage& image, const std::shared_ptr<const void>& owner,
                       const GraphicsSceneFileIO::ImageStorageResolver& resolver)
{
    qint32 width = 0;
    qint32 height = 0;
    qint32 stride = 0;
    qint32 bitsPerPixel = 0;
    qint32 sourceFormat = 0;
    quint8 pixelFormat = 0;
    quint8 bitAlignment = 0;
    quint64 frameSequence = 0;
    QByteArray payload;
    stream >> width >> height >> stride >> bitsPerPixel >> image.declaredMonoSourceBits
           >> sourceFormat >> pixelFormat >> bitAlignment >> frameSequence;
    if (stream.status() != QDataStream::Ok
        || pixelFormat >= GraphicsImagePixelFormatTable::kFormatCount
        || bitAlignment > static_cast<quint8>(GraphicsImageBitAlignment::MostSignificant))
    {
        return false;
    }

    if (owner || resolver) {
        quint64 size = 0; stream >> size;
        if (stream.status() != QDataStream::Ok || size > kMaxBlobBytes || !hasUnreadBytes(stream, size)) return false;
        auto& buffer = static_cast<QBuffer&>(*stream.device());
        const auto position = buffer.pos();
        const auto* pixels = reinterpret_cast<const std::uint8_t*>(buffer.buffer().constData() + position);
        const auto bits = graphicsImagePixelFormatInfo(static_cast<GraphicsImagePixelFormat>(pixelFormat)).componentBits;
        const std::size_t alignment = bits == 32 ? alignof(std::uint32_t) : (bits == 16 ? alignof(std::uint16_t) : 1);
        if (resolver) image.storage = resolver(pixels, std::size_t(size));
        if (image.storage) {
            if (reinterpret_cast<std::uintptr_t>(image.storage.get()) % alignment != 0) return false;
        } else if (owner && reinterpret_cast<std::uintptr_t>(pixels) % alignment == 0) {
            image.storage = std::shared_ptr<const std::uint8_t>(owner, pixels);
        } else {
            // Encoded blobs need not start at a typed sample boundary. Preserve
            // portable native access instead of exposing an unaligned typed view.
            auto bytes = std::make_shared<QByteArray>(reinterpret_cast<const char*>(pixels), qsizetype(size));
            image.storage = std::shared_ptr<const std::uint8_t>(bytes, reinterpret_cast<const std::uint8_t*>(bytes->constData()));
        }
        image.size = std::size_t(size);
        if (!buffer.seek(position + qint64(size))) return false;
    } else {
        if (!readBlob(stream, payload, kMaxBlobBytes)) return false;
        auto bytes = std::make_shared<QByteArray>(std::move(payload));
        image.storage = std::shared_ptr<const std::uint8_t>(bytes, reinterpret_cast<const std::uint8_t*>(bytes->constData()));
        image.size = static_cast<std::size_t>(bytes->size());
    }
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.bitsPerPixel = bitsPerPixel;
    image.sourceFormat = sourceFormat;
    image.pixelFormat = static_cast<GraphicsImagePixelFormat>(pixelFormat);
    image.bitAlignment = static_cast<GraphicsImageBitAlignment>(bitAlignment);
    image.frameSequence = static_cast<std::uint64_t>(frameSequence);
    return image.isValid();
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
        worldZ[index] = frame.physicalZAt(index, GraphicsLengthUnit::Millimeter);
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
    if (const auto* resource = frame.firstPointCloud(); resource != nullptr)
    {
        return resource->payload;
    }
    if (const auto* resource = frame.firstRange(); resource != nullptr)
    {
        PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(resource->payload);
        if (cloud.isValid())
        {
            return cloud;
        }
    }
    if (const auto* resource = frame.firstSurface(); resource != nullptr)
    {
        PointCloudData cloud;
        cloud.xyz = resource->payload.xyz;
        cloud.rgb = resource->payload.rgb;
        cloud.scalarFields = resource->payload.scalarFields;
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
    if (const auto* resource = frame.firstSurface(); resource != nullptr)
    {
        return resource->payload;
    }
    if (const auto* resource = frame.firstRange(); resource != nullptr)
    {
        return RangeFrameGeometryBuilder::buildSurfaceMesh(resource->payload);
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
    result.frame.addRange("range", std::move(frame), "Range");
    result.frame.metadata.sourceName = QFileInfo(filePath).absoluteFilePath().toStdString();
    result.frame.metadata.cohortId = result.frame.metadata.sourceName;
    result.frame.metadata.frameId = result.frame.ranges.front().payload.frameId;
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
SaveResult saveGraphicsFrame(const GraphicsFrame& frame, const QString& requestedFilePath)
{
    if (requestedFilePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }
    if (!frame.isValid())
    {
        return failure(QStringLiteral("The scene contains no valid data to save."));
    }

    const QString filePath = withExtension(requestedFilePath, QStringLiteral("gfd"));
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        return failure(file.errorString());
    }
    auto result = writeGraphicsFrame(frame, file);
    if (!result.success) return result;
    if (!file.commit()) return failure(file.errorString());
    result.filePath = filePath;
    return result;
}

SaveResult writeGraphicsFrame(const GraphicsFrame& frame, QIODevice& device)
{
    if (!device.isWritable() || device.openMode().testFlag(QIODevice::Text))
        return failure(QStringLiteral("An open binary writable device is required."));
    if (!frame.isValid())
        return failure(QStringLiteral("The scene contains no valid data to save."));
    QDataStream stream(&device);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    if (stream.writeRawData(kMagic, static_cast<int>(sizeof(kMagic) - 1U)) != static_cast<int>(sizeof(kMagic) - 1U))
    {
        return failure(QStringLiteral("Could not write the GraphicsFrame header."));
    }
    stream << kVersion;
    const auto writeResources = [&stream](const auto& resources, const auto& writePayload)
    {
        if (resources.size() > kMaxResourcesPerType) return false;
        stream << static_cast<quint32>(resources.size());
        for (const auto& resource : resources)
        {
            if (!writeResourceDescriptor(stream, resource.descriptor)
                || !writeView(stream, resource.initialView)
                || !writePayload(stream, resource.payload))
            {
                return false;
            }
        }
        return stream.status() == QDataStream::Ok;
    };
    if (!writeFrameMetadata(stream, frame.metadata)
        || !writeResources(frame.images, writeGraphicsImage)
        || !writeResources(frame.ranges, writeRangeFrame)
        || !writeResources(frame.pointClouds, writePointCloud)
        || !writeResources(frame.surfaces, writeSurfaceMesh))
    {
        return failure(QStringLiteral("Could not write the GraphicsFrame data."));
    }
    SaveResult result;
    result.success = true;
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
    if (const auto* surface = frame.firstSurface(); surface != nullptr)
    {
        return saveSurfacePly(surface->payload, filePath);
    }
    const auto* range = frame.firstRange();
    if (displayMode == GraphicsDisplayMode::Surface3D
        && range != nullptr)
    {
        if (const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(range->payload); mesh.has_value())
        {
            return saveSurfacePly(*mesh, filePath);
        }
    }
    if (displayMode == GraphicsDisplayMode::PointCloud3D
        && range != nullptr
        && !frame.hasPointCloud())
    {
        const PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(range->payload);
        return savePointCloudPly(cloud, filePath);
    }
    if (const auto* cloud = frame.firstPointCloud(); cloud != nullptr)
    {
        return savePointCloudPly(cloud->payload, filePath);
    }
    if (range != nullptr)
    {
        const PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(range->payload);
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
    const auto* range = sourceFrame.firstRange();
    if (range == nullptr
        || !range->payload.canDerivePointCloud()
        || !range->payload.hasUniformPhysicalXY())
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTI export."));
    }
    const RangeFrame& frame = range->payload;

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(frame.width, frame.height, 1);
    const double originX = frame.physicalXAt(0U, 0, GraphicsLengthUnit::Millimeter);
    const double originY = frame.physicalYAt(0U, 0, GraphicsLengthUnit::Millimeter);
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
    const auto* range = sourceFrame.firstRange();
    if (range == nullptr
        || !range->payload.canDerivePointCloud())
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTS export."));
    }
    const RangeFrame& frame = range->payload;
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
            const double worldX = frame.physicalXAt(index, x, GraphicsLengthUnit::Millimeter);
            const double worldY = frame.physicalYAt(index, y, GraphicsLengthUnit::Millimeter);
            const double worldZ = frame.physicalZAt(index, GraphicsLengthUnit::Millimeter);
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

GraphicsFrameFileLoadResult loadGraphicsFrame(const QString& filePath)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return loadFailure(GraphicsSceneFileError::FileNotFound,
                           QStringLiteral("The selected GraphicsFrame file does not exist."));
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return loadFailure(GraphicsSceneFileError::OpenFailed, file.errorString());
    }
    return readGraphicsFrame(file);
}

GraphicsFrameFileLoadResult readGraphicsFrame(QIODevice& device, std::shared_ptr<const void> imageStorageOwner,
                                            ImageStorageResolver imageStorageResolver)
{
    if (!device.isReadable() || device.isSequential()
        || device.openMode().testFlag(QIODevice::Text)
        || ((imageStorageOwner || imageStorageResolver) && !qobject_cast<QBuffer*>(&device)))
        return loadFailure(GraphicsSceneFileError::OpenFailed,
                           QStringLiteral("An open binary non-sequential readable device is required."));
    QDataStream stream(&device);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    char magic[sizeof(kMagic) - 1U]{};
    if (stream.readRawData(magic, static_cast<int>(sizeof(magic))) != static_cast<int>(sizeof(magic))
        || std::equal(std::begin(magic), std::end(magic), std::begin(kMagic)) == false)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The file is not a GraphicsFrame file."));
    }
    quint16 version = 0;
    stream >> version;
    if (stream.status() != QDataStream::Ok || version != kVersion)
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The GraphicsFrame version or flags are unsupported."));
    }

    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    if (!readFrameMetadata(stream, result.frame.metadata))
    {
        return loadFailure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The GraphicsFrame metadata is invalid."));
    }
    const auto readResources = [&stream](auto& resources, const auto& readPayload)
    {
        quint32 count = 0;
        stream >> count;
        if (stream.status() != QDataStream::Ok || count > kMaxResourcesPerType) return false;
        resources.reserve(count);
        for (quint32 index = 0; index < count; ++index)
        {
            typename std::decay_t<decltype(resources)>::value_type resource;
            if (!readResourceDescriptor(stream, resource.descriptor)
                || !readView(stream, resource.initialView)
                || !readPayload(stream, resource.payload))
            {
                return false;
            }
            resources.push_back(std::move(resource));
        }
        return true;
    };
    if (!readResources(result.frame.images, [&imageStorageOwner, &imageStorageResolver](QDataStream& stream, GraphicsImage& image) {
            return readGraphicsImage(stream, image, imageStorageOwner, imageStorageResolver);
        })
        || !readResources(result.frame.ranges, readRangeFrame)
        || !readResources(result.frame.pointClouds, readPointCloud)
        || !readResources(result.frame.surfaces, readSurfaceMesh))
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The GraphicsFrame resources are invalid."),
                           GraphicsSceneFileKind::GraphicsFrameFile);
    }
    if (stream.status() != QDataStream::Ok || !result.frame.isValid())
    {
        return loadFailure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The GraphicsFrame file contains no valid resources."),
                           GraphicsSceneFileKind::GraphicsFrameFile);
    }
    return result;
}
} // namespace GraphicsSceneFileIO
