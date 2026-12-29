#include "GraphicsSceneFileIO.h"
#include "VtkXmlValidator.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"

#include "data/GraphicsRangeAssembly.h"
#include "data/GraphicsRangeReader.h"
#include "engine/range/RangeFrameGeometryBuilder.h"

#include <cstring>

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
#include <vtkIntArray.h>
#include <vtkMatrix3x3.h>
#include <vtkPointData.h>
#include <vtkPointSet.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkShortArray.h>
#include <vtkSignedCharArray.h>
#include <vtkStringArray.h>
#include <vtkStructuredGrid.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedCharArray.h>
#include <vtkUnsignedIntArray.h>
#include <vtkUnsignedShortArray.h>
#include <vtkXMLImageDataReader.h>
#include <vtkXMLImageDataWriter.h>
#include <vtkXMLPolyDataWriter.h>
#include <vtkXMLStructuredGridReader.h>
#include <vtkXMLStructuredGridWriter.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
GraphicsFileSaveResult failure(const QString& error)
{
    GraphicsFileSaveResult result;
    result.error = error;
    return result;
}

constexpr char kVtkFormatField[] = "PlaygroundFormat";
constexpr char kVtkLengthUnitField[] = "PlaygroundLengthUnit";
constexpr char kVtkCoordinateModeField[] = "PlaygroundCoordinateMode";
constexpr char kVtkExplicitCoordinatesField[] = "PlaygroundExplicitCoordinates";
constexpr char kVtkSensorTypeField[] = "PlaygroundSensorType";
constexpr char kVtkFrameIdField[] = "PlaygroundFrameId";
constexpr char kVtkRangeFieldName[] = "PlaygroundRangeFieldName";
constexpr char kVtkRangeFieldUnit[] = "PlaygroundRangeFieldUnit";
constexpr char kVtkIntensityFieldName[] = "PlaygroundIntensityFieldName";
constexpr char kVtkIntensityFieldUnit[] = "PlaygroundIntensityFieldUnit";
constexpr char kVtkConfidenceFieldName[] = "PlaygroundConfidenceFieldName";
constexpr char kVtkConfidenceFieldUnit[] = "PlaygroundConfidenceFieldUnit";

/** Names in the file for one measured quantity of a Range. The array holds the samples as they are stored. */
struct VtkRangeField
{
    const char* samples;
    const char* validity;
    const char* scale;
    const char* offset;
    const char* invalidValue;
    GraphicsChannelRole role;
    GraphicsField RangeFrame::* field;
};

constexpr VtkRangeField kVtkRangeFields[]{
    {"Range", "ValidMask", "PlaygroundZScale", "PlaygroundZOffset", "PlaygroundZInvalidValue",
     GraphicsChannelRole::CoordinateC, &RangeFrame::z},
    {"Intensity", "IntensityValidMask", "PlaygroundIntensityScale", "PlaygroundIntensityOffset",
     "PlaygroundIntensityInvalidValue", GraphicsChannelRole::Intensity, &RangeFrame::intensity},
    {"Confidence", "ConfidenceValidMask", "PlaygroundConfidenceScale", "PlaygroundConfidenceOffset",
     "PlaygroundConfidenceInvalidValue", GraphicsChannelRole::Confidence, &RangeFrame::confidence}};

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
                      frame.x ? "1" : "0");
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
    addVtkDoubleField(fieldData, "PlaygroundXOffset", frame.xOffset);
    addVtkDoubleField(fieldData, "PlaygroundYOffset", frame.yOffset);
    for (const auto& names : kVtkRangeFields)
    {
        const GraphicsField& field = frame.*names.field;
        if (!field) continue;
        addVtkDoubleField(fieldData, names.scale, field.scale);
        addVtkDoubleField(fieldData, names.offset, field.offset);
        if (field.invalidValue) addVtkDoubleField(fieldData, names.invalidValue, *field.invalidValue);
    }
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
    {
        addVtkDoubleField(fieldData, "PlaygroundXRowStep", frame.xRowStep);
        addVtkDoubleField(fieldData, "PlaygroundYColumnStep", frame.yColumnStep);
    }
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

/** Adds the stored values of a channel in the array type that holds them all. */
template <typename Array>
void addSamplesAs(vtkPointData* pointData, const char* name, const GraphicsChannelReader& samples)
{
    auto array = vtkSmartPointer<Array>::New();
    array->SetName(name);
    array->SetNumberOfTuples(static_cast<vtkIdType>(samples.width()) * samples.height());
    for (int row = 0; row < samples.height(); ++row)
        if (!samples.readRow(row, 0, array->GetPointer(static_cast<vtkIdType>(row) * samples.width()), samples.width()))
            return;
    pointData->AddArray(array);
}

void addSamples(vtkPointData* pointData, const char* name, const GraphicsChannelReader& samples)
{
    if (!samples) return;
    const auto type = samples.channel().type;
    const unsigned bits = samples.channel().bits;
    if (type == GraphicsSampleType::Float && bits <= 32U) return addSamplesAs<vtkFloatArray>(pointData, name, samples);
    // Only a floating-point array can say that a sample is missing.
    if (type == GraphicsSampleType::Float || bits > 32U || !samples.isComplete())
        return addSamplesAs<vtkDoubleArray>(pointData, name, samples);
    if (type == GraphicsSampleType::Signed)
        return bits <= 8U ? addSamplesAs<vtkSignedCharArray>(pointData, name, samples)
            : bits <= 16U ? addSamplesAs<vtkShortArray>(pointData, name, samples)
                          : addSamplesAs<vtkIntArray>(pointData, name, samples);
    return bits <= 8U ? addSamplesAs<vtkUnsignedCharArray>(pointData, name, samples)
        : bits <= 16U ? addSamplesAs<vtkUnsignedShortArray>(pointData, name, samples)
                      : addSamplesAs<vtkUnsignedIntArray>(pointData, name, samples);
}

/** Adds one byte for each sample, zero for an invalid one. */
void addValidity(vtkPointData* pointData, const char* name, const GraphicsChannelReader& validity)
{
    if (!validity) return;
    auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
    array->SetName(name);
    array->SetNumberOfTuples(static_cast<vtkIdType>(validity.width()) * validity.height());
    vtkIdType index = 0;
    for (int y = 0; y < validity.height(); ++y)
        for (int x = 0; x < validity.width(); ++x)
        {
            const auto value = validity.value(x, y);
            array->SetValue(index++, value && *value != 0.0 ? 1U : 0U);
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

const char* vtkScalarFieldName(const ScalarField& field)
{
    if (!field.name.empty()) return field.name.c_str();
    return field.descriptor.id.empty() ? "ScalarField" : field.descriptor.id.c_str();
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
        addFloatArray(pointData, vtkScalarFieldName(field), field.values);
    }
}

/**
 * Calls `add` with each calibrated height in millimetres, or NaN if there is none. A height that only the validity
 * excludes stays, because the file has the validity too.
 */
template <typename Add>
void forEachStoredHeight(const GraphicsRangeHandle& range, Add&& add)
{
    GraphicsField heights = range->z;
    heights.validity = {};
    range.frame().read(heights).visit([&](const auto& values) {
        for (int y = 0; y < range->height; ++y)
            for (int x = 0; x < range->width; ++x)
                add(x, y, convertGraphicsLength(values(x, y), range->lengthUnit, GraphicsLengthUnit::Millimeter));
    });
}

void addRangePointData(vtkPointData* pointData,
                       vtkFieldData* fieldData,
                       const GraphicsRangeHandle& range)
{
    const GraphicsFrame& frame = range.frame();
    const auto count = static_cast<vtkIdType>(range->width) * range->height;
    auto worldZ = vtkSmartPointer<vtkDoubleArray>::New();
    worldZ->SetName("Z");
    worldZ->SetNumberOfTuples(count);
    vtkIdType index = 0;
    forEachStoredHeight(range, [&](int, int, const double height) { worldZ->SetValue(index++, height); });
    pointData->AddArray(worldZ);
    for (const auto& names : kVtkRangeFields)
    {
        const GraphicsField& field = (*range).*names.field;
        if (field) addSamples(pointData, names.samples, frame.read(field.samples));
        if (field.validity) addValidity(pointData, names.validity, frame.read(field.validity));
    }
    if (range->color)
        // Programs that read VTK files expect bytes.
        GraphicsColorReader(frame, range->color).visit([&](const auto& colors) {
            auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
            array->SetName("RGB");
            array->SetNumberOfComponents(3);
            array->SetNumberOfTuples(count);
            unsigned char* bytes = array->GetPointer(0);
            for (int y = 0; y < range->height; ++y)
                for (int x = 0; x < range->width; ++x, bytes += 3)
                {
                    const GraphicsColorBytes color = colors(x, y);
                    bytes[0] = color.red;
                    bytes[1] = color.green;
                    bytes[2] = color.blue;
                }
            pointData->AddArray(array);
        });
    addRangeMetadata(fieldData, *range);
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

/** Geometry to export; retain the source of derived coordinates or primary mesh measurements. */
template <typename Geometry>
struct ExportGeometry
{
    Geometry data;
    GraphicsRangeHandle range;
    // Set when exporting a supplied mesh as points, whose primary scalar is
    // separate from its named fields. No sample storage is copied here.
    const SurfaceMeshData* surfaceAsPoints = nullptr;
};

/**
 * The export coordinates, one point after the other. Range-derived geometry has
 * a point per renderable sample in row order; it is read from the range again,
 * because its own coordinates are absolute Float32 millimetres, which cannot
 * hold a nanometre pitch away from the origin.
 */
class ExportPositions
{
public:
    ExportPositions(const GraphicsSpan<float>& xyz, const GraphicsRangeHandle& range) : m_xyz(xyz)
    {
        if (range) m_range.emplace(range);
    }

    [[nodiscard]] std::size_t count() const { return m_xyz.size() / 3U; }
    [[nodiscard]] bool isDouble() const { return m_range.has_value(); }
    [[nodiscard]] std::array<double, 3> next()
    {
        if (!m_range)
        {
            const std::size_t base = 3U * m_next++;
            return {m_xyz[base], m_xyz[base + 1U], m_xyz[base + 2U]};
        }
        for (;;)
        {
            const auto position = m_range->position(m_column, m_row);
            if (++m_column == m_range->width()) m_column = 0, ++m_row;
            if (position) return position.xyz();
        }
    }

private:
    const GraphicsSpan<float>& m_xyz;
    std::optional<GraphicsRangeReader> m_range;
    std::size_t m_next = 0U;
    int m_column = 0;
    int m_row = 0;
};

std::optional<ExportGeometry<PointCloudData>> pointCloudForExport(
    const GraphicsFrame& frame,
    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (displayMode == GraphicsDisplayMode::Surface3D)
    {
        return std::nullopt;
    }
    if (const auto* resource = frame.firstPointCloud(); resource != nullptr)
    {
        return ExportGeometry<PointCloudData>{resource->payload};
    }
    if (const auto* resource = frame.firstRange(); resource != nullptr)
    {
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        auto cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, {frame, *resource});
        if (cloud && cloud.value().isValid())
        {
            noteGraphicsSaveScratchPointCloud(cloud.value());
            return ExportGeometry<PointCloudData>{std::move(cloud).value(), {frame, *resource}};
        }
    }
    if (const auto* resource = frame.firstSurface(); resource != nullptr)
    {
        PointCloudData cloud;
        cloud.coordinateUnit = resource->payload.coordinateUnit;
        cloud.xyz = resource->payload.xyz;
        cloud.rgb = resource->payload.rgb;
        cloud.scalarFields = resource->payload.scalarFields;
        if (cloud.isValid())
        {
            return ExportGeometry<PointCloudData>{std::move(cloud), {}, &resource->payload};
        }
    }
    return std::nullopt;
}

std::optional<ExportGeometry<SurfaceMeshData>> surfaceForExport(
    const GraphicsFrame& frame,
    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        return std::nullopt;
    }
    if (const auto* resource = frame.firstSurface(); resource != nullptr)
    {
        return ExportGeometry<SurfaceMeshData>{resource->payload};
    }
    if (const auto* resource = frame.firstRange(); resource != nullptr)
    {
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(builder, {frame, *resource});
        if (mesh)
        {
            noteGraphicsSaveScratchSurface(mesh.value());
            return ExportGeometry<SurfaceMeshData>{std::move(mesh).value(), {frame, *resource}};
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
    if (!field || field->GetNumberOfTuples() <= 0 || field->GetNumberOfValues() <= 0)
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
    if (!field || field->GetNumberOfTuples() <= 0 || field->GetNumberOfComponents() != 1)
    {
        return std::nullopt;
    }
    return field->GetComponent(0, 0);
}

/** @brief Converts a stored sample to an integer channel; a NaN has no integer value and becomes zero. */
template <typename Value>
Value vtkIntegerSample(const double value) noexcept
{
    static_assert(std::is_integral_v<Value> && sizeof(Value) <= 4U, "Every value must be exact as double.");
    if (std::isnan(value)) return Value{};
    return static_cast<Value>(std::clamp(value, static_cast<double>(std::numeric_limits<Value>::lowest()),
                                         static_cast<double>(std::numeric_limits<Value>::max())));
}

/**
 * Adds the first values of each tuple in the type of the array, one for each of `channels`. An integer type that has no
 * samples of its own is read as double.
 */
GraphicsFrameError addVtkSamples(GraphicsFrameAssembler& builder, GraphicsRangeSamples& samples, vtkDataArray& array,
                                 const std::initializer_list<GraphicsRangeSamples::Channel> channels)
{
    const auto addAs = [&](auto zero) {
        using Value = decltype(zero);
        const auto tuples = static_cast<std::size_t>(array.GetNumberOfTuples());
        const auto components = static_cast<std::size_t>(array.GetNumberOfComponents());
        if (tuples > (std::numeric_limits<std::size_t>::max)() / channels.size()) return GraphicsFrameError::Capacity;
        auto region = builder.reserve<Value>(tuples * channels.size());
        if (!region) return region.error();
        Value* target = region.value().data();
        const auto* const stored = array.HasStandardMemoryLayout() && array.GetDataTypeSize() == int(sizeof(Value))
            ? static_cast<const Value*>(array.GetVoidPointer(0)) : nullptr;
        for (std::size_t tuple = 0U; tuple < tuples; ++tuple)
            for (std::size_t channel = 0U; channel < channels.size(); ++channel)
                *target++ = stored != nullptr
                    ? stored[tuple * components + channel]
                    : static_cast<Value>(array.GetComponent(static_cast<vtkIdType>(tuple), static_cast<int>(channel)));
        samples.add(builder.seal(std::move(region).value()), channels);
        return GraphicsFrameError::None;
    };
    switch (array.GetDataType())
    {
    case VTK_CHAR: return std::is_signed_v<char> ? addAs(std::int8_t{}) : addAs(std::uint8_t{});
    case VTK_SIGNED_CHAR: return addAs(std::int8_t{});
    case VTK_UNSIGNED_CHAR: return addAs(std::uint8_t{});
    case VTK_SHORT: return addAs(std::int16_t{});
    case VTK_UNSIGNED_SHORT: return addAs(std::uint16_t{});
    case VTK_INT: return addAs(std::int32_t{});
    case VTK_UNSIGNED_INT: return addAs(std::uint32_t{});
    case VTK_FLOAT: return addAs(float{});
    default: break;
    }
    // An array of 64-bit integers has the size of a double, but its bits are no doubles.
    if (array.GetDataType() == VTK_DOUBLE) return addAs(double{});
    auto numbers = vtkSmartPointer<vtkDoubleArray>::New();
    numbers->DeepCopy(&array);
    return addVtkSamples(builder, samples, *numbers, channels);
}

/** An array with one value for each sample, or null. */
vtkDataArray* vtkScalars(vtkPointData* pointData, const char* name, const vtkIdType count)
{
    vtkDataArray* const array = pointData != nullptr ? pointData->GetArray(name) : nullptr;
    return array != nullptr && array->GetNumberOfTuples() == count && array->GetNumberOfComponents() == 1 ? array : nullptr;
}

/** Adds the colors of the file, which are bytes in a numeric array of any type. */
GraphicsFrameError addVtkColors(GraphicsFrameAssembler& builder,
                                GraphicsRangeSamples& samples,
                                vtkPointData* pointData,
                                const vtkIdType count,
                                GraphicsColorField& color)
{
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
            destination[base + static_cast<std::size_t>(component)] =
                vtkIntegerSample<std::uint8_t>(array->GetComponent(index, component));
        }
    }
    samples.add(builder.seal(std::move(region).value()),
                {{GraphicsChannelRole::Red, &color.red}, {GraphicsChannelRole::Green, &color.green},
                 {GraphicsChannelRole::Blue, &color.blue}});
    return GraphicsFrameError::None;
}

// VTI can describe a regular in-plane grid without providing per-sample XY.
struct AffineGridXY
{
    double xOrigin, yOrigin, xColumn, yColumn, xRow, yRow;
};

// VTI uses positive spacing and a direction transform. Keep this first
// affine export slice to ordinary positively oriented orthogonal XY grids.
// The reported basis is never orthogonalized or replaced by diagonal pitches.
struct VtiAffineGrid
{
    double spacingX, spacingY;
    std::array<double, 9> direction;
};

std::optional<VtiAffineGrid> vtiAffineGrid(const RangeFrame& frame) noexcept
{
    if (!frame.hasAffinePhysicalXY()) return std::nullopt;
    const double columnLength = std::hypot(frame.xScale, frame.yColumnStep);
    const double rowLength = std::hypot(frame.xRowStep, frame.yScale);
    if (!std::isfinite(columnLength) || !std::isfinite(rowLength)
        || columnLength <= 0.0 || rowLength <= 0.0)
        return std::nullopt;
    const double cx = frame.xScale / columnLength;
    const double cy = frame.yColumnStep / columnLength;
    const double rx = frame.xRowStep / rowLength;
    const double ry = frame.yScale / rowLength;
    const double dot = cx * rx + cy * ry;
    // The dimensionless tolerance covers binary64 normalization roundoff
    // for orthogonal rotations. It is not a geometric shear tolerance.
    constexpr double roundoff = 8.0 * std::numeric_limits<double>::epsilon();
    if (!std::isfinite(dot) || std::abs(dot) > roundoff || cx * ry - cy * rx <= 0.0)
        return std::nullopt;
    constexpr auto mm = GraphicsLengthUnit::Millimeter;
    const double spacingX = convertGraphicsLength(columnLength, frame.lengthUnit, mm);
    const double spacingY = convertGraphicsLength(rowLength, frame.lengthUnit, mm);
    const double xOrigin = convertGraphicsLength(frame.xOffset, frame.lengthUnit, mm);
    const double yOrigin = convertGraphicsLength(frame.yOffset, frame.lengthUnit, mm);
    if (!std::isfinite(xOrigin) || !std::isfinite(yOrigin)
        || !std::isfinite(spacingX) || !std::isfinite(spacingY)
        || spacingX <= 0.0 || spacingY <= 0.0)
        return std::nullopt;
    return VtiAffineGrid{spacingX, spacingY, {cx, rx, 0.0, cy, ry, 0.0, 0.0, 0.0, 1.0}};
}

GraphicsFrameFileLoadResult loadStructuredRange(vtkDataSet* data,
                                                const int width,
                                                const int height,
                                                const double fallbackXScale,
                                                const double fallbackYScale,
                                                const double fallbackXOffset,
                                                const double fallbackYOffset,
                                                const std::optional<AffineGridXY>& affineFallback,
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
    GraphicsFrameAssembler builder(context);

    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    bool validLengthUnit = false;
    const int lengthUnit = vtkStringField(data->GetFieldData(), kVtkLengthUnitField)
        .value_or(QString()).toInt(&validLengthUnit);
    frame.lengthUnit = validLengthUnit && lengthUnit >= static_cast<int>(GraphicsLengthUnit::Millimeter)
        && lengthUnit <= static_cast<int>(GraphicsLengthUnit::Nanometer)
        ? static_cast<GraphicsLengthUnit>(lengthUnit) : GraphicsLengthUnit::Unspecified;
    // The grid of a file from another program always has physical coordinates.
    bool validCoordinateMode = false;
    const int coordinateMode = vtkStringField(data->GetFieldData(), kVtkCoordinateModeField)
        .value_or(QString()).toInt(&validCoordinateMode);
    const auto xScale = vtkDoubleField(data->GetFieldData(), "PlaygroundXScale");
    const auto yScale = vtkDoubleField(data->GetFieldData(), "PlaygroundYScale");
    const auto xOffset = vtkDoubleField(data->GetFieldData(), "PlaygroundXOffset");
    const auto yOffset = vtkDoubleField(data->GetFieldData(), "PlaygroundYOffset");
    // Preserve explicitly supplied GE XY calibration. The direction-derived
    // fallback belongs only to an ordinary VTI that does not supply it.
    const bool useAffineFallback = affineFallback
        && !validCoordinateMode && !xScale && !yScale && !xOffset && !yOffset;
    frame.xyCoordinateMode = validCoordinateMode
        && coordinateMode >= static_cast<int>(RangeFrameXYCoordinateMode::PixelGrid)
        && coordinateMode <= static_cast<int>(RangeFrameXYCoordinateMode::AffinePhysical)
        ? static_cast<RangeFrameXYCoordinateMode>(coordinateMode)
        : (useAffineFallback ? RangeFrameXYCoordinateMode::AffinePhysical
                             : RangeFrameXYCoordinateMode::UniformPhysical);
    frame.xScale = xScale.value_or(useAffineFallback ? affineFallback->xColumn : fallbackXScale);
    frame.yScale = yScale.value_or(useAffineFallback ? affineFallback->yRow : fallbackYScale);
    frame.xOffset = xOffset.value_or(useAffineFallback ? affineFallback->xOrigin : fallbackXOffset);
    frame.yOffset = yOffset.value_or(useAffineFallback ? affineFallback->yOrigin : fallbackYOffset);
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
    {
        frame.xRowStep = vtkDoubleField(data->GetFieldData(), "PlaygroundXRowStep")
            .value_or(useAffineFallback ? affineFallback->xRow : 0.0);
        frame.yColumnStep = vtkDoubleField(data->GetFieldData(), "PlaygroundYColumnStep")
            .value_or(useAffineFallback ? affineFallback->yColumn : 0.0);
    }

    const auto storageRefused = [](const GraphicsFrameError error, const char* const what) {
        return GraphicsFrameFileLoadResult::frameFailure(error,
                           QStringLiteral("The VTK structured data could not allocate %1 storage.").arg(QLatin1String(what)),
                           GraphicsSceneFileKind::DepthRaster);
    };
    GraphicsRangeSamples samples(builder, "range", {}, width, height);
    for (const auto& names : kVtkRangeFields)
    {
        GraphicsField& field = frame.*names.field;
        vtkDataArray* stored = vtkScalars(pointData, names.samples, count);
        // Another program may only have written calibrated heights.
        if (stored == nullptr && names.field == &RangeFrame::z) stored = vtkScalars(pointData, "Z", count);
        if (stored == nullptr) continue;
        if (const auto error = addVtkSamples(builder, samples, *stored, {{names.role, &field.samples}});
            error != GraphicsFrameError::None)
            return storageRefused(error, names.samples);
        if (vtkDataArray* const validity = vtkScalars(pointData, names.validity, count))
            if (const auto error = addVtkSamples(builder, samples, *validity, {{GraphicsChannelRole::Validity, &field.validity}});
                error != GraphicsFrameError::None)
                return storageRefused(error, names.validity);
        field.scale = vtkDoubleField(data->GetFieldData(), names.scale).value_or(1.0);
        field.offset = vtkDoubleField(data->GetFieldData(), names.offset).value_or(0.0);
        field.invalidValue = vtkDoubleField(data->GetFieldData(), names.invalidValue);
    }
    if (!frame.z)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data has no Range or Z array."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    if (const auto error = addVtkColors(builder, samples, pointData, count, frame.color); error != GraphicsFrameError::None)
        return storageRefused(error, "RGB");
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
            vtkPoints* const points = static_cast<vtkPointSet*>(data)->GetPoints();
            if (const auto error = addVtkSamples(builder, samples, *points->GetData(),
                                                 {{GraphicsChannelRole::CoordinateA, &frame.x.samples},
                                                  {GraphicsChannelRole::CoordinateB, &frame.y.samples}});
                error != GraphicsFrameError::None)
                return storageRefused(error, "XY coordinate");
            // The coordinates of a file are millimetres.
            frame.x.scale = frame.y.scale =
                convertGraphicsLength(1.0, GraphicsLengthUnit::Millimeter, frame.lengthUnit);
            frame.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        }
    }
    if (!frame.isValid())
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data does not contain a valid RangeFrame."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    builder.addRange("range", std::move(frame), "Range");
    GraphicsFileIO::setFileMetadata(builder, filePath);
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

struct PlyScalarColumn
{
    QString name;
    GraphicsSpan<float> values;
};

// PLY names are single property tokens. Names used for built-in vertex
// attributes are interpreted by the reader, not as measurement fields.
bool acceptsPlyScalarName(const std::string& originalName, const QString& name)
{
    static constexpr std::string_view attributes[] = {
        "x", "y", "z", "red", "green", "blue", "diffuse_red", "diffuse_green", "diffuse_blue",
        "alpha", "nx", "ny", "nz", "u", "v", "texture_u", "texture_v", "s", "t"};
    return !name.isEmpty() && name.toStdString() == originalName
        && std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.isSpace() || c.isNull(); })
        && std::find(std::begin(attributes), std::end(attributes), originalName) == std::end(attributes);
}

bool writePlyHeader(QTextStream& stream, const std::size_t pointCount,
                    const bool isDouble, const bool hasRgb, const std::size_t triangleCount,
                    const GraphicsLengthUnit unit, const std::vector<PlyScalarColumn>& columns)
{
    const char* type = isDouble ? "double" : "float";
    stream << "ply\nformat ascii 1.0\n";
    if (unit != GraphicsLengthUnit::Unspecified)
    {
        stream << "comment PlaygroundCoordinateUnit " << graphicsLengthUnitSymbol(unit) << "\n";
    }
    stream << (triangleCount == 0U ? "obj_info is_mesh 0\n" : "obj_info is_mesh 1\n");
    stream << "element vertex " << pointCount << "\n"
           << "property " << type << " x\nproperty " << type << " y\nproperty " << type << " z\n";
    if (hasRgb)
    {
        stream << "property uchar red\nproperty uchar green\nproperty uchar blue\n";
    }
    for (const auto& column : columns)
    {
        stream << "property float " << column.name << '\n';
    }
    if (triangleCount > 0U)
    {
        stream << "element face " << triangleCount << "\n"
               << "property list uchar uint vertex_indices\n";
    }
    stream << "end_header\n";
    return stream.status() == QTextStream::Status::Ok;
}

/** @brief Atomically writes validated vertex data and optional triangle cells. */
GraphicsFileSaveResult writePly(ExportPositions positions,
                               const GraphicsSpan<std::uint8_t>& rgb,
                               const GraphicsSpan<std::uint32_t>& triangles,
                               const GraphicsLengthUnit unit,
                               const GraphicsSpan<float>& heights,
                               const std::vector<ScalarField>& fields,
                               const QString& filePath)
{
    std::vector<PlyScalarColumn> columns;
    columns.reserve(fields.size() + (heights.empty() ? 0U : 1U));
    if (!heights.empty())
    {
        columns.push_back({QStringLiteral("Height"), heights});
    }
    for (const auto& field : fields)
    {
        const QString name = QString::fromStdString(field.name);
        // The PLY mesh reader restores Height to the primary surface scalar array.
        if (!acceptsPlyScalarName(field.name, name)
            || (!triangles.empty() && name == QStringLiteral("Height"))
            || std::any_of(columns.begin(), columns.end(),
                           [&name](const auto& column) { return column.name == name; }))
        {
            return failure(QStringLiteral("A scalar field name cannot be preserved in PLY. Save as GFD instead."));
        }
        columns.push_back({name, field.values});
    }

    GraphicsSaveProfiler::StageTimer totalStage("writer.ply.total");
    QSaveFile file(GraphicsFileIO::withDefaultExtension(filePath, QStringLiteral("ply")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return failure(file.errorString());
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    // Enough significant digits to read back the same Float32 or double value.
    const int digits = positions.isDouble() ? std::numeric_limits<double>::max_digits10
                                            : std::numeric_limits<float>::max_digits10;
    stream.setRealNumberNotation(QTextStream::SmartNotation);
    stream.setRealNumberPrecision(digits);
    const std::size_t pointCount = positions.count();
    const std::size_t triangleCount = triangles.size() / 3U;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.ply.encode");
        if (!writePlyHeader(stream, pointCount, positions.isDouble(), !rgb.empty(), triangleCount, unit, columns))
        {
            return failure(QStringLiteral("Could not write the PLY header."));
        }
        for (std::size_t point = 0; point < pointCount; ++point)
        {
            const std::size_t base = point * 3U;
            const auto position = positions.next();
            stream << position[0] << ' ' << position[1] << ' ' << position[2];
            if (!rgb.empty())
            {
                stream << ' ' << static_cast<unsigned int>(rgb[base])
                       << ' ' << static_cast<unsigned int>(rgb[base + 1U])
                       << ' ' << static_cast<unsigned int>(rgb[base + 2U]);
            }
            for (const auto& column : columns)
            {
                stream << ' ' << column.values[point];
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
GraphicsFileSaveResult savePointCloudPly(const ExportGeometry<PointCloudData>& cloud, const QString& filePath)
{
    if (!cloud.data.isValid())
    {
        return failure(QStringLiteral("No valid point cloud is available."));
    }
    const GraphicsSpan<float> heights = cloud.surfaceAsPoints ? cloud.surfaceAsPoints->scalars
                                                              : GraphicsSpan<float>{};
    return writePly({cloud.data.xyz, cloud.range}, cloud.data.rgb, {}, cloud.data.coordinateUnit,
                    heights, cloud.data.scalarFields, filePath);
}

/** @brief Validates mesh data before the shared PLY serializer. */
GraphicsFileSaveResult saveSurfacePly(const ExportGeometry<SurfaceMeshData>& mesh, const QString& filePath)
{
    if (!mesh.data.isValid())
    {
        return failure(QStringLiteral("No valid surface mesh is available."));
    }
    return writePly({mesh.data.xyz, mesh.range}, mesh.data.rgb, mesh.data.triangles,
                    mesh.data.coordinateUnit, mesh.data.scalars, mesh.data.scalarFields, filePath);
}
/** Reads one aligned frame record from the current stream position. */
} // namespace

namespace GraphicsSceneFileIO
{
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
    const auto exportedMesh = surfaceForExport(frame, displayMode);
    // The Save offer accepts ranges with valid points even when no triangles
    // can be formed. Retain those points when the preferred mesh is absent.
    const auto exportedCloud = exportedMesh.has_value() ? std::optional<ExportGeometry<PointCloudData>>{}
        : pointCloudForExport(frame, GraphicsDisplayMode::PointCloud3D);
    if (!exportedMesh.has_value() && !exportedCloud.has_value())
    {
        return failure(QStringLiteral("No exportable 3D geometry is available."));
    }

    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    auto points = vtkSmartPointer<vtkPoints>::New();
    const SurfaceMeshData* mesh = exportedMesh ? &exportedMesh->data : nullptr;
    const PointCloudData* cloud = exportedCloud ? &exportedCloud->data : nullptr;
    const SurfaceMeshData* sourceSurface = mesh ? mesh : exportedCloud->surfaceAsPoints;
    // VTK replaces a same-named point array. Check the actual serialized
    // names before writing either surface representation so neither
    // independent measurement can be silently replaced.
    if (sourceSurface && !sourceSurface->scalars.empty()
        && std::any_of(sourceSurface->scalarFields.begin(), sourceSurface->scalarFields.end(),
                       [](const ScalarField& field) {
                           return !field.values.empty()
                               && std::string_view(vtkScalarFieldName(field)) == "Height";
                       }))
    {
        return failure(QStringLiteral("A scalar field name cannot be preserved in VTP. Save as GFD instead."));
    }
    ExportPositions positions(mesh ? mesh->xyz : cloud->xyz, mesh ? exportedMesh->range : exportedCloud->range);
    if (positions.isDouble()) points->SetDataTypeToDouble();
    const std::size_t pointCount = positions.count();
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    for (std::size_t point = 0; point < pointCount; ++point)
    {
        points->SetPoint(static_cast<vtkIdType>(point), positions.next().data());
    }
    polyData->SetPoints(points);

    if (mesh)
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
        auto* pointData = polyData->GetPointData();
        addRgbArray(pointData, cloud->rgb);
        addScalarFields(pointData, cloud->scalarFields);
        if (sourceSurface)
        {
            addFloatArray(pointData, "Height", sourceSurface->scalars);
        }
        addVtkStringField(polyData->GetFieldData(), kVtkFormatField, "PointCloud");
    }
    const auto unit = mesh ? mesh->coordinateUnit : cloud->coordinateUnit;
    addVtkStringField(polyData->GetFieldData(), "PlaygroundCoordinateUnit", graphicsLengthUnitSymbol(unit));

    auto writer = vtkSmartPointer<vtkXMLPolyDataWriter>::New();
    return writeVtkData(writer.GetPointer(), polyData.GetPointer(), filePath,
                        QStringLiteral("vtp"));
}

bool supportsVtiGrid(const RangeFrame& frame) noexcept
{
    return frame.hasUniformPhysicalXY() || vtiAffineGrid(frame).has_value();
}

GraphicsFileSaveResult saveVti(const GraphicsFrame& sourceFrame, const QString& filePath)
{
    const auto* resource = sourceFrame.firstRange();
    if (resource == nullptr
        || !resource->payload.canDerivePointCloud()
        || !supportsVtiGrid(resource->payload))
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTI export."));
    }
    const GraphicsRangeHandle range(sourceFrame, *resource);
    const RangeFrame& frame = *range;

    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(frame.width, frame.height, 1);
    const auto origin = GraphicsRangeReader(range).physicalXY(0, 0, GraphicsLengthUnit::Millimeter);
    const auto affine = vtiAffineGrid(frame);
    const double spacingX = affine ? affine->spacingX : convertGraphicsLength(
        frame.xScale, frame.lengthUnit, GraphicsLengthUnit::Millimeter);
    const double spacingY = affine ? affine->spacingY : convertGraphicsLength(
        frame.yScale, frame.lengthUnit, GraphicsLengthUnit::Millimeter);
    if (!origin || !std::isfinite(spacingX) || !std::isfinite(spacingY)
        || spacingX <= 0.0 || spacingY <= 0.0)
    {
        return failure(QStringLiteral("The RangeFrame grid geometry is invalid."));
    }
    image->SetOrigin(origin.x, origin.y, 0.0);
    image->SetSpacing(spacingX, spacingY, 1.0);
    if (affine)
        image->SetDirectionMatrix(affine->direction.data());
    addRangePointData(image->GetPointData(), image->GetFieldData(), range);

    auto writer = vtkSmartPointer<vtkXMLImageDataWriter>::New();
    return writeVtkData(writer.GetPointer(), image.GetPointer(), filePath,
                        QStringLiteral("vti"));
}

GraphicsFileSaveResult saveVts(const GraphicsFrame& sourceFrame, const QString& filePath)
{
    const auto* resource = sourceFrame.firstRange();
    if (resource == nullptr
        || !resource->payload.canDerivePointCloud())
    {
        return failure(QStringLiteral("A valid RangeFrame is required for VTS export."));
    }
    const GraphicsRangeHandle range(sourceFrame, *resource);
    const RangeFrame& frame = *range;
    const std::size_t count = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    auto grid = vtkSmartPointer<vtkStructuredGrid>::New();
    grid->SetDimensions(frame.width, frame.height, 1);
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToDouble();
    points->SetNumberOfPoints(static_cast<vtkIdType>(count));
    const GraphicsRangeReader reader(range);
    vtkIdType point = 0;
    forEachStoredHeight(range, [&](const int x, const int y, const double height) {
        // A missing height does not invalidate known physical X/Y.
        const auto xy = reader.physicalXY(x, y, GraphicsLengthUnit::Millimeter);
        points->SetPoint(point++, xy.x, xy.y, height);
    });
    grid->SetPoints(points);
    addRangePointData(grid->GetPointData(), grid->GetFieldData(), range);

    auto writer = vtkSmartPointer<vtkXMLStructuredGridWriter>::New();
    return writeVtkData(writer.GetPointer(), grid.GetPointer(), filePath,
                        QStringLiteral("vts"));
}

GraphicsFrameFileLoadResult loadVti(const QString& filePath, GraphicsFrameContext& context)
{
    auto reader = vtkSmartPointer<vtkXMLImageDataReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    try
    {
        const GraphicsVtkXmlValidation::Result validation =
            GraphicsVtkXmlValidation::validate(filePath, QStringLiteral("ImageData"));
        if (!validation.ok)
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                               validation.diagnostic, GraphicsSceneFileKind::DepthRaster);
        }
        reader->Update();
    }
    catch (const std::exception&)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTI file reader failed."),
                           GraphicsSceneFileKind::DepthRaster);
    }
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
    // VTK's origin is world position at index (0,0,0), not necessarily the
    // first sample of the extent. GE's uniform grid starts at local (0,0).
    // These are fallbacks; explicit GE calibration fields still take precedence.
    const int* extent = image->GetExtent();
    const double firstX = origin[0] + static_cast<double>(extent[0]) * spacing[0];
    const double firstY = origin[1] + static_cast<double>(extent[2]) * spacing[1];
    std::optional<AffineGridXY> affine;
    const auto* direction = image->GetDirectionMatrix();
    // Do not change the existing axis-aligned path. For an oriented grid lying
    // in the XY plane, VTK's first point includes extent and direction; its
    // columns give the basis, not the diagonal entries of the spacing alone.
    if (direction && direction->GetElement(2, 0) == 0.0 && direction->GetElement(2, 1) == 0.0
        && (direction->GetElement(0, 0) != 1.0 || direction->GetElement(1, 1) != 1.0
            || direction->GetElement(0, 1) != 0.0 || direction->GetElement(1, 0) != 0.0))
    {
        double first[3]{};
        image->GetPoint(0, first);
        affine = AffineGridXY{first[0], first[1],
            spacing[0] * direction->GetElement(0, 0), spacing[0] * direction->GetElement(1, 0),
            spacing[1] * direction->GetElement(0, 1), spacing[1] * direction->GetElement(1, 1)};
    }
    return loadStructuredRange(image, dimensions[0], dimensions[1],
                               spacing[0], spacing[1], firstX, firstY, affine, false, filePath, context);
}

GraphicsFrameFileLoadResult loadVts(const QString& filePath, GraphicsFrameContext& context)
{
    auto reader = vtkSmartPointer<vtkXMLStructuredGridReader>::New();
    const QByteArray encodedPath = QFile::encodeName(filePath);
    reader->SetFileName(encodedPath.constData());
    try
    {
        const GraphicsVtkXmlValidation::Result validation =
            GraphicsVtkXmlValidation::validate(filePath, QStringLiteral("StructuredGrid"));
        if (!validation.ok)
        {
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                               validation.diagnostic, GraphicsSceneFileKind::DepthRaster);
        }
        reader->Update();
    }
    catch (const std::exception&)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                           QStringLiteral("The VTS file reader failed."),
                           GraphicsSceneFileKind::DepthRaster);
    }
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
                               1.0, 1.0, 0.0, 0.0, std::nullopt, true, filePath, context);
}

} // namespace GraphicsSceneFileIO
