#include "PlyGeometryReader.h"

#include <QByteArray>
#include <QFile>

#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFieldData.h>
#include <vtkFloatArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStringArray.h>
#include <vtkType.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace GraphicsPlyGeometryReader
{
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

/** Whether `float` holds every value of the type. */
bool plyTypeFitsFloat(const PlyType type) noexcept
{
    return type == PlyType::Float32 || (plyTypeIsInteger(type) && plyTypeSize(type) <= 2U);
}

/** The VTK type for values of the type. Values are read as double, which holds all but the 64-bit integers. */
int plyArrayType(const PlyType type) noexcept
{
    switch (type)
    {
    case PlyType::Int8: return VTK_SIGNED_CHAR;
    case PlyType::UInt8: return VTK_UNSIGNED_CHAR;
    case PlyType::Int16: return VTK_SHORT;
    case PlyType::UInt16: return VTK_UNSIGNED_SHORT;
    case PlyType::Int32: return VTK_INT;
    case PlyType::UInt32: return VTK_UNSIGNED_INT;
    case PlyType::Float32: return VTK_FLOAT;
    default: return VTK_DOUBLE;
    }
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
    if (token.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return false;
    const QByteArray view = QByteArray::fromRawData(token.data(), static_cast<int>(token.size()));
    bool ok = false;
    const double parsed = view.toDouble(&ok);
    if (!ok) return false;
    value = parsed;
    return true;
}

bool parsePlySignedToken(const std::string& token, std::int64_t& value)
{
    if (token.empty() || token.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return false;
    }
    const QByteArray view = QByteArray::fromRawData(token.data(), static_cast<int>(token.size()));
    bool ok = false;
    const qlonglong parsed = view.toLongLong(&ok, 10);
    if (!ok) return false;
    value = static_cast<std::int64_t>(parsed);
    return true;
}

bool parsePlyUnsignedToken(const std::string& token, std::uint64_t& value)
{
    if (token.empty() || token[0] == '-'
        || token.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
    {
        return false;
    }
    const QByteArray view = QByteArray::fromRawData(token.data(), static_cast<int>(token.size()));
    bool ok = false;
    const qulonglong parsed = view.toULongLong(&ok, 10);
    if (!ok) return false;
    value = static_cast<std::uint64_t>(parsed);
    return true;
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
        const std::uint64_t largest = (std::numeric_limits<std::uint64_t>::max)() >> (64U - 8U * plyTypeSize(type));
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
            // The most negative number has one more than the largest.
            return magnitude <= largest / 2U + (negative ? 1U : 0U);
        }
        std::uint64_t unsignedValue = 0U;
        if (!parsePlyUnsignedToken(token, unsignedValue)) return false;
        negative = false;
        magnitude = unsignedValue;
        return magnitude <= largest;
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
    std::vector<vtkSmartPointer<vtkDataArray>> scalarArrays;
    vtkSmartPointer<vtkDataArray> colorArray;
    bool typedColor = false;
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
    if (faceElementIndex != elements.size() && elements[faceElementIndex].count > 0U)
    {
        bool hasIndices = false;
        for (const PlyProperty& property : elements[faceElementIndex].properties)
        {
            if (property.isList
                && (property.name == "vertex_indices" || property.name == "vertex_index")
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
    bool red = false, green = false, blue = false;
    bool diffuseRed = false, diffuseGreen = false, diffuseBlue = false;
    bool nx = false, ny = false, nz = false;
    bool u = false, v = false, tu = false, tv = false, s = false, t = false;
    for (const PlyProperty& property : vertexElement.properties)
    {
        red = red || property.name == "red";
        green = green || property.name == "green";
        blue = blue || property.name == "blue";
        diffuseRed = diffuseRed || property.name == "diffuse_red";
        diffuseGreen = diffuseGreen || property.name == "diffuse_green";
        diffuseBlue = diffuseBlue || property.name == "diffuse_blue";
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
    const bool basicRgb = red && green && blue;
    const bool diffuseRgb = diffuseRed && diffuseGreen && diffuseBlue;
    const bool hasRgb = basicRgb || diffuseRgb;
    const char* const redName = basicRgb ? "red" : "diffuse_red";
    const char* const greenName = basicRgb ? "green" : "diffuse_green";
    const char* const blueName = basicRgb ? "blue" : "diffuse_blue";
    const bool hasUV = u && v;
    const bool hasTextureUV = tu && tv;
    const bool hasST = s && t;
    const bool hasTexcoords = hasUV || hasTextureUV || hasST;
    const char* const uName = hasUV ? "u" : hasTextureUV ? "texture_u" : "s";
    const char* const vName = hasUV ? "v" : hasTextureUV ? "texture_v" : "t";
    const bool hasAlpha = hasRgb && std::any_of(vertexElement.properties.begin(),
        vertexElement.properties.end(), [](const PlyProperty& property) { return property.name == "alpha"; });
    targets.hasRgb = hasRgb;
    targets.hasAlpha = hasAlpha;
    targets.hasNormals = nx && ny && nz;
    targets.hasTexcoords = hasTexcoords;
    targets.roles.reserve(vertexElement.properties.size());
    const vtkIdType vertexCount = static_cast<vtkIdType>(vertexElement.count);
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataType(std::all_of(vertexElement.properties.begin(), vertexElement.properties.end(),
                                    [](const PlyProperty& property) {
                                        const bool isCoordinate = property.name == "x" || property.name == "y" || property.name == "z";
                                        return !isCoordinate || plyTypeFitsFloat(property.scalarType);
                                    }) ? VTK_FLOAT : VTK_DOUBLE);
    points->SetNumberOfPoints(vertexCount);
    if (hasRgb)
    {
        const auto propertyType = [&](const char* name) {
            const auto found = std::find_if(vertexElement.properties.begin(), vertexElement.properties.end(),
                [&](const PlyProperty& property) { return property.name == name; });
            return found == vertexElement.properties.end() ? PlyType::Invalid : found->scalarType;
        };
        const PlyType colorType = propertyType(redName);
        targets.typedColor = colorType == propertyType(greenName) && colorType == propertyType(blueName)
            && (colorType == PlyType::UInt16 || colorType == PlyType::UInt32
                || colorType == PlyType::Float32 || colorType == PlyType::Float64);
        targets.colorArray = vtkSmartPointer<vtkDataArray>::Take(vtkDataArray::CreateDataArray(
            targets.typedColor ? plyArrayType(colorType) : VTK_UNSIGNED_CHAR));
        targets.colorArray->SetNumberOfComponents(hasAlpha && !targets.typedColor ? 4 : 3);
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
        else if (hasRgb && property.name == redName) role = PlyVertexRole::Red;
        else if (hasRgb && property.name == greenName) role = PlyVertexRole::Green;
        else if (hasRgb && property.name == blueName) role = PlyVertexRole::Blue;
        else if (hasAlpha && property.name == "alpha") role = PlyVertexRole::Alpha;
        else if (targets.hasNormals && property.name == "nx") role = PlyVertexRole::Nx;
        else if (targets.hasNormals && property.name == "ny") role = PlyVertexRole::Ny;
        else if (targets.hasNormals && property.name == "nz") role = PlyVertexRole::Nz;
        else if (hasTexcoords && property.name == uName) role = PlyVertexRole::U;
        else if (hasTexcoords && property.name == vName) role = PlyVertexRole::V;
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
            auto array = vtkSmartPointer<vtkDataArray>::Take(vtkDataArray::CreateDataArray(plyArrayType(property.scalarType)));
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
                        targets.scalarArrays[slot]->SetComponent(static_cast<vtkIdType>(record), 0, value);
                        break;
                    }
                    case PlyVertexRole::Ignore: break;
                    }
                }
                points->SetPoint(static_cast<vtkIdType>(record), x, y, z);
                if (targets.colorArray)
                {
                    if (targets.typedColor)
                    {
                        targets.colorArray->SetTuple3(static_cast<vtkIdType>(record), color[0], color[1], color[2]);
                    }
                    else if (hasAlpha)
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
                    if (property.name == "vertex_indices" || property.name == "vertex_index")
                    {
                        if (count > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())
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
                if (!sawIndices)
                {
                    return fail(QStringLiteral("The PLY face data is incomplete."));
                }
                if (ids.size() >= 3U)
                {
                    polys->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
                }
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
        targets.colorArray->SetName(targets.colorArray->GetNumberOfComponents() == 4 ? "RGBA" : "RGB");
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

} // namespace GraphicsPlyGeometryReader
