#include "GraphicsSceneFileIO.h"
#include "engine/GraphicsFrameInternals.h"
#include "framerecord/GraphicsFrameRecord.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"

#include <QDataStream>
#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
constexpr char kMagic[] = "GFR2\0";
constexpr char kCoverageMagic[] = "GFR3\0";
// The header carries the GraphicsEngine version that wrote the file. Sample arrays
// remain aligned for borrowed typed spans.
#if !defined(GRAPHICSENGINE_FILE_VERSION_MAJOR) || !defined(GRAPHICSENGINE_FILE_VERSION_MINOR) \
    || !defined(GRAPHICSENGINE_FILE_VERSION_PATCH)
#error "GraphicsSceneFileIO requires the GraphicsEngine version compile definitions from CMake."
#endif

/** The GraphicsEngine version that wrote a GFD file, selected by the header. */
struct FileVersion
{
    quint16 major = 0;
    quint16 minor = 0;
    quint16 patch = 0;
};

constexpr FileVersion kRunningFileVersion{static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MAJOR),
                                          static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_MINOR),
                                          static_cast<quint16>(GRAPHICSENGINE_FILE_VERSION_PATCH)};

int compareFileVersions(const FileVersion& lhs, const FileVersion& rhs)
{
    if (lhs.major != rhs.major) return lhs.major < rhs.major ? -1 : 1;
    if (lhs.minor != rhs.minor) return lhs.minor < rhs.minor ? -1 : 1;
    if (lhs.patch != rhs.patch) return lhs.patch < rhs.patch ? -1 : 1;
    return 0;
}

QString fileVersionString(const FileVersion& version)
{
    return QStringLiteral("%1.%2.%3").arg(int(version.major)).arg(int(version.minor)).arg(int(version.patch));
}
// A GFD file has no fixed size limit: a frame that fits in memory can be saved and loaded again.
// The reader treats every stored count as untrusted and proves that the unread bytes can hold the
// items before it allocates them; lists grow only as their items are read.

/** For arrays whose count nothing else in the record bounds; the unread bytes still do. */
constexpr std::size_t kBoundedByFile = (std::numeric_limits<std::size_t>::max)();
/** Longest raw transfer per call. QDataStream takes an int length before Qt 6.7. */
constexpr std::size_t kMaxTransferBytes = 1024U * 1024U * 1024U;
/** Most list entries reserved from a stored count before any of them has been read. */
constexpr quint32 kMaxReservedEntries = 64U;

/** Unread bytes of the stream; zero for a missing or sequential device, whose size proves nothing. */
quint64 unreadBytes(const QDataStream& stream)
{
    const QIODevice* device = stream.device();
    if (device == nullptr || device->isSequential())
    {
        return 0U;
    }
    const qint64 remaining = device->size() - device->pos();
    return remaining > 0 ? static_cast<quint64>(remaining) : 0U;
}

/**
 * @brief Reports whether @p padding bytes and @p count elements are really stored ahead.
 * @note Called before allocating from an untrusted count, so a truncated or crafted file fails
 *       without a large allocation. No product is formed, so a huge count cannot overflow.
 */
bool holdsElements(const QDataStream& stream, const quint64 padding, const quint64 count,
                   const std::size_t elementBytes)
{
    const quint64 remaining = unreadBytes(stream);
    return padding <= remaining && count <= (remaining - padding) / elementBytes
        && count <= (std::numeric_limits<std::size_t>::max)() / elementBytes;
}

bool writeBytes(QDataStream& stream, const void* const data, const std::size_t bytes)
{
    const auto* const source = static_cast<const char*>(data);
    for (std::size_t offset = 0; offset < bytes;)
    {
        const auto part = static_cast<int>((std::min)(bytes - offset, kMaxTransferBytes));
        if (stream.writeRawData(source + offset, part) != part)
        {
            return false;
        }
        offset += static_cast<std::size_t>(part);
    }
    return true;
}

bool readBytes(QDataStream& stream, void* const data, const std::size_t bytes)
{
    auto* const target = static_cast<char*>(data);
    for (std::size_t offset = 0; offset < bytes;)
    {
        const auto part = static_cast<int>((std::min)(bytes - offset, kMaxTransferBytes));
        if (stream.readRawData(target + offset, part) != part)
        {
            return false;
        }
        offset += static_cast<std::size_t>(part);
    }
    return true;
}

/**
 * @brief Computes a range grid's sample count.
 * @return False for non-positive dimensions or a grid whose three RGB values per sample would
 *         overflow; callers check this before allocating or writing sample payloads.
 */
bool rangeSampleCount(const int width, const int height, std::size_t& count)
{
    if (width <= 0 || height <= 0)
    {
        return false;
    }
    const auto unsignedWidth = static_cast<std::size_t>(width);
    const auto unsignedHeight = static_cast<std::size_t>(height);
    if (unsignedHeight > (std::numeric_limits<std::size_t>::max)() / unsignedWidth)
    {
        return false;
    }
    count = unsignedWidth * unsignedHeight;
    return count <= (std::numeric_limits<std::size_t>::max)() / 3U;
}

GraphicsFileSaveResult failure(const QString& error)
{
    GraphicsFileSaveResult result;
    result.error = error;
    return result;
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
bool writeAlignedBlob(QDataStream& stream, const std::uint8_t* const data, const std::size_t bytes)
{
    QIODevice* const device = stream.device();
    if (device == nullptr)
    {
        return false;
    }
    stream << static_cast<quint64>(bytes);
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
    return writeBytes(stream, data, bytes);
}

bool writeString(QDataStream& stream, const std::string& value)
{
    stream << static_cast<quint64>(value.size());
    return stream.status() == QDataStream::Ok && writeBytes(stream, value.data(), value.size());
}

bool readString(QDataStream& stream, std::string& value)
{
    quint64 size = 0;
    stream >> size;
    if (stream.status() != QDataStream::Ok || !holdsElements(stream, 0U, size, 1U))
    {
        return false;
    }
    value.resize(static_cast<std::size_t>(size));
    return readBytes(stream, value.data(), value.size());
}

template <typename T>
bool writeVector(QDataStream& stream, const GraphicsSpan<T>& values, const std::size_t maxElements)
{
    static_assert(alignof(T) <= 256, "Encoded sample alignment must fit in one byte.");
    static_assert(alignof(T) <= GraphicsSceneFileIO::kPayloadAlignment,
                  "Sample padding is measured from a payload-aligned stream start.");
    if (values.size() > maxElements)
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
    return writeBytes(stream, values.data(), values.sizeBytes());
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
GraphicsFrameError readVector(QDataStream& stream, GraphicsFrameAssembler& builder, GraphicsSpan<T>& values,
                              const std::size_t maxElements, const std::shared_ptr<const void>& owner,
                              const GraphicsSceneFileIO::StorageResolver& resolver = {})
{
    static_assert(alignof(T) <= 256, "Encoded sample alignment must fit in one byte.");
    quint64 count = 0;
    quint8 padding = 0;
    stream >> count >> padding;
    if (stream.status() != QDataStream::Ok
        || count > maxElements
        || !holdsElements(stream, padding, count, sizeof(T)))
    {
        return GraphicsFrameError::InvalidInput;
    }
    const std::size_t bytes = static_cast<std::size_t>(count) * sizeof(T);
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
            auto storage = resolver(reinterpret_cast<const std::uint8_t*>(encoded), bytes);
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
                return buffer->seek(position + static_cast<qint64>(bytes)) ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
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
            return buffer->seek(position + static_cast<qint64>(bytes)) ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
        }
    }

    auto region = builder.reserve<T>(static_cast<std::size_t>(count));
    if (!region)
    {
        return region.error();
    }
    if (!readBytes(stream, region.value().data(), bytes))
    {
        return GraphicsFrameError::InvalidInput;
    }
    values = builder.seal(std::move(region).value());
    return GraphicsFrameError::None;
}

/**
 * @brief Writes an enumerator as one byte, refusing values the reader rejects.
 * @note Compares before narrowing, so a wide value cannot wrap into a valid byte.
 */
template <typename Enum>
bool writeEnum(QDataStream& stream, const Enum value, const Enum last)
{
    const auto raw = static_cast<std::underlying_type_t<Enum>>(value);
    if (raw < 0 || raw > static_cast<std::underlying_type_t<Enum>>(last))
    {
        return false;
    }
    stream << static_cast<quint8>(raw);
    return stream.status() == QDataStream::Ok;
}

bool writeCoordinateUnit(QDataStream& stream, const GraphicsLengthUnit unit)
{
    return writeEnum(stream, unit, GraphicsLengthUnit::Unspecified);
}

bool readCoordinateUnit(QDataStream& stream, GraphicsLengthUnit& unit)
{
    quint8 value = 0;
    stream >> value;
    if (stream.status() != QDataStream::Ok || value > static_cast<quint8>(GraphicsLengthUnit::Unspecified))
    {
        return false;
    }
    unit = static_cast<GraphicsLengthUnit>(value);
    return true;
}

bool writeDescriptor(QDataStream& stream, const MeasurementFieldDescriptor& descriptor)
{
    return writeString(stream, descriptor.id)
        && writeString(stream, descriptor.displayName)
        && writeString(stream, descriptor.unitSymbol)
        && writeEnum(stream, descriptor.domain, MeasurementValueDomain::Displayed)
        && writeEnum(stream, descriptor.sampleKind, MeasurementSampleKind::Scalar)
        && (stream << descriptor.bitsPerSample, stream.status() == QDataStream::Ok);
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

bool writeRangeFrame(QDataStream& stream, const RangeFrame& frame, const bool aliasedZ)
{
    if (!frame.isValid())
    {
        return false;
    }
    std::size_t expected = 0;
    if (!rangeSampleCount(frame.width, frame.height, expected))
    {
        return false;
    }

    stream << static_cast<qint32>(frame.width)
           << static_cast<qint32>(frame.height);
    if (!writeCoordinateUnit(stream, frame.lengthUnit))
    {
        return false;
    }
    stream << frame.xScale << frame.yScale << frame.zScale
           << frame.xOffset << frame.yOffset << frame.zOffset;
    if (!writeEnum(stream, frame.xyCoordinateMode, RangeFrameXYCoordinateMode::AffinePhysical))
        return false;
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
        stream << frame.xRowStep << frame.yColumnStep;
    if (!writeVector(stream, aliasedZ ? GraphicsSpan<float>{} : frame.zValues, expected)
        || !writeVector(stream, frame.xValues, expected)
        || !writeVector(stream, frame.yValues, expected)
        || !writeVector(stream, frame.validMask, expected)
        || !writeVector(stream, frame.intensityValidMask, expected)
        || !writeVector(stream, frame.confidenceValidMask, expected)
        || !writeVector(stream, frame.intensity, expected)
        || !writeVector(stream, frame.confidence, expected)
        || !writeVector(stream, frame.rangeRaw, expected)
        || !writeVector(stream, frame.intensityRaw, expected)
        || !writeVector(stream, frame.confidenceRaw, expected)
        || !writeVector(stream, frame.rgb, expected * 3U))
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

GraphicsFrameError readRangeFrame(QDataStream& stream, GraphicsFrameAssembler& builder, RangeFrame& frame,
                                  const std::shared_ptr<const void>& owner,
                                  const GraphicsSceneFileIO::StorageResolver& resolver,
                                  const FileVersion& fileVersion)
{
    (void)fileVersion;
    qint32 width = 0;
    qint32 height = 0;
    quint8 lengthUnit = 0;
    quint8 coordinateMode = 0;
    stream >> width >> height >> lengthUnit
           >> frame.xScale >> frame.yScale >> frame.zScale
           >> frame.xOffset >> frame.yOffset >> frame.zOffset
           >> coordinateMode;
    if (stream.status() != QDataStream::Ok
        || lengthUnit > static_cast<quint8>(GraphicsLengthUnit::Unspecified)
        || coordinateMode > static_cast<quint8>(RangeFrameXYCoordinateMode::AffinePhysical))
    {
        return GraphicsFrameError::InvalidInput;
    }
    if (coordinateMode == static_cast<quint8>(RangeFrameXYCoordinateMode::AffinePhysical))
    {
        stream >> frame.xRowStep >> frame.yColumnStep;
        if (stream.status() != QDataStream::Ok) return GraphicsFrameError::InvalidInput;
    }
    std::size_t expected = 0;
    if (!rangeSampleCount(width, height, expected))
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
    return GraphicsFrameError::None; // The complete frame validates after its source aliases are resolved.
}

bool writePointCloud(QDataStream& stream, const PointCloudData& cloud)
{
    if (!cloud.isValid() || !writeCoordinateUnit(stream, cloud.coordinateUnit)
        || !writeVector(stream, cloud.xyz, kBoundedByFile)
        || !writeVector(stream, cloud.rgb, cloud.xyz.size())
        || cloud.scalarFields.size() > (std::numeric_limits<quint32>::max)())
    {
        return false;
    }
    stream << static_cast<quint32>(cloud.scalarFields.size());
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    for (const ScalarField& field : cloud.scalarFields)
    {
        if (!writeString(stream, field.name)
            || !writeVector(stream, field.values, pointCount)
            || !writeDescriptor(stream, field.descriptor))
        {
            return false;
        }
    }
    return stream.status() == QDataStream::Ok;
}

GraphicsFrameError readPointCloud(QDataStream& stream, GraphicsFrameAssembler& builder, PointCloudData& cloud,
                                  const std::shared_ptr<const void>& owner,
                                  const GraphicsSceneFileIO::StorageResolver& resolver,
                                  const FileVersion& fileVersion)
{
    (void)fileVersion;
    if (!readCoordinateUnit(stream, cloud.coordinateUnit))
    {
        return GraphicsFrameError::InvalidInput;
    }
    GraphicsFrameError err = GraphicsFrameError::None;
    if ((err = readVector(stream, builder, cloud.xyz, kBoundedByFile, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, cloud.rgb, cloud.xyz.size(), owner, resolver)) != GraphicsFrameError::None)
    {
        return err;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok)
    {
        return GraphicsFrameError::InvalidInput;
    }
    cloud.scalarFields.clear();
    cloud.scalarFields.reserve((std::min)(fieldCount, kMaxReservedEntries));
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    for (quint32 index = 0; index < fieldCount; ++index)
    {
        ScalarField& field = cloud.scalarFields.emplace_back();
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
        && writeCoordinateUnit(stream, mesh.coordinateUnit)
        && writeVector(stream, mesh.xyz, kBoundedByFile)
        && writeVector(stream, mesh.triangles, kBoundedByFile)
        && writeVector(stream, mesh.scalars, mesh.xyz.size() / 3U)
        && writeVector(stream, mesh.rgb, mesh.xyz.size())
        && mesh.scalarFields.size() <= (std::numeric_limits<quint32>::max)()
        && ([&]()
        {
            stream << static_cast<quint32>(mesh.scalarFields.size());
            const std::size_t pointCount = mesh.xyz.size() / 3U;
            for (const ScalarField& field : mesh.scalarFields)
            {
                if (!writeString(stream, field.name)
                    || !writeVector(stream, field.values, pointCount)
                    || !writeDescriptor(stream, field.descriptor))
                {
                    return false;
                }
            }
            return stream.status() == QDataStream::Ok;
        })();
}

GraphicsFrameError readSurfaceMesh(QDataStream& stream, GraphicsFrameAssembler& builder, SurfaceMeshData& mesh,
                                   const std::shared_ptr<const void>& owner,
                                   const GraphicsSceneFileIO::StorageResolver& resolver,
                                   const FileVersion& fileVersion)
{
    (void)fileVersion;
    if (!readCoordinateUnit(stream, mesh.coordinateUnit))
    {
        return GraphicsFrameError::InvalidInput;
    }
    GraphicsFrameError err = GraphicsFrameError::None;
    if ((err = readVector(stream, builder, mesh.xyz, kBoundedByFile, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.triangles, kBoundedByFile, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.scalars, mesh.xyz.size() / 3U, owner, resolver)) != GraphicsFrameError::None
        || (err = readVector(stream, builder, mesh.rgb, mesh.xyz.size(), owner, resolver)) != GraphicsFrameError::None)
    {
        return err;
    }
    quint32 fieldCount = 0;
    stream >> fieldCount;
    if (stream.status() != QDataStream::Ok)
    {
        return GraphicsFrameError::InvalidInput;
    }
    mesh.scalarFields.clear();
    mesh.scalarFields.reserve((std::min)(fieldCount, kMaxReservedEntries));
    const std::size_t pointCount = mesh.xyz.size() / 3U;
    for (quint32 index = 0; index < fieldCount; ++index)
    {
        ScalarField& field = mesh.scalarFields.emplace_back();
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

/*
 * The stored capture fields, for both directions. A CaptureWriter or CaptureReader stops when a member returns false.
 * This order is the file format of GraphicsEngine 1.0.0 and cannot change.
 */

template <typename Fields, typename Attributes>
[[nodiscard]] bool visitAttributes(Fields& io, Attributes& attributes)
{
    // All members are stored whatever the type is, so a reader keeps a type it does not know.
    return io.list(attributes, [&io](auto& attribute) {
        return io.value(attribute.name) && io.value(attribute.unit) && io.value(attribute.type)
            && io.value(attribute.integer) && io.value(attribute.real) && io.value(attribute.text);
    });
}

template <typename Fields, typename Capture>
[[nodiscard]] bool visitCapture(Fields& io, Capture& capture)
{
    return io.value(capture.time.ticks) && io.value(capture.time.ticksPerSecond) && io.value(capture.time.clock)
        && io.value(capture.content)
        && io.value(capture.region.x) && io.value(capture.region.y)
        && io.optional(capture.pose, [&io](auto& pose) {
               return io.value(pose.rotation) && io.value(pose.translation);
           })
        && io.value(capture.poseReferenceId)
        && io.value(capture.camera.vendor) && io.value(capture.camera.model)
        && io.value(capture.camera.serialNumber)
        && io.optional(capture.camera.calibration, [&io](auto& calibration) {
               return io.value(calibration.focalLength) && io.value(calibration.principalPoint)
                   && io.value(calibration.distortionModel) && io.value(calibration.distortion)
                   && io.value(calibration.stereoBaseline);
           })
        && visitAttributes(io, capture.attributes);
}

/** Writes the fields that visitCapture() lists. */
struct CaptureWriter
{
    QDataStream& stream;

    bool value(const std::uint64_t field) { stream << static_cast<quint64>(field); return ok(); }
    bool value(const std::int64_t field) { stream << static_cast<qint64>(field); return ok(); }
    bool value(const std::uint32_t field) { stream << static_cast<quint32>(field); return ok(); }
    bool value(const double field) { stream << field; return ok(); }
    bool value(const std::string& field) { return writeString(stream, field); }
    template <typename Enum, std::enable_if_t<std::is_enum_v<Enum>, int> = 0>
    bool value(const Enum field)
    {
        static_assert(sizeof(Enum) == 1U);
        stream << static_cast<quint8>(field);
        return ok();
    }
    template <std::size_t N>
    bool value(const std::array<double, N>& field)
    {
        for (const double component : field) stream << component;
        return ok();
    }
    template <typename T, typename Visit>
    bool optional(const std::optional<T>& field, Visit&& visit)
    {
        stream << static_cast<quint8>(field ? 1U : 0U);
        return ok() && (!field || visit(*field));
    }
    template <typename Visit>
    bool list(const GraphicsAttributeList& attributes, Visit&& visit)
    {
        stream << static_cast<quint32>(attributes.size());
        for (const GraphicsAttribute& attribute : attributes)
            if (!visit(attribute)) return false;
        return ok();
    }

private:
    [[nodiscard]] bool ok() const { return stream.status() == QDataStream::Ok; }
};

/** Reads the fields that visitCapture() lists. Publishing the frame checks their values. */
struct CaptureReader
{
    QDataStream& stream;

    bool value(std::uint64_t& field) { return number<quint64>(field); }
    bool value(std::int64_t& field) { return number<qint64>(field); }
    bool value(std::uint32_t& field) { return number<quint32>(field); }
    bool value(double& field) { stream >> field; return ok(); }
    bool value(std::string& field) { return readString(stream, field); }
    template <typename Enum, std::enable_if_t<std::is_enum_v<Enum>, int> = 0>
    bool value(Enum& field) { return number<quint8>(field); }
    template <std::size_t N>
    bool value(std::array<double, N>& field)
    {
        for (double& component : field) stream >> component;
        return ok();
    }
    template <typename T, typename Visit>
    bool optional(std::optional<T>& field, Visit&& visit)
    {
        quint8 present = 0;
        stream >> present;
        if (!ok() || present > 1U) return false;
        field.reset();
        return present == 0U || visit(field.emplace());
    }
    template <typename Visit>
    bool list(GraphicsAttributeList& attributes, Visit&& visit)
    {
        quint32 count = 0;
        stream >> count;
        if (!ok() || count > GraphicsAttributeList::kMaximumCount) return false;
        attributes.clear();
        for (quint32 index = 0; index < count; ++index)
            if (!visit(attributes.appendRecycled())) return false;
        return true;
    }

private:
    // QDataStream has no overload for the standard 64-bit types of every platform.
    template <typename Stored, typename Field>
    bool number(Field& field)
    {
        Stored stored{};
        stream >> stored;
        field = static_cast<Field>(stored);
        return ok();
    }
    [[nodiscard]] bool ok() const { return stream.status() == QDataStream::Ok; }
};

bool writeFrameMetadata(QDataStream& stream, const GraphicsFrameMetadata& metadata)
{
    CaptureWriter writer{stream};
    return writer.value(metadata.sourceName)
        && writer.value(metadata.cohortId)
        && writer.value(metadata.frameId)
        && writer.optional(metadata.frameIndex, [&writer](auto& number) { return writer.value(number); })
        && visitAttributes(writer, metadata.attributes);
}

bool readFrameMetadata(QDataStream& stream, GraphicsFrameMetadata& metadata)
{
    CaptureReader reader{stream};
    return reader.value(metadata.sourceName)
        && reader.value(metadata.cohortId)
        && reader.value(metadata.frameId)
        && reader.optional(metadata.frameIndex, [&reader](auto& number) { return reader.value(number); })
        && visitAttributes(reader, metadata.attributes);
}

bool writeResourceDescriptor(QDataStream& stream, const GraphicsResourceDescriptor& descriptor)
{
    CaptureWriter writer{stream};
    return writeString(stream, descriptor.id)
        && writeString(stream, descriptor.displayName)
        && writeString(stream, descriptor.groupId)
        && writeString(stream, descriptor.registeredResourceId)
        && (stream << static_cast<quint8>(descriptor.registration), stream.status() == QDataStream::Ok)
        && writeString(stream, descriptor.sourceGridResourceId)
        && visitCapture(writer, descriptor.capture);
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
    CaptureReader reader{stream};
    return readString(stream, descriptor.sourceGridResourceId)
        && visitCapture(reader, descriptor.capture);
}

bool writeGraphicsImage(QDataStream& stream, const GraphicsImage& image, const bool aliasedPixels)
{
    if (!image.isValid())
    {
        return false;
    }

    stream << static_cast<qint32>(image.width)
           << static_cast<qint32>(image.height)
           << static_cast<qint32>(image.stride)
           << static_cast<qint32>(image.bitsPerPixel)
           << image.declaredMonoSourceBits
           << static_cast<qint32>(image.sourceFormat)
           << static_cast<quint8>(image.pixelFormat);
    if (!writeEnum(stream, image.packing, GraphicsImagePacking::PackedPairs))
    {
        return false;
    }
    stream << static_cast<quint64>(image.frameSequence);
    return stream.status() == QDataStream::Ok
        && writeAlignedBlob(stream, aliasedPixels ? nullptr : image.data(), aliasedPixels ? 0U : image.pixels.size());
}

/** Reads a byte payload using the existing image owner/resolver and alignment contract. */
GraphicsFrameError readAlignedBlob(QDataStream& stream, GraphicsFrameAssembler& builder,
                                   GraphicsSpan<std::uint8_t>& values, const std::size_t alignment,
                                   const std::shared_ptr<const void>& owner,
                                   const GraphicsSceneFileIO::StorageResolver& resolver)
{
    quint64 size = 0;
    quint8 padding = 0;
    stream >> size >> padding;
    if (stream.status() != QDataStream::Ok
        || padding >= GraphicsSceneFileIO::kPayloadAlignment
        || !holdsElements(stream, padding, size, 1U))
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
        values = {};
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
                values = std::move(span).value();
            }
        }
        if (values.empty() && owner && reinterpret_cast<std::uintptr_t>(pixels) % alignment == 0)
        {
            auto span = builder.borrow<std::uint8_t>(
                owner, pixels, std::size_t(size), GraphicsBorrow::Immutable);
            if (!span) return span.error();
            values = std::move(span).value();
        }
        else if (values.empty())
        {
            // Encoded blobs need not start at a typed sample boundary. Preserve
            // portable native access instead of exposing an unaligned typed view.
            auto region = builder.reserve<std::uint8_t>(std::size_t(size), alignment);
            if (!region) return region.error();
            std::memcpy(region.value().data(), pixels, std::size_t(size));
            values = builder.seal(std::move(region).value());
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
        if (!readBytes(stream, region.value().data(), static_cast<std::size_t>(size)))
        {
            return GraphicsFrameError::InvalidInput;
        }
        values = builder.seal(std::move(region).value());
    }
    return GraphicsFrameError::None;
}

GraphicsFrameError readGraphicsImage(QDataStream& stream, GraphicsFrameAssembler& builder, GraphicsImage& image,
                                     const std::shared_ptr<const void>& owner,
                                     const GraphicsSceneFileIO::StorageResolver& resolver,
                                     const FileVersion& fileVersion)
{
    (void)fileVersion;
    qint32 width = 0;
    qint32 height = 0;
    qint32 stride = 0;
    qint32 bitsPerPixel = 0;
    qint32 sourceFormat = 0;
    quint8 pixelFormat = 0;
    quint8 packing = 0;
    quint64 frameSequence = 0;
    stream >> width >> height >> stride >> bitsPerPixel >> image.declaredMonoSourceBits
           >> sourceFormat >> pixelFormat >> packing >> frameSequence;
    if (stream.status() != QDataStream::Ok
        || pixelFormat >= graphics_image_detail::PixelFormatTable::kFormatCount
        || packing > static_cast<quint8>(GraphicsImagePacking::PackedPairs))
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::size_t alignment = graphics_image_detail::componentAlignment(
        static_cast<GraphicsImagePixelFormat>(pixelFormat), static_cast<GraphicsImagePacking>(packing));
    const auto error = readAlignedBlob(stream, builder, image.pixels, alignment, owner, resolver);
    if (error != GraphicsFrameError::None) return error;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.bitsPerPixel = bitsPerPixel;
    image.sourceFormat = sourceFormat;
    image.pixelFormat = static_cast<GraphicsImagePixelFormat>(pixelFormat);
    image.packing = static_cast<GraphicsImagePacking>(packing);
    image.frameSequence = static_cast<std::uint64_t>(frameSequence);
    return GraphicsFrameError::None; // The complete frame validates after its source aliases are resolved.
}

// The new source section is lossless. Descriptor bytes use the same codec as
// the transported frame record; the GFD envelope retains its existing aligned
// streaming sample arrays and does not impose transport-wide resource limits.
bool writeSizedRecord(QDataStream& stream, const std::vector<std::uint8_t>& bytes)
{
    stream << static_cast<quint64>(bytes.size());
    return stream.status() == QDataStream::Ok && writeBytes(stream, bytes.data(), bytes.size());
}

bool readSizedRecord(QDataStream& stream, std::vector<std::uint8_t>& bytes)
{
    quint64 size = 0U;
    stream >> size;
    if (stream.status() != QDataStream::Ok || !holdsElements(stream, 0U, size, 1U)) return false;
    bytes.resize(static_cast<std::size_t>(size));
    return readBytes(stream, bytes.data(), bytes.size());
}

// GFR3 adds one bounded canonical metadata record per resource descriptor.
// The ordinary GFR2 sized records and every sample transfer remain unchanged.
bool writeRasterCoverageRecord(QDataStream& stream, const GraphicsResourceDescriptor& descriptor)
{
    std::vector<std::uint8_t> encoded;
    return writeGraphicsRasterCoverageRecord(descriptor.rasterCoverage, encoded)
        && encoded.size() <= kGraphicsRasterCoverageRecordMaximumBytes
        && writeSizedRecord(stream, encoded);
}

bool readRasterCoverageRecord(QDataStream& stream, GraphicsResourceDescriptor& descriptor)
{
    quint64 size = 0U;
    stream >> size;
    if (stream.status() != QDataStream::Ok || size > kGraphicsRasterCoverageRecordMaximumBytes
        || !holdsElements(stream, 0U, size, 1U)) return false;
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(size));
    if (!readBytes(stream, encoded.data(), encoded.size())) return false;
    auto coverage = readGraphicsRasterCoverageRecord(encoded.data(), encoded.size());
    if (!coverage) return false;
    descriptor.rasterCoverage = std::move(coverage).value();
    return true;
}

bool writeSourceComponent(QDataStream& stream, const GraphicsSampleComponent& source)
{
    std::vector<std::uint8_t> layout;
    if (!source.isValid() || !writeGraphicsSampleLayoutRecord(source.layout, layout)
        || !writeSizedRecord(stream, layout)) return false;
    for (const auto& part : source.partBytes)
        if (!writeAlignedBlob(stream, part.data(), part.size())) return false;
    return stream.status() == QDataStream::Ok;
}

GraphicsFrameError readSourceComponent(QDataStream& stream, GraphicsFrameAssembler& builder,
                                       GraphicsSampleComponentResource& resource,
                                       const GraphicsFrameContent& content,
                                       const std::shared_ptr<const void>& owner,
                                       const GraphicsSceneFileIO::StorageResolver& resolver)
{
    auto& source = resource.payload;
    std::vector<std::uint8_t> encoded;
    if (!readSizedRecord(stream, encoded)) return GraphicsFrameError::InvalidInput;
    auto layout = readGraphicsSampleLayoutRecord(encoded.data(), encoded.size());
    if (!layout) return layout.error();
    source.layout = std::move(layout).value();
    source.partBytes.resize(source.layout.parts.size());
    for (std::size_t i = 0U; i < source.partBytes.size(); ++i)
    {
        const auto error = readAlignedBlob(stream, builder, source.partBytes[i],
            graphics_frame_detail::sourcePartAlignment(resource, i, content.images, content.ranges), owner, resolver);
        if (error != GraphicsFrameError::None) return error;
    }
    return source.isValid() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
}

bool writeSourceRelations(QDataStream& stream, const GraphicsFrame& frame)
{
    const auto hasRelations = [](const auto& descriptor) {
        return !descriptor.sampleAliases.empty() || !descriptor.derivedFromSources.empty();
    };
    std::size_t count = 0U;
    const auto measure = [&](const auto& resources) {
        for (const auto& resource : resources) if (hasRelations(resource.descriptor)) ++count;
    };
    measure(frame.images());
    measure(frame.ranges());
    measure(frame.pointClouds());
    measure(frame.surfaces());
    if (count > (std::numeric_limits<quint32>::max)()) return false;
    stream << static_cast<quint32>(count);
    const auto write = [&](const auto& resources) {
        for (const auto& resource : resources)
        {
            const auto& descriptor = resource.descriptor;
            if (!hasRelations(descriptor)) continue;
            std::vector<std::uint8_t> encoded;
            if (!writeString(stream, descriptor.id) || !writeGraphicsSourceRelationsRecord(descriptor, encoded)
                || !writeSizedRecord(stream, encoded)) return false;
        }
        return true;
    };
    return write(frame.images()) && write(frame.ranges()) && write(frame.pointClouds()) && write(frame.surfaces())
        && stream.status() == QDataStream::Ok;
}

bool readSourceRelations(QDataStream& stream, GraphicsFrameContent& content)
{
    quint32 count = 0U;
    stream >> count;
    if (stream.status() != QDataStream::Ok
        || count > content.images.size() + content.ranges.size() + content.pointClouds.size() + content.surfaces.size())
        return false;
    for (quint32 i = 0U; i < count; ++i)
    {
        std::string id;
        std::vector<std::uint8_t> encoded;
        if (!readString(stream, id) || !readSizedRecord(stream, encoded)) return false;
        auto relations = readGraphicsSourceRelationsRecord(encoded.data(), encoded.size());
        if (!relations || (relations.value().sampleAliases.empty() && relations.value().derivedFromSources.empty()))
            return false;
        const auto attach = [&](auto& resources) {
            const auto found = std::find_if(resources.begin(), resources.end(),
                [&](const auto& resource) { return resource.descriptor.id == id; });
            if (found == resources.end() || !found->descriptor.sampleAliases.empty()
                || !found->descriptor.derivedFromSources.empty()) return false;
            // An aliased sample is not independently stored in the typed payload.
            if (!relations.value().sampleAliases.empty())
            {
                using Payload = std::decay_t<decltype(found->payload)>;
                if constexpr (std::is_same_v<Payload, GraphicsImage>) {
                    if (!found->payload.pixels.empty()) return false;
                } else if constexpr (std::is_same_v<Payload, RangeFrame>) {
                    if (!found->payload.zValues.empty()) return false;
                } else return false;
            }
            found->descriptor.sampleAliases = std::move(relations.value().sampleAliases);
            found->descriptor.derivedFromSources = std::move(relations.value().derivedFromSources);
            return true;
        };
        if (!attach(content.images) && !attach(content.ranges) && !attach(content.pointClouds) && !attach(content.surfaces))
            return false;
    }
    return true;
}

GraphicsFrameFileLoadResult readFrameRecord(
    QDataStream& stream,
    GraphicsFrameContext& context,
    const bool loadedFromFile,
    const std::shared_ptr<const void>& storageOwner,
    const GraphicsSceneFileIO::StorageResolver& storageResolver,
    const FileVersion& fileVersion,
    const bool coverageSchema)
{
    GraphicsFrameAssembler builder(context);
    if (!readFrameMetadata(stream, builder.content().metadata))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The GraphicsFrame metadata is invalid."));
    }
    builder.content().fileOrigin.loaded = loadedFromFile;
    GraphicsFrameError resourceError = GraphicsFrameError::None;
    const auto readResources = [&stream, &resourceError, coverageSchema](auto& resources, const auto& readPayload)
    {
        quint32 count = 0;
        stream >> count;
        if (stream.status() != QDataStream::Ok)
        {
            resourceError = GraphicsFrameError::InvalidInput;
            return false;
        }
        resources.reserve((std::min)(count, kMaxReservedEntries));
        for (quint32 index = 0; index < count; ++index)
        {
            typename std::decay_t<decltype(resources)>::value_type resource;
            if (!readResourceDescriptor(stream, resource.descriptor)
                || (coverageSchema && !readRasterCoverageRecord(stream, resource.descriptor))
                || !readView(stream, resource.initialView))
            {
                resourceError = GraphicsFrameError::InvalidInput;
                return false;
            }
            const GraphicsFrameError payloadErr = readPayload(stream, resource);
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
    if (!readResources(content.images, [&](QDataStream& s, auto& image) {
            return readGraphicsImage(s, builder, image.payload, storageOwner, storageResolver, fileVersion);
        })
        || !readResources(content.ranges, [&](QDataStream& s, auto& range) {
            return readRangeFrame(s, builder, range.payload, storageOwner, storageResolver, fileVersion);
        })
        || !readResources(content.pointClouds, [&](QDataStream& s, auto& cloud) {
            return readPointCloud(s, builder, cloud.payload, storageOwner, storageResolver, fileVersion);
        })
        || !readResources(content.surfaces, [&](QDataStream& s, auto& mesh) {
            return readSurfaceMesh(s, builder, mesh.payload, storageOwner, storageResolver, fileVersion);
        })
        // Know the requested source aliases before placing those byte arrays.
        // Without an actual typed alias a raw source part needs only byte alignment.
        || !readSourceRelations(stream, content)
        || !readResources(content.sourceComponents, [&](QDataStream& s, auto& source) {
            return readSourceComponent(s, builder, source, content, storageOwner, storageResolver);
        }))
    {
        return GraphicsFrameFileLoadResult::frameFailure(
                           resourceError == GraphicsFrameError::None ? GraphicsFrameError::InvalidInput : resourceError,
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
    if (stream.readRawData(magic, static_cast<int>(sizeof(magic))) != static_cast<int>(sizeof(magic)))
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The file is not a GraphicsFrame file."));
    }
    const bool coverageSchema = std::equal(std::begin(magic), std::end(magic), std::begin(kCoverageMagic));
    if (!coverageSchema && !std::equal(std::begin(magic), std::end(magic), std::begin(kMagic)))
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The file is not a GraphicsFrame file."));
    }
    const QString runningVersion = fileVersionString(kRunningFileVersion);
    const QString truncatedDiagnostic = QStringLiteral(
        "The GraphicsFrame header is truncated and carries no complete GraphicsEngine version; "
        "save the file again with GraphicsEngine %1.").arg(runningVersion);
    FileVersion fileVersion;
    stream >> fileVersion.major >> fileVersion.minor >> fileVersion.patch;
    if (stream.status() != QDataStream::Ok)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed, truncatedDiagnostic);
    }
    if (compareFileVersions(fileVersion, kRunningFileVersion) > 0)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The GraphicsFrame file was written by GraphicsEngine %1, which is newer than "
                                           "this build (%2); a newer GraphicsEngine is needed to open it.")
                                .arg(fileVersionString(fileVersion), runningVersion));
    }
    quint32 count = 0;
    stream >> count;
    if (stream.status() != QDataStream::Ok || count == 0U)
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The GraphicsFrame scene source count is invalid."));
    }

    GraphicsSceneFileLoadResult scene;
    scene.kind = GraphicsSceneFileKind::GraphicsFrameFile;
    scene.sources.reserve((std::min)(count, kMaxReservedEntries));
    std::unordered_set<std::string> seenIds;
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
        if (!seenIds.insert(descriptor.id).second)
        {
            return sceneFailure(GraphicsSceneFileError::InvalidData,
                                QStringLiteral("The GraphicsFrame scene repeats a source ID."));
        }
        GraphicsFrameFileLoadResult record =
            readFrameRecord(stream, context, loadedFromFile, storageOwner, storageResolver, fileVersion, coverageSchema);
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
    if (loadedFromFile && device.pos() != device.size())
    {
        return sceneFailure(GraphicsSceneFileError::DecodeFailed,
                            QStringLiteral("The GraphicsFrame file has data after its declared sources."));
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
GraphicsFileSaveResult writeFrameRecord(QDataStream& stream, const GraphicsFrame& frame, const bool coverageSchema)
{
    const auto writeResources = [&stream, coverageSchema](const auto& resources, const auto& writePayload)
    {
        if (resources.size() > (std::numeric_limits<quint32>::max)()) return false;
        stream << static_cast<quint32>(resources.size());
        for (const auto& resource : resources)
        {
            if (!writeResourceDescriptor(stream, resource.descriptor)
                || (coverageSchema && !writeRasterCoverageRecord(stream, resource.descriptor))
                || !writeView(stream, resource.initialView)
                || !writePayload(stream, resource))
            {
                return false;
            }
        }
        return stream.status() == QDataStream::Ok;
    };
    if (!writeFrameMetadata(stream, frame.metadata())
        || !writeResources(frame.images(), [](QDataStream& s, const auto& image) {
            return writeGraphicsImage(s, image.payload,
                graphics_frame_detail::hasSampleAlias(image.descriptor, GraphicsAliasedSample::ImagePixels));
        })
        || !writeResources(frame.ranges(), [](QDataStream& s, const auto& range) {
            return writeRangeFrame(s, range.payload,
                graphics_frame_detail::hasSampleAlias(range.descriptor, GraphicsAliasedSample::RangeZ));
        })
        || !writeResources(frame.pointClouds(), [](QDataStream& s, const auto& cloud) { return writePointCloud(s, cloud.payload); })
        || !writeResources(frame.surfaces(), [](QDataStream& s, const auto& mesh) { return writeSurfaceMesh(s, mesh.payload); })
        || !writeSourceRelations(stream, frame)
        || !writeResources(frame.sourceComponents(), [](QDataStream& s, const auto& source) { return writeSourceComponent(s, source.payload); }))
    {
        return failure(QStringLiteral("Could not write the GraphicsFrame data."));
    }
    GraphicsFileSaveResult result;
    result.success = true;
    return result;
}


/** Writes the whole-scene container after the header: count, then descriptor, length and record per source. */
GraphicsFileSaveResult writeSceneRecords(
    QDataStream& stream, QIODevice& device, const std::vector<GraphicsSceneFileSource>& sources,
    const bool coverageSchema)
{
    if (sources.empty() || sources.size() > (std::numeric_limits<quint32>::max)())
        return failure(QStringLiteral("The scene source count is outside the supported range."));
    std::unordered_set<std::string_view> seenIds;
    seenIds.reserve(sources.size());
    for (const GraphicsSceneFileSource& source : sources)
    {
        if (source.root == nullptr || !source.root->isValid())
            return failure(QStringLiteral("The scene contains no valid data to save."));
        if (!seenIds.insert(source.descriptor.id).second)
            return failure(QStringLiteral("The scene repeats a source ID."));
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
        const GraphicsFileSaveResult record = writeFrameRecord(stream, *source.root, coverageSchema);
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

bool hasRasterCoverage(const GraphicsFrame& frame)
{
    const auto hasReport = [](const auto& resources) {
        return std::any_of(resources.begin(), resources.end(),
            [](const auto& resource) { return resource.descriptor.rasterCoverage.has_value(); });
    };
    return hasReport(frame.images()) || hasReport(frame.ranges()) || hasReport(frame.pointClouds())
        || hasReport(frame.surfaces()) || hasReport(frame.sourceComponents());
}

GraphicsFileSaveResult writeSceneImpl(const std::vector<GraphicsSceneFileSource>& sources, QIODevice& device)
{
    if (!device.isWritable() || device.isSequential() || device.openMode().testFlag(QIODevice::Text))
        return failure(QStringLiteral("An open binary random-access writable device is required."));
    QDataStream stream(&device);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    const bool coverageSchema = std::any_of(sources.begin(), sources.end(),
        [](const auto& source) { return source.root && hasRasterCoverage(*source.root); });
    const auto* magic = coverageSchema ? kCoverageMagic : kMagic;
    if (stream.writeRawData(magic, static_cast<int>(sizeof(kMagic) - 1U)) != static_cast<int>(sizeof(kMagic) - 1U))
        return failure(QStringLiteral("Could not write the GraphicsFrame header."));
    stream << kRunningFileVersion.major << kRunningFileVersion.minor << kRunningFileVersion.patch;
    return writeSceneRecords(stream, device, sources, coverageSchema);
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
