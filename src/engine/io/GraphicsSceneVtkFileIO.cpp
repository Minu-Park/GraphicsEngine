#include "GraphicsSceneFileIO.h"
#include "VtkSampleReading.h"
#include "VtkXmlValidator.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"

#include "data/GraphicsResourceAssembly.h"
#include "data/GraphicsPointReader.h"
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
#include <vtkTypeInt64Array.h>
#include <vtkTypeUInt64Array.h>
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
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
using GraphicsVtkSamples::addVtkSamples;
using GraphicsVtkSamples::vtkIntegerSample;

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
constexpr char kVtkRangeField[] = "PlaygroundRangeField";
constexpr char kVtkIntensityField[] = "PlaygroundIntensityField";
constexpr char kVtkConfidenceField[] = "PlaygroundConfidenceField";

/** Names in the file for one measured quantity of a Range. The array holds the samples as they are stored. */
struct VtkFieldNames
{
    std::string samples;
    std::string validity;
    std::string scale;
    std::string offset;
    std::string invalidValue;
    std::string storedBits;
};

struct VtkRangeField
{
    VtkFieldNames names;
    GraphicsChannelRole role;
    GraphicsField RangeFrame::* field;
};

const std::array<VtkRangeField, 3>& vtkRangeFields()
{
    static const std::array<VtkRangeField, 3> fields{{
        {{"Range", "ValidMask", "PlaygroundZScale", "PlaygroundZOffset", "PlaygroundZInvalidValue", "PlaygroundZStoredBits"},
         GraphicsChannelRole::CoordinateC, &RangeFrame::z},
        {{"Intensity", "IntensityValidMask", "PlaygroundIntensityScale", "PlaygroundIntensityOffset",
          "PlaygroundIntensityInvalidValue", "PlaygroundIntensityStoredBits"},
         GraphicsChannelRole::Intensity, &RangeFrame::intensity},
        {{"Confidence", "ConfidenceValidMask", "PlaygroundConfidenceScale", "PlaygroundConfidenceOffset",
          "PlaygroundConfidenceInvalidValue", "PlaygroundConfidenceStoredBits"},
         GraphicsChannelRole::Confidence, &RangeFrame::confidence}}};
    return fields;
}

/** The arrays of a structured file that are not scalar fields. */
std::set<std::string> vtkFixedArrayNames()
{
    std::set<std::string> names{"Z", "RGB"};
    for (const auto& field : vtkRangeFields())
    {
        names.insert(field.names.samples);
        names.insert(field.names.validity);
    }
    return names;
}

/** The start of the names that describe the scalar field at `index` of a Range. */
std::string vtkScalarFieldPrefix(const std::size_t index)
{
    return "PlaygroundScalarField" + std::to_string(index);
}

/** Whether VTK can write a name. It does not escape the characters that mean something in XML. */
bool isVtkArrayCharacter(const char character) noexcept
{
    return static_cast<unsigned char>(character) >= 0x20U && std::strchr("<>&\"'", character) == nullptr;
}

/**
 * Names for a scalar field. Its array has the name of the field if that is possible. addRangePointData() writes the name
 * itself too.
 */
VtkFieldNames vtkScalarFieldNames(const std::size_t index, const std::string& name, std::set<std::string>& used)
{
    std::string array = name;
    std::replace_if(array.begin(), array.end(), [](const char character) { return !isVtkArrayCharacter(character); }, '_');
    while (used.count(array) != 0U || used.count(array + "ValidMask") != 0U) array += '_';
    used.insert({array, array + "ValidMask"});
    const std::string prefix = vtkScalarFieldPrefix(index);
    return {array, array + "ValidMask", prefix + "Scale", prefix + "Offset", prefix + "InvalidValue", prefix + "StoredBits"};
}

void addVtkStringField(vtkFieldData* fieldData, const char* name, const std::string& value)
{
    if (!fieldData)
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

/** Adds a number in the array type that holds it exactly. */
void addVtkNumberField(vtkFieldData* fieldData, const char* name, const GraphicsNumber& number)
{
    if (const auto real = number.as<double>()) return addVtkDoubleField(fieldData, name, *real);
    const auto add = [&](auto array, const auto value) {
        array->SetName(name);
        array->InsertNextValue(value);
        fieldData->AddArray(array);
    };
    if (const auto positive = number.as<vtkTypeUInt64>()) add(vtkSmartPointer<vtkTypeUInt64Array>::New(), *positive);
    else if (const auto negative = number.as<vtkTypeInt64>()) add(vtkSmartPointer<vtkTypeInt64Array>::New(), *negative);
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

/** What a field means: names of the texts in the file. */
struct VtkDescriptorNames
{
    std::string id, displayName, unit, domain, sampleKind, bitsPerSample;
};

/** The names for a field whose other names start with `prefix`. */
VtkDescriptorNames vtkDescriptorNames(const std::string& prefix, const char* const displayName)
{
    return {prefix + "Id", prefix + displayName, prefix + "Unit",
            prefix + "Domain", prefix + "SampleKind", prefix + "BitsPerSample"};
}

/** Names of a fixed field, which has no other name than the displayed one. */
VtkDescriptorNames vtkFixedDescriptorNames(const char* const prefix)
{
    return vtkDescriptorNames(prefix, "Name");
}

VtkDescriptorNames vtkScalarDescriptorNames(const std::size_t index)
{
    return vtkDescriptorNames(vtkScalarFieldPrefix(index), "DisplayName");
}

void addVtkDescriptor(vtkFieldData* fieldData, const VtkDescriptorNames& names, const MeasurementFieldDescriptor& descriptor)
{
    // An empty text is written too. A missing one says nothing.
    const auto add = [&](const std::string& name, const std::string& value) {
        addVtkStringField(fieldData, name.c_str(), value);
    };
    add(names.id, descriptor.id);
    add(names.displayName, descriptor.displayName);
    add(names.unit, descriptor.unitSymbol);
    add(names.domain, std::to_string(static_cast<unsigned>(descriptor.domain)));
    add(names.sampleKind, std::to_string(static_cast<unsigned>(descriptor.sampleKind)));
    add(names.bitsPerSample, std::to_string(static_cast<unsigned>(descriptor.bitsPerSample)));
}

/** Reads each part of a descriptor that the file has. The others stay as they are. */
void readVtkDescriptor(vtkFieldData* fieldData, const VtkDescriptorNames& names, MeasurementFieldDescriptor& descriptor)
{
    const auto text = [&](const std::string& name, std::string& member) {
        if (const auto value = vtkStringField(fieldData, name.c_str())) member = value->toStdString();
    };
    const auto number = [&](const std::string& name, auto& member) {
        bool isNumber = false;
        const unsigned value = vtkStringField(fieldData, name.c_str()).value_or(QString()).toUInt(&isNumber);
        // A later version can write a domain or a kind that this one does not know.
        if (isNumber && value <= std::numeric_limits<std::uint8_t>::max()) member = static_cast<std::decay_t<decltype(member)>>(value);
    };
    text(names.id, descriptor.id);
    text(names.displayName, descriptor.displayName);
    text(names.unit, descriptor.unitSymbol);
    number(names.domain, descriptor.domain);
    number(names.sampleKind, descriptor.sampleKind);
    number(names.bitsPerSample, descriptor.bitsPerSample);
}

/** The smallest VTK integer container that represents every code of the channel. */
unsigned vtkIntegerBits(const unsigned bits) noexcept
{
    return bits <= 8U ? 8U : bits <= 16U ? 16U : bits <= 32U ? 32U : 64U;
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
    // Without them, a reader takes the name of the file.
    if (!frame.sensorType.empty()) addVtkStringField(fieldData, kVtkSensorTypeField, frame.sensorType);
    if (!frame.frameId.empty()) addVtkStringField(fieldData, kVtkFrameIdField, frame.frameId);
    addVtkDescriptor(fieldData, vtkFixedDescriptorNames(kVtkRangeField), frame.rangeField);
    addVtkDescriptor(fieldData, vtkFixedDescriptorNames(kVtkIntensityField), frame.intensityField);
    addVtkDescriptor(fieldData, vtkFixedDescriptorNames(kVtkConfidenceField), frame.confidenceField);
    addVtkDoubleField(fieldData, "PlaygroundXScale", frame.xScale);
    addVtkDoubleField(fieldData, "PlaygroundYScale", frame.yScale);
    addVtkDoubleField(fieldData, "PlaygroundXOffset", frame.xOffset);
    addVtkDoubleField(fieldData, "PlaygroundYOffset", frame.yOffset);
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::AffinePhysical)
    {
        addVtkDoubleField(fieldData, "PlaygroundXRowStep", frame.xRowStep);
        addVtkDoubleField(fieldData, "PlaygroundYColumnStep", frame.yColumnStep);
    }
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

/** A missing integer becomes zero in its array; addValidity() marks it, distinct from a measured zero. */
template <typename Array>
void addIntegerSamplesAs(vtkPointData* pointData, const char* name, const GraphicsChannelReader& samples)
{
    if (samples.isComplete() && !samples.hasWideIntegers()) return addSamplesAs<Array>(pointData, name, samples);
    using Value = typename Array::ValueType;
    auto array = vtkSmartPointer<Array>::New();
    array->SetName(name);
    array->SetNumberOfTuples(static_cast<vtkIdType>(samples.width()) * samples.height());
    vtkIdType index = 0;
    for (int row = 0; row < samples.height(); ++row)
        for (int column = 0; column < samples.width(); ++column)
        {
            const auto stored = samples.exactValue(column, row);
            array->SetValue(index++, stored ? stored->as<Value>().value_or(Value{}) : Value{});
        }
    pointData->AddArray(array);
}

void addSamples(vtkPointData* pointData, const char* name, const GraphicsChannelReader& samples)
{
    if (!samples) return;
    const auto type = samples.channel().type;
    const unsigned bits = samples.channel().bits;
    if (type == GraphicsSampleType::Float)
        return bits <= 32U ? addSamplesAs<vtkFloatArray>(pointData, name, samples)
                           : addSamplesAs<vtkDoubleArray>(pointData, name, samples);
    const unsigned containerBits = vtkIntegerBits(bits);
    if (type == GraphicsSampleType::Signed)
        return containerBits == 8U ? addIntegerSamplesAs<vtkSignedCharArray>(pointData, name, samples)
            : containerBits == 16U ? addIntegerSamplesAs<vtkShortArray>(pointData, name, samples)
            : containerBits == 32U ? addIntegerSamplesAs<vtkIntArray>(pointData, name, samples)
                                   : addIntegerSamplesAs<vtkTypeInt64Array>(pointData, name, samples);
    return containerBits == 8U ? addIntegerSamplesAs<vtkUnsignedCharArray>(pointData, name, samples)
        : containerBits == 16U ? addIntegerSamplesAs<vtkUnsignedShortArray>(pointData, name, samples)
        : containerBits == 32U ? addIntegerSamplesAs<vtkUnsignedIntArray>(pointData, name, samples)
                               : addIntegerSamplesAs<vtkTypeUInt64Array>(pointData, name, samples);
}

/** Adds one byte for each sample if the array of the samples cannot tell which are invalid: zero for an invalid one. */
void addValidity(vtkPointData* pointData, const char* name, const GraphicsChannelReader& samples,
                 const GraphicsChannelReader& validity)
{
    const bool canMiss = samples && samples.channel().type != GraphicsSampleType::Float && !samples.isComplete();
    if (!validity && !canMiss) return;
    auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
    array->SetName(name);
    array->SetNumberOfTuples(static_cast<vtkIdType>(samples.width()) * samples.height());
    vtkIdType index = 0;
    for (int y = 0; y < samples.height(); ++y)
        for (int x = 0; x < samples.width(); ++x)
        {
            const bool valid = !validity || graphics_channel_detail::isMarkedValid(validity, x, y);
            array->SetValue(index++, valid && (!canMiss || samples.exactValue(x, y)) ? 1U : 0U);
        }
    pointData->AddArray(array);
}

/** Adds the colors as bytes, which programs that read VTK files expect. */
void addColors(vtkPointData* pointData, const GraphicsColorReader& colors, const int width, const int height)
{
    if (!colors) return;
    auto array = vtkSmartPointer<vtkUnsignedCharArray>::New();
    array->SetName("RGB");
    array->SetNumberOfComponents(3);
    array->SetNumberOfTuples(static_cast<vtkIdType>(width) * height);
    unsigned char* bytes = array->GetPointer(0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x, bytes += 3)
        {
            const GraphicsColorBytes color = colors.at(x, y);
            bytes[0] = color.red;
            bytes[1] = color.green;
            bytes[2] = color.blue;
        }
    pointData->AddArray(array);
}

/** The common declared type of complete RGB channels, without a display conversion. */
int pointColorType(const GraphicsColorReader& colors)
{
    if (!colors) return VTK_VOID;
    const auto& first = colors.samples(0).channel();
    for (std::size_t part = 0; part < 3; ++part)
    {
        const auto& reader = colors.samples(part);
        if (!reader.isComplete() || reader.channel().type != first.type || reader.channel().bits != first.bits)
            return VTK_VOID;
    }
    if (first.type == GraphicsSampleType::Unsigned)
    {
        if (first.bits == 8U) return VTK_UNSIGNED_CHAR;
        if (first.bits == 16U) return VTK_UNSIGNED_SHORT;
        if (first.bits == 32U) return VTK_UNSIGNED_INT;
    }
    if (first.type == GraphicsSampleType::Float)
    {
        if (first.bits == 32U) return VTK_FLOAT;
        if (first.bits == 64U) return VTK_DOUBLE;
    }
    return VTK_VOID;
}

/** A scalar field for a file format that knows neither calibration nor validity. */
struct ExportField
{
    std::string name;
    GraphicsFieldReader values;
    /** The VTK type that holds all calibrated values exactly, and NaN if a value can be missing. */
    int type = VTK_DOUBLE;
};

/** Whether `double` holds every valid value of a field. Only integers of more than 53 bits can have others. */
bool valuesFitDouble(const GraphicsField& field, const GraphicsFieldReader& reader)
{
    const auto& samples = reader.samples();
    // A calibrated value is a double by definition.
    if (!samples.hasWideIntegers() || field.scale != 1.0 || field.offset != 0.0) return true;
    for (int row = 0; row < reader.height(); ++row)
        for (int column = 0; column < reader.width(); ++column)
            if (reader.physical(column, row) && !samples.exactValue(column, row)->as<double>()) return false;
    return true;
}

int exportType(const GraphicsField& field, const GraphicsFieldReader& reader)
{
    const GraphicsChannel& channel = reader.samples().channel();
    const bool isStored = field.scale == 1.0 && field.offset == 0.0;
    const bool isComplete = !field.invalidValue && !field.validity && reader.samples().isComplete();
    const bool isSigned = channel.type == GraphicsSampleType::Signed;
    if (isStored && isComplete && reader.samples().hasWideIntegers()) return isSigned ? VTK_TYPE_INT64 : VTK_TYPE_UINT64;
    if (channel.type == GraphicsSampleType::Float || !isStored || !isComplete || channel.bits > 32U)
        return graphicsValuesFitFloat(field, reader) ? VTK_FLOAT : VTK_DOUBLE;
    if (channel.bits <= 8U) return isSigned ? VTK_SIGNED_CHAR : VTK_UNSIGNED_CHAR;
    if (channel.bits <= 16U) return isSigned ? VTK_SHORT : VTK_UNSIGNED_SHORT;
    return isSigned ? VTK_INT : VTK_UNSIGNED_INT;
}

/** Adds the calibrated values of the first row of a field. */
template <typename Value>
void addFieldAs(vtkPointData* pointData, const ExportField& field, const std::size_t count)
{
    auto array = vtkSmartPointer<vtkDataArray>::Take(vtkDataArray::CreateDataArray(field.type));
    array->SetName(field.name.c_str());
    array->SetNumberOfTuples(static_cast<vtkIdType>(count));
    auto* const target = static_cast<Value*>(array->GetVoidPointer(0));
    if constexpr (std::is_integral_v<Value> && sizeof(Value) == 8U)
    {
        if (!field.values.samples().readRow(0, 0, target, static_cast<int>(count))) return;
    }
    else
        field.values.visit([&](const auto& values) {
            for (std::size_t point = 0U; point < count; ++point)
                target[point] = static_cast<Value>(values(static_cast<int>(point), 0));
        });
    pointData->AddArray(array);
}

void addField(vtkPointData* pointData, const ExportField& field, const std::size_t count)
{
    if (field.type == VTK_TYPE_INT64) return addFieldAs<vtkTypeInt64>(pointData, field, count);
    if (field.type == VTK_TYPE_UINT64) return addFieldAs<vtkTypeUInt64>(pointData, field, count);
    switch (field.type)
    {
    case VTK_SIGNED_CHAR: return addFieldAs<signed char>(pointData, field, count);
    case VTK_UNSIGNED_CHAR: return addFieldAs<unsigned char>(pointData, field, count);
    case VTK_SHORT: return addFieldAs<short>(pointData, field, count);
    case VTK_UNSIGNED_SHORT: return addFieldAs<unsigned short>(pointData, field, count);
    case VTK_INT: return addFieldAs<int>(pointData, field, count);
    case VTK_UNSIGNED_INT: return addFieldAs<unsigned int>(pointData, field, count);
    case VTK_FLOAT: return addFieldAs<float>(pointData, field, count);
    default: return addFieldAs<double>(pointData, field, count);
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
    const auto addStoredField = [&](const VtkFieldNames& names, const GraphicsField& field) {
        const auto samples = frame.read(field.samples);
        addSamples(pointData, names.samples.c_str(), samples);
        addValidity(pointData, names.validity.c_str(), samples,
                    field.validity ? frame.read(field.validity) : GraphicsChannelReader());
        // The VTK container can be wider than the channel's actual significant bits.
        // This is distinct from a producer's optional measurement descriptor precision.
        if (samples && samples.channel().type != GraphicsSampleType::Float
            && vtkIntegerBits(samples.channel().bits) != samples.channel().bits)
            addVtkStringField(fieldData, names.storedBits.c_str(), std::to_string(samples.channel().bits));
        addVtkDoubleField(fieldData, names.scale.c_str(), field.scale);
        addVtkDoubleField(fieldData, names.offset.c_str(), field.offset);
        if (field.invalidValue) addVtkNumberField(fieldData, names.invalidValue.c_str(), *field.invalidValue);
    };
    for (const auto& [names, role, field] : vtkRangeFields())
        if ((*range).*field) addStoredField(names, (*range).*field);
    auto used = vtkFixedArrayNames();
    for (std::size_t scalar = 0U; scalar < range->scalarFields.size(); ++scalar)
    {
        const ScalarField& field = range->scalarFields[scalar];
        const VtkFieldNames names = vtkScalarFieldNames(scalar, field.name, used);
        addStoredField(names, field.values);
        const std::string prefix = vtkScalarFieldPrefix(scalar);
        addVtkStringField(fieldData, (prefix + "Array").c_str(), names.samples);
        addVtkStringField(fieldData, (prefix + "Name").c_str(), field.name);
        addVtkDescriptor(fieldData, vtkScalarDescriptorNames(scalar), field.descriptor);
    }
    addColors(pointData, GraphicsRangeReader(range).color(), range->width, range->height);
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

/** Points to export, and the triangles between them if there are any. */
struct ExportGeometry
{
    explicit ExportGeometry(const GraphicsPointCloudHandle& cloud) : ExportGeometry(cloud.frame(), *cloud) {}
    explicit ExportGeometry(const GraphicsSurfaceHandle& surface)
        : ExportGeometry(surface.frame(), *surface)
    {
        triangles = GraphicsTriangleReader(surface);
    }
    /** Reads points that belong to `frame`. */
    ExportGeometry(const GraphicsFrame& frame, const GraphicsPointSet& source)
        : points(frame, source), colorDeclared(static_cast<bool>(source.color)), colorType(pointColorType(points.color()))
    {
        requireDouble(frame, source.x);
        requireDouble(frame, source.y);
        requireDouble(frame, source.z);
        fields.reserve(source.scalarFields.size());
        for (const ScalarField& field : source.scalarFields)
        {
            auto values = frame.read(field.values);
            const int type = exportType(field.values, values);
            const bool isExact = valuesFitDouble(field.values, values);
            fitPly = fitPly && isExact;
            fitVtp = fitVtp && (isExact || type == VTK_TYPE_INT64 || type == VTK_TYPE_UINT64);
            fields.push_back({field.name, std::move(values), type});
        }
    }

    /** Notes whether `double`, the largest type that both formats have for a coordinate, holds a field of the frame. */
    void requireDouble(const GraphicsFrame& frame, const GraphicsField& field)
    {
        if (field && !valuesFitDouble(field, frame.read(field))) fitPly = fitVtp = false;
    }

    GraphicsPointReader points;
    bool colorDeclared = false;
    int colorType = VTK_VOID;
    std::vector<ExportField> fields;
    GraphicsTriangleReader triangles;
    /** Whether the file can hold every coordinate and every value of the fields. PLY has no integers of 64 bits. */
    bool fitPly = true;
    bool fitVtp = true;
};

/** Opens points that were made from a Range. Their coordinates are floating-point numbers, and their fields are exact. */
template <typename Points>
ExportGeometry geometryOfRange(const GraphicsRangeHandle& range, const Points& points)
{
    ExportGeometry geometry(points);
    for (const GraphicsField* const field : {&range->x, &range->y, &range->z})
        geometry.requireDouble(range.frame(), *field);
    return geometry;
}

std::optional<ExportGeometry> pointsForExport(const GraphicsFrame& frame)
{
    if (const auto* resource = frame.firstPointCloud())
        return ExportGeometry(GraphicsPointCloudHandle(frame, *resource));
    if (const auto* resource = frame.firstRange())
    {
        auto context = GraphicsFrameContext::local();
        const auto cloud = RangeFrameGeometryBuilder::buildPointCloud(context, {frame, *resource});
        if (cloud)
        {
            noteGraphicsSaveScratchPointCloud(cloud.value().frame());
            return geometryOfRange({frame, *resource}, cloud.value());
        }
    }
    if (const auto* resource = frame.firstSurface()) return ExportGeometry(frame, resource->payload);
    return std::nullopt;
}

std::optional<ExportGeometry> surfaceForExport(
    const GraphicsFrame& frame,
    const std::optional<GraphicsDisplayMode> displayMode)
{
    if (displayMode == GraphicsDisplayMode::PointCloud3D) return std::nullopt;
    if (const auto* resource = frame.firstSurface()) return ExportGeometry(GraphicsSurfaceHandle(frame, *resource));
    if (const auto* resource = frame.firstRange())
    {
        auto context = GraphicsFrameContext::local();
        const auto mesh = RangeFrameGeometryBuilder::buildSurfaceMesh(context, {frame, *resource});
        if (mesh)
        {
            noteGraphicsSaveScratchSurface(mesh.value().frame());
            return geometryOfRange({frame, *resource}, mesh.value());
        }
    }
    return std::nullopt;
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

/** Like vtkDoubleField(), without rounding a 64-bit integer. */
std::optional<GraphicsNumber> vtkNumberField(vtkFieldData* fieldData, const char* name)
{
    vtkAbstractArray* const array = fieldData ? fieldData->GetAbstractArray(name) : nullptr;
    if (array != nullptr && array->GetNumberOfTuples() > 0 && array->GetNumberOfComponents() == 1)
    {
        if (const auto* integers = vtkTypeInt64Array::SafeDownCast(array)) return GraphicsNumber(integers->GetValue(0));
        if (const auto* integers = vtkTypeUInt64Array::SafeDownCast(array)) return GraphicsNumber(integers->GetValue(0));
    }
    const auto real = vtkDoubleField(fieldData, name);
    return real ? std::optional<GraphicsNumber>(*real) : std::nullopt;
}

/** An array with one value for each sample, or null. */
vtkDataArray* vtkScalars(vtkPointData* pointData, const char* name, const vtkIdType count)
{
    vtkDataArray* const array = pointData != nullptr ? pointData->GetArray(name) : nullptr;
    return array != nullptr && array->GetNumberOfTuples() == count && array->GetNumberOfComponents() == 1 ? array : nullptr;
}

/** Adds the colors of the file, which are bytes in a numeric array of any type. */
GraphicsFrameError addVtkColors(GraphicsFrameAssembler& builder,
                                GraphicsResourceSamples& samples,
                                vtkPointData* pointData,
                                const vtkIdType count,
                                GraphicsColorField& color)
{
    if (!pointData)
    {
        return GraphicsFrameError::NoError;
    }
    vtkDataArray* array = pointData->GetArray("RGB");
    if (!array || array->GetNumberOfTuples() != count || array->GetNumberOfComponents() != 3)
    {
        return GraphicsFrameError::NoError;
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
    return GraphicsFrameError::NoError;
}

// VTI can describe a regular in-plane grid without providing per-sample XY.
struct AffineGridXY
{
    double xOrigin, yOrigin, xColumn, yColumn, xRow, yRow;
};

// VTI uses positive spacing and a direction transform. The direction keeps
// the signs of the grid basis, including a reflected or reversed axis.
// The reported basis is never orthogonalized or replaced by diagonal pitches.
struct VtiAffineGrid
{
    double spacingX, spacingY;
    std::array<double, 9> direction;
};

std::optional<VtiAffineGrid> vtiAffineGrid(const RangeFrame& frame) noexcept
{
    constexpr auto mm = GraphicsLengthUnit::Millimeter;
    constexpr double roundoff = 8.0 * std::numeric_limits<double>::epsilon();
    if (frame.xyCoordinateMode == RangeFrameXYCoordinateMode::UniformPhysical)
    {
        if (!frame.hasUniformPhysicalXY()) return std::nullopt;
        const double spacingX = std::fabs(convertGraphicsLength(frame.xScale, frame.lengthUnit, mm));
        const double spacingY = std::fabs(convertGraphicsLength(frame.yScale, frame.lengthUnit, mm));
        if (!std::isfinite(spacingX) || !std::isfinite(spacingY) || spacingX <= 0.0 || spacingY <= 0.0)
            return std::nullopt;
        const double sx = frame.xScale < 0.0 ? -1.0 : 1.0;
        const double sy = frame.yScale < 0.0 ? -1.0 : 1.0;
        return VtiAffineGrid{spacingX, spacingY, {sx, 0.0, 0.0, 0.0, sy, 0.0, 0.0, 0.0, 1.0}};
    }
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
    const double area = cx * ry - cy * rx;
    // The dimensionless tolerance covers binary64 normalization roundoff
    // for orthogonal rotations. It is not a geometric shear tolerance.
    if (!std::isfinite(dot) || !std::isfinite(area) || std::abs(dot) > roundoff || std::abs(area) <= roundoff)
        return std::nullopt;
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

/** Retains the significant bits of a GE-authored widened integer array. Its stored codes must all fit. */
bool restoreVtkStoredBits(GraphicsFrameAssembler& builder, const GraphicsChannelRef& reference, const unsigned bits)
{
    auto& sources = builder.content().sourceComponents;
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& resource) {
        return resource.descriptor.id == reference.componentId;
    });
    if (source == sources.end() || reference.channel >= source->payload.layout.channels.size()) return false;
    auto& channel = source->payload.layout.channels[reference.channel];
    if ((channel.type != GraphicsSampleType::Signed && channel.type != GraphicsSampleType::Unsigned)
        || bits == 0U || bits > channel.bits || vtkIntegerBits(bits) != channel.bits)
        return false;
    if (bits == channel.bits) return true;

    // The ordinary VTK array already has a dense channel of its declared native word width.
    // Check the numeric declaration against those exact codes before using its low bits.
    const auto samples = graphics_frame_detail::readChannel(source->payload, reference.channel);
    if (!samples || !samples.isComplete()) return false;
    const bool isSigned = channel.type == GraphicsSampleType::Signed;
    const std::uint64_t limit = std::uint64_t{1U} << (bits - (isSigned ? 1U : 0U));
    for (int row = 0; row < samples.height(); ++row)
        for (int column = 0; column < samples.width(); ++column)
        {
            const auto value = samples.exactValue(column, row);
            if (!value) return false;
            if (isSigned)
            {
                const auto code = value->as<std::int64_t>();
                const auto signedLimit = static_cast<std::int64_t>(limit);
                if (!code || *code < -signedLimit || *code >= signedLimit) return false;
            }
            else
            {
                const auto code = value->as<std::uint64_t>();
                if (!code || *code >= limit) return false;
            }
        }
    channel.bits = static_cast<std::uint8_t>(bits);
    return true;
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
                           QStringLiteral("The VTK structured data could not restore %1 samples or their stored precision.").arg(QLatin1String(what)),
                           GraphicsSceneFileKind::DepthRaster);
    };
    GraphicsResourceSamples samples(builder, "range", {}, width, height);
    // Takes the samples from `stored` and the rest from the names.
    const auto readField = [&](vtkDataArray& stored, const VtkFieldNames& names, const GraphicsChannelRole role,
                               GraphicsField& field) {
        if (const auto error = addVtkSamples(builder, samples, stored, {{role, &field.samples}});
            error != GraphicsFrameError::NoError)
            return error;
        if (const auto precision = vtkStringField(data->GetFieldData(), names.storedBits.c_str()))
        {
            bool isNumber = false;
            const unsigned bits = precision->toUInt(&isNumber);
            if (!isNumber || !restoreVtkStoredBits(builder, field.samples, bits)) return GraphicsFrameError::InvalidInput;
        }
        if (vtkDataArray* const validity = vtkScalars(pointData, names.validity.c_str(), count))
            if (const auto error = addVtkSamples(builder, samples, *validity, {{GraphicsChannelRole::Validity, &field.validity}});
                error != GraphicsFrameError::NoError)
                return error;
        field.scale = vtkDoubleField(data->GetFieldData(), names.scale.c_str()).value_or(1.0);
        field.offset = vtkDoubleField(data->GetFieldData(), names.offset.c_str()).value_or(0.0);
        field.invalidValue = vtkNumberField(data->GetFieldData(), names.invalidValue.c_str());
        return GraphicsFrameError::NoError;
    };
    for (const auto& [names, role, member] : vtkRangeFields())
    {
        vtkDataArray* stored = vtkScalars(pointData, names.samples.c_str(), count);
        // Another program may only have written calibrated heights.
        if (stored == nullptr && member == &RangeFrame::z) stored = vtkScalars(pointData, "Z", count);
        if (stored == nullptr) continue;
        if (const auto error = readField(*stored, names, role, frame.*member); error != GraphicsFrameError::NoError)
            return storageRefused(error, names.samples.c_str());
    }
    if (!frame.z)
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                           QStringLiteral("The VTK structured data has no Range or Z array."),
                           GraphicsSceneFileKind::DepthRaster);
    }
    if (const auto error = addVtkColors(builder, samples, pointData, count, frame.color); error != GraphicsFrameError::NoError)
        return storageRefused(error, "RGB");

    auto used = vtkFixedArrayNames();
    for (std::size_t scalar = 0U;; ++scalar)
    {
        const std::string prefix = vtkScalarFieldPrefix(scalar);
        const auto text = [&](const char* const what) {
            return vtkStringField(data->GetFieldData(), (prefix + what).c_str()).value_or(QString()).toStdString();
        };
        const std::string array = text("Array");
        if (array.empty()) break;
        vtkDataArray* const stored = vtkScalars(pointData, array.c_str(), count);
        if (stored == nullptr)
            return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::InvalidData,
                               QStringLiteral("The VTK structured data lacks the array of a scalar field."),
                               GraphicsSceneFileKind::DepthRaster);
        const VtkFieldNames names{array, array + "ValidMask", prefix + "Scale", prefix + "Offset", prefix + "InvalidValue", prefix + "StoredBits"};
        ScalarField& field = frame.scalarFields.emplace_back();
        field.name = text("Name");
        readVtkDescriptor(data->GetFieldData(), vtkScalarDescriptorNames(scalar), field.descriptor);
        if (const auto error = readField(*stored, names, GraphicsChannelRole::Unknown, field.values);
            error != GraphicsFrameError::NoError)
            return storageRefused(error, "scalar field");
        used.insert({names.samples, names.validity});
    }
    // Every other array of numbers from another program is a scalar field too.
    for (int index = 0; index < pointData->GetNumberOfArrays(); ++index)
    {
        const char* const name = pointData->GetArrayName(index);
        vtkDataArray* const stored = name != nullptr && used.count(name) == 0U ? vtkScalars(pointData, name, count) : nullptr;
        if (stored == nullptr) continue;
        ScalarField field;
        const std::string utf8Name = QString::fromUtf8(name).toStdString();
        if (utf8Name.empty()) continue;
        field.name = rangeScalarFieldName(frame, utf8Name);
        if (const auto error = addVtkSamples(builder, samples, *stored, {{GraphicsChannelRole::Unknown, &field.values.samples}});
            error != GraphicsFrameError::NoError)
            return storageRefused(error, "scalar field");
        frame.scalarFields.push_back(std::move(field));
    }
    frame.rangeField.unitSymbol = graphicsLengthUnitSymbol(frame.lengthUnit);
    if (frame.lengthUnit != GraphicsLengthUnit::Unspecified) frame.rangeField.domain = MeasurementValueDomain::Calibrated;
    readVtkDescriptor(data->GetFieldData(), vtkFixedDescriptorNames(kVtkRangeField), frame.rangeField);
    readVtkDescriptor(data->GetFieldData(), vtkFixedDescriptorNames(kVtkIntensityField), frame.intensityField);
    readVtkDescriptor(data->GetFieldData(), vtkFixedDescriptorNames(kVtkConfidenceField), frame.confidenceField);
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
                error != GraphicsFrameError::NoError)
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

/** PLY has no integers of 64 bits; writePly() refuses the values that `double` does not hold. */
const char* plyType(const int vtkType) noexcept
{
    switch (vtkType)
    {
    case VTK_SIGNED_CHAR: return "char";
    case VTK_UNSIGNED_CHAR: return "uchar";
    case VTK_SHORT: return "short";
    case VTK_UNSIGNED_SHORT: return "ushort";
    case VTK_INT: return "int";
    case VTK_UNSIGNED_INT: return "uint";
    case VTK_FLOAT: return "float";
    default: return "double";
    }
}

/** Writes a number with as many digits as its type needs to be read back unchanged. */
void writePlyNumber(QTextStream& stream, const double value, const int type)
{
    if (type == VTK_FLOAT || plyType(type) == plyType(VTK_DOUBLE))
    {
        stream.setRealNumberPrecision(type == VTK_FLOAT ? std::numeric_limits<float>::max_digits10
                                                        : std::numeric_limits<double>::max_digits10);
        stream << value;
    }
    else
        stream << static_cast<qint64>(value);
}

bool writePlyHeader(QTextStream& stream, const ExportGeometry& geometry, const int positionType)
{
    const char* const type = plyType(positionType);
    stream << "ply\nformat ascii 1.0\n";
    if (const auto unit = geometry.points.lengthUnit(); unit != GraphicsLengthUnit::Unspecified)
    {
        stream << "comment PlaygroundCoordinateUnit " << graphicsLengthUnitSymbol(unit) << "\n";
    }
    stream << (geometry.triangles ? "obj_info is_mesh 1\n" : "obj_info is_mesh 0\n");
    stream << "element vertex " << geometry.points.count() << "\n"
           << "property " << type << " x\nproperty " << type << " y\nproperty " << type << " z\n";
    if (geometry.points.color())
    {
        const char* const colorType = plyType(geometry.colorType);
        stream << "property " << colorType << " red\nproperty " << colorType
               << " green\nproperty " << colorType << " blue\n";
    }
    for (const auto& field : geometry.fields)
    {
        stream << "property " << plyType(field.type) << ' ' << QString::fromStdString(field.name) << '\n';
    }
    if (geometry.triangles)
    {
        stream << "element face " << geometry.triangles.count() << "\n"
               << "property list uchar uint vertex_indices\n";
    }
    stream << "end_header\n";
    return stream.status() == QTextStream::Status::Ok;
}

/** @brief Atomically writes vertex data and optional triangle cells. */
GraphicsFileSaveResult writePly(const ExportGeometry& geometry, const QString& filePath)
{
    if (!geometry.points) return failure(QStringLiteral("No exportable 3D geometry is available."));
    if (geometry.colorDeclared && geometry.colorType == VTK_VOID)
        return failure(QStringLiteral("Point color type cannot be preserved in PLY. Save as GFD instead."));
    for (const ExportField& field : geometry.fields)
        if (!acceptsPlyScalarName(field.name, QString::fromStdString(field.name)))
            return failure(QStringLiteral("A scalar field name cannot be preserved in PLY. Save as GFD instead."));

    if (!geometry.fitPly)
        return failure(QStringLiteral("PLY cannot hold all 64-bit integers of this data. Save as GFD instead."));

    GraphicsSaveProfiler::StageTimer totalStage("writer.ply.total");
    QSaveFile file(GraphicsFileIO::withDefaultExtension(filePath, QStringLiteral("ply")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        return failure(file.errorString());
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    stream.setRealNumberNotation(QTextStream::SmartNotation);
    const GraphicsPointReader& points = geometry.points;
    const int positionType = points.fitFloat() ? VTK_FLOAT : VTK_DOUBLE;
    {
        GraphicsSaveProfiler::StageTimer stage("writer.ply.encode");
        if (!writePlyHeader(stream, geometry, positionType))
        {
            return failure(QStringLiteral("Could not write the PLY header."));
        }
        for (std::size_t point = 0; point < points.count(); ++point)
        {
            const int column = static_cast<int>(point);
            const GraphicsPointPosition position = points.position(point);
            writePlyNumber(stream, position.x, positionType);
            stream << ' ';
            writePlyNumber(stream, position.y, positionType);
            stream << ' ';
            writePlyNumber(stream, position.z, positionType);
            if (points.color())
            {
                if (geometry.colorType == VTK_UNSIGNED_CHAR)
                {
                    const GraphicsColorBytes color = points.color().at(column, 0);
                    stream << ' ' << static_cast<unsigned int>(color.red)
                           << ' ' << static_cast<unsigned int>(color.green)
                           << ' ' << static_cast<unsigned int>(color.blue);
                }
                else
                {
                    for (std::size_t part = 0; part < 3; ++part)
                    {
                        const auto value = points.color().samples(part).value(column, 0);
                        if (!value) return failure(QStringLiteral("Point color is unavailable. Save as GFD instead."));
                        stream << ' ';
                        writePlyNumber(stream, *value, geometry.colorType);
                    }
                }
            }
            for (const auto& field : geometry.fields)
            {
                stream << ' ';
                writePlyNumber(stream, field.values.physical(column, 0).value_or(
                    std::numeric_limits<double>::quiet_NaN()), field.type);
            }
            stream << '\n';
        }
        for (std::size_t triangle = 0; triangle < geometry.triangles.count(); ++triangle)
        {
            const auto corners = geometry.triangles[triangle];
            stream << "3 " << corners[0] << ' ' << corners[1] << ' ' << corners[2] << '\n';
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
            return writePly(*mesh, filePath);
        }
    }
    // Sparse ranges can contain valid points without any triangles. PLY
    // supports those points even when Surface3D cannot produce a mesh.
    if (const auto points = pointsForExport(frame); points.has_value())
    {
        return writePly(*points, filePath);
    }
    return failure(QStringLiteral("No exportable 3D geometry is available."));
}

GraphicsFileSaveResult saveVtp(const GraphicsFrame& frame,
                   const QString& filePath,
                   const std::optional<GraphicsDisplayMode> displayMode)
{
    // The Save offer accepts ranges with valid points even when no triangles
    // can be formed. Retain those points when the preferred mesh is absent.
    auto exported = surfaceForExport(frame, displayMode);
    if (!exported) exported = pointsForExport(frame);
    if (!exported || !exported->points)
    {
        return failure(QStringLiteral("No exportable 3D geometry is available."));
    }
    const GraphicsPointReader& source = exported->points;
    if (exported->colorDeclared && exported->colorType == VTK_VOID)
        return failure(QStringLiteral("Point color type cannot be preserved in VTP. Save as GFD instead."));

    // VTK replaces an array with the same name, so a measurement would be lost without a word.
    for (const ExportField& field : exported->fields)
        if ((source.color() && field.name == "RGB")
            || !std::all_of(field.name.begin(), field.name.end(), isVtkArrayCharacter))
            return failure(QStringLiteral("A scalar field name cannot be preserved in VTP. Save as GFD instead."));

    if (!exported->fitVtp)
        return failure(QStringLiteral("These 64-bit integers cannot be preserved in VTP. Save as GFD instead."));

    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    auto points = vtkSmartPointer<vtkPoints>::New();
    if (!source.fitFloat()) points->SetDataTypeToDouble();
    const std::size_t pointCount = source.count();
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    source.visitPositions([&](const auto& positions) {
        for (std::size_t point = 0; point < pointCount; ++point)
        {
            const GraphicsPointPosition position = positions(point);
            points->SetPoint(static_cast<vtkIdType>(point), position.x, position.y, position.z);
        }
    });
    polyData->SetPoints(points);
    if (exported->triangles)
    {
        auto polys = vtkSmartPointer<vtkCellArray>::New();
        for (std::size_t triangle = 0; triangle < exported->triangles.count(); ++triangle)
        {
            const auto corners = exported->triangles[triangle];
            const vtkIdType ids[3]{static_cast<vtkIdType>(corners[0]), static_cast<vtkIdType>(corners[1]),
                                   static_cast<vtkIdType>(corners[2])};
            polys->InsertNextCell(3, ids);
        }
        polyData->SetPolys(polys);
    }
    if (exported->colorType == VTK_UNSIGNED_CHAR)
        addColors(polyData->GetPointData(), source.color(), static_cast<int>(pointCount), 1);
    else if (exported->colorDeclared)
    {
        auto array = vtkSmartPointer<vtkDataArray>::Take(vtkDataArray::CreateDataArray(exported->colorType));
        array->SetName("RGB");
        array->SetNumberOfComponents(3);
        array->SetNumberOfTuples(static_cast<vtkIdType>(pointCount));
        for (std::size_t point = 0; point < pointCount; ++point)
            for (std::size_t part = 0; part < 3; ++part)
            {
                const auto value = source.color().samples(part).value(static_cast<int>(point), 0);
                if (!value) return failure(QStringLiteral("Point color is unavailable. Save as GFD instead."));
                array->SetComponent(static_cast<vtkIdType>(point), static_cast<int>(part), *value);
            }
        polyData->GetPointData()->AddArray(array);
    }
    for (const ExportField& field : exported->fields) addField(polyData->GetPointData(), field, pointCount);
    addVtkStringField(polyData->GetFieldData(), kVtkFormatField, exported->triangles ? "SurfaceMesh" : "PointCloud");
    if (source.lengthUnit() != GraphicsLengthUnit::Unspecified)
        addVtkStringField(polyData->GetFieldData(), "PlaygroundCoordinateUnit", graphicsLengthUnitSymbol(source.lengthUnit()));

    auto writer = vtkSmartPointer<vtkXMLPolyDataWriter>::New();
    return writeVtkData(writer.GetPointer(), polyData.GetPointer(), filePath,
                        QStringLiteral("vtp"));
}

bool supportsVtiGrid(const RangeFrame& frame) noexcept
{
    return vtiAffineGrid(frame).has_value();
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
    if (!origin || !affine)
    {
        return failure(QStringLiteral("The RangeFrame grid geometry is invalid."));
    }
    image->SetOrigin(origin.x, origin.y, 0.0);
    image->SetSpacing(affine->spacingX, affine->spacingY, 1.0);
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
    // The height has an array of its own with the stored samples.
    for (const GraphicsField* const field : {&frame.x, &frame.y})
        if (*field && !valuesFitDouble(*field, sourceFrame.read(*field)))
            return failure(QStringLiteral("These 64-bit coordinates cannot be preserved in VTS. Save as GFD instead."));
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
    const auto* direction = image->GetDirectionMatrix();
    // A plane whose column or row direction leaves the XY plane cannot be
    // represented as an axis-aligned Range; never round it into one.
    if (direction && (direction->GetElement(2, 0) != 0.0 || direction->GetElement(2, 1) != 0.0))
    {
        return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::UnsupportedTopology,
                           QStringLiteral("A tilted VTI plane is not an axis-aligned Range. Save or convert it as GFD."),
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
    // Do not change the existing axis-aligned path. For an oriented grid lying
    // in the XY plane, VTK's first point includes extent and direction; its
    // columns give the basis, not the diagonal entries of the spacing alone.
    if (direction && (direction->GetElement(0, 0) != 1.0 || direction->GetElement(1, 1) != 1.0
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
