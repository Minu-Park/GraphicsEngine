#pragma once
#include <cstdint>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/resource.h>
#else
#include <sys/resource.h>
#endif
struct BenchProcessSample {
    std::uint64_t cpuNs = 0, workingSet = 0, peakWorkingSet = 0, commit = 0, peakCommit = 0;
    bool memoryValid = false, commitValid = false;
};
inline BenchProcessSample benchProcessSample() {
    BenchProcessSample result;
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        ULARGE_INTEGER k{}, u{}; k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
        u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime; result.cpuNs = (k.QuadPart + u.QuadPart) * 100;
    }
    PROCESS_MEMORY_COUNTERS_EX mem{}; mem.cb = sizeof(mem);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem))) {
        result.memoryValid = result.commitValid = true; result.workingSet = mem.WorkingSetSize;
        result.peakWorkingSet = mem.PeakWorkingSetSize; result.commit = mem.PagefileUsage; result.peakCommit = mem.PeakPagefileUsage;
    }
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        result.cpuNs = (std::uint64_t(usage.ru_utime.tv_sec) + std::uint64_t(usage.ru_stime.tv_sec)) * 1000000000ULL
            + (std::uint64_t(usage.ru_utime.tv_usec) + std::uint64_t(usage.ru_stime.tv_usec)) * 1000ULL;
#ifdef __APPLE__
        result.peakWorkingSet = std::uint64_t(usage.ru_maxrss);
        mach_task_basic_info_data_t info{}; mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
        if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
            result.workingSet = info.resident_size; result.memoryValid = true;
        }
#endif
    }
#endif
    return result;
}

