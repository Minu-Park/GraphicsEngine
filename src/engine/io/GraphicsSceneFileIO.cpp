#include "GraphicsSceneFileIO.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"

#include "engine/range/RangeFrameGeometryBuilder.h"

#include <cstring>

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
// Version 6 adds the direct-geometry source-grid relationship. Sample arrays
// remain aligned for borrowed typed spans. Older versions are not read.
constexpr quint16 kVersion = 7;
constexpr quint32 kMaxSceneSources = 1024U;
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

GraphicsFileSaveResult failure(const QString& error)
{
    GraphicsFileSaveResult result;
    result.error = error;
    return result;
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

/**
 * @brief Writes a length-prefixed blob whose first byte is aligned to
 *        `GraphicsSceneFileIO::kPayloadAlignment` relative to the encoded stream start.
 *
 * Zero-copy frame slots place the stream so its first image payload lands on
 * the storage the source wrote. Aligning that payload there makes the stream
 * start itself payload aligned, which every sample array padding is measured
 * from. The alignment is a fixed file-format constant rather than a platform
 * type property, so every platform writes and accepts the same bytes. The file
 * encoding keeps this alignment because the file starts aligned.
 */
bool writeAlignedBlob(QDataStream& stream, const QByteArray& data, const quint64 maxBytes)
{
    if (static_cast<quint64>(data.size()) > maxBytes)
    {
        return false;
    }
    QIODevice* const device = stream.device();
    if (device == nullptr)
    {
        return false;
    }
    stream << static_cast<quint64>(data.size());
    if (stream.status() != QDataStream::Ok)
    {
        return false;
    }
    const qint64 position = device->pos();
    if (position < 0)
    {
        return false;
    }
    constexpr auto alignment = static_cast<qint64>(GraphicsSceneFileIO::kPayloadAlignment);
    const auto padding = static_cast<quint8>((alignment - (position + 1) % alignment) % alignment);
    stream << padding;
    if (stream.status() != QDataStream::Ok)
    {
        return false;
    }
    static const char zeros[GraphicsSceneFileIO::kPayloadAlignment] = {};
    if (padding != 0 && stream.writeRawData(zeros, padding) != padding)
    {
        return false;
    }
    return data.isEmpty()
        || stream.writeRawData(data.constData(), data.size()) == data.size();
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
bool writeVector(QDataStream& stream, const GraphicsSpan<T>& values)
{
    static_assert(alignof(T) <= 256, "Encoded sample alignment must fit in one byte.");
    static_assert(alignof(T) <= GraphicsSceneFileIO::kPayloadAlignment,
                  "Sample padding is measured from a payload-aligned stream start.");
    if (values.size() > kMaxElements
        || values.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()) / sizeof(T))
    {
        return false;
    }
    QIODevice* const device = stream.device();
    if (device == nullptr)
    {
        return false;
    }
    stream << static_cast<quint64>(values.size());
    if (stream.status() != QDataStream::Ok)
    {
        return false;
    }
    const qint64 position = device->pos();
    if (position < 0)
    {
        return false;
    }
    const auto alignment = static_cast<qint64>(alignof(T));
    const auto padding = static_cast<quint8>((alignment - (position + 1) % alignment) % alignment);
    stream << padding;
    if (stream.status() != QDataStream::Ok)
    {
        return false;
    }
    static const char zeros[GraphicsSceneFileIO::kPayloadAlignment] = {};
    if (padding != 0 && stream.writeRawData(zeros, padding) != padding)
    {
        return false;
    }
    const int bytes = static_cast<int>(values.size() * sizeof(T));
    return bytes == 0
        || stream.writeRawData(reinterpret_cast<const char*>(values.data()), bytes) == bytes;
}

/**
 * Reads one sample array. The writer records the padding that aligns the array
 * to alignof(T) relative to the encoded stream start. When @p owner is supplied
 * the typed span aliases the encoded QBuffer instead of allocating; a resolver
 * may instead supply the array from its own storage, which must be aligned to
 * alignof(T). An unaligned span fails the read instead of copying (the writer
 * guarantees alignment).
 */
template <typename T>
GraphicsFrameError readVector(QDataStream& stream, GraphicsFrameBuilder& builder, GraphicsSpan<T>& values,
                              const std::size_t maxElements, const std::shared_ptr<const void>& owner,
                              const GraphicsSceneFileIO::StorageResolver& resolver = {})
{
    static_assert(alignof(T) <= 256, "Encoded sample alignment must fit in one byte.");
    quint64 count = 0;
    quint8 padding = 0;
    stream >> count >> padding;
    if (stream.status() != QDataStream::Ok
        || count > maxElements
        || count > static_cast<quint64>((std::numeric_limits<int>::max)()) / sizeof(T)
        || !hasUnreadBytes(stream, static_cast<quint64>(padding) + count * sizeof(T)))
    {
        return GraphicsFrameError::InvalidInput;
    }
    const int bytes = static_cast<int>(count * sizeof(T));
    if (padding != 0)
    {
        char ignored[256]{};
        if (stream.readRawData(ignored, padding) != padding)
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    if (count == 0)
    {
        values = {};
        return GraphicsFrameError::None;
    }
    if (owner || resolver)
    {
        auto* const buffer = qobject_cast<QBuffer*>(stream.device());
        if (buffer == nullptr)
        {
            return GraphicsFrameError::InvalidInput;
        }
        const qsizetype position = buffer->pos();
        const auto* const encoded = buffer->buffer().constData() + position;
        if (resolver)
        {
            auto storage = resolver(reinterpret_cast<const std::uint8_t*>(encoded), std::size_t(bytes));
            if (storage)
            {
                const auto* const samples = reinterpret_cast<const T*>(storage.get());
                if (reinterpret_cast<std::uintptr_t>(samples) % alignof(T) != 0)
                {
                    return GraphicsFrameError::InvalidInput;
                }
                auto borrowed = builder.borrow<T>(
                    std::move(storage), samples, static_cast<std::size_t>(count), GraphicsBorrow::Immutable);
                if (!borrowed)
                {
                    return borrowed.error();
                }
                values = std::move(borrowed).value();
                return buffer->seek(position + bytes) ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
            }
        }
        if (owner)
        {
            const auto* const samples = reinterpret_cast<const T*>(encoded);
            if (reinterpret_cast<std::uintptr_t>(samples) % alignof(T) != 0)
            {
                return GraphicsFrameError::InvalidInput;
            }
            auto borrowed = builder.borrow<T>(
                owner, samples, static_cast<std::size_t>(count), GraphicsBorrow::Immutable);
            if (!borrowed)
            {
                return borrowed.error();
            }
            values = std::move(borrowed).value();
            return buffer->seek(position + bytes) ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
        }
    }

    auto region = builder.reserve<T>(static_cast<std::size_t>(count));
    if (!region)
    {
        return region.error();
    }
    if (bytes != 0 && stream.readRawData(reinterpret_cast<char*>(region.value().data()), bytes) != bytes)
    {
        return GraphicsFrameError::InvalidInput;
    }
    values = builder.seal(std::move(region).value());
    return GraphicsFrameError::None;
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

GraphicsFrameError readRangeFrame(QDataStream& stream, GraphicsFrameBuilder& builder, RangeFrame& frame,
                                  const std::shared_ptr<const void>& owner,
                                  const GraphicsSceneFileIO::StorageResolver& resolver)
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
        || lengthUnit > static_cast<quint8>(GraphicsLengthUnit::Unspecified)
        || coordinateMode > static_cast<quint8>(RangeFrameXYCoordinateMode::ExplicitXY))
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::size_t unsignedWidth = static_cast<std::size_t>(width);
    const std::size_t unsignedHeight = static_cast<std::size_t>(height);
    if (unsignedHeight > (std::numeric_limits<std::size_t>::max)() / unsignedWidth)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::size_t expected = unsignedWidth * unsignedHeight;
    if (expected > kMaxElements)
    {
        return GraphicsFrameError::InvalidInput;
    }
    const auto readChannel = [&](auto& target, const std::size_t maxCount) -> GraphicsFrameError {
        return readVector(stream, builder, target, maxCount, owner, resolver);
    };
    GraphicsFrameError err = GraphicsFrameError::None;
    if ((err = readChannel(frame.zValues, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.xValues, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.yValues, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.validMask, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.intensityValidMask, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.confidenceValidMask, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.intensity, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.confidence, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.rangeRaw, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.intensityRaw, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.confidenceRaw, expected)) != GraphicsFrameError::None
        || (err = readChannel(frame.rgb, expected * 3U)) != GraphicsFrameError::None)
    {
        return err;
    }
    stream >> frame.rangeBits >> frame.intensityBits >> frame.confidenceBits;
    if (!readDescriptor(stream, frame.rangeField)
        || !readDescriptor(stream, frame.intensityField)
        || !readDescriptor(stream, frame.confidenceField)
        || !readString(stream, frame.sensorType)
        || !readString(stream, frame.frameId))
    {
        return GraphicsFrameError::InvalidInput;
    }
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = static_cast<GraphicsLengthUnit>(lengthUnit);
    frame.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(coordinateMode);
    return frame.isValid() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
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

GraphicsFrameError readPointCloud(QDataStream& stream, GraphicsFrameBuilder& builder, PointCloudData& cloud,
                                  const std::shared_ptr<const void>& owner,
                                  const GraphicsSceneFileIO::StorageResolver& resolver)
{
    GraphicsFrameError err = GraphicsFrameError::None;
    if ((err = readVector(stream, builder, cloud.xyz, kMaxElements * 3U, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, cloud.rgb, kMaxElements * 3U, owner, resolver)) != GraphicsFrameError::None)
    {
        return err;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok || fieldCount > 64U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    cloud.scalarFields.resize(fieldCount);
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    for (ScalarField& field : cloud.scalarFields)
    {
        if (!readString(stream, field.name))
        {
            return GraphicsFrameError::InvalidInput;
        }
        if ((err = readVector(stream, builder, field.values, pointCount, owner, resolver)) != GraphicsFrameError::None)
        {
            return err;
        }
        if (!readDescriptor(stream, field.descriptor))
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    return cloud.isValid() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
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

GraphicsFrameError readSurfaceMesh(QDataStream& stream, GraphicsFrameBuilder& builder, SurfaceMeshData& mesh,
                                   const std::shared_ptr<const void>& owner,
                                   const GraphicsSceneFileIO::StorageResolver& resolver)
{
    GraphicsFrameError err = GraphicsFrameError::None;
    if ((err = readVector(stream, builder, mesh.xyz, kMaxElements * 3U, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.triangles, kMaxElements * 3U, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.scalars, kMaxElements, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.rgb, kMaxElements * 3U, owner, resolver)) != GraphicsFrameError::None)
    {
        return err;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok || fieldCount > 64U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    mesh.scalarFields.resize(fieldCount);
    const std::size_t pointCount = mesh.xyz.size() / 3U;
    for (ScalarField& field : mesh.scalarFields)
    {
        if (!readString(stream, field.name))
        {
            return GraphicsFrameError::InvalidInput;
        }
        if ((err = readVector(stream, builder, field.values, pointCount, owner, resolver)) != GraphicsFrameError::None)
        {
            return err;
        }
        if (!readDescriptor(stream, field.descriptor))
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    return mesh.isValid() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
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
        && (stream << static_cast<quint8>(descriptor.registration), stream.status() == QDataStream::Ok)
        && writeString(stream, descriptor.sourceGridResourceId);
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
    return readString(stream, descriptor.sourceGridResourceId);
}

bool writeGraphicsImage(QDataStream& stream, const GraphicsImage& image)
{
    if (!image.isValid()
        || image.pixels.size() > kMaxBlobBytes
        || image.pixels.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return false;
    }

    // Borrow for this synchronous write only; encoding need not clone the native image.
    const QByteArray payload = QByteArray::fromRawData(
        reinterpret_cast<const char*>(image.data()),
        static_cast<int>(image.pixels.size()));
    stream << static_cast<qint32>(image.width)
           << static_cast<qint32>(image.height)
           << static_cast<qint32>(image.stride)
           << static_cast<qint32>(image.bitsPerPixel)
           << image.declaredMonoSourceBits
           << static_cast<qint32>(image.sourceFormat)
           << static_cast<quint8>(image.pixelFormat)
           << static_cast<quint8>(image.bitAlignment)
           << static_cast<quint64>(image.frameSequence);
    return stream.status() == QDataStream::Ok && writeAlignedBlob(stream, payload, kMaxBlobBytes);
}

GraphicsFrameError readGraphicsImage(QDataStream& stream, GraphicsFrameBuilder& builder, GraphicsImage& image,
                                     const std::shared_ptr<const void>& owner,
                                     const GraphicsSceneFileIO::StorageResolver& resolver)
{
    qint32 width = 0;
    qint32 height = 0;
    qint32 stride = 0;
    qint32 bitsPerPixel = 0;
    qint32 sourceFormat = 0;
    quint8 pixelFormat = 0;
    quint8 bitAlignment = 0;
    quint64 frameSequence = 0;
    stream >> width >> height >> stride >> bitsPerPixel >> image.declaredMonoSourceBits
           >> sourceFormat >> pixelFormat >> bitAlignment >> frameSequence;
    if (stream.status() != QDataStream::Ok
        || pixelFormat >= GraphicsImagePixelFormatTable::kFormatCount
        || bitAlignment > static_cast<quint8>(GraphicsImageBitAlignment::MostSignificant))
    {
        return GraphicsFrameError::InvalidInput;
    }

    const auto bits = graphicsImagePixelFormatInfo(static_cast<GraphicsImagePixelFormat>(pixelFormat)).componentBits;
    const std::size_t alignment = bits == 32 ? alignof(std::uint32_t) : (bits == 16 ? alignof(std::uint16_t) : 1);
    quint64 size = 0;
    quint8 padding = 0;
    stream >> size >> padding;
    if (stream.status() != QDataStream::Ok || size > kMaxBlobBytes
        || size > static_cast<quint64>((std::numeric_limits<int>::max)())
        || padding >= GraphicsSceneFileIO::kPayloadAlignment
        || !hasUnreadBytes(stream, static_cast<quint64>(padding) + size))
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (padding != 0)
    {
        char ignored[GraphicsSceneFileIO::kPayloadAlignment]{};
        if (stream.readRawData(ignored, padding) != padding)
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    if (size == 0)
    {
        image.pixels = {};
    }
    else if (owner || resolver)
    {
        auto& buffer = static_cast<QBuffer&>(*stream.device());
        const auto position = buffer.pos();
        const auto* pixels = reinterpret_cast<const std::uint8_t*>(buffer.buffer().constData() + position);
        if (resolver)
        {
            if (auto borrowedStorage = resolver(pixels, std::size_t(size)))
            {
                const auto* ptr = borrowedStorage.get();
                if (reinterpret_cast<std::uintptr_t>(ptr) % alignment != 0)
                {
                    return GraphicsFrameError::InvalidInput;
                }
                auto span = builder.borrow<std::uint8_t>(
                    std::move(borrowedStorage), ptr, std::size_t(size), GraphicsBorrow::Immutable);
                if (!span) return span.error();
                image.pixels = std::move(span).value();
            }
        }
        if (image.pixels.empty() && owner && reinterpret_cast<std::uintptr_t>(pixels) % alignment == 0)
        {
            auto span = builder.borrow<std::uint8_t>(
                owner, pixels, std::size_t(size), GraphicsBorrow::Immutable);
            if (!span) return span.error();
            image.pixels = std::move(span).value();
        }
        else if (image.pixels.empty())
        {
            // Encoded blobs need not start at a typed sample boundary. Preserve
            // portable native access instead of exposing an unaligned typed view.
            auto region = builder.reserve<std::uint8_t>(std::size_t(size), alignment);
            if (!region) return region.error();
            std::memcpy(region.value().data(), pixels, std::size_t(size));
            image.pixels = builder.seal(std::move(region).value());
        }
        if (!buffer.seek(position + qint64(size)))
        {
            return GraphicsFrameError::InvalidInput;
        }
    }
    else
    {
        auto region = builder.reserve<std::uint8_t>(static_cast<std::size_t>(size), alignment);
        if (!region) return region.error();
        if (stream.readRawData(reinterpret_cast<char*>(region.value().data()), static_cast<int>(size))
            != static_cast<int>(size))
        {
            return GraphicsFrameError::InvalidInput;
        }
        image.pixels = builder.seal(std::move(region).value());
    }
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.bitsPerPixel = bitsPerPixel;
    image.sourceFormat = sourceFormat;
    image.pixelFormat = static_cast<GraphicsImagePixelFormat>(pixelFormat);
    image.bitAlignment = static_cast<GraphicsImageBitAlignment>(bitAlignment);
    image.frameSequence = static_cast<std::uint64_t>(frameSequence);
    return image.isValid() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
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

template <typename Values>
void addFloatArray(vtkPointData* pointData,
                   const char* name,
                   const Values& values)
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

template <typename Values>
void addByteArray(vtkPointData* pointData,
                  const char* name,
                  const Values& values)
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

template <typename Values>
void addUShortArray(vtkPointData* pointData,
                    const char* name,
                    const Values& values)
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

template <typename Values>
void addRgbArray(vtkPointData* pointData, const Values& values)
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
GraphicsFileSaveResult writeVtkData(Writer* writer,
                                             DataSet* data,
                                             const QString& requestedFilePath,
                                             const QString& extension)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.vtk.total");
    if (requestedFilePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }
    const QString filePath = GraphicsFileIO::withDefaultExtension(requestedFilePath, extension);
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
    {
        GraphicsSaveProfiler::StageTimer stage("writer.vtk.encode");
        if (writer->Write() == 0)
        {
            return failure(QStringLiteral("Could not write the VTK XML file."));
        }
    }
    QString error;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.vtk.publish");
        if (!GraphicsFileIO::publishStagedFile(stagingPath, filePath, error))
        {
            return failure(error);
        }
    }
    GraphicsFileSaveResult result;
    result.success = true;
    result.filePath = filePath;
    totalStage.setBytes(QFileInfo(filePath).size());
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
        GraphicsFrameBuilder builder(GraphicsFrameContext::local());
        auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, resource->payload);
        if (cloud && cloud.value().isValid())
        {
            noteGraphicsSaveScratchPointCloud(cloud.value());
            return std::move(cloud).value();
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
        GraphicsFrameBuilder builder(GraphicsFrameContext::local());
        auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(builder, resource->payload);
        if (mesh)
        {
            noteGraphicsSaveScratchSurface(mesh.value());
            return std::move(mesh).value();
        }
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

/** @brief Reserves and fills a scalar channel directly from VTK, distinguishing absent data from admission failure. */
template <typename Value>
GraphicsFrameError readVtkScalarChannel(GraphicsFrameBuilder& builder,
                                        vtkPointData* pointData,
                                        const char* name,
                                        const vtkIdType count,
                                        GraphicsSpan<Value>& target)
{
    target = {};
    if (pointData == nullptr)
    {
        return GraphicsFrameError::None;
    }
    vtkDataArray* array = pointData->GetArray(name);
    if (array == nullptr || array->GetNumberOfTuples() != count
        || array->GetNumberOfComponents() != 1)
    {
        return GraphicsFrameError::None;
    }
    auto region = builder.reserve<Value>(static_cast<std::size_t>(count));
    if (!region)
    {
        return region.error();
    }
    Value* destination = region.value().data();
    constexpr double minimum = static_cast<double>(std::numeric_limits<Value>::lowest());
    constexpr double maximum = static_cast<double>(std::numeric_limits<Value>::max());
    for (vtkIdType index = 0; index < count; ++index)
    {
        const double value = array->GetComponent(index, 0);
        if constexpr (std::is_floating_point_v<Value>)
        {
            if (value < minimum || value > maximum)
            {
                return GraphicsFrameError::InvalidInput;
            }
            destination[static_cast<std::size_t>(index)] = static_cast<Value>(value);
        }
        else
        {
            destination[static_cast<std::size_t>(index)] = static_cast<Value>(std::clamp(value, minimum, maximum));
        }
    }
    target = builder.seal(std::move(region).value());
    return GraphicsFrameError::None;
}

GraphicsFrameError readVtkRgbChannel(GraphicsFrameBuilder& builder,
                                     vtkPointData* pointData,
                                     const vtkIdType count,
                                     GraphicsSpan<std::uint8_t>& target)
{
    target = {};
    if (!pointData)
    {
        return GraphicsFrameError::None;
    }
    vtkDataArray* array = pointData->GetArray("RGB");
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 3)
    {
        return GraphicsFrameError::None;
    }
    const std::size_t sampleCount = static_cast<std::size_t>(count);
    if (sampleCount > (std::numeric_limits<std::size_t>::max)() / 3U)
    {
        return GraphicsFrameError::Capacity;
    }
    auto region = builder.reserve<std::uint8_t>(sampleCount * 3U);
    if (!region)
    {
        return region.error();
    }
    std::uint8_t* destination = region.value().data();
    for (vtkIdType index = 0; index < count; ++index)
    {
        const std::size_t base = static_cast<std::size_t>(index) * 3U;
        for (int component = 0; component < 3; ++component)
        {
            destination[base + static_cast<std::size_t>(component)] = static_cast<std::uint8_t>(
                std::clamp(array->GetComponent(index, component), 0.0, 255.0));
        }
    }
    target = builder.seal(std::move(region).value());
    return GraphicsFrameError::None;
}

GraphicsFrameFileLoadResult loadStructuredRange(vtkDataSet* data,
                                                const int width,
                                                const int height,
                                                const double fallbackXScale,
                                                const double fallbackYScale,
                                                const double fallbackXOffset,
                                                const double fallbackYOffset,
                                                const bool readCoordinates,
                                                const QString& filePath,
                                                GraphicsFrameContext& context)
{
    if (!data || width <= 0 || height <= 0)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data dimensions are invalid."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    const std::size_t uWidth = static_cast<std::size_t>(width);
    const std::size_t uHeight = static_cast<std::size_t>(height);
    if (uHeight > (std::numeric_limits<std::size_t>::max)() / uWidth)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedDimensions,
                           QStringLiteral("The VTK structured data dimensions exceed addressable memory."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    const vtkIdType count = static_cast<vtkIdType>(width) * static_cast<vtkIdType>(height);
    vtkPointData* pointData = data->GetPointData();
    GraphicsFrameBuilder builder(context);

    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    bool validLengthUnit = false;
    const int lengthUnit = vtkStringField(data->GetFieldData(), kVtkLengthUnitField)
        .value_or(QString()).toInt(&validLengthUnit);
    frame.lengthUnit = validLengthUnit && lengthUnit >= static_cast<int>(GraphicsLengthUnit::Millimeter)
        && lengthUnit <= static_cast<int>(GraphicsLengthUnit::Nanometer)
        ? static_cast<GraphicsLengthUnit>(lengthUnit) : GraphicsLengthUnit::Unspecified;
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

    GraphicsFrameError err = readVtkScalarChannel(builder, pointData, "Range", count, frame.zValues);
    if (err != GraphicsFrameError::None)
    {
        return GraphicsFrameFileLoadResult::frameFailure(err,
                           QStringLiteral("The VTK structured data could not allocate Range storage."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    if (frame.zValues.empty())
    {
        err = readVtkScalarChannel(builder, pointData, "Z", count, frame.zValues);
        if (err != GraphicsFrameError::None)
        {
            return GraphicsFrameFileLoadResult::frameFailure(err,
                               QStringLiteral("The VTK structured data could not allocate Z storage."),
                               GraphicsSceneFileKind::DepthRaster);
        }
    }
    if (frame.zValues.empty())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data has no Range or Z array."),
                           GraphicsSceneFileKind::DepthRaster);
    }

    err = readVtkScalarChannel(builder, pointData, "ValidMask", count, frame.validMask);
    if (err != GraphicsFrameError::None)
    {
        return GraphicsFrameFileLoadResult::frameFailure(err,
                           QStringLiteral("The VTK structured data could not allocate ValidMask storage."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    const QString validMaskMode = vtkStringField(
        data->GetFieldData(), kVtkValidMaskModeField).value_or(QString());
    if (frame.validMask.empty() && validMaskMode != QStringLiteral("implicit-all"))
    {
        auto validRegion = builder.reserve<std::uint8_t>(static_cast<std::size_t>(count));
        if (!validRegion)
        {
            return GraphicsFrameFileLoadResult::frameFailure(validRegion.error(),
                               QStringLiteral("The VTK structured data could not reserve ValidMask."),
                               GraphicsSceneFileKind::DepthRaster);
        }
        std::uint8_t* maskData = validRegion.value().data();
        for (vtkIdType index = 0; index < count; ++index)
        {
            maskData[static_cast<std::size_t>(index)] = std::isfinite(
                static_cast<double>(frame.zValues[static_cast<std::size_t>(index)])) ? 1U : 0U;
        }
        frame.validMask = builder.seal(std::move(validRegion).value());
    }

    if ((err = readVtkScalarChannel(builder, pointData, "Intensity", count, frame.intensity)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "Confidence", count, frame.confidence)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "IntensityValidMask", count, frame.intensityValidMask)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "ConfidenceValidMask", count, frame.confidenceValidMask)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "RangeRaw", count, frame.rangeRaw)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "IntensityRaw", count, frame.intensityRaw)) != GraphicsFrameError::None
        || (err = readVtkScalarChannel(builder, pointData, "ConfidenceRaw", count, frame.confidenceRaw)) != GraphicsFrameError::None
        || (err = readVtkRgbChannel(builder, pointData, count, frame.rgb)) != GraphicsFrameError::None)
    {
        return GraphicsFrameFileLoadResult::frameFailure(err,
                           QStringLiteral("The VTK structured data could not allocate channel storage."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    frame.rangeField.displayName = vtkStringField(data->GetFieldData(), kVtkRangeFieldName)
        .value_or(QStringLiteral("Range")).toStdString();
    frame.rangeField.unitSymbol = vtkStringField(data->GetFieldData(), kVtkRangeFieldUnit)
        .value_or(QString::fromUtf8(graphicsLengthUnitSymbol(frame.lengthUnit))).toStdString();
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
        const QString explicitCoordinates = vtkStringField(
            data->GetFieldData(), kVtkExplicitCoordinatesField).value_or(QStringLiteral("1"));
        if (explicitCoordinates != QStringLiteral("0"))
        {
            auto xRegion = builder.reserve<float>(static_cast<std::size_t>(count));
            if (!xRegion)
            {
                return GraphicsFrameFileLoadResult::frameFailure(xRegion.error(),
                                   QStringLiteral("The VTK structured data could not reserve XY coordinates."),
                                   GraphicsSceneFileKind::DepthRaster);
            }
            auto yRegion = builder.reserve<float>(static_cast<std::size_t>(count));
            if (!yRegion)
            {
                return GraphicsFrameFileLoadResult::frameFailure(yRegion.error(),
                                   QStringLiteral("The VTK structured data could not reserve XY coordinates."),
                                   GraphicsSceneFileKind::DepthRaster);
            }
            float* xData = xRegion.value().data();
            float* yData = yRegion.value().data();
            for (vtkIdType index = 0; index < count; ++index)
            {
                double coordinates[3]{};
                data->GetPoint(index, coordinates);
                xData[static_cast<std::size_t>(index)] = static_cast<float>(
                    convertGraphicsLength(coordinates[0], GraphicsLengthUnit::Millimeter, frame.lengthUnit));
                yData[static_cast<std::size_t>(index)] = static_cast<float>(
                    convertGraphicsLength(coordinates[1], GraphicsLengthUnit::Millimeter, frame.lengthUnit));
            }
            frame.xValues = builder.seal(std::move(xRegion).value());
            frame.yValues = builder.seal(std::move(yRegion).value());
        }
    }
    if (!frame.isValid())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data does not contain a valid RangeFrame."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    builder.addRange("range", std::move(frame), "Range");
    builder.setMetadata(GraphicsFileIO::metadataForPath(filePath));
    builder.content().metadata.frameId = builder.content().ranges.front().payload.frameId;
    auto published = std::move(builder).publish();
    if (!published)
    {
        return GraphicsFrameFileLoadResult::frameFailure(published.error(),
                           QStringLiteral("The VTK structured data does not contain a valid RangeFrame."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::DepthRaster;
    result.frame = std::move(published).value();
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

/** @brief Atomically writes validated XYZ/RGB data and optional triangle cells. */
GraphicsFileSaveResult writePly(const GraphicsSpan<float>& xyz,
                               const GraphicsSpan<std::uint8_t>& rgb,
                               const GraphicsSpan<std::uint32_t>& triangles,
                               const QString& filePath)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.ply.total");
    QSaveFile file(GraphicsFileIO::withDefaultExtension(filePath, QStringLiteral("ply")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return failure(file.errorString());
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    stream.setRealNumberNotation(QTextStream::FixedNotation);
    stream.setRealNumberPrecision(9);
    const std::size_t pointCount = xyz.size() / 3U;
    const std::size_t triangleCount = triangles.size() / 3U;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.ply.encode");
        if (!writePlyHeader(stream, pointCount, !rgb.empty(), triangleCount))
        {
            return failure(QStringLiteral("Could not write the PLY header."));
        }
        for (std::size_t point = 0; point < pointCount; ++point)
        {
            const std::size_t base = point * 3U;
            stream << static_cast<double>(xyz[base]) << ' '
                   << static_cast<double>(xyz[base + 1U]) << ' '
                   << static_cast<double>(xyz[base + 2U]);
            if (!rgb.empty())
            {
                stream << ' ' << static_cast<unsigned int>(rgb[base])
                       << ' ' << static_cast<unsigned int>(rgb[base + 1U])
                       << ' ' << static_cast<unsigned int>(rgb[base + 2U]);
            }
            stream << '\n';
        }
        for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
        {
            const std::size_t base = triangle * 3U;
            stream << "3 " << triangles[base] << ' '
                   << triangles[base + 1U] << ' ' << triangles[base + 2U] << '\n';
        }
    }
    {
        GraphicsSaveProfiler::StageTimer stage("writer.ply.commit");
        stream.flush();
        if (stream.status() != QTextStream::Status::Ok || !file.commit())
        {
            return failure(file.errorString());
        }
    }
    GraphicsFileSaveResult result;
    result.success = true;
    result.filePath = file.fileName();
    totalStage.setBytes(QFileInfo(result.filePath).size());
    return result;
}

/** @brief Validates point-cloud data before the shared PLY serializer. */
GraphicsFileSaveResult savePointCloudPly(const PointCloudData& cloud, const QString& filePath)
{
    if (!cloud.isValid())
    {
        return failure(QStringLiteral("No valid point cloud is available."));
    }
    return writePly(cloud.xyz, cloud.rgb, {}, filePath);
}

/** @brief Validates mesh data before the shared PLY serializer. */
GraphicsFileSaveResult saveSurfacePly(const SurfaceMeshData& mesh, const QString& filePath)
{
    if (!mesh.isValid())
    {
        return failure(QStringLiteral("No valid surface mesh is available."));
    }
    return writePly(mesh.xyz, mesh.rgb, mesh.triangles, filePath);
}
/** Reads one aligned frame record from the current stream position. */
GraphicsFrameFileLoadResult readFrameRecord(
    QDataStream& stream,
    GraphicsFrameContext& context,
    const bool loadedFromFile,
    const std::shared_ptr<const void>& storageOwner,
    const GraphicsSceneFileIO::StorageResolver& storageResolver)
{
    GraphicsFrameBuilder builder(context);
    if (!readFrameMetadata(stream, builder.content().metadata))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The GraphicsFrame metadata is invalid."));
    }
    builder.content().metadata.loadedFromFile = loadedFromFile;
    GraphicsFrameError resourceError = GraphicsFrameError::None;
    const auto readResources = [&stream, &resourceError](auto& resources, const auto& readPayload)
    {
        quint32 count = 0;
        stream >> count;
        if (stream.status() != QDataStream::Ok || count > kMaxResourcesPerType)
        {
            resourceError = GraphicsFrameError::InvalidInput;
            return false;
        }
        resources.reserve(count);
        for (quint32 index = 0; index < count; ++index)
        {
            typename std::decay_t<decltype(resources)>::value_type resource;
            if (!readResourceDescriptor(stream, resource.descriptor)
                || !readView(stream, resource.initialView))
            {
                resourceError = GraphicsFrameError::InvalidInput;
                return false;
            }
            const GraphicsFrameError payloadErr = readPayload(stream, resource.payload);
            if (payloadErr != GraphicsFrameError::None)
            {
                resourceError = payloadErr;
                return false;
            }
            resources.push_back(std::move(resource));
        }
        return true;
    };
    GraphicsFrameContent& content = builder.content();
    if (!readResources(content.images, [&builder, &storageOwner, &storageResolver](QDataStream& s, GraphicsImage& image) {
            return readGraphicsImage(s, builder, image, storageOwner, storageResolver);
        })
        || !readResources(content.ranges, [&builder, &storageOwner, &storageResolver](QDataStream& s, RangeFrame& range) {
            return readRangeFrame(s, builder, range, storageOwner, storageResolver);
        })
        || !readResources(content.pointClouds, [&builder, &storageOwner, &storageResolver](QDataStream& s, PointCloudData& cloud) {
            return readPointCloud(s, builder, cloud, storageOwner, storageResolver);
        })
        || !readResources(content.surfaces, [&builder, &storageOwner, &storageResolver](QDataStream& s, SurfaceMeshData& mesh) {
            return readSurfaceMesh(s, builder, mesh, storageOwner, storageResolver);
        }))
    {
        return GraphicsFrameFileLoadResult::frameFailure(resourceError,
                           QStringLiteral("The GraphicsFrame resources are invalid."),
                           GraphicsSceneFileKind::GraphicsFrameFile,
                           GraphicsSceneFileError::InvalidData);
    }
    auto published = std::move(builder).publish();
    if (stream.status() != QDataStream::Ok || !published)
    {
        const GraphicsFrameError publishError = published ? GraphicsFrameError::InvalidInput : published.error();
        return GraphicsFrameFileLoadResult::frameFailure(publishError,
                           QStringLiteral("The GraphicsFrame file contains no valid resources."),
                           GraphicsSceneFileKind::GraphicsFrameFile,
                           GraphicsSceneFileError::InvalidData);
    }
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    result.frame = std::move(published).value();
    return result;
}

GraphicsSceneFileLoadResult sceneFailure(
    const GraphicsSceneFileError error, const QString& diagnostic,
    const GraphicsFrameError frameError = GraphicsFrameError::None)
{
    GraphicsSceneFileLoadResult result;
    result.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    result.error = error;
    result.frameError = frameError;
    result.diagnostic = diagnostic;
    return result;
}

/** Reads the whole-scene container: header, source count and one descriptor plus record per source. */
GraphicsSceneFileLoadResult readSceneImpl(
    QIODevice& device,
    GraphicsFrameContext& context,
    const bool loadedFromFile,
    std::shared_ptr<const void> storageOwner,
    GraphicsSceneFileIO::StorageResolver storageResolver)
{
    if (!device.isReadable() || device.isSequential()
        || device.openMode().testFlag(QIODevice::Text)
        || ((storageOwner || storageResolver) && !qobject_cast<QBuffer*>(&device)))
        return sceneFailure(GraphicsSceneFileError::OpenFailed,
                            QStringLiteral("An open binary non-sequential readable device is required."));
    QDataStream stream(&device);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    char magic[sizeof(kMagic) - 1U]{};
    if (stream.readRawData(magic, static_cast<int>(sizeof(magic))) != static_cast<int>(sizeof(magic))
        || std::equal(std::begin(magic), std::end(magic), std::begin(kMagic)) == false)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The file is not a GraphicsFrame file."));
    }
    quint16 version = 0;
    stream >> version;
    if (stream.status() != QDataStream::Ok || version != kVersion)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The GraphicsFrame version or flags are unsupported."));
    }
    quint32 count = 0;
    stream >> count;
    if (stream.status() != QDataStream::Ok || count == 0U || count > kMaxSceneSources)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The GraphicsFrame scene source count is invalid."));
    }

    GraphicsSceneFileLoadResult scene;
    scene.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    scene.sources.reserve(count);
    std::vector<std::string> seenIds;
    seenIds.reserve(count);
    for (quint32 index = 0; index < count; ++index)
    {
        GraphicsSourceDescriptor descriptor;
        quint32 descriptorIndex = 0;
        quint64 length = 0;
        if (!readString(stream, descriptor.id) || !readString(stream, descriptor.displayName))
        {
            return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                                QStringLiteral("The GraphicsFrame source descriptor is invalid."));
        }
        stream >> descriptorIndex >> length;
        const qint64 start = device.pos();
        if (stream.status() != QDataStream::Ok || start < 0 || device.size() < start
            || length > static_cast<quint64>(device.size() - start))
        {
            return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                                QStringLiteral("The GraphicsFrame source record length is invalid."));
        }
        descriptor.index = descriptorIndex;
        if (std::find(seenIds.begin(), seenIds.end(), descriptor.id) != seenIds.end())
        {
            return sceneFailure(GraphicsSceneFileError::InvalidData,
                                QStringLiteral("The GraphicsFrame scene repeats a source ID."));
        }
        seenIds.push_back(descriptor.id);
        GraphicsFrameFileLoadResult record =
            readFrameRecord(stream, context, loadedFromFile, storageOwner, storageResolver);
        if (!record.succeeded())
        {
            GraphicsSceneFileLoadResult failed = sceneFailure(record.error, record.diagnostic, record.frameError);
            failed.kind = record.kind;
            return failed;
        }
        if (device.pos() - start != static_cast<qint64>(length))
        {
            return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                                QStringLiteral("The GraphicsFrame source record length does not match its content."));
        }
        scene.sources.push_back({descriptor, std::make_shared<const GraphicsFrame>(std::move(record.frame))});
    }
    return scene;
}

/** Frame-level reader: a neutral one-source caller of the same container. */
GraphicsFrameFileLoadResult readGraphicsFrameImpl(
    QIODevice& device,
    GraphicsFrameContext& context,
    const bool loadedFromFile,
    std::shared_ptr<const void> storageOwner,
    GraphicsSceneFileIO::StorageResolver storageResolver)
{
    GraphicsSceneFileLoadResult scene = readSceneImpl(
        device, context, loadedFromFile, std::move(storageOwner), std::move(storageResolver));
    if (!scene.succeeded())
    {
        return GraphicsFrameFileLoadResult::failure(
            scene.error, scene.diagnostic, scene.kind, scene.frameError);
    }
    if (scene.sources.size() != 1U)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedScope,
            QStringLiteral("The file holds several sources; open it as a scene."),
            GraphicsSceneFileKind::GraphicsFrameFile);
    }
    GraphicsFrameFileLoadResult result;
    result.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    result.frame = *scene.sources.front().root;
    return result;
}

/** Writes one aligned frame record at the stream's absolute device offset. */
GraphicsFileSaveResult writeFrameRecord(QDataStream& stream, const GraphicsFrame& frame)
{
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
    if (!writeFrameMetadata(stream, frame.metadata())
        || !writeResources(frame.images(), writeGraphicsImage)
        || !writeResources(frame.ranges(), writeRangeFrame)
        || !writeResources(frame.pointClouds(), writePointCloud)
        || !writeResources(frame.surfaces(), writeSurfaceMesh))
    {
        return failure(QStringLiteral("Could not write the GraphicsFrame data."));
    }
    GraphicsFileSaveResult result;
    result.success = true;
    return result;
}


/** Writes the whole-scene container after the header: count, then descriptor, length and record per source. */
GraphicsFileSaveResult writeSceneRecords(
    QDataStream& stream, QIODevice& device, const std::vector<GraphicsSceneFileSource>& sources)
{
    if (sources.empty() || sources.size() > kMaxSceneSources)
        return failure(QStringLiteral("The scene source count is outside the supported range."));
    std::vector<const std::string*> seenIds;
    seenIds.reserve(sources.size());
    for (const GraphicsSceneFileSource& source : sources)
    {
        if (source.root == nullptr || !source.root->isValid())
            return failure(QStringLiteral("The scene contains no valid data to save."));
        for (const std::string* id : seenIds)
            if (*id == source.descriptor.id)
                return failure(QStringLiteral("The scene repeats a source ID."));
        seenIds.push_back(&source.descriptor.id);
    }
    stream << static_cast<quint32>(sources.size());
    for (const GraphicsSceneFileSource& source : sources)
    {
        if (!writeString(stream, source.descriptor.id) || !writeString(stream, source.descriptor.displayName))
            return failure(QStringLiteral("Could not write the GraphicsFrame source descriptor."));
        stream << static_cast<quint32>(source.descriptor.index);
        const qint64 lengthPosition = device.pos();
        stream << static_cast<quint64>(0);
        const qint64 start = device.pos();
        const GraphicsFileSaveResult record = writeFrameRecord(stream, *source.root);
        if (!record.success) return record;
        const qint64 end = device.pos();
        if (lengthPosition < 0 || start < 0 || end < start || !device.seek(lengthPosition))
            return failure(QStringLiteral("Could not finalize the GraphicsFrame source record."));
        stream << static_cast<quint64>(end - start);
        if (stream.status() != QDataStream::Ok || !device.seek(end))
            return failure(QStringLiteral("Could not finalize the GraphicsFrame source record."));
    }
    GraphicsFileSaveResult result;
    result.success = true;
    return result;
}

GraphicsFileSaveResult writeSceneImpl(const std::vector<GraphicsSceneFileSource>& sources, QIODevice& device)
{
    if (!device.isWritable() || device.isSequential() || device.openMode().testFlag(QIODevice::Text))
        return failure(QStringLiteral("An open binary random-access writable device is required."));
    QDataStream stream(&device);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    if (stream.writeRawData(kMagic, static_cast<int>(sizeof(kMagic) - 1U)) != static_cast<int>(sizeof(kMagic) - 1U))
        return failure(QStringLiteral("Could not write the GraphicsFrame header."));
    stream << kVersion;
    return writeSceneRecords(stream, device, sources);
}

/** Borrows one frame as an unnamed single-source scene without copying its payload. */
std::vector<GraphicsSceneFileSource> singleSourceScene(const GraphicsFrame& frame)
{
    GraphicsSceneFileSource source;
    source.root = std::shared_ptr<const GraphicsFrame>(std::shared_ptr<const GraphicsFrame>{}, &frame);
    return {std::move(source)};
}

} // namespace

namespace GraphicsSceneFileIO
{
GraphicsFileSaveResult saveGraphicsScene(
    const std::vector<GraphicsSceneFileSource>& sources, const QString& requestedFilePath)
{
    GraphicsSaveProfiler::StageTimer totalStage("writer.gfd.total");
    if (requestedFilePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }

    const QString filePath = GraphicsFileIO::withDefaultExtension(requestedFilePath, QStringLiteral("gfd"));
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
    {
        return failure(file.errorString());
    }
    GraphicsFileSaveResult result;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.gfd.encode");
        result = writeSceneImpl(sources, file);
    }
    if (!result.success) return result;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.gfd.commit");
        if (!file.commit()) return failure(file.errorString());
    }
    result.filePath = filePath;
    totalStage.setBytes(QFileInfo(filePath).size());
    return result;
}

GraphicsFileSaveResult saveGraphicsFrame(const GraphicsFrame& frame, const QString& requestedFilePath)
{
    if (!frame.isValid())
    {
        return failure(QStringLiteral("The scene contains no valid data to save."));
    }
    return saveGraphicsScene(singleSourceScene(frame), requestedFilePath);
}

GraphicsFileSaveResult writeGraphicsScene(
    const std::vector<GraphicsSceneFileSource>& sources, QIODevice& device)
{
    return writeSceneImpl(sources, device);
}

GraphicsFileSaveResult writeGraphicsFrame(const GraphicsFrame& frame, QIODevice& device)
{
    if (!frame.isValid())
        return failure(QStringLiteral("The scene contains no valid data to save."));
    return writeSceneImpl(singleSourceScene(frame), device);
}

GraphicsSceneFileLoadResult readGraphicsScene(QIODevice& device, GraphicsFrameContext& context,
                                              std::shared_ptr<const void> storageOwner,
                                              StorageResolver storageResolver)
{
    return readSceneImpl(device, context, false, std::move(storageOwner), std::move(storageResolver));
}

GraphicsSceneFileLoadResult loadGraphicsScene(const QString& filePath, GraphicsFrameContext& context)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return sceneFailure(GraphicsSceneFileError::FileNotFound,
                            QStringLiteral("The selected GraphicsFrame file does not exist."));
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return sceneFailure(GraphicsSceneFileError::OpenFailed, file.errorString());
    }
    return readSceneImpl(file, context, true, {}, {});
}

GraphicsFileSaveResult savePly(const GraphicsFrame& frame,
                   const QString& filePath,
                   const std::optional<GraphicsDisplayMode> displayMode)
{
    if (filePath.trimmed().isEmpty())
    {
        return failure(QStringLiteral("The destination path is empty."));
    }
    // A 2D/default range export remains a point cloud. Only an explicit mesh
    // or Surface3D requests triangulation; PointCloud3D still selects points.
    if (frame.hasSurfaceMesh() || displayMode == GraphicsDisplayMode::Surface3D)
    {
        if (const auto mesh = surfaceForExport(frame, displayMode); mesh.has_value())
        {
            return saveSurfacePly(*mesh, filePath);
        }
    }
    // Sparse ranges can contain valid points without any triangles. PLY
    // supports those points even when Surface3D cannot produce a mesh.
    if (const auto cloud = pointCloudForExport(frame, GraphicsDisplayMode::PointCloud3D); cloud.has_value())
    {
        return savePointCloudPly(*cloud, filePath);
    }
    return failure(QStringLiteral("No exportable 3D geometry is available."));
}

GraphicsFileSaveResult saveVtp(const GraphicsFrame& frame,
                   const QString& filePath,
                   const std::optional<GraphicsDisplayMode> displayMode)
{
    const auto mesh = surfaceForExport(frame, displayMode);
    // The Save offer accepts ranges with valid points even when no triangles
    // can be formed. Retain those points when the preferred mesh is absent.
    const auto cloud = mesh.has_value() ? std::optional<PointCloudData>{}
        : pointCloudForExport(frame, GraphicsDisplayMode::PointCloud3D);
    if (!mesh.has_value() && !cloud.has_value())
    {
        return failure(QStringLiteral("No exportable 3D geometry is available."));
    }

    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    auto points = vtkSmartPointer<vtkPoints>::New();
    const GraphicsSpan<float>& coordinates = mesh.has_value() ? mesh->xyz : cloud->xyz;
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
    const auto unit = mesh ? mesh->coordinateUnit : cloud->coordinateUnit;
    addVtkStringField(polyData->GetFieldData(), "PlaygroundCoordinateUnit", graphicsLengthUnitSymbol(unit));

    auto writer = vtkSmartPointer<vtkXMLPolyDataWriter>::New();
    return writeVtkData(writer.GetPointer(), polyData.GetPointer(), filePath,
                        QStringLiteral("vtp"));
}

GraphicsFileSaveResult saveVti(const GraphicsFrame& sourceFrame, const QString& filePath)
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

GraphicsFileSaveResult saveVts(const GraphicsFrame& sourceFrame, const QString& filePath)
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

GraphicsFrameFileLoadResult loadVti(const QString& filePath, GraphicsFrameContext& context)
{
    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    reader->Update();
    vtkImageData* image = reader->GetOutput();
    if (!image)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTI file could not be decoded."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    int dimensions[3]{};
    image->GetDimensions(dimensions);
    if (dimensions[2] != 1)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedDimensions,
                           QStringLiteral("Only a single 2D VTI plane is supported."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    double origin[3]{};
    double spacing[3]{};
    image->GetOrigin(origin);
    image->GetSpacing(spacing);
    return loadStructuredRange(image, dimensions[0], dimensions[1],
                               spacing[0], spacing[1], origin[0], origin[1], false, filePath, context);
}

GraphicsFrameFileLoadResult loadVts(const QString& filePath, GraphicsFrameContext& context)
{
    auto reader = vtkSmartPointer<vtkXMLStructuredGridReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    reader->Update();
    vtkStructuredGrid* grid = reader->GetOutput();
    if (!grid)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTS file could not be decoded."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    int dimensions[3]{};
    grid->GetDimensions(dimensions);
    if (dimensions[2] != 1 || !grid->GetPoints())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedDimensions,
                           QStringLiteral("The VTS file must contain a single organized plane."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    return loadStructuredRange(grid, dimensions[0], dimensions[1],
                               1.0, 1.0, 0.0, 0.0, true, filePath, context);
}

GraphicsFrameFileLoadResult loadGraphicsFrame(const QString& filePath, GraphicsFrameContext& context)
{
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::FileNotFound,
                           QStringLiteral("The selected GraphicsFrame file does not exist."));
    }
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::OpenFailed, file.errorString());
    }
    return readGraphicsFrameImpl(file, context, true, {}, {});
}

GraphicsFrameFileLoadResult readGraphicsFrame(QIODevice& device, GraphicsFrameContext& context,
                                            std::shared_ptr<const void> storageOwner,
                                            StorageResolver storageResolver)
{
    return readGraphicsFrameImpl(device, context, false, std::move(storageOwner), std::move(storageResolver));
}
} // namespace GraphicsSceneFileIO
