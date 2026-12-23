#include "GraphicsSceneFileLoaderDetail.h"
#include "GraphicsLoadFormatPlan.h"
#include "VtkPolyDataGeometry.h"
#include "VtkXmlValidator.h"
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>

#include <vtkCellArray.h>
#include <vtkDoubleArray.h>
#include <vtkFieldData.h>
#include <vtkFloatArray.h>
#include <vtkImageData.h>
#include <vtkOBJReader.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkSTLReader.h>
#include <vtkStringArray.h>
#include <vtkType.h>
#include <vtkUnsignedCharArray.h>
#include <vtkXMLPolyDataReader.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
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


enum class PlyType
{
    Invalid, Int8, UInt8, Int16, UInt16, Int32, UInt32, Int64, UInt64, Float32, Float64
};

PlyType parsePlyType(const std::string& name) noexcept
{
    if (name == "char" || name == "int8") return PlyType::Int8;
    if (name == "uchar" || name == "uint8") return PlyType::UInt8;
    if (name == "short" || name == "int16") return PlyType::Int16;
    if (name == "ushort" || name == "uint16") return PlyType::UInt16;
    if (name == "int" || name == "int32") return PlyType::Int32;
    if (name == "uint" || name == "uint32") return PlyType::UInt32;
    if (name == "int64") return PlyType::Int64;
    if (name == "uint64") return PlyType::UInt64;
    if (name == "double" || name == "float64") return PlyType::Float64;
    if (name == "float" || name == "float32") return PlyType::Float32;
    return PlyType::Invalid;
}

std::size_t plyTypeSize(const PlyType type) noexcept
{
    switch (type)
    {
    case PlyType::Int8: case PlyType::UInt8: return 1U;
    case PlyType::Int16: case PlyType::UInt16: return 2U;
    case PlyType::Int32: case PlyType::UInt32: case PlyType::Float32: return 4U;
    case PlyType::Int64: case PlyType::UInt64: case PlyType::Float64: return 8U;
    default: return 0U;
    }
}

bool plyTypeIsInteger(const PlyType type) noexcept
{
    return type != PlyType::Invalid && type != PlyType::Float32 && type != PlyType::Float64;
}

bool plyTypeIsSigned(const PlyType type) noexcept
{
    return type == PlyType::Int8 || type == PlyType::Int16 || type == PlyType::Int32 || type == PlyType::Int64;
}

struct PlyProperty
{
    bool isList = false;
    PlyType scalarType = PlyType::Invalid;
    PlyType countType = PlyType::Invalid;
    PlyType itemType = PlyType::Invalid;
    std::string name;
};

struct PlyElement
{
    std::string name;
    std::uint64_t count = 0;
    std::vector<PlyProperty> properties;
};

class PlyStream
{
public:
    PlyStream(QFile& file, const qint64 bodyStart, const qint64 fileSize)
        : m_file(file), m_fileSize(fileSize), m_position(bodyStart) {}

    [[nodiscard]] qint64 remaining() const noexcept { return m_fileSize - m_position; }

    bool getChar(unsigned char& value)
    {
        if (!ensure()) return false;
        value = m_buffer[m_at++];
        ++m_position;
        return true;
    }

    bool peekChar(unsigned char& value)
    {
        if (!ensure()) return false;
        value = m_buffer[m_at];
        return true;
    }

    bool readBytes(void* const destination, const std::size_t count)
    {
        auto* const target = static_cast<unsigned char*>(destination);
        std::size_t done = 0U;
        while (done < count)
        {
            if (!ensure()) return false;
            const std::size_t take = (std::min)(count - done, m_have - m_at);
            std::memcpy(target + done, m_buffer.data() + m_at, take);
            m_at += take;
            m_position += static_cast<qint64>(take);
            done += take;
        }
        return true;
    }

    bool skipBytes(const std::uint64_t count)
    {
        if (count > static_cast<std::uint64_t>(remaining())) return false;
        std::uint64_t left = count;
        while (left > 0U)
        {
            if (!ensure()) return false;
            const std::size_t take = static_cast<std::size_t>(
                (std::min<std::uint64_t>)(left, static_cast<std::uint64_t>(m_have - m_at)));
            m_at += take;
            m_position += static_cast<qint64>(take);
            left -= take;
        }
        return true;
    }

    bool skipWhitespace()
    {
        while (true)
        {
            unsigned char value = 0;
            if (!peekChar(value)) return false;
            if (!isSpace(value)) return true;
            if (!getChar(value)) return false;
        }
    }

    bool nextToken(std::string& token)
    {
        token.clear();
        unsigned char value = 0;
        if (!skipWhitespace()) return false;
        while (peekChar(value) && !isSpace(value))
        {
            if (!getChar(value)) break;
            token.push_back(static_cast<char>(value));
        }
        return !token.empty();
    }

    static bool isSpace(const unsigned char value) noexcept
    {
        return value == ' ' || value == '\t' || value == '\r' || value == '\n'
            || value == '\f' || value == '\v';
    }

private:
    bool ensure()
    {
        if (m_at < m_have) return true;
        if (m_position >= m_fileSize) return false;
        const qint64 read = m_file.read(reinterpret_cast<char*>(m_buffer.data()),
                                        static_cast<qint64>(m_buffer.size()));
        if (read <= 0) return false;
        m_have = static_cast<std::size_t>(read);
        m_at = 0U;
        return true;
    }

    QFile& m_file;
    qint64 m_fileSize = 0;
    qint64 m_position = 0;
    std::array<unsigned char, 65536> m_buffer{};
    std::size_t m_at = 0U;
    std::size_t m_have = 0U;
};

std::vector<std::string> splitPlyTokens(const QByteArray& line)
{
    std::vector<std::string> tokens;
    std::size_t index = 0U;
    const auto size = static_cast<std::size_t>(line.size());
    while (index < size)
    {
        while (index < size && PlyStream::isSpace(static_cast<unsigned char>(line.at(static_cast<qsizetype>(index)))))
        {
            ++index;
        }
        const std::size_t begin = index;
        while (index < size && !PlyStream::isSpace(static_cast<unsigned char>(line.at(static_cast<qsizetype>(index)))))
        {
            ++index;
        }
        if (index > begin)
        {
            tokens.emplace_back(line.constData() + begin, index - begin);
        }
    }
    return tokens;
}

std::string lowerAscii(std::string value)
{
    for (char& character : value)
    {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    return value;
}

bool parsePlyDoubleToken(const std::string& token, double& value)
{
    if (token.empty()) return false;
    std::string lower = lowerAscii(token);
    const bool negative = !lower.empty() && lower[0] == '-';
    const std::string unsignedPart = (!lower.empty() && (lower[0] == '+' || lower[0] == '-'))
        ? lower.substr(1) : lower;
    if (unsignedPart == "nan")
    {
        value = std::copysign((std::numeric_limits<double>::quiet_NaN)(), negative ? -1.0 : 1.0);
        return true;
    }
    if (unsignedPart == "inf" || unsignedPart == "infinity")
    {
        value = std::copysign((std::numeric_limits<double>::infinity)(), negative ? -1.0 : 1.0);
        return true;
    }
    std::string text = token;
    if (!text.empty() && text[0] == '+') text.erase(text.begin());
    double parsed = 0.0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed, std::chars_format::general);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size()) return false;
    value = parsed;
    return true;
}

bool parsePlySignedToken(const std::string& token, std::int64_t& value)
{
    if (token.empty()) return false;
    std::string text = token;
    if (text[0] == '+') text.erase(text.begin());
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

bool parsePlyUnsignedToken(const std::string& token, std::uint64_t& value)
{
    if (token.empty() || token[0] == '-') return false;
    std::string text = token;
    if (text[0] == '+') text.erase(text.begin());
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

std::uint64_t decodePlyWord(const unsigned char* const bytes, const std::size_t size, const bool bigEndian) noexcept
{
    std::uint64_t value = 0U;
    if (bigEndian)
    {
        for (std::size_t index = 0; index < size; ++index)
        {
            value = (value << 8U) | bytes[index];
        }
    }
    else
    {
        for (std::size_t index = size; index > 0U; --index)
        {
            value = (value << 8U) | bytes[index - 1U];
        }
    }
    return value;
}

bool readPlyInteger(PlyStream& stream, const bool ascii, const PlyType type,
                    const bool bigEndian, bool& negative, std::uint64_t& magnitude)
{
    if (!plyTypeIsInteger(type)) return false;
    if (ascii)
    {
        std::string token;
        if (!stream.nextToken(token)) return false;
        if (plyTypeIsSigned(type))
        {
            std::int64_t signedValue = 0;
            if (!parsePlySignedToken(token, signedValue)) return false;
            negative = signedValue < 0;
            magnitude = negative
                ? static_cast<std::uint64_t>(-(signedValue + 1)) + 1U
                : static_cast<std::uint64_t>(signedValue);
            return true;
        }
        std::uint64_t unsignedValue = 0U;
        if (!parsePlyUnsignedToken(token, unsignedValue)) return false;
        negative = false;
        magnitude = unsignedValue;
        return true;
    }
    const std::size_t size = plyTypeSize(type);
    unsigned char bytes[8]{};
    if (!stream.readBytes(bytes, size)) return false;
    const std::uint64_t raw = decodePlyWord(bytes, size, bigEndian);
    if (plyTypeIsSigned(type))
    {
        if (size == 8U)
        {
            const std::int64_t signedValue = static_cast<std::int64_t>(raw);
            negative = signedValue < 0;
            magnitude = negative
                ? static_cast<std::uint64_t>(-(signedValue + 1)) + 1U
                : static_cast<std::uint64_t>(signedValue);
            return true;
        }
        const unsigned int bits = static_cast<unsigned int>(size * 8U);
        const std::uint64_t signBit = std::uint64_t(1U) << (bits - 1U);
        if ((raw & signBit) != 0U)
        {
            negative = true;
            const std::uint64_t extended = raw | ~((std::uint64_t(1U) << bits) - 1U);
            const std::int64_t signedValue = static_cast<std::int64_t>(extended);
            magnitude = static_cast<std::uint64_t>(-(signedValue + 1)) + 1U;
        }
        else
        {
            negative = false;
            magnitude = raw;
        }
        return true;
    }
    negative = false;
    magnitude = raw;
    return true;
}

bool readPlyScalarDouble(PlyStream& stream, const bool ascii, const PlyType type,
                         const bool bigEndian, double& value)
{
    if (plyTypeIsInteger(type))
    {
        bool negative = false;
        std::uint64_t magnitude = 0U;
        if (!readPlyInteger(stream, ascii, type, bigEndian, negative, magnitude)) return false;
        value = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
        return true;
    }
    if (type == PlyType::Float32)
    {
        if (ascii)
        {
            double parsed = 0.0;
            std::string token;
            if (!stream.nextToken(token) || !parsePlyDoubleToken(token, parsed)) return false;
            value = static_cast<double>(static_cast<float>(parsed));
            return true;
        }
        unsigned char bytes[4]{};
        if (!stream.readBytes(bytes, 4)) return false;
        const std::uint32_t raw = static_cast<std::uint32_t>(decodePlyWord(bytes, 4, bigEndian));
        float parsed = 0.0F;
        std::memcpy(&parsed, &raw, sizeof(parsed));
        value = static_cast<double>(parsed);
        return true;
    }
    if (type == PlyType::Float64)
    {
        if (ascii)
        {
            std::string token;
            if (!stream.nextToken(token) || !parsePlyDoubleToken(token, value)) return false;
            return true;
        }
        unsigned char bytes[8]{};
        if (!stream.readBytes(bytes, 8)) return false;
        const std::uint64_t raw = decodePlyWord(bytes, 8, bigEndian);
        std::memcpy(&value, &raw, sizeof(value));
        return true;
    }
    return false;
}

std::uint8_t plyColorByte(const double value) noexcept
{
    if (!std::isfinite(value)) return 0U;
    return static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0));
}

struct PlyVertexTargets
{
    bool hasRgb = false;
    bool hasAlpha = false;
    bool hasNormals = false;
    bool hasTexcoords = false;
    std::vector<int> roles;
    std::vector<vtkSmartPointer<vtkDoubleArray>> scalarArrays;
    vtkSmartPointer<vtkUnsignedCharArray> colorArray;
    vtkSmartPointer<vtkFloatArray> normalArray;
    vtkSmartPointer<vtkFloatArray> texcoordArray;
};

enum class PlyVertexRole { Ignore, X, Y, Z, Red, Green, Blue, Alpha, Nx, Ny, Nz, U, V, Scalar };

bool readPlyGeometry(const QString& filePath, GraphicsSceneFileError& error,
                     QString& diagnostic, vtkSmartPointer<vtkPolyData>& output)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        error = GraphicsSceneFileError::OpenFailed;
        diagnostic = QStringLiteral("The PLY file could not be opened.");
        return false;
    }
    const qint64 fileSize = file.size();
    bool sawFormat = false;
    bool binary = false;
    bool bigEndian = false;
    bool sawHeaderEnd = false;
    std::vector<PlyElement> elements;
    std::string unitSymbol;
    {
        const QByteArray magicLine = file.readLine();
        const QByteArray magic = magicLine.trimmed();
        if (magic != "ply")
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY header does not start with ply.");
            return false;
        }
    }

    while (!sawHeaderEnd)
    {
        if (file.pos() >= fileSize)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY header is incomplete.");
            return false;
        }
        const QByteArray rawLine = file.readLine();
        if (rawLine.isEmpty())
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY header could not be read.");
            return false;
        }
        QByteArray line = rawLine;
        while (!line.isEmpty() && (line.endsWith('\n') || line.endsWith('\r')))
        {
            line.chop(1);
        }
        line = line.trimmed();
        if (line.isEmpty()) continue;
        const std::vector<std::string> tokens = splitPlyTokens(line);
        if (tokens.empty()) continue;
        const std::string& keyword = tokens[0];
        if (keyword == "comment")
        {
            const int commentAt = line.indexOf("comment");
            if (commentAt >= 0)
            {
                const QByteArray rest = line.mid(commentAt + 7).trimmed();
                const QByteArray lowerRest = rest.toLower();
                for (const QByteArray& prefix : {QByteArray("playgroundcoordinateunit"),
                                                  QByteArray("units"), QByteArray("unit")})
                {
                    if (lowerRest.startsWith(prefix))
                    {
                        const QByteArray value = rest.mid(prefix.size()).trimmed();
                        const std::string symbol = value.toStdString();
                        if (symbol == "mm" || symbol == "um" || symbol == "\xC2\xB5m" || symbol == "nm")
                        {
                            unitSymbol = symbol;
                        }
                        break;
                    }
                }
            }
            continue;
        }
        if (keyword == "obj_info")
        {
            continue;
        }
        if (keyword == "format")
        {
            if (sawFormat || tokens.size() != 3 || tokens[2] != "1.0")
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY format line is invalid.");
                return false;
            }
            if (tokens[1] == "ascii")
            {
                sawFormat = true;
                binary = false;
            }
            else if (tokens[1] == "binary_little_endian")
            {
                sawFormat = true;
                binary = true;
                bigEndian = false;
            }
            else if (tokens[1] == "binary_big_endian")
            {
                sawFormat = true;
                binary = true;
                bigEndian = true;
            }
            else
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY format is unsupported.");
                return false;
            }
            continue;
        }
        if (keyword == "element")
        {
            if (!sawFormat || tokens.size() != 3)
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY element line is invalid.");
                return false;
            }
            const std::string name = tokens[1];
            if (name.empty()
                || std::any_of(elements.begin(), elements.end(), [&](const PlyElement& element) {
                       return element.name == name;
                   }))
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY element is duplicated or unnamed.");
                return false;
            }
            std::int64_t count = 0;
            if (!parsePlySignedToken(tokens[2], count) || count < 0)
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY element count is invalid.");
                return false;
            }
            PlyElement element;
            element.name = name;
            element.count = static_cast<std::uint64_t>(count);
            elements.push_back(std::move(element));
            continue;
        }
        if (keyword == "property")
        {
            if (elements.empty() || (tokens.size() != 3 && tokens.size() != 5))
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY property line is invalid.");
                return false;
            }
            PlyProperty property;
            if (tokens[1] == "list")
            {
                if (tokens.size() != 5)
                {
                    error = GraphicsSceneFileError::DecodeFailed;
                    diagnostic = QStringLiteral("The PLY list property is invalid.");
                    return false;
                }
                property.isList = true;
                property.countType = parsePlyType(tokens[2]);
                property.itemType = parsePlyType(tokens[3]);
                property.name = tokens[4];
                if (!plyTypeIsInteger(property.countType) || property.itemType == PlyType::Invalid
                    || property.name.empty())
                {
                    error = GraphicsSceneFileError::DecodeFailed;
                    diagnostic = QStringLiteral("The PLY list property type is invalid.");
                    return false;
                }
            }
            else
            {
                if (tokens.size() != 3)
                {
                    error = GraphicsSceneFileError::DecodeFailed;
                    diagnostic = QStringLiteral("The PLY property line is invalid.");
                    return false;
                }
                property.scalarType = parsePlyType(tokens[1]);
                property.name = tokens[2];
                if (property.scalarType == PlyType::Invalid || property.name.empty())
                {
                    error = GraphicsSceneFileError::DecodeFailed;
                    diagnostic = QStringLiteral("The PLY property type is invalid.");
                    return false;
                }
            }
            PlyElement& element = elements.back();
            if (std::any_of(element.properties.begin(), element.properties.end(),
                            [&](const PlyProperty& existing) { return existing.name == property.name; }))
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY element has a duplicate property.");
                return false;
            }
            element.properties.push_back(std::move(property));
            continue;
        }
        if (keyword == "end_header")
        {
            if (tokens.size() != 1 || !sawFormat)
            {
                error = GraphicsSceneFileError::DecodeFailed;
                diagnostic = QStringLiteral("The PLY end_header line is invalid.");
                return false;
            }
            sawHeaderEnd = true;
            break;
        }
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY header contains an unknown keyword.");
        return false;
    }
    if (!sawFormat || !sawHeaderEnd)
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY header is missing required lines.");
        return false;
    }

    std::size_t vertexElementIndex = elements.size();
    std::size_t faceElementIndex = elements.size();
    for (std::size_t index = 0; index < elements.size(); ++index)
    {
        if (elements[index].name == "vertex") vertexElementIndex = index;
        if (elements[index].name == "face") faceElementIndex = index;
    }
    if (vertexElementIndex == elements.size())
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY file has no vertex element.");
        return false;
    }
    const PlyElement& vertexElement = elements[vertexElementIndex];
    if (std::any_of(vertexElement.properties.begin(), vertexElement.properties.end(),
                    [](const PlyProperty& property) { return property.isList; }))
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY vertex element contains a list property.");
        return false;
    }
    bool hasX = false, hasY = false, hasZ = false;
    for (const PlyProperty& property : vertexElement.properties)
    {
        if (property.name == "x") hasX = true;
        if (property.name == "y") hasY = true;
        if (property.name == "z") hasZ = true;
    }
    if (!hasX || !hasY || !hasZ)
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY vertex element is missing coordinates.");
        return false;
    }
    if (faceElementIndex != elements.size())
    {
        bool hasIndices = false;
        for (const PlyProperty& property : elements[faceElementIndex].properties)
        {
            if (property.isList && property.name == "vertex_indices"
                && plyTypeIsInteger(property.itemType))
            {
                hasIndices = true;
            }
        }
        if (!hasIndices)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY face element is missing vertex_indices.");
            return false;
        }
    }

    const qint64 bodyStart = file.pos();
    if (bodyStart < 0 || bodyStart > fileSize)
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY header position is invalid.");
        return false;
    }
    const std::uint64_t remainingBytes = static_cast<std::uint64_t>(fileSize - bodyStart);
    std::uint64_t totalMinimum = 0U;
    const auto mulFits = [](const std::uint64_t a, const std::uint64_t b, std::uint64_t& result) {
        if (a != 0U && b > (std::numeric_limits<std::uint64_t>::max)() / a) return false;
        result = a * b;
        return true;
    };
    for (const PlyElement& element : elements)
    {
        if (element.count > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY element count is too large.");
            return false;
        }
        std::uint64_t recordMinimum = 0U;
        if (binary)
        {
            for (const PlyProperty& property : element.properties)
            {
                const std::uint64_t bytes = property.isList
                    ? plyTypeSize(property.countType) : plyTypeSize(property.scalarType);
                if (recordMinimum > (std::numeric_limits<std::uint64_t>::max)() - bytes)
                {
                    error = GraphicsSceneFileError::DecodeFailed;
                    diagnostic = QStringLiteral("The PLY record size overflows.");
                    return false;
                }
                recordMinimum += bytes;
            }
        }
        else
        {
            recordMinimum = element.properties.size();
        }
        if (element.count > 0U && recordMinimum == 0U)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY element has no properties.");
            return false;
        }
        std::uint64_t elementMinimum = 0U;
        if (!mulFits(element.count, recordMinimum, elementMinimum)
            || totalMinimum > (std::numeric_limits<std::uint64_t>::max)() - elementMinimum)
        {
            error = GraphicsSceneFileError::DecodeFailed;
            diagnostic = QStringLiteral("The PLY element size overflows.");
            return false;
        }
        totalMinimum += elementMinimum;
    }
    if (totalMinimum > remainingBytes)
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY body is shorter than its declared elements.");
        return false;
    }
    if (vertexElement.count > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / (3U * sizeof(double)))
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY vertex count exceeds addressable memory.");
        return false;
    }
    if (vertexElement.count > static_cast<std::uint64_t>((std::numeric_limits<vtkIdType>::max)()))
    {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = QStringLiteral("The PLY vertex count is too large.");
        return false;
    }

    PlyVertexTargets targets;
    const bool hasRgb = [&] {
        bool red = false, green = false, blue = false;
        bool diffuseRed = false, diffuseGreen = false, diffuseBlue = false;
        for (const PlyProperty& property : vertexElement.properties)
        {
            red = red || property.name == "red";
            green = green || property.name == "green";
            blue = blue || property.name == "blue";
            diffuseRed = diffuseRed || property.name == "diffuse_red";
            diffuseGreen = diffuseGreen || property.name == "diffuse_green";
            diffuseBlue = diffuseBlue || property.name == "diffuse_blue";
        }
        return (red && green && blue) || (diffuseRed && diffuseGreen && diffuseBlue);
    }();
    const bool hasAlpha = hasRgb && std::any_of(vertexElement.properties.begin(),
        vertexElement.properties.end(), [](const PlyProperty& property) { return property.name == "alpha"; });
    bool nx = false, ny = false, nz = false;
    bool u = false, v = false, tu = false, tv = false, s = false, t = false;
    for (const PlyProperty& property : vertexElement.properties)
    {
        nx = nx || property.name == "nx";
        ny = ny || property.name == "ny";
        nz = nz || property.name == "nz";
        u = u || property.name == "u";
        v = v || property.name == "v";
        tu = tu || property.name == "texture_u";
        tv = tv || property.name == "texture_v";
        s = s || property.name == "s";
        t = t || property.name == "t";
    }
    targets.hasRgb = hasRgb;
    targets.hasAlpha = hasAlpha;
    targets.hasNormals = nx && ny && nz;
    targets.hasTexcoords = (u && v) || (tu && tv) || (s && t);
    targets.roles.reserve(vertexElement.properties.size());
    const vtkIdType vertexCount = static_cast<vtkIdType>(vertexElement.count);
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToDouble();
    points->SetNumberOfPoints(vertexCount);
    if (hasRgb)
    {
        targets.colorArray = vtkSmartPointer<vtkUnsignedCharArray>::New();
        targets.colorArray->SetNumberOfComponents(hasAlpha ? 4 : 3);
        targets.colorArray->SetNumberOfTuples(vertexCount);
    }
    if (targets.hasNormals)
    {
        targets.normalArray = vtkSmartPointer<vtkFloatArray>::New();
        targets.normalArray->SetNumberOfComponents(3);
        targets.normalArray->SetNumberOfTuples(vertexCount);
    }
    if (targets.hasTexcoords)
    {
        targets.texcoordArray = vtkSmartPointer<vtkFloatArray>::New();
        targets.texcoordArray->SetNumberOfComponents(2);
        targets.texcoordArray->SetNumberOfTuples(vertexCount);
    }
    for (const PlyProperty& property : vertexElement.properties)
    {
        PlyVertexRole role = PlyVertexRole::Ignore;
        if (property.name == "x") role = PlyVertexRole::X;
        else if (property.name == "y") role = PlyVertexRole::Y;
        else if (property.name == "z") role = PlyVertexRole::Z;
        else if (hasRgb && (property.name == "red" || property.name == "diffuse_red")) role = PlyVertexRole::Red;
        else if (hasRgb && (property.name == "green" || property.name == "diffuse_green")) role = PlyVertexRole::Green;
        else if (hasRgb && (property.name == "blue" || property.name == "diffuse_blue")) role = PlyVertexRole::Blue;
        else if (hasAlpha && property.name == "alpha") role = PlyVertexRole::Alpha;
        else if (targets.hasNormals && property.name == "nx") role = PlyVertexRole::Nx;
        else if (targets.hasNormals && property.name == "ny") role = PlyVertexRole::Ny;
        else if (targets.hasNormals && property.name == "nz") role = PlyVertexRole::Nz;
        else if (targets.hasTexcoords && (property.name == "u" || property.name == "texture_u" || property.name == "s")) role = PlyVertexRole::U;
        else if (targets.hasTexcoords && (property.name == "v" || property.name == "texture_v" || property.name == "t")) role = PlyVertexRole::V;
        else if (property.name == "red" || property.name == "green" || property.name == "blue"
                 || property.name == "diffuse_red" || property.name == "diffuse_green" || property.name == "diffuse_blue"
                 || property.name == "alpha" || property.name == "nx" || property.name == "ny" || property.name == "nz"
                 || property.name == "u" || property.name == "v" || property.name == "texture_u"
                 || property.name == "texture_v" || property.name == "s" || property.name == "t")
        {
            role = PlyVertexRole::Ignore;
        }
        else
        {
            role = PlyVertexRole::Scalar;
            auto array = vtkSmartPointer<vtkDoubleArray>::New();
            array->SetName(property.name.c_str());
            array->SetNumberOfComponents(1);
            array->SetNumberOfTuples(vertexCount);
            targets.scalarArrays.push_back(array);
        }
        targets.roles.push_back(static_cast<int>(role));
    }

    PlyStream stream(file, bodyStart, fileSize);
    auto polys = vtkSmartPointer<vtkCellArray>::New();
    const bool hasFaceElement = faceElementIndex != elements.size();
    auto fail = [&](QString message) {
        error = GraphicsSceneFileError::DecodeFailed;
        diagnostic = std::move(message);
        return false;
    };
    const auto readListCount = [&](const PlyProperty& property, const std::uint64_t maximum,
                                   std::uint64_t& count) -> bool {
        bool negative = false;
        std::uint64_t magnitude = 0U;
        if (!readPlyInteger(stream, !binary, property.countType, bigEndian, negative, magnitude)
            || negative || magnitude > maximum)
        {
            return false;
        }
        count = magnitude;
        return true;
    };
    const auto skipListItems = [&](const PlyProperty& property, const std::uint64_t count) -> bool {
        if (binary)
        {
            const std::size_t itemSize = plyTypeSize(property.itemType);
            if (itemSize == 0U || count > static_cast<std::uint64_t>(stream.remaining()) / itemSize)
            {
                return false;
            }
            return stream.skipBytes(count * itemSize);
        }
        for (std::uint64_t item = 0U; item < count; ++item)
        {
            std::string token;
            if (!stream.nextToken(token)) return false;
        }
        return true;
    };

    for (std::size_t elementIndex = 0; elementIndex < elements.size(); ++elementIndex)
    {
        const PlyElement& element = elements[elementIndex];
        if (elementIndex == vertexElementIndex)
        {
            for (std::uint64_t record = 0U; record < element.count; ++record)
            {
                double x = 0.0, y = 0.0, z = 0.0;
                double color[4] = {0.0, 0.0, 0.0, 0.0};
                double normal[3] = {0.0, 0.0, 0.0};
                double texcoord[2] = {0.0, 0.0};
                for (std::size_t propertyIndex = 0U; propertyIndex < element.properties.size(); ++propertyIndex)
                {
                    const PlyProperty& property = element.properties[propertyIndex];
                    double value = 0.0;
                    if (!readPlyScalarDouble(stream, !binary, property.scalarType, bigEndian, value))
                    {
                        return fail(QStringLiteral("The PLY vertex data is truncated or malformed."));
                    }
                    switch (static_cast<PlyVertexRole>(targets.roles[propertyIndex]))
                    {
                    case PlyVertexRole::X: x = value; break;
                    case PlyVertexRole::Y: y = value; break;
                    case PlyVertexRole::Z: z = value; break;
                    case PlyVertexRole::Red: color[0] = value; break;
                    case PlyVertexRole::Green: color[1] = value; break;
                    case PlyVertexRole::Blue: color[2] = value; break;
                    case PlyVertexRole::Alpha: color[3] = value; break;
                    case PlyVertexRole::Nx: normal[0] = value; break;
                    case PlyVertexRole::Ny: normal[1] = value; break;
                    case PlyVertexRole::Nz: normal[2] = value; break;
                    case PlyVertexRole::U: texcoord[0] = value; break;
                    case PlyVertexRole::V: texcoord[1] = value; break;
                    case PlyVertexRole::Scalar: {
                        // Assign each scalar property to its own array in property order.
                        std::size_t slot = 0U;
                        for (std::size_t earlier = 0U; earlier < propertyIndex; ++earlier)
                        {
                            if (static_cast<PlyVertexRole>(targets.roles[earlier]) == PlyVertexRole::Scalar) ++slot;
                        }
                        targets.scalarArrays[slot]->SetValue(static_cast<vtkIdType>(record), value);
                        break;
                    }
                    case PlyVertexRole::Ignore: break;
                    }
                }
                points->SetPoint(static_cast<vtkIdType>(record), x, y, z);
                if (targets.colorArray)
                {
                    if (hasAlpha)
                    {
                        targets.colorArray->SetTuple4(static_cast<vtkIdType>(record),
                            plyColorByte(color[0]), plyColorByte(color[1]),
                            plyColorByte(color[2]), plyColorByte(color[3]));
                    }
                    else
                    {
                        targets.colorArray->SetTuple3(static_cast<vtkIdType>(record),
                            plyColorByte(color[0]), plyColorByte(color[1]), plyColorByte(color[2]));
                    }
                }
                if (targets.normalArray)
                {
                    targets.normalArray->SetTuple3(static_cast<vtkIdType>(record),
                        static_cast<float>(normal[0]), static_cast<float>(normal[1]),
                        static_cast<float>(normal[2]));
                }
                if (targets.texcoordArray)
                {
                    targets.texcoordArray->SetTuple2(static_cast<vtkIdType>(record),
                        static_cast<float>(texcoord[0]), static_cast<float>(texcoord[1]));
                }
            }
            continue;
        }
        if (elementIndex == faceElementIndex)
        {
            std::vector<vtkIdType> ids;
            for (std::uint64_t record = 0U; record < element.count; ++record)
            {
                ids.clear();
                bool sawIndices = false;
                for (const PlyProperty& property : element.properties)
                {
                    if (!property.isList)
                    {
                        double ignored = 0.0;
                        if (!readPlyScalarDouble(stream, !binary, property.scalarType, bigEndian, ignored))
                        {
                            return fail(QStringLiteral("The PLY face data is truncated or malformed."));
                        }
                        continue;
                    }
                    const std::size_t itemSize = plyTypeSize(property.itemType);
                    const std::uint64_t maximum = binary
                        ? static_cast<std::uint64_t>(stream.remaining()) / itemSize
                        : static_cast<std::uint64_t>(stream.remaining());
                    std::uint64_t count = 0U;
                    if (itemSize == 0U || !readListCount(property, maximum, count))
                    {
                        return fail(QStringLiteral("The PLY face list count is invalid."));
                    }
                    if (property.name == "vertex_indices")
                    {
                        if (count < 3U || count > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())
                            || count > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / sizeof(vtkIdType))
                        {
                            return fail(QStringLiteral("The PLY face vertex count is invalid."));
                        }
                        ids.resize(static_cast<std::size_t>(count));
                        for (std::uint64_t slot = 0U; slot < count; ++slot)
                        {
                            bool negative = false;
                            std::uint64_t index = 0U;
                            if (!readPlyInteger(stream, !binary, property.itemType, bigEndian, negative, index)
                                || negative || index >= static_cast<std::uint64_t>(vertexCount))
                            {
                                return fail(QStringLiteral("The PLY face vertex index is out of range."));
                            }
                            ids[static_cast<std::size_t>(slot)] = static_cast<vtkIdType>(index);
                        }
                        sawIndices = true;
                    }
                    else if (!skipListItems(property, count))
                    {
                        return fail(QStringLiteral("The PLY face list data is truncated."));
                    }
                }
                if (!sawIndices || ids.size() < 3U)
                {
                    return fail(QStringLiteral("The PLY face data is incomplete."));
                }
                polys->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
            }
            continue;
        }
        for (std::uint64_t record = 0U; record < element.count; ++record)
        {
            for (const PlyProperty& property : element.properties)
            {
                if (!property.isList)
                {
                    double ignored = 0.0;
                    if (!readPlyScalarDouble(stream, !binary, property.scalarType, bigEndian, ignored))
                    {
                        return fail(QStringLiteral("The PLY element data is truncated or malformed."));
                    }
                    continue;
                }
                const std::size_t itemSize = plyTypeSize(property.itemType);
                const std::uint64_t maximum = binary
                    ? static_cast<std::uint64_t>(stream.remaining()) / itemSize
                    : static_cast<std::uint64_t>(stream.remaining());
                std::uint64_t count = 0U;
                if (itemSize == 0U || !readListCount(property, maximum, count)
                    || !skipListItems(property, count))
                {
                    return fail(QStringLiteral("The PLY element list data is invalid."));
                }
            }
        }
    }

    output = vtkSmartPointer<vtkPolyData>::New();
    output->SetPoints(points);
    vtkPointData* const pointData = output->GetPointData();
    if (targets.colorArray)
    {
        targets.colorArray->SetName(hasAlpha ? "RGBA" : "RGB");
        pointData->AddArray(targets.colorArray);
    }
    if (targets.normalArray)
    {
        targets.normalArray->SetName("Normals");
        pointData->AddArray(targets.normalArray);
    }
    if (targets.texcoordArray)
    {
        targets.texcoordArray->SetName("TCoords");
        pointData->AddArray(targets.texcoordArray);
    }
    for (const auto& scalar : targets.scalarArrays)
    {
        pointData->AddArray(scalar);
    }
    if (hasFaceElement)
    {
        output->SetPolys(polys);
    }
    if (!unitSymbol.empty())
    {
        auto unit = vtkSmartPointer<vtkStringArray>::New();
        unit->SetName("PlaygroundCoordinateUnit");
        unit->InsertNextValue(unitSymbol);
        output->GetFieldData()->AddArray(unit);
    }
    return true;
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
            if (!readPlyGeometry(filePath, error, diagnostic, output))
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

/** @brief PNG header fields and validated grayscale precision metadata. */
struct PngHeaderInfo
{
    int width = 0;
    int height = 0;
    int bitDepth = 0;
    int colorType = 0;
    int significantBits = 0;
    int interlace = 0;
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
            if (file.pos() != fileSize)
            {
                diagnostic = QStringLiteral("The PNG has data after its end chunk.");
                return false;
            }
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
    const auto fileBytes = static_cast<std::uint64_t>((std::max<qint64>)(0, QFileInfo(filePath).size()));
    if (streamBytes / kDeflateMaximumRatio > fileBytes)
    {
        return depthPayloadIncomplete(
            QStringLiteral("The PNG header declares more data than the file can contain."));
    }

    // Reserve destination storage before Qt decodes the PNG so capacity/disconnect
    // refusal never triggers an unmanaged decoder allocation.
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
        QImage converted;
        const QImage* source = &target;
        if (target.format() != format)
        {
            converted = target.convertToFormat(format);
            if (converted.isNull())
            {
                return GraphicsFrameFileLoadResult::failure(GraphicsSceneFileError::DecodeFailed,
                               QStringLiteral("The depth PNG pixel format is unsupported."),
                               GraphicsSceneFileKind::DepthRaster);
            }
            source = &converted;
        }
        for (int y = 0; y < height; ++y)
        {
            const int sourceRow = height - 1 - y;
            const auto* line = source->constScanLine(sourceRow);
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
