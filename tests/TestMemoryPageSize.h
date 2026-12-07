#pragma once

#include <cstddef>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <unistd.h>
#endif

namespace GraphicsEngineTest {

/**
 * Test-local OS page-size query. This mirrors the operating-system call used by
 * `graphics_backend_detail::memoryPageSize()` in `GraphicsMemoryBudget.cpp`, so test
 * executables linked only against the shared backend library need no unexported detail symbol.
 */
inline std::size_t memoryPageSize() noexcept
{
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
#elif defined(__APPLE__) || defined(__linux__)
    const auto size = sysconf(_SC_PAGESIZE);
    return size > 0 ? static_cast<std::size_t>(size) : 0U;
#else
    return 0U;
#endif
}

} // namespace GraphicsEngineTest
