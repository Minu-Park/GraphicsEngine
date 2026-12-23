#pragma once

#include <QFile>
#include <QString>

#include <vtkDataCompressor.h>
#include <vtkLZ4DataCompressor.h>
#include <vtkLZMADataCompressor.h>
#include <vtkSmartPointer.h>
#include <vtkZLibDataCompressor.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

/** @brief Shared preflight checks for VTK XML files before the VTK readers see them. */
namespace GraphicsVtkXmlValidation
{
struct Result
{
    bool ok = true;
    QString diagnostic;

    bool fail(const QString& message)
    {
        if (ok)
        {
            ok = false;
            diagnostic = message;
        }
        return false;
    }
};

enum class DataType
{
    Invalid, Int8, UInt8, Int16, UInt16, Int32, UInt32, Int64, UInt64, Float32, Float64, String, Bit
};

enum class Compressor { None, ZLib, LZ4, LZMA };
enum class ArrayFormat { Ascii, BinaryInline, Appended };
enum class ArrayRole { Normal, Points, Offsets, Connectivity };

inline std::size_t dataTypeSize(const DataType type) noexcept
{
    switch (type)
    {
    case DataType::Int8: case DataType::UInt8: return 1U;
    case DataType::Int16: case DataType::UInt16: return 2U;
    case DataType::Int32: case DataType::UInt32: case DataType::Float32: return 4U;
    case DataType::Int64: case DataType::UInt64: case DataType::Float64: return 8U;
    default: return 0U;
    }
}

inline bool isIntegerType(const DataType type) noexcept
{
    return type == DataType::Int8 || type == DataType::UInt8 || type == DataType::Int16
        || type == DataType::UInt16 || type == DataType::Int32 || type == DataType::UInt32
        || type == DataType::Int64 || type == DataType::UInt64;
}

inline bool isSignedType(const DataType type) noexcept
{
    return type == DataType::Int8 || type == DataType::Int16 || type == DataType::Int32
        || type == DataType::Int64;
}

inline DataType parseDataType(const std::string& name) noexcept
{
    if (name == "Int8") return DataType::Int8;
    if (name == "UInt8") return DataType::UInt8;
    if (name == "Int16") return DataType::Int16;
    if (name == "UInt16") return DataType::UInt16;
    if (name == "Int32") return DataType::Int32;
    if (name == "UInt32") return DataType::UInt32;
    if (name == "Int64") return DataType::Int64;
    if (name == "UInt64") return DataType::UInt64;
    if (name == "Float32") return DataType::Float32;
    if (name == "Float64") return DataType::Float64;
    if (name == "String") return DataType::String;
    if (name == "Bit") return DataType::Bit;
    return DataType::Invalid;
}

inline bool parseSignedInteger(const std::string& text, std::int64_t& value)
{
    if (text.empty()) return false;
    std::string copy = text;
    if (copy[0] == '+') copy.erase(copy.begin());
    if (copy.empty()) return false;
    const auto result = std::from_chars(copy.data(), copy.data() + copy.size(), value);
    return result.ec == std::errc() && result.ptr == copy.data() + copy.size();
}

inline bool parseUnsignedInteger(const std::string& text, std::uint64_t& value)
{
    if (text.empty() || text[0] == '-') return false;
    std::string copy = text;
    if (copy[0] == '+') copy.erase(copy.begin());
    if (copy.empty()) return false;
    const auto result = std::from_chars(copy.data(), copy.data() + copy.size(), value);
    return result.ec == std::errc() && result.ptr == copy.data() + copy.size();
}

using Attributes = std::vector<std::pair<std::string, std::string>>;

inline const std::string* findAttribute(const Attributes& attributes, const std::string& name) noexcept
{
    for (const auto& attribute : attributes)
    {
        if (attribute.first == name) return &attribute.second;
    }
    return nullptr;
}

inline bool attributeCount(const Attributes& attributes, const std::string& name,
                           const bool required, std::int64_t& value, Result& result)
{
    const std::string* const text = findAttribute(attributes, name);
    if (text == nullptr)
    {
        if (required) return result.fail(QStringLiteral("The VTK XML element is missing %1.").arg(QString::fromStdString(name)));
        value = 0;
        return true;
    }
    if (!parseSignedInteger(*text, value))
    {
        return result.fail(QStringLiteral("The VTK XML attribute %1 is not an integer.").arg(QString::fromStdString(name)));
    }
    return true;
}

inline bool parseExtentAttribute(const Attributes& attributes, const std::string& name,
                                 std::array<int, 6>& extent, Result& result)
{
    const std::string* const text = findAttribute(attributes, name);
    if (text == nullptr)
    {
        return result.fail(QStringLiteral("The VTK XML structured element is missing %1.").arg(QString::fromStdString(name)));
    }
    std::array<std::int64_t, 6> values{};
    std::size_t count = 0U;
    std::size_t index = 0U;
    while (index < text->size())
    {
        while (index < text->size() && ((*text)[index] == ' ' || (*text)[index] == '\t'
                                        || (*text)[index] == '\r' || (*text)[index] == '\n'))
        {
            ++index;
        }
        const std::size_t begin = index;
        while (index < text->size() && !((*text)[index] == ' ' || (*text)[index] == '\t'
                                         || (*text)[index] == '\r' || (*text)[index] == '\n'))
        {
            ++index;
        }
        if (index > begin)
        {
            if (count >= 6U) return result.fail(QStringLiteral("The VTK XML %1 attribute has too many values.").arg(QString::fromStdString(name)));
            if (!parseSignedInteger(text->substr(begin, index - begin), values[count]))
            {
                return result.fail(QStringLiteral("The VTK XML %1 attribute is not an integer array.").arg(QString::fromStdString(name)));
            }
            ++count;
        }
    }
    if (count != 6U)
    {
        return result.fail(QStringLiteral("The VTK XML %1 attribute must have six integers.").arg(QString::fromStdString(name)));
    }
    for (std::size_t axis = 0U; axis < 6U; ++axis)
    {
        if (values[axis] < (std::numeric_limits<int>::min)() || values[axis] > (std::numeric_limits<int>::max)())
        {
            return result.fail(QStringLiteral("The VTK XML %1 extent is outside the integer range.").arg(QString::fromStdString(name)));
        }
        extent[axis] = static_cast<int>(values[axis]);
    }
    return true;
}

inline bool checkedMul(const std::uint64_t a, const std::uint64_t b, std::uint64_t& value) noexcept
{
    if (a != 0U && b > (std::numeric_limits<std::uint64_t>::max)() / a) return false;
    value = a * b;
    return true;
}

inline bool extentPointProduct(const std::array<int, 6>& extent, std::uint64_t& product,
                               Result& result)
{
    std::uint64_t total = 1U;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (extent[2 * axis + 1] < extent[2 * axis])
        {
            return result.fail(QStringLiteral("The VTK XML extent has a negative length."));
        }
        const std::uint64_t dimension = static_cast<std::uint64_t>(
            static_cast<std::int64_t>(extent[2 * axis + 1]) - extent[2 * axis] + 1);
        if (!checkedMul(total, dimension, total))
        {
            return result.fail(QStringLiteral("The VTK XML extent size overflows."));
        }
    }
    if (total > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())
        || total > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / (3U * sizeof(double)))
    {
        return result.fail(QStringLiteral("The VTK XML extent exceeds addressable memory."));
    }
    product = total;
    return true;
}

inline bool extentCellProduct(const std::array<int, 6>& extent, const std::array<bool, 3>& axesEmpty,
                              std::uint64_t& product, Result& result)
{
    std::uint64_t total = 1U;
    for (int axis = 0; axis < 3; ++axis)
    {
        std::int64_t dimension = static_cast<std::int64_t>(extent[2 * axis + 1]) - extent[2 * axis];
        if (dimension < 0)
        {
            return result.fail(QStringLiteral("The VTK XML extent has a negative cell count."));
        }
        if (axis < 3 && axesEmpty[static_cast<std::size_t>(axis)] && dimension == 0)
        {
            dimension = 1;
        }
        const std::uint64_t unsignedDimension = static_cast<std::uint64_t>(dimension);
        if (!checkedMul(total, unsignedDimension, total))
        {
            return result.fail(QStringLiteral("The VTK XML cell extent size overflows."));
        }
    }
    if (total > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())
        || total > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()) / sizeof(float))
    {
        return result.fail(QStringLiteral("The VTK XML cell extent exceeds addressable memory."));
    }
    product = total;
    return true;
}

class Scanner
{
public:
    explicit Scanner(QFile& file) : m_file(file), m_size(file.size())
    {
        m_file.seek(0);
    }

    qint64 position() const noexcept { return m_position; }
    qint64 size() const noexcept { return m_size; }

    bool get(char& value)
    {
        if (!ensure()) return false;
        value = static_cast<char>(m_buffer[m_at++]);
        ++m_position;
        return true;
    }

    bool peek(char& value)
    {
        if (!ensure()) return false;
        value = static_cast<char>(m_buffer[m_at]);
        return true;
    }

    bool readString(const char* const text)
    {
        for (const char* cursor = text; *cursor != '\0'; ++cursor)
        {
            char value = 0;
            if (!get(value) || value != *cursor) return false;
        }
        return true;
    }

private:
    bool ensure()
    {
        if (m_at < m_have) return true;
        if (m_position >= m_size) return false;
        const qint64 read = m_file.read(reinterpret_cast<char*>(m_buffer.data()),
                                        static_cast<qint64>(m_buffer.size()));
        if (read <= 0) return false;
        m_have = static_cast<std::size_t>(read);
        m_at = 0U;
        return true;
    }

    QFile& m_file;
    qint64 m_size = 0;
    qint64 m_position = 0;
    std::array<unsigned char, 65536> m_buffer{};
    std::size_t m_at = 0U;
    std::size_t m_have = 0U;
};

inline bool isXmlSpace(const char value) noexcept
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

inline bool isNameChar(const char value) noexcept
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
        || (value >= '0' && value <= '9') || value == '_' || value == ':' || value == '-' || value == '.';
}

inline bool parseStartTag(Scanner& scanner, std::string& name, Attributes& attributes,
                          bool& selfClosing, Result& result)
{
    name.clear();
    attributes.clear();
    selfClosing = false;
    char value = 0;
    while (scanner.peek(value) && isNameChar(value))
    {
        scanner.get(value);
        name.push_back(value);
    }
    if (name.empty())
    {
        return result.fail(QStringLiteral("The VTK XML element has no name."));
    }
    while (true)
    {
        while (scanner.peek(value) && isXmlSpace(value)) scanner.get(value);
        if (!scanner.peek(value))
        {
            return result.fail(QStringLiteral("The VTK XML start tag is incomplete."));
        }
        if (value == '>')
        {
            scanner.get(value);
            return true;
        }
        if (value == '/')
        {
            scanner.get(value);
            char close = 0;
            if (!scanner.get(close) || close != '>')
            {
                return result.fail(QStringLiteral("The VTK XML empty tag is malformed."));
            }
            selfClosing = true;
            return true;
        }
        std::string attributeName;
        while (scanner.peek(value) && isNameChar(value))
        {
            scanner.get(value);
            attributeName.push_back(value);
        }
        if (attributeName.empty())
        {
            return result.fail(QStringLiteral("The VTK XML attribute name is malformed."));
        }
        while (scanner.peek(value) && isXmlSpace(value)) scanner.get(value);
        if (!scanner.get(value) || value != '=')
        {
            return result.fail(QStringLiteral("The VTK XML attribute has no value."));
        }
        while (scanner.peek(value) && isXmlSpace(value)) scanner.get(value);
        if (!scanner.get(value) || (value != '"' && value != '\''))
        {
            return result.fail(QStringLiteral("The VTK XML attribute is not quoted."));
        }
        const char quote = value;
        std::string attributeValue;
        bool closed = false;
        while (scanner.get(value))
        {
            if (value == quote)
            {
                closed = true;
                break;
            }
            if (value == '<' || value == '\0')
            {
                return result.fail(QStringLiteral("The VTK XML attribute value is malformed."));
            }
            attributeValue.push_back(value);
        }
        if (!closed)
        {
            return result.fail(QStringLiteral("The VTK XML attribute value is incomplete."));
        }
        if (findAttribute(attributes, attributeName) != nullptr)
        {
            return result.fail(QStringLiteral("The VTK XML element repeats an attribute."));
        }
        attributes.emplace_back(std::move(attributeName), std::move(attributeValue));
    }
}

inline bool parseEndTag(Scanner& scanner, std::string& name, Result& result)
{
    name.clear();
    char value = 0;
    while (scanner.peek(value) && isNameChar(value))
    {
        scanner.get(value);
        name.push_back(value);
    }
    if (name.empty())
    {
        return result.fail(QStringLiteral("The VTK XML end tag has no name."));
    }
    while (scanner.peek(value) && isXmlSpace(value)) scanner.get(value);
    if (!scanner.get(value) || value != '>')
    {
        return result.fail(QStringLiteral("The VTK XML end tag is malformed."));
    }
    return true;
}

inline bool skipComment(Scanner& scanner, Result& result)
{
    // The opening "<!--" was already consumed.
    int dashes = 0;
    while (true)
    {
        char value = 0;
        if (!scanner.get(value)) return result.fail(QStringLiteral("The VTK XML comment is incomplete."));
        if (value == '-')
        {
            ++dashes;
        }
        else if (value == '>' && dashes >= 2)
        {
            return true;
        }
        else
        {
            dashes = 0;
        }
    }
}

inline bool skipProcessingInstruction(Scanner& scanner, Result& result)
{
    char previous = 0;
    while (true)
    {
        char value = 0;
        if (!scanner.get(value)) return result.fail(QStringLiteral("The VTK XML processing instruction is incomplete."));
        if (previous == '?' && value == '>') return true;
        previous = value;
    }
}

inline bool skipDeclaration(Scanner& scanner, Result& result)
{
    char value = 0;
    int brackets = 0;
    while (scanner.get(value))
    {
        if (value == '[') ++brackets;
        else if (value == ']' && brackets > 0) --brackets;
        else if (value == '>' && brackets == 0) return true;
    }
    return result.fail(QStringLiteral("The VTK XML declaration is incomplete."));
}

struct ArrayInfo
{
    std::string name;
    DataType type = DataType::Invalid;
    std::int64_t tupleCount = 0;
    std::int64_t components = 1;
    ArrayFormat format = ArrayFormat::Ascii;
    ArrayRole role = ArrayRole::Normal;
    bool hasOffset = false;
    std::int64_t offset = 0;
    bool expectedKnown = true;
    std::uint64_t expectedBytes = 0;
    bool isString = false;
    bool isBit = false;
    std::size_t typeSize = 0U;

    qint64 firstNonWhitespace = 0;
    qint64 lastNonWhitespaceEnd = 0;
    bool hasNonWhitespace = false;
    std::int64_t inlineTokenCount = 0;
    std::int64_t inlineNonWhitespaceChars = 0;
    bool base64GrammarOk = true;
    int base64GroupPosition = 0;
    bool base64NeedsSecondPad = false;

    std::uint64_t offsetLast = 0;
    bool offsetsValid = false;
    std::uint64_t connectivityAvailable = 0;
    std::uint64_t appendedExtent = 0;
};

struct GroupState
{
    std::int64_t count = 0;
    int offsetsArray = -1;
    int connectivityArray = -1;
};

struct PieceInfo
{
    bool explicitPiece = false;
    bool structured = false;
    bool polyData = false;
    std::uint64_t pointCount = 0;
    std::uint64_t cellCount = 0;
    std::array<std::int64_t, 4> groupCounts{};
    std::array<GroupState, 4> groups{};
    bool hasPointCountAttribute = false;
    bool hasPointsElement = false;
    int pointsArrayCount = 0;
    bool valid = true;
};

struct openElement
{
    std::string name;
    bool isArray = false;
    bool isRoot = false;
    bool isPrimary = false;
    bool isPiece = false;
    bool isGroup = false;
    bool isPoints = false;
    std::size_t arrayIndex = 0;
    int savedPiece = -1;
    int savedGroup = -1;
    bool tokenActive = false;
};

class DataStream
{
public:
    DataStream(QFile& file, qint64 start, qint64 end, bool base64, bool skipWhitespace)
        : m_file(file), m_end(end), m_position(start), m_base64(base64), m_skipWhitespace(skipWhitespace)
    {
        m_file.seek(start);
    }

    qint64 position() const noexcept { return m_position; }
    qint64 end() const noexcept { return m_end; }

    bool readByte(unsigned char& value)
    {
        if (!m_base64)
        {
            if (m_position >= m_end) return false;
            if (!ensure()) return false;
            value = m_buffer[m_at++];
            ++m_position;
            return true;
        }
        if (m_pendingAt >= m_pendingHave)
        {
            if (!decodeGroup()) return false;
        }
        value = m_pending[m_pendingAt++];
        return true;
    }

    bool readBytes(unsigned char* destination, std::size_t count)
    {
        for (std::size_t index = 0U; index < count; ++index)
        {
            if (!readByte(destination[index])) return false;
        }
        return true;
    }

    bool readWord(const std::size_t wordSize, const bool bigEndian, std::uint64_t& value)
    {
        unsigned char bytes[8]{};
        if (wordSize != 4U && wordSize != 8U) return false;
        if (!readBytes(bytes, wordSize)) return false;
        value = 0U;
        if (bigEndian)
        {
            for (std::size_t index = 0U; index < wordSize; ++index) value = (value << 8U) | bytes[index];
        }
        else
        {
            for (std::size_t index = wordSize; index > 0U; --index) value = (value << 8U) | bytes[index - 1U];
        }
        return true;
    }

private:
    bool ensure()
    {
        if (m_at < m_have) return true;
        if (m_position >= m_end) return false;
        const qint64 wanted = (std::min)(static_cast<qint64>(m_buffer.size()), m_end - m_position);
        if (!m_file.seek(m_position)) return false;
        const qint64 read = m_file.read(reinterpret_cast<char*>(m_buffer.data()), wanted);
        if (read <= 0) return false;
        m_have = static_cast<std::size_t>(read);
        m_at = 0U;
        return true;
    }

    bool nextBase64Char(unsigned char& value)
    {
        while (true)
        {
            if (!ensure()) return false;
            value = m_buffer[m_at++];
            ++m_position;
            if (m_skipWhitespace && (value == ' ' || value == '\t' || value == '\r' || value == '\n'))
            {
                continue;
            }
            return true;
        }
    }

    static int base64Value(const unsigned char character) noexcept
    {
        if (character >= 'A' && character <= 'Z') return character - 'A';
        if (character >= 'a' && character <= 'z') return character - 'a' + 26;
        if (character >= '0' && character <= '9') return character - '0' + 52;
        if (character == '+') return 62;
        if (character == '/') return 63;
        return -1;
    }

    bool decodeGroup()
    {
        unsigned char characters[4]{};
        for (int index = 0; index < 4; ++index)
        {
            if (!nextBase64Char(characters[index])) return false;
            if (characters[index] == '=') continue;
            if (base64Value(characters[index]) < 0) return false;
        }
        const int d0 = base64Value(characters[0]);
        const int d1 = base64Value(characters[1]);
        if (d0 < 0 || d1 < 0) return false;
        const bool pad2 = characters[2] == '=';
        const bool pad3 = characters[3] == '=';
        if (pad2 && !pad3) return false;
        m_pendingHave = 0U;
        m_pendingAt = 0U;
        auto push = [&](const int value) {
            m_pending[m_pendingHave++] = static_cast<unsigned char>(value);
        };
        push((d0 << 2) | (d1 >> 4));
        if (!pad2)
        {
            const int d2 = base64Value(characters[2]);
            if (d2 < 0) return false;
            push(((d1 & 0x0F) << 4) | (d2 >> 2));
            if (!pad3)
            {
                const int d3 = base64Value(characters[3]);
                if (d3 < 0) return false;
                push(((d2 & 0x03) << 6) | d3);
            }
        }
        return true;
    }

    QFile& m_file;
    qint64 m_end = 0;
    qint64 m_position = 0;
    bool m_base64 = false;
    bool m_skipWhitespace = false;
    std::array<unsigned char, 65536> m_buffer{};
    std::size_t m_at = 0U;
    std::size_t m_have = 0U;
    std::array<unsigned char, 3> m_pending{};
    std::size_t m_pendingAt = 0U;
    std::size_t m_pendingHave = 0U;
};


inline qint64 findLastClosingTag(QFile& file, const qint64 fileSize, const QByteArray& tag)
{
    const qint64 length = static_cast<qint64>(tag.size());
    if (fileSize < length) return -1;
    const qint64 windowStart = (std::max<qint64>)(0, fileSize - 65536);
    if (!file.seek(windowStart)) return -1;
    const QByteArray tail = file.read(fileSize - windowStart);
    const qsizetype index = tail.lastIndexOf(tag);
    return index >= 0 ? windowStart + index : -1;
}

inline bool decompressBlock(const Compressor compressor, const unsigned char* const input,
                            const std::size_t inputSize, unsigned char* const output,
                            const std::size_t outputSize)
{
    if (outputSize == 0U) return true;
    if (inputSize == 0U) return false;
    switch (compressor)
    {
    case Compressor::ZLib: {
        auto helper = vtkSmartPointer<vtkZLibDataCompressor>::New();
        return helper->Uncompress(input, inputSize, output, outputSize) == outputSize;
    }
    case Compressor::LZ4: {
        auto helper = vtkSmartPointer<vtkLZ4DataCompressor>::New();
        return helper->Uncompress(input, inputSize, output, outputSize) == outputSize;
    }
    case Compressor::LZMA: {
        auto helper = vtkSmartPointer<vtkLZMADataCompressor>::New();
        return helper->Uncompress(input, inputSize, output, outputSize) == outputSize;
    }
    default:
        return false;
    }
}

inline std::uint64_t maximumExpansion(const Compressor compressor) noexcept
{
    switch (compressor)
    {
    case Compressor::ZLib: return 1032U;
    case Compressor::LZ4: return 256U;
    case Compressor::LZMA: return 65536U;
    default: return 1U;
    }
}

inline bool encodedLengthFits(const std::uint64_t bytes, std::uint64_t& encoded) noexcept
{
    if (bytes > (std::numeric_limits<std::uint64_t>::max)() - 2U) return false;
    const std::uint64_t groups = (bytes + 2U) / 3U;
    if (groups > (std::numeric_limits<std::uint64_t>::max)() / 4U) return false;
    encoded = groups * 4U;
    return true;
}

inline void decodeWordBytes(const unsigned char* bytes, const std::size_t size,
                            const bool bigEndian, std::uint64_t& raw) noexcept
{
    raw = 0U;
    if (bigEndian)
    {
        for (std::size_t index = 0U; index < size; ++index) raw = (raw << 8U) | bytes[index];
    }
    else
    {
        for (std::size_t index = size; index > 0U; --index) raw = (raw << 8U) | bytes[index - 1U];
    }
}

inline bool validateVtkXmlFile(const QString& filePath, const QString& expectedType, Result& result)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return result.fail(QStringLiteral("The VTK XML file could not be opened."));
    }
    const qint64 fileSize = file.size();
    if (fileSize <= 0)
    {
        return result.fail(QStringLiteral("The VTK XML file is empty."));
    }
    Scanner scanner(file);
    bool sawRoot = false;
    bool rootClosed = false;
    bool sawPrimary = false;
    bool primaryOpen = false;
    bool sawAppended = false;
    bool appendedBase64 = true;
    qint64 appendedDataStart = -1;
    bool byteOrderBigEndian = false;
    std::size_t headerWordSize = 4U;
    Compressor compressor = Compressor::None;

    std::array<int, 6> wholeExtent{};
    std::array<bool, 3> wholeAxesEmpty{};
    bool wholeValid = false;
    std::uint64_t wholePointProduct = 0U;
    std::uint64_t wholeCellProduct = 0U;
    std::vector<PieceInfo> pieces;
    int activePiece = -1;
    int activeGroup = -1;
    int explicitPieceCount = 0;
    std::uint64_t sumExplicitPiecePoints = 0U;
    std::vector<ArrayInfo> arrays;
    std::vector<openElement> stack;

    const auto finishElement = [&](const openElement& frame) {
        if (frame.isGroup) activeGroup = frame.savedGroup;
        if (frame.isPiece) activePiece = frame.savedPiece;
        if (frame.isPrimary)
        {
            activePiece = frame.savedPiece;
            primaryOpen = false;
        }
        if (frame.isRoot) rootClosed = true;
    };

    bool stopScanning = false;
    while (!stopScanning)
    {
        char character = 0;
        if (!scanner.get(character))
        {
            break;
        }
        if (character != '<')
        {
            const qint64 characterPosition = scanner.position() - 1;
            if (stack.empty())
            {
                if (!isXmlSpace(character)) return result.fail(QStringLiteral("The VTK XML has text outside its root element."));
                continue;
            }
            openElement& top = stack.back();
            if (top.isArray)
            {
                ArrayInfo& info = arrays[top.arrayIndex];
                if (isXmlSpace(character))
                {
                    top.tokenActive = false;
                }
                else
                {
                    if (!top.tokenActive)
                    {
                        ++info.inlineTokenCount;
                        top.tokenActive = true;
                    }
                    ++info.inlineNonWhitespaceChars;
                    if (!info.hasNonWhitespace)
                    {
                        info.hasNonWhitespace = true;
                        info.firstNonWhitespace = characterPosition;
                    }
                    info.lastNonWhitespaceEnd = characterPosition + 1;
                    if (info.format == ArrayFormat::BinaryInline && info.base64GrammarOk)
                    {
                        const char value = character;
                        if (value == '=')
                        {
                            if (info.base64GroupPosition == 2)
                            {
                                info.base64NeedsSecondPad = true;
                                info.base64GroupPosition = 3;
                            }
                            else if (info.base64GroupPosition == 3)
                            {
                                info.base64NeedsSecondPad = false;
                                info.base64GroupPosition = 0;
                            }
                            else
                            {
                                info.base64GrammarOk = false;
                            }
                        }
                        else
                        {
                            const bool alphabet = (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z')
                                || (value >= '0' && value <= '9') || value == '+' || value == '/';
                            if (!alphabet) info.base64GrammarOk = false;
                            if (info.base64GroupPosition == 3)
                            {
                                if (info.base64NeedsSecondPad) info.base64GrammarOk = false;
                                info.base64NeedsSecondPad = false;
                                info.base64GroupPosition = 0;
                            }
                            else
                            {
                                ++info.base64GroupPosition;
                            }
                        }
                    }
                }
            }
            continue;
        }

        const qint64 tagPosition = scanner.position() - 1;
        char next = 0;
        if (!scanner.peek(next))
        {
            return result.fail(QStringLiteral("The VTK XML ends inside a tag."));
        }
        if (next == '?')
        {
            scanner.get(next);
            if (!skipProcessingInstruction(scanner, result)) return false;
            continue;
        }
        if (next == '!')
        {
            scanner.get(next);
            if (!scanner.get(next)) return result.fail(QStringLiteral("The VTK XML declaration is incomplete."));
            if (next == '-')
            {
                if (!scanner.get(next) || next != '-')
                {
                    return result.fail(QStringLiteral("The VTK XML comment is malformed."));
                }
                if (!skipComment(scanner, result)) return false;
            }
            else if (next == '[')
            {
                if (!scanner.readString("CDATA[")) return result.fail(QStringLiteral("The VTK XML declaration is malformed."));
                bool closed = false;
                char previous = 0;
                int brackets = 0;
                while (scanner.get(next))
                {
                    if (next == ']')
                    {
                        ++brackets;
                    }
                    else if (next == '>' && brackets >= 2)
                    {
                        closed = true;
                        break;
                    }
                    else
                    {
                        brackets = 0;
                        previous = next;
                    }
                }
                Q_UNUSED(previous);
                if (!closed) return result.fail(QStringLiteral("The VTK XML CDATA section is incomplete."));
            }
            else
            {
                bool closed = false;
                int brackets = 0;
                char value = next;
                while (true)
                {
                    if (value == '[') ++brackets;
                    else if (value == ']' && brackets > 0) --brackets;
                    else if (value == '>' && brackets == 0) { closed = true; break; }
                    if (!scanner.get(value)) break;
                }
                if (!closed) return result.fail(QStringLiteral("The VTK XML declaration is incomplete."));
            }
            continue;
        }
        if (next == '/')
        {
            scanner.get(next);
            std::string name;
            if (!parseEndTag(scanner, name, result)) return false;
            if (stack.empty() || stack.back().name != name)
            {
                return result.fail(QStringLiteral("The VTK XML closing tag does not match its element."));
            }
            const openElement frame = stack.back();
            stack.pop_back();
            finishElement(frame);
            continue;
        }

        std::string elementName;
        Attributes attributes;
        bool selfClosing = false;
        if (!parseStartTag(scanner, elementName, attributes, selfClosing, result)) return false;
        if (!sawRoot)
        {
            if (elementName != "VTKFile")
            {
                return result.fail(QStringLiteral("The VTK XML root element is not VTKFile."));
            }
            sawRoot = true;
            const std::string* const typeAttribute = findAttribute(attributes, "type");
            if (typeAttribute == nullptr || *typeAttribute != expectedType.toStdString())
            {
                return result.fail(QStringLiteral("The VTK XML root type does not match the selected reader."));
            }
            if (const std::string* const order = findAttribute(attributes, "byte_order"))
            {
                if (*order == "BigEndian") byteOrderBigEndian = true;
                else if (*order == "LittleEndian") byteOrderBigEndian = false;
                else return result.fail(QStringLiteral("The VTK XML byte_order is unsupported."));
            }
            if (const std::string* const headerType = findAttribute(attributes, "header_type"))
            {
                if (*headerType == "UInt32") headerWordSize = 4U;
                else if (*headerType == "UInt64") headerWordSize = 8U;
                else return result.fail(QStringLiteral("The VTK XML header_type is unsupported."));
            }
            if (const std::string* const compressorName = findAttribute(attributes, "compressor"))
            {
                if (*compressorName == "vtkZLibDataCompressor") compressor = Compressor::ZLib;
                else if (*compressorName == "vtkLZ4DataCompressor") compressor = Compressor::LZ4;
                else if (*compressorName == "vtkLZMADataCompressor") compressor = Compressor::LZMA;
                else return result.fail(QStringLiteral("The VTK XML compressor is unsupported."));
            }
            openElement frame;
            frame.name = elementName;
            frame.isRoot = true;
            if (selfClosing)
            {
                rootClosed = true;
            }
            else
            {
                stack.push_back(std::move(frame));
            }
            continue;
        }
        if (rootClosed)
        {
            return result.fail(QStringLiteral("The VTK XML has more than one root element."));
        }
        if (elementName == "AppendedData")
        {
            if (stack.size() != 1U || !stack.back().isRoot)
            {
                return result.fail(QStringLiteral("The VTK XML AppendedData element is misplaced."));
            }
            if (const std::string* const encoding = findAttribute(attributes, "encoding"))
            {
                if (*encoding == "raw") appendedBase64 = false;
                else if (*encoding == "base64") appendedBase64 = true;
                else return result.fail(QStringLiteral("The VTK XML AppendedData encoding is unsupported."));
            }
            else
            {
                appendedBase64 = true;
            }
            if (selfClosing)
            {
                appendedDataStart = scanner.position();
                sawAppended = true;
                stopScanning = true;
                continue;
            }
            char value = 0;
            bool foundUnderscore = false;
            while (scanner.get(value))
            {
                if (!isXmlSpace(value))
                {
                    foundUnderscore = value == '_';
                    break;
                }
            }
            if (!foundUnderscore)
            {
                return result.fail(QStringLiteral("The VTK XML AppendedData does not start with an underscore."));
            }
            appendedDataStart = scanner.position();
            sawAppended = true;
            stopScanning = true;
            continue;
        }

        openElement frame;
        frame.name = elementName;
        if (elementName == expectedType.toStdString() && stack.size() == 1U && stack.back().isRoot)
        {
            if (sawPrimary)
            {
                return result.fail(QStringLiteral("The VTK XML repeats its primary data element."));
            }
            sawPrimary = true;
            primaryOpen = true;
            frame.isPrimary = true;
            frame.savedPiece = activePiece;
            PieceInfo piece;
            piece.explicitPiece = false;
            if (expectedType == QStringLiteral("ImageData") || expectedType == QStringLiteral("StructuredGrid"))
            {
                if (!parseExtentAttribute(attributes, "WholeExtent", wholeExtent, result)) return false;
                if (!extentPointProduct(wholeExtent, wholePointProduct, result)) return false;
                for (int axis = 0; axis < 3; ++axis)
                {
                    wholeAxesEmpty[static_cast<std::size_t>(axis)] =
                        !(wholeExtent[2 * axis + 1] > wholeExtent[2 * axis]);
                }
                if (!extentCellProduct(wholeExtent, wholeAxesEmpty, wholeCellProduct, result)) return false;
                wholeValid = true;
                piece.structured = true;
                piece.pointCount = wholePointProduct;
                piece.cellCount = wholeCellProduct;
            }
            else
            {
                piece.polyData = true;
                std::int64_t points = 0;
                if (findAttribute(attributes, "NumberOfPoints") != nullptr)
                {
                    if (!attributeCount(attributes, "NumberOfPoints", true, points, result)) return false;
                    if (points < 0) return result.fail(QStringLiteral("The VTK XML PolyData NumberOfPoints is negative."));
                    piece.pointCount = static_cast<std::uint64_t>(points);
                    piece.hasPointCountAttribute = true;
                }
                const char* const groupNames[4] = {"NumberOfVerts", "NumberOfLines", "NumberOfStrips", "NumberOfPolys"};
                std::uint64_t totalCells = 0U;
                for (int group = 0; group < 4; ++group)
                {
                    std::int64_t count = 0;
                    if (findAttribute(attributes, groupNames[group]) != nullptr)
                    {
                        if (!attributeCount(attributes, groupNames[group], false, count, result)) return false;
                        if (count < 0) return result.fail(QStringLiteral("The VTK XML PolyData cell count is negative."));
                    }
                    piece.groupCounts[static_cast<std::size_t>(group)] = count;
                    if (totalCells > (std::numeric_limits<std::uint64_t>::max)() - static_cast<std::uint64_t>(count))
                    {
                        return result.fail(QStringLiteral("The VTK XML PolyData cell count overflows."));
                    }
                    totalCells += static_cast<std::uint64_t>(count);
                }
                if (totalCells > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                {
                    return result.fail(QStringLiteral("The VTK XML PolyData cell count is too large."));
                }
                piece.cellCount = totalCells;
            }
            pieces.push_back(std::move(piece));
            activePiece = static_cast<int>(pieces.size() - 1U);
        }
        else if (elementName == "Piece")
        {
            if (!primaryOpen || !sawPrimary)
            {
                return result.fail(QStringLiteral("The VTK XML Piece element is outside its dataset."));
            }
            frame.isPiece = true;
            frame.savedPiece = activePiece;
            PieceInfo piece;
            piece.explicitPiece = true;
            ++explicitPieceCount;
            if (expectedType == QStringLiteral("ImageData") || expectedType == QStringLiteral("StructuredGrid"))
            {
                std::array<int, 6> extent{};
                if (!parseExtentAttribute(attributes, "Extent", extent, result)) return false;
                if (!wholeValid) return result.fail(QStringLiteral("The VTK XML Piece has no WholeExtent."));
                for (int axis = 0; axis < 3; ++axis)
                {
                    if (extent[2 * axis] < wholeExtent[2 * axis] || extent[2 * axis + 1] > wholeExtent[2 * axis + 1])
                    {
                        return result.fail(QStringLiteral("The VTK XML Piece extent lies outside WholeExtent."));
                    }
                }
                std::uint64_t piecePoints = 0U;
                std::uint64_t pieceCells = 0U;
                if (!extentPointProduct(extent, piecePoints, result)) return false;
                if (!extentCellProduct(extent, wholeAxesEmpty, pieceCells, result)) return false;
                if (sumExplicitPiecePoints > (std::numeric_limits<std::uint64_t>::max)() - piecePoints)
                {
                    return result.fail(QStringLiteral("The VTK XML Piece point counts overflow."));
                }
                sumExplicitPiecePoints += piecePoints;
                piece.structured = true;
                piece.pointCount = piecePoints;
                piece.cellCount = pieceCells;
            }
            else
            {
                piece.polyData = true;
                std::int64_t points = 0;
                if (!attributeCount(attributes, "NumberOfPoints", true, points, result)) return false;
                if (points < 0) return result.fail(QStringLiteral("The VTK XML PolyData NumberOfPoints is negative."));
                piece.pointCount = static_cast<std::uint64_t>(points);
                piece.hasPointCountAttribute = true;
                const char* const groupNames[4] = {"NumberOfVerts", "NumberOfLines", "NumberOfStrips", "NumberOfPolys"};
                std::uint64_t totalCells = 0U;
                for (int group = 0; group < 4; ++group)
                {
                    std::int64_t count = 0;
                    if (findAttribute(attributes, groupNames[group]) != nullptr)
                    {
                        if (!attributeCount(attributes, groupNames[group], false, count, result)) return false;
                        if (count < 0) return result.fail(QStringLiteral("The VTK XML PolyData cell count is negative."));
                    }
                    piece.groupCounts[static_cast<std::size_t>(group)] = count;
                    if (totalCells > (std::numeric_limits<std::uint64_t>::max)() - static_cast<std::uint64_t>(count))
                    {
                        return result.fail(QStringLiteral("The VTK XML PolyData cell count overflows."));
                    }
                    totalCells += static_cast<std::uint64_t>(count);
                }
                if (totalCells > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                {
                    return result.fail(QStringLiteral("The VTK XML PolyData cell count is too large."));
                }
                piece.cellCount = totalCells;
            }
            pieces.push_back(std::move(piece));
            activePiece = static_cast<int>(pieces.size() - 1U);
        }
        else if (elementName == "Verts" || elementName == "Lines" || elementName == "Strips" || elementName == "Polys")
        {
            if (activePiece < 0 || !pieces[static_cast<std::size_t>(activePiece)].polyData)
            {
                return result.fail(QStringLiteral("The VTK XML cell element is outside a PolyData piece."));
            }
            frame.isGroup = true;
            frame.savedGroup = activeGroup;
            activeGroup = elementName == "Verts" ? 0 : elementName == "Lines" ? 1
                : elementName == "Strips" ? 2 : 3;
        }
        else if (elementName == "Points")
        {
            if (activePiece < 0)
            {
                return result.fail(QStringLiteral("The VTK XML Points element is outside a piece."));
            }
            PieceInfo& piece = pieces[static_cast<std::size_t>(activePiece)];
            if (piece.hasPointsElement)
            {
                return result.fail(QStringLiteral("The VTK XML piece repeats its Points element."));
            }
            piece.hasPointsElement = true;
            frame.isPoints = true;
        }
        else if (elementName == "DataArray" || elementName == "Array")
        {
            if (activePiece < 0 && !primaryOpen)
            {
                return result.fail(QStringLiteral("The VTK XML array is outside its dataset."));
            }
            for (const openElement& ancestor : stack)
            {
                if (ancestor.isArray)
                {
                    return result.fail(QStringLiteral("The VTK XML contains a nested array element."));
                }
            }
            std::string container;
            for (auto iterator = stack.rbegin(); iterator != stack.rend(); ++iterator)
            {
                if (iterator->name == "FieldData" || iterator->name == "PointData" || iterator->name == "CellData"
                    || iterator->name == "Points" || iterator->name == "Verts" || iterator->name == "Lines"
                    || iterator->name == "Strips" || iterator->name == "Polys")
                {
                    container = iterator->name;
                    break;
                }
            }
            if (container.empty())
            {
                return result.fail(QStringLiteral("The VTK XML array has an unknown data section."));
            }
            ArrayInfo info;
            if (const std::string* const nameAttribute = findAttribute(attributes, "Name"))
            {
                info.name = *nameAttribute;
            }
            const std::string* const typeText = findAttribute(attributes, "type");
            if (typeText == nullptr)
            {
                return result.fail(QStringLiteral("The VTK XML array is missing its type."));
            }
            info.type = parseDataType(*typeText);
            if (info.type == DataType::Invalid)
            {
                return result.fail(QStringLiteral("The VTK XML array type %1 is unsupported.").arg(QString::fromStdString(*typeText)));
            }
            info.typeSize = dataTypeSize(info.type);
            info.isString = info.type == DataType::String;
            info.isBit = info.type == DataType::Bit;
            std::int64_t components = 1;
            if (findAttribute(attributes, "NumberOfComponents") != nullptr)
            {
                if (!attributeCount(attributes, "NumberOfComponents", false, components, result)) return false;
                const std::uint64_t fileBound = static_cast<std::uint64_t>((std::max<qint64>)(1, fileSize));
                if (components <= 0 || components > (std::numeric_limits<int>::max)()
                    || static_cast<std::uint64_t>(components) > fileBound)
                {
                    return result.fail(QStringLiteral("The VTK XML NumberOfComponents is invalid or unbounded."));
                }
            }
            info.components = components;
            if (info.isString && components != 1)
            {
                return result.fail(QStringLiteral("The VTK XML string array must have one component."));
            }
            std::int64_t numberOfTuplesAttribute = 0;
            const bool hasTuplesAttribute = findAttribute(attributes, "NumberOfTuples") != nullptr;
            if (hasTuplesAttribute)
            {
                if (!attributeCount(attributes, "NumberOfTuples", true, numberOfTuplesAttribute, result)) return false;
                if (numberOfTuplesAttribute < 0)
                {
                    return result.fail(QStringLiteral("The VTK XML NumberOfTuples is negative."));
                }
            }
            const std::string* const formatText = findAttribute(attributes, "format");
            ArrayFormat format = ArrayFormat::Ascii;
            if (formatText != nullptr)
            {
                if (*formatText == "ascii") format = ArrayFormat::Ascii;
                else if (*formatText == "binary") format = ArrayFormat::BinaryInline;
                else if (*formatText == "appended") format = ArrayFormat::Appended;
                else return result.fail(QStringLiteral("The VTK XML array format is unsupported."));
            }
            std::int64_t offset = 0;
            const std::string* const offsetText = findAttribute(attributes, "offset");
            if (offsetText != nullptr)
            {
                if (!parseSignedInteger(*offsetText, offset) || offset < 0)
                {
                    return result.fail(QStringLiteral("The VTK XML array offset is invalid."));
                }
                if (formatText != nullptr && format != ArrayFormat::Appended)
                {
                    return result.fail(QStringLiteral("The VTK XML array combines an offset with a non-appended format."));
                }
                format = ArrayFormat::Appended;
                info.hasOffset = true;
                info.offset = offset;
            }
            else if (format == ArrayFormat::Appended)
            {
                return result.fail(QStringLiteral("The VTK XML appended array has no offset."));
            }
            info.format = format;

            const std::size_t arrayIndex = arrays.size();
            if (container == "FieldData")
            {
                info.role = ArrayRole::Normal;
                info.tupleCount = hasTuplesAttribute ? numberOfTuplesAttribute : 0;
            }
            else if (container == "PointData" || container == "CellData")
            {
                if (activePiece < 0)
                {
                    return result.fail(QStringLiteral("The VTK XML point or cell array is outside a piece."));
                }
                const PieceInfo& piece = pieces[static_cast<std::size_t>(activePiece)];
                const std::uint64_t tuples = container == "PointData" ? piece.pointCount : piece.cellCount;
                if (tuples > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                {
                    return result.fail(QStringLiteral("The VTK XML array tuple count is too large."));
                }
                info.role = ArrayRole::Normal;
                info.tupleCount = static_cast<std::int64_t>(tuples);
            }
            else if (container == "Points")
            {
                if (activePiece < 0)
                {
                    return result.fail(QStringLiteral("The VTK XML Points array is outside a piece."));
                }
                PieceInfo& piece = pieces[static_cast<std::size_t>(activePiece)];
                if (info.components != 3)
                {
                    return result.fail(QStringLiteral("The VTK XML Points array must have three components."));
                }
                if (info.isString || info.isBit)
                {
                    return result.fail(QStringLiteral("The VTK XML Points array type is unsupported."));
                }
                if (piece.pointCount > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                {
                    return result.fail(QStringLiteral("The VTK XML Points tuple count is too large."));
                }
                ++piece.pointsArrayCount;
                if (piece.pointsArrayCount > 1)
                {
                    return result.fail(QStringLiteral("The VTK XML piece contains multiple Points arrays."));
                }
                info.role = ArrayRole::Points;
                info.tupleCount = static_cast<std::int64_t>(piece.pointCount);
            }
            else
            {
                if (activePiece < 0 || activeGroup < 0)
                {
                    return result.fail(QStringLiteral("The VTK XML cell array is outside a piece cell section."));
                }
                PieceInfo& piece = pieces[static_cast<std::size_t>(activePiece)];
                GroupState& group = piece.groups[static_cast<std::size_t>(activeGroup)];
                if (!isIntegerType(info.type) || info.components != 1)
                {
                    return result.fail(QStringLiteral("The VTK XML cell array must be an integer array with one component."));
                }
                if (info.name == "offsets")
                {
                    if (group.offsetsArray >= 0)
                    {
                        return result.fail(QStringLiteral("The VTK XML cell section repeats its offsets array."));
                    }
                    group.offsetsArray = static_cast<int>(arrayIndex);
                    info.role = ArrayRole::Offsets;
                    info.tupleCount = piece.groupCounts[static_cast<std::size_t>(activeGroup)];
                }
                else if (info.name == "connectivity")
                {
                    if (group.connectivityArray >= 0)
                    {
                        return result.fail(QStringLiteral("The VTK XML cell section repeats its connectivity array."));
                    }
                    group.connectivityArray = static_cast<int>(arrayIndex);
                    info.role = ArrayRole::Connectivity;
                    info.tupleCount = 0;
                }
                else
                {
                    return result.fail(QStringLiteral("The VTK XML cell section contains an unknown array."));
                }
            }

            if (info.role == ArrayRole::Connectivity)
            {
                info.expectedKnown = false;
                info.expectedBytes = 0U;
            }
            else if (info.isString)
            {
                info.expectedKnown = false;
                info.expectedBytes = 0U;
            }
            else
            {
                const std::uint64_t tupleCount = static_cast<std::uint64_t>(info.tupleCount);
                std::uint64_t values = 0U;
                if (!checkedMul(tupleCount, static_cast<std::uint64_t>(info.components), values))
                {
                    return result.fail(QStringLiteral("The VTK XML array value count overflows."));
                }
                std::uint64_t bytes = 0U;
                if (info.isBit)
                {
                    if (values > (std::numeric_limits<std::uint64_t>::max)() - 7U) return result.fail(QStringLiteral("The VTK XML bit array size overflows."));
                    bytes = (values + 7U) / 8U;
                }
                else
                {
                    if (!checkedMul(values, static_cast<std::uint64_t>(info.typeSize), bytes))
                    {
                        return result.fail(QStringLiteral("The VTK XML array byte size overflows."));
                    }
                }
                if (bytes > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()))
                {
                    return result.fail(QStringLiteral("The VTK XML array exceeds addressable memory."));
                }
                if (info.role == ArrayRole::Offsets && bytes != values * info.typeSize)
                {
                    return result.fail(QStringLiteral("The VTK XML offsets array size is invalid."));
                }
                info.expectedKnown = true;
                info.expectedBytes = bytes;
            }
            frame.isArray = true;
            frame.arrayIndex = arrayIndex;
            arrays.push_back(std::move(info));
        }

        if (!stack.empty() && stack.back().isArray)
        {
            stack.back().tokenActive = false;
        }
        if (selfClosing)
        {
            finishElement(frame);
        }
        else
        {
            stack.push_back(std::move(frame));
        }
    }

    if (!sawRoot || !sawPrimary)
    {
        return result.fail(QStringLiteral("The VTK XML file has no primary dataset."));
    }
    if (!sawAppended)
    {
        if (!stack.empty() || !rootClosed)
        {
            return result.fail(QStringLiteral("The VTK XML file is truncated or incomplete."));
        }
        for (const ArrayInfo& info : arrays)
        {
            if (info.format == ArrayFormat::Appended)
            {
                return result.fail(QStringLiteral("The VTK XML array is appended but the file has no AppendedData section."));
            }
        }
    }

    QFile source(filePath);
    if (!source.open(QIODevice::ReadOnly))
    {
        return result.fail(QStringLiteral("The VTK XML file could not be reopened."));
    }
    qint64 appendedRegionEnd = fileSize;
    if (sawAppended)
    {
        if (appendedDataStart < 0 || appendedDataStart > fileSize)
        {
            return result.fail(QStringLiteral("The VTK XML AppendedData section is invalid."));
        }
        const qint64 closing = findLastClosingTag(source, fileSize, QByteArray("</AppendedData>"));
        if (closing >= 0)
        {
            if (closing < appendedDataStart)
            {
                return result.fail(QStringLiteral("The VTK XML AppendedData closing tag is misplaced."));
            }
            appendedRegionEnd = closing;
        }
        for (const ArrayInfo& info : arrays)
        {
            if (info.format == ArrayFormat::Appended && !info.hasOffset)
            {
                return result.fail(QStringLiteral("The VTK XML appended array is missing its offset."));
            }
        }
    }

    const auto maxExpansionFits = [&](const std::uint64_t uncompressed,
                                      const std::uint64_t compressed) -> bool {
        const std::uint64_t expansion = maximumExpansion(compressor);
        if (compressed == 0U) return uncompressed == 0U;
        if (compressed > (std::numeric_limits<std::uint64_t>::max)() / expansion) return true;
        return uncompressed <= compressed * expansion;
    };

    const auto validateBinaryArray = [&](ArrayInfo& info, const qint64 startPos, const qint64 endPos,
                                         const bool base64, const bool skipWhitespace,
                                         const bool inlineData) -> bool {
        DataStream stream(source, startPos, endPos, base64, skipWhitespace);
        const std::uint64_t availableRaw = endPos > startPos
            ? static_cast<std::uint64_t>(endPos - startPos) : 0U;
        const auto failArray = [&](const QString& reason) {
            return result.fail(QStringLiteral("The VTK XML array %1 %2")
                                   .arg(QString::fromStdString(info.name), reason));
        };
        std::uint64_t blockExtent = 0U;
        std::uint64_t totalUncompressed = 0U;
        std::uint64_t sumCompressed = 0U;
        std::uint64_t headerBytes = 0U;
        std::uint64_t numBlocks = 0U;
        std::uint64_t blockSize = 0U;
        std::uint64_t lastBlockSize = 0U;
        std::vector<std::uint64_t> compressedSizes;
        const bool compressed = compressor != Compressor::None;

        if (compressed)
        {
            if (!stream.readWord(headerWordSize, byteOrderBigEndian, numBlocks))
            {
                return failArray(QStringLiteral("is truncated in its compression header."));
            }
            if (numBlocks > (std::numeric_limits<std::uint64_t>::max)() - 3U)
            {
                return failArray(QStringLiteral("has an overflowing compression header."));
            }
            if (!checkedMul(numBlocks + 3U, headerWordSize, headerBytes))
            {
                return failArray(QStringLiteral("has an overflowing compression header."));
            }
            std::uint64_t headerEncoded = headerBytes;
            if (base64 && !encodedLengthFits(headerBytes, headerEncoded))
            {
                return failArray(QStringLiteral("has an overflowing compression header."));
            }
            if (headerEncoded > availableRaw)
            {
                return failArray(QStringLiteral("has a compression header larger than the stored data."));
            }
            if (!stream.readWord(headerWordSize, byteOrderBigEndian, blockSize)
                || !stream.readWord(headerWordSize, byteOrderBigEndian, lastBlockSize))
            {
                return failArray(QStringLiteral("is truncated in its compression header."));
            }
            if (lastBlockSize > blockSize)
            {
                return failArray(QStringLiteral("has an invalid compression block size."));
            }
            if (numBlocks == 0U)
            {
                if (lastBlockSize != 0U)
                {
                    return failArray(QStringLiteral("has an invalid compression block count."));
                }
                totalUncompressed = 0U;
            }
            else
            {
                if (blockSize == 0U)
                {
                    return failArray(QStringLiteral("has a zero compression block size."));
                }
                if (lastBlockSize == 0U)
                {
                    if (!checkedMul(numBlocks, blockSize, totalUncompressed))
                    {
                        return failArray(QStringLiteral("has an overflowing compression size."));
                    }
                }
                else
                {
                    std::uint64_t fullBlocks = 0U;
                    if (!checkedMul(numBlocks - 1U, blockSize, fullBlocks)
                        || fullBlocks > (std::numeric_limits<std::uint64_t>::max)() - lastBlockSize)
                    {
                        return failArray(QStringLiteral("has an overflowing compression size."));
                    }
                    totalUncompressed = fullBlocks + lastBlockSize;
                }
            }
            compressedSizes.resize(static_cast<std::size_t>(numBlocks));
            for (std::uint64_t block = 0U; block < numBlocks; ++block)
            {
                std::uint64_t size = 0U;
                if (!stream.readWord(headerWordSize, byteOrderBigEndian, size))
                {
                    return failArray(QStringLiteral("is truncated in its compression size table."));
                }
                if (size == 0U)
                {
                    return failArray(QStringLiteral("has a zero compressed block size."));
                }
                if (sumCompressed > (std::numeric_limits<std::uint64_t>::max)() - size)
                {
                    return failArray(QStringLiteral("has an overflowing compressed size."));
                }
                sumCompressed += size;
                compressedSizes[static_cast<std::size_t>(block)] = size;
            }
            std::uint64_t headerEncodedCheck = headerBytes;
            std::uint64_t payloadEncoded = sumCompressed;
            if (base64)
            {
                if (!encodedLengthFits(headerBytes, headerEncodedCheck)
                    || !encodedLengthFits(sumCompressed, payloadEncoded)
                    || headerEncodedCheck > (std::numeric_limits<std::uint64_t>::max)() - payloadEncoded)
                {
                    return failArray(QStringLiteral("has an overflowing compressed block extent."));
                }
                blockExtent = headerEncodedCheck + payloadEncoded;
            }
            else
            {
                if (headerBytes > (std::numeric_limits<std::uint64_t>::max)() - sumCompressed)
                {
                    return failArray(QStringLiteral("has an overflowing compressed block extent."));
                }
                blockExtent = headerBytes + sumCompressed;
            }
            if (blockExtent > availableRaw)
            {
                return failArray(QStringLiteral("declares compressed data past the stored block."));
            }
            if (!maxExpansionFits(totalUncompressed, sumCompressed))
            {
                return failArray(QStringLiteral("declares an implausible compression ratio."));
            }
        }
        else
        {
            std::uint64_t rsize = 0U;
            if (!stream.readWord(headerWordSize, byteOrderBigEndian, rsize))
            {
                return failArray(QStringLiteral("is truncated in its data header."));
            }
            headerBytes = headerWordSize;
            totalUncompressed = rsize;
            if (base64)
            {
                if (headerBytes > (std::numeric_limits<std::uint64_t>::max)() - rsize)
                {
                    return failArray(QStringLiteral("has an overflowing data header."));
                }
                const std::uint64_t totalBytes = headerBytes + rsize;
                if (!encodedLengthFits(totalBytes, blockExtent))
                {
                    return failArray(QStringLiteral("has an overflowing data block extent."));
                }
            }
            else
            {
                if (headerBytes > (std::numeric_limits<std::uint64_t>::max)() - rsize)
                {
                    return failArray(QStringLiteral("has an overflowing data header."));
                }
                blockExtent = headerBytes + rsize;
            }
            if (blockExtent > availableRaw)
            {
                return failArray(QStringLiteral("declares data past the stored block."));
            }
        }

        if (info.role == ArrayRole::Connectivity)
        {
            if (info.typeSize == 0U || totalUncompressed % info.typeSize != 0U)
            {
                return failArray(QStringLiteral("has an invalid connectivity size."));
            }
            info.connectivityAvailable = totalUncompressed / info.typeSize;
        }
        else if (info.isString)
        {
            if (info.tupleCount == 0)
            {
                if (totalUncompressed != 0U)
                {
                    return failArray(QStringLiteral("has unexpected string data."));
                }
            }
            else if (totalUncompressed < static_cast<std::uint64_t>(info.tupleCount))
            {
                return failArray(QStringLiteral("is too short for its declared strings."));
            }
        }
        else if (totalUncompressed != info.expectedBytes)
        {
            return failArray(QStringLiteral("size does not match its declared tuple and component counts."));
        }

        if (inlineData)
        {
            if (blockExtent != static_cast<std::uint64_t>(info.inlineNonWhitespaceChars))
            {
                return failArray(QStringLiteral("does not match its inline base64 block framing."));
            }
        }
        else
        {
            info.appendedExtent = blockExtent;
        }

        if (info.role == ArrayRole::Offsets)
        {
            const std::uint64_t expectedValues = static_cast<std::uint64_t>(info.tupleCount);
            std::uint64_t valueCount = 0U;
            std::uint64_t previous = 0U;
            std::uint64_t last = 0U;
            unsigned char valueBytes[8]{};
            std::size_t valuePosition = 0U;
            bool valuesValid = true;
            const auto consumeValueBytes = [&](const unsigned char* const bytes, const std::size_t count) -> bool {
                if (!valuesValid) return false;
                for (std::size_t index = 0U; index < count; ++index)
                {
                    valueBytes[valuePosition++] = bytes[index];
                    if (valuePosition == info.typeSize)
                    {
                        valuePosition = 0U;
                        std::uint64_t raw = 0U;
                        decodeWordBytes(valueBytes, info.typeSize, byteOrderBigEndian, raw);
                        std::uint64_t magnitude = raw;
                        bool negative = false;
                        if (isSignedType(info.type))
                        {
                            if (info.typeSize == 8U)
                            {
                                const std::int64_t signedValue = static_cast<std::int64_t>(raw);
                                negative = signedValue < 0;
                                magnitude = negative
                                    ? static_cast<std::uint64_t>(-(signedValue + 1)) + 1U
                                    : static_cast<std::uint64_t>(signedValue);
                            }
                            else
                            {
                                const unsigned int bits = static_cast<unsigned int>(info.typeSize * 8U);
                                if ((raw >> (bits - 1U)) != 0U)
                                {
                                    negative = true;
                                    const std::uint64_t extended = raw | ~((std::uint64_t(1U) << bits) - 1U);
                                    const std::int64_t signedValue = static_cast<std::int64_t>(extended);
                                    magnitude = static_cast<std::uint64_t>(-(signedValue + 1)) + 1U;
                                }
                            }
                        }
                        if (negative || valueCount >= expectedValues
                            || (valueCount > 0U && magnitude < previous))
                        {
                            valuesValid = false;
                            return false;
                        }
                        previous = magnitude;
                        last = magnitude;
                        ++valueCount;
                    }
                }
                return true;
            };
            if (compressed)
            {
                for (std::uint64_t block = 0U; block < numBlocks; ++block)
                {
                    const std::uint64_t compressedSize = compressedSizes[static_cast<std::size_t>(block)];
                    const std::uint64_t uncompressedSize = (lastBlockSize != 0U && block == numBlocks - 1U)
                        ? lastBlockSize : blockSize;
                    if (compressedSize > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)())
                        || uncompressedSize > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()))
                    {
                        return failArray(QStringLiteral("has an oversized compression block."));
                    }
                    std::vector<unsigned char> compressedData(static_cast<std::size_t>(compressedSize));
                    if (!stream.readBytes(compressedData.data(), compressedData.size()))
                    {
                        return failArray(QStringLiteral("is truncated in its compressed payload."));
                    }
                    std::vector<unsigned char> uncompressedData(static_cast<std::size_t>(uncompressedSize));
                    if (!decompressBlock(compressor, compressedData.data(), compressedData.size(),
                                         uncompressedData.data(), uncompressedData.size()))
                    {
                        return failArray(QStringLiteral("could not be decompressed."));
                    }
                    if (!consumeValueBytes(uncompressedData.data(), uncompressedData.size())) break;
                }
            }
            else
            {
                std::vector<unsigned char> chunk(4096);
                std::uint64_t left = totalUncompressed;
                while (left > 0U && valuesValid)
                {
                    const std::size_t part = static_cast<std::size_t>((std::min<std::uint64_t>)(left, chunk.size()));
                    if (!stream.readBytes(chunk.data(), part))
                    {
                        return failArray(QStringLiteral("is truncated in its payload."));
                    }
                    if (!consumeValueBytes(chunk.data(), part)) break;
                    left -= part;
                }
                if (left != 0U && valuesValid)
                {
                    return failArray(QStringLiteral("is truncated in its payload."));
                }
            }
            if (!valuesValid || valuePosition != 0U || valueCount != expectedValues)
            {
                return failArray(QStringLiteral("has invalid offsets."));
            }
            info.offsetLast = expectedValues == 0U ? 0U : last;
            info.offsetsValid = true;
        }
        else if (info.isString)
        {
            std::uint64_t nulCount = 0U;
            unsigned char lastByte = 1U;
            bool stringValid = true;
            const auto consumeStringBytes = [&](const unsigned char* const bytes, const std::size_t count) -> bool {
                for (std::size_t index = 0U; index < count; ++index)
                {
                    if (bytes[index] == 0U)
                    {
                        ++nulCount;
                        if (nulCount > static_cast<std::uint64_t>(info.tupleCount))
                        {
                            stringValid = false;
                            return false;
                        }
                    }
                    lastByte = bytes[index];
                }
                return true;
            };
            if (compressed)
            {
                for (std::uint64_t block = 0U; block < numBlocks; ++block)
                {
                    const std::uint64_t compressedSize = compressedSizes[static_cast<std::size_t>(block)];
                    const std::uint64_t uncompressedSize = (lastBlockSize != 0U && block == numBlocks - 1U)
                        ? lastBlockSize : blockSize;
                    if (compressedSize > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)())
                        || uncompressedSize > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()))
                    {
                        return failArray(QStringLiteral("has an oversized compression block."));
                    }
                    std::vector<unsigned char> compressedData(static_cast<std::size_t>(compressedSize));
                    if (!stream.readBytes(compressedData.data(), compressedData.size()))
                    {
                        return failArray(QStringLiteral("is truncated in its compressed payload."));
                    }
                    std::vector<unsigned char> uncompressedData(static_cast<std::size_t>(uncompressedSize));
                    if (!decompressBlock(compressor, compressedData.data(), compressedData.size(),
                                         uncompressedData.data(), uncompressedData.size()))
                    {
                        return failArray(QStringLiteral("could not be decompressed."));
                    }
                    if (!consumeStringBytes(uncompressedData.data(), uncompressedData.size())) break;
                }
            }
            else
            {
                std::vector<unsigned char> chunk(4096);
                std::uint64_t left = totalUncompressed;
                while (left > 0U && stringValid)
                {
                    const std::size_t part = static_cast<std::size_t>((std::min<std::uint64_t>)(left, chunk.size()));
                    if (!stream.readBytes(chunk.data(), part))
                    {
                        return failArray(QStringLiteral("is truncated in its payload."));
                    }
                    if (!consumeStringBytes(chunk.data(), part)) break;
                    left -= part;
                }
                if (left != 0U && stringValid)
                {
                    return failArray(QStringLiteral("is truncated in its payload."));
                }
            }
            if (!stringValid
                || (info.tupleCount == 0 ? totalUncompressed != 0U
                                         : (nulCount != static_cast<std::uint64_t>(info.tupleCount) || lastByte != 0U)))
            {
                return failArray(QStringLiteral("does not have complete NUL-terminated string framing."));
            }
        }
        return true;
    };

    for (ArrayInfo& info : arrays)
    {
        if (info.format == ArrayFormat::Ascii)
        {
            const auto failArray = [&](const QString& reason) {
                return result.fail(QStringLiteral("The VTK XML array %1 %2")
                                       .arg(QString::fromStdString(info.name), reason));
            };
            if (info.role == ArrayRole::Connectivity)
            {
                info.connectivityAvailable = static_cast<std::uint64_t>(info.inlineTokenCount);
                continue;
            }
            if (info.role == ArrayRole::Offsets)
            {
                const std::uint64_t expectedValues = static_cast<std::uint64_t>(info.tupleCount);
                if (static_cast<std::uint64_t>(info.inlineTokenCount) < expectedValues)
                {
                    return failArray(QStringLiteral("has fewer offsets than its declared tuples."));
                }
                if (expectedValues == 0U)
                {
                    info.offsetLast = 0U;
                    info.offsetsValid = true;
                    continue;
                }
                if (!info.hasNonWhitespace || info.lastNonWhitespaceEnd <= info.firstNonWhitespace)
                {
                    return failArray(QStringLiteral("has no offset values."));
                }
                DataStream stream(source, info.firstNonWhitespace, info.lastNonWhitespaceEnd, false, false);
                std::uint64_t previous = 0U;
                std::uint64_t last = 0U;
                for (std::uint64_t index = 0U; index < expectedValues; ++index)
                {
                    std::string token;
                    while (true)
                    {
                        unsigned char value = 0;
                        if (!stream.readByte(value)) break;
                        if (isXmlSpace(static_cast<char>(value))) continue;
                        token.push_back(static_cast<char>(value));
                        while (stream.readByte(value))
                        {
                            if (isXmlSpace(static_cast<char>(value))) break;
                            token.push_back(static_cast<char>(value));
                        }
                        break;
                    }
                    if (token.empty())
                    {
                        return failArray(QStringLiteral("has too few ASCII offsets."));
                    }
                    std::uint64_t magnitude = 0U;
                    if (isSignedType(info.type))
                    {
                        std::int64_t signedValue = 0;
                        if (!parseSignedInteger(token, signedValue) || signedValue < 0)
                        {
                            return failArray(QStringLiteral("has an invalid ASCII offset."));
                        }
                        magnitude = static_cast<std::uint64_t>(signedValue);
                    }
                    else if (!parseUnsignedInteger(token, magnitude))
                    {
                        return failArray(QStringLiteral("has an invalid ASCII offset."));
                    }
                    if (index > 0U && magnitude < previous)
                    {
                        return failArray(QStringLiteral("has non-monotonic offsets."));
                    }
                    previous = magnitude;
                    last = magnitude;
                }
                info.offsetLast = last;
                info.offsetsValid = true;
                continue;
            }
            if (info.isString)
            {
                if (static_cast<std::uint64_t>(info.inlineTokenCount) < static_cast<std::uint64_t>(info.tupleCount))
                {
                    return failArray(QStringLiteral("has fewer string tokens than declared tuples."));
                }
            }
            else if (!info.isBit)
            {
                const std::uint64_t required = static_cast<std::uint64_t>(info.tupleCount)
                    * static_cast<std::uint64_t>(info.components);
                if (static_cast<std::uint64_t>(info.inlineTokenCount) < required)
                {
                    return failArray(QStringLiteral("has fewer ASCII values than declared."));
                }
            }
            else
            {
                const std::uint64_t required = static_cast<std::uint64_t>(info.tupleCount)
                    * static_cast<std::uint64_t>(info.components);
                if (static_cast<std::uint64_t>(info.inlineTokenCount) < required)
                {
                    return failArray(QStringLiteral("has fewer ASCII bit values than declared."));
                }
            }
            continue;
        }

        // Binary inline and appended arrays.
        if (info.format == ArrayFormat::BinaryInline)
        {
            if (!info.base64GrammarOk || info.base64GroupPosition != 0 || info.base64NeedsSecondPad)
            {
                return result.fail(QStringLiteral("The VTK XML array %1 has invalid base64 framing.")
                                       .arg(QString::fromStdString(info.name)));
            }
            if (!info.hasNonWhitespace || info.lastNonWhitespaceEnd <= info.firstNonWhitespace)
            {
                return result.fail(QStringLiteral("The VTK XML array %1 has no inline binary data.")
                                       .arg(QString::fromStdString(info.name)));
            }
            if (!validateBinaryArray(info, info.firstNonWhitespace, info.lastNonWhitespaceEnd,
                                     true, true, true))
            {
                return false;
            }
        }
        else
        {
            if (!sawAppended || appendedDataStart < 0)
            {
                return result.fail(QStringLiteral("The VTK XML appended array %1 has no AppendedData section.")
                                       .arg(QString::fromStdString(info.name)));
            }
            const qint64 regionEnd = appendedRegionEnd;
            const qint64 regionSize = regionEnd - appendedDataStart;
            if (info.offset < 0 || info.offset > regionSize)
            {
                return result.fail(QStringLiteral("The VTK XML array %1 offset lies outside AppendedData.")
                                       .arg(QString::fromStdString(info.name)));
            }
            if (appendedBase64 && (info.offset % 4) != 0)
            {
                return result.fail(QStringLiteral("The VTK XML array %1 has a misaligned base64 offset.")
                                       .arg(QString::fromStdString(info.name)));
            }
            if (!validateBinaryArray(info, appendedDataStart + info.offset, regionEnd,
                                     appendedBase64, false, false))
            {
                return false;
            }
        }
    }

    if (sawAppended)
    {
        const qint64 regionSize = appendedRegionEnd - appendedDataStart;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> blocks;
        for (const ArrayInfo& info : arrays)
        {
            if (info.format != ArrayFormat::Appended) continue;
            const std::uint64_t offset = static_cast<std::uint64_t>(info.offset);
            const std::uint64_t extent = info.appendedExtent;
            if (extent > static_cast<std::uint64_t>(regionSize)
                || offset > static_cast<std::uint64_t>(regionSize) - extent)
            {
                return result.fail(QStringLiteral("The VTK XML appended array %1 extends past AppendedData.")
                                       .arg(QString::fromStdString(info.name)));
            }
            blocks.emplace_back(offset, extent);
        }
        std::sort(blocks.begin(), blocks.end());
        std::uint64_t previousEnd = 0U;
        for (const auto& block : blocks)
        {
            if (block.first < previousEnd)
            {
                return result.fail(QStringLiteral("The VTK XML appended arrays overlap or share a corrupt offset."));
            }
            previousEnd = block.first + block.second;
        }
    }

    std::vector<int> activePieces;
    if (explicitPieceCount > 0)
    {
        for (std::size_t index = 0U; index < pieces.size(); ++index)
        {
            if (pieces[index].explicitPiece) activePieces.push_back(static_cast<int>(index));
        }
        if ((expectedType == QStringLiteral("ImageData") || expectedType == QStringLiteral("StructuredGrid"))
            && sumExplicitPiecePoints != wholePointProduct)
        {
            return result.fail(QStringLiteral("The VTK XML Piece extents do not cover the declared WholeExtent."));
        }
    }
    else
    {
        for (std::size_t index = 0U; index < pieces.size(); ++index)
        {
            if (!pieces[index].explicitPiece) activePieces.push_back(static_cast<int>(index));
        }
    }

    for (const int pieceIndex : activePieces)
    {
        PieceInfo& piece = pieces[static_cast<std::size_t>(pieceIndex)];
        if (piece.polyData)
        {
            if (!piece.explicitPiece && !piece.hasPointCountAttribute)
            {
                return result.fail(QStringLiteral("The VTK XML PolyData piece is missing NumberOfPoints."));
            }
            for (int group = 0; group < 4; ++group)
            {
                GroupState& state = piece.groups[static_cast<std::size_t>(group)];
                const std::int64_t count = piece.groupCounts[static_cast<std::size_t>(group)];
                if (state.offsetsArray >= 0 && state.connectivityArray >= 0)
                {
                    const ArrayInfo& offsets = arrays[static_cast<std::size_t>(state.offsetsArray)];
                    const ArrayInfo& connectivity = arrays[static_cast<std::size_t>(state.connectivityArray)];
                    if (offsets.type != connectivity.type)
                    {
                        return result.fail(QStringLiteral("The VTK XML cell offsets and connectivity types differ."));
                    }
                }
                if (count > 0)
                {
                    if (state.offsetsArray < 0 || state.connectivityArray < 0)
                    {
                        return result.fail(QStringLiteral("The VTK XML cell section is missing connectivity or offsets."));
                    }
                    const ArrayInfo& offsets = arrays[static_cast<std::size_t>(state.offsetsArray)];
                    const ArrayInfo& connectivity = arrays[static_cast<std::size_t>(state.connectivityArray)];
                    if (!offsets.offsetsValid || offsets.offsetLast != connectivity.connectivityAvailable)
                    {
                        return result.fail(QStringLiteral("The VTK XML cell connectivity length does not match its offsets."));
                    }
                }
            }
        }
        if ((expectedType == QStringLiteral("PolyData") || expectedType == QStringLiteral("StructuredGrid"))
            && (piece.pointCount > 0U || piece.hasPointsElement))
        {
            if (!piece.hasPointsElement || piece.pointsArrayCount != 1)
            {
                return result.fail(QStringLiteral("The VTK XML piece is missing its Points array."));
            }
        }
    }
    return true;
}

inline Result validate(const QString& filePath, const QString& expectedType)
{
    Result result;
    validateVtkXmlFile(filePath, expectedType, result);
    return result;
}

} // namespace GraphicsVtkXmlValidation
