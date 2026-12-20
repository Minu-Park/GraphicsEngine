#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "ipc/NativeIpcChannel.h"

namespace GraphicsFramePlane
{
using PlaneText = std::string;
using PlaneBytes = std::string;
using PlaneBytesView = std::string_view;
using PlaneChannel = Ipc::native::IpcChannel;
#define GE_PLANE_TEXT(literal) ::std::string(literal)

namespace detail
{
[[nodiscard]] inline PlaneBytes copyBytes(const char* data, std::size_t size)
{
    if (size == 0) return {};
    return PlaneBytes(data, size);
}

[[nodiscard]] inline std::string_view borrowBytes(const char* data, Ipc::ChannelSize size)
{
    return {data, static_cast<std::size_t>(size)};
}

[[nodiscard]] inline const char* byteData(PlaneBytesView bytes) noexcept
{
    return bytes.data();
}

[[nodiscard]] inline PlaneText textFromUtf8(const std::string& text)
{
    return text;
}

[[nodiscard]] inline PlaneText textFromLocal(const char* text)
{
    return text;
}

[[nodiscard]] inline std::string textToUtf8(const PlaneText& text)
{
    return text;
}

inline const std::string& textArgument(const std::string& arg) { return arg; }

template <typename Int>
std::string textArgument(Int arg) { return std::to_string(arg); }

template <typename... Arguments>
[[nodiscard]] PlaneText formatText(const char* pattern, const Arguments&... args)
{
    // Formats only fixed local diagnostic strings, never peer-provided formats.
    const std::string_view input(pattern);
    const std::string replacements[]{textArgument(args)...};
    std::string out;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto digit = i + 1 < input.size() ? input[i + 1] : '\0';
        if (input[i] == '%' && digit >= '1' && digit <= '9'
            && static_cast<std::size_t>(digit - '1') < sizeof...(args)) {
            out += replacements[digit - '1'];
            ++i;
        } else {
            out += input[i];
        }
    }
    return out;
}

template <typename Action>
class ScopeExit final
{
public:
    explicit ScopeExit(Action action) : _action(std::move(action)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit() noexcept { if (_active) _action(); }
    void dismiss() noexcept { _active = false; }

private:
    Action _action;
    bool _active = true;
};
}
}
