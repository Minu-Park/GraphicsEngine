#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

/** Writes tagged records by hand, without the code under test, so that a test states the stored bytes itself. */
namespace TaggedRecordFixture
{
using Bytes = std::vector<std::uint8_t>;

inline Bytes field(const std::uint32_t id, const Bytes& content)
{
    Bytes bytes;
    for (const std::uint32_t word : {id, static_cast<std::uint32_t>(content.size())})
        for (unsigned shift = 0; shift < 32U; shift += 8U) bytes.push_back(static_cast<std::uint8_t>(word >> shift));
    bytes.insert(bytes.end(), content.begin(), content.end());
    return bytes;
}

inline Bytes bytesOf(const std::uint64_t number)
{
    Bytes bytes;
    for (unsigned shift = 0; shift < 64U; shift += 8U) bytes.push_back(static_cast<std::uint8_t>(number >> shift));
    return bytes;
}

inline Bytes join(const std::initializer_list<Bytes> parts)
{
    Bytes bytes;
    for (const Bytes& part : parts) bytes.insert(bytes.end(), part.begin(), part.end());
    return bytes;
}

inline Bytes number(const std::uint32_t id, const std::int64_t value)
{
    return field(id, bytesOf(static_cast<std::uint64_t>(value)));
}

inline Bytes reals(const std::uint32_t id, const std::initializer_list<double> values)
{
    Bytes content;
    for (const double value : values)
    {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const Bytes one = bytesOf(bits);
        content.insert(content.end(), one.begin(), one.end());
    }
    return field(id, content);
}

inline Bytes text(const std::uint32_t id, const std::string& value)
{
    return field(id, Bytes(value.begin(), value.end()));
}

inline Bytes record(const std::uint32_t id, const std::initializer_list<Bytes> fields) { return field(id, join(fields)); }
} // namespace TaggedRecordFixture
