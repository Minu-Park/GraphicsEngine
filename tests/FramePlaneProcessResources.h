#pragma once

/**
 * @file FramePlaneProcessResources.h
 * @brief Test-only measurement of what the calling process holds at the operating-system level.
 *
 * The frame-plane tests use it to compare session topologies by their OS cost: open handles (descriptors on POSIX),
 * mapped views and threads. Mapped views are counted on Windows only; on macOS and Linux the private and shared
 * mapped memory of a process is read from outside with vmmap or /proc/<pid>/smaps.
 */

#include <cstddef>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#endif

namespace FramePlaneTest {

struct ProcessResources
{
    /** Open handles on Windows, open file descriptors elsewhere. */
    std::size_t handles = 0;
    /** Mapped (not image) allocations; meaningful only when viewsKnown. */
    std::size_t views = 0;
    bool viewsKnown = false;
    std::size_t threads = 0;
};

[[nodiscard]] inline ProcessResources processResources()
{
    ProcessResources result;
#ifdef _WIN32
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    result.handles = handles;
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const char* address = static_cast<const char*>(info.lpMinimumApplicationAddress);
    const char* const end = static_cast<const char*>(info.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION region{};
    while (address < end && VirtualQuery(address, &region, sizeof(region)) == sizeof(region)) {
        if (region.Type == MEM_MAPPED && region.State == MEM_COMMIT && region.AllocationBase == region.BaseAddress) ++result.views;
        address = static_cast<const char*>(region.BaseAddress) + region.RegionSize;
    }
    result.viewsKnown = true;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID == GetCurrentProcessId()) ++result.threads;
        }
        CloseHandle(snapshot);
    }
#else
    if (DIR* const dir = ::opendir("/dev/fd")) {
        while (::readdir(dir) != nullptr) ++result.handles;
        ::closedir(dir);
    }
#endif
    return result;
}

} // namespace FramePlaneTest
