#pragma once

/**
 * @file GraphicsText.h
 * @brief Internal: which texts a frame can hold, so that a file or another process can take each of them.
 */

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace graphics_frame_detail
{
/** The longest text of a frame, in bytes. */
inline constexpr std::size_t kMaximumTextBytes = 65536U;

[[nodiscard]] inline bool isUtf8(const char* const text, const std::size_t size) noexcept
{
    const auto* const data = reinterpret_cast<const std::uint8_t*>(text);
    const auto continues = [&](const std::size_t at, const std::uint8_t low = 0x80U, const std::uint8_t high = 0xBFU) {
        return at < size && data[at] >= low && data[at] <= high;
    };
    std::size_t at = 0;
    while (at < size)
    {
        const std::uint8_t first = data[at];
        if (first < 0x80U) { ++at; continue; }
        if (first >= 0xC2U && first <= 0xDFU)
        {
            if (!continues(at + 1U)) return false;
            at += 2U;
        }
        else if (first >= 0xE0U && first <= 0xEFU)
        {
            // Overlong forms and the surrogates of UTF-16 are no characters.
            const std::uint8_t low = first == 0xE0U ? 0xA0U : 0x80U;
            const std::uint8_t high = first == 0xEDU ? 0x9FU : 0xBFU;
            if (!continues(at + 1U, low, high) || !continues(at + 2U)) return false;
            at += 3U;
        }
        else if (first >= 0xF0U && first <= 0xF4U)
        {
            const std::uint8_t low = first == 0xF0U ? 0x90U : 0x80U;
            const std::uint8_t high = first == 0xF4U ? 0x8FU : 0xBFU;
            if (!continues(at + 1U, low, high) || !continues(at + 2U) || !continues(at + 3U)) return false;
            at += 4U;
        }
        else return false;
    }
    return true;
}

/** The first text of a frame that it cannot hold. */
struct TextProblem
{
    /** Which text it is, or null while there is no problem. */
    const char* subject = nullptr;
    const char* problem = nullptr;

    void check(const char* const name, const std::string_view text) noexcept
    {
        if (problem != nullptr) return;
        if (text.size() > kMaximumTextBytes) problem = " is longer than 64 KiB";
        else if (!isUtf8(text.data(), text.size())) problem = " is not UTF-8";
        if (problem != nullptr) subject = name;
    }

    /** An id also stands in logs, lists and names of files, where a NUL or a line break would end it early. */
    void checkId(const char* const name, const std::string_view id) noexcept
    {
        check(name, id);
        if (problem != nullptr) return;
        for (const char character : id)
            if (const auto code = static_cast<unsigned char>(character); code < 0x20U || code == 0x7FU)
            {
                problem = " has a control character";
                subject = name;
                return;
            }
    }

    [[nodiscard]] explicit operator bool() const noexcept { return problem != nullptr; }
};
} // namespace graphics_frame_detail
