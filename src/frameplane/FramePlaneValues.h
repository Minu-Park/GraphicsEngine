#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
#include "ipc/NativeIpcChannel.h"
#else
#include "ipc/IpcChannel.h"
#endif

namespace GraphicsFramePlane
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
using PlaneText = std::string;
using PlaneBytes = std::string;
using PlaneBytesView = std::string_view;
using PlaneChannel = Ipc::native::IpcChannel;
#define GE_PLANE_TEXT(literal) ::std::string(literal)
#else
using PlaneText = QString;
using PlaneBytes = QByteArray;
using PlaneBytesView = const QByteArray&;
using PlaneChannel = Ipc::IpcChannel;
#define GE_PLANE_TEXT(literal) QStringLiteral(literal)
#endif

namespace detail
{
[[nodiscard]] inline PlaneBytes copyBytes(const char* data, std::size_t size)
{
    if (size == 0) return {};
    #ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
    return PlaneBytes(data, size);
#else
    return PlaneBytes(data, static_cast<qsizetype>(size));
#endif
}

#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
[[nodiscard]] inline std::string_view borrowBytes(const char* data, Ipc::ChannelSize size)
{
    return {data, static_cast<std::size_t>(size)};
}
#else
[[nodiscard]] inline QByteArray borrowBytes(const char* data, Ipc::ChannelSize size)
{
    return QByteArray::fromRawData(data, size);
}
#endif

[[nodiscard]] inline const char* byteData(PlaneBytesView bytes) noexcept
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
    return bytes.data();
#else
    return bytes.constData();
#endif
}

[[nodiscard]] inline PlaneText textFromUtf8(const std::string& text)
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
    return text;
#else
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
#endif
}

[[nodiscard]] inline PlaneText textFromLocal(const char* text)
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
    return text;
#else
    return QString::fromLocal8Bit(text);
#endif
}

[[nodiscard]] inline std::string textToUtf8(const PlaneText& text)
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
    return text;
#else
    return text.toStdString();
#endif
}

#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
inline const std::string& textArgument(const std::string& arg) { return arg; }

template <typename Int>
std::string textArgument(Int arg) { return std::to_string(arg); }
#endif

template <typename... Arguments>
[[nodiscard]] PlaneText formatText(const char* pattern, const Arguments&... args)
{
#ifdef GRAPHICSENGINE_NATIVE_FRAMEPLANE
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
#else
    auto out = QString::fromLatin1(pattern);
    ((out = out.arg(args)), ...);
    return out;
#endif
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
