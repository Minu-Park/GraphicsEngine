#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <chrono>
#include <cstdio>
#include <algorithm>
#ifdef _MSC_VER
#include <intrin.h>
#define BENCH_RETURN_ADDRESS() _ReturnAddress()
#else
#define BENCH_RETURN_ADDRESS() __builtin_return_address(0)
#endif
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#else
#include <dlfcn.h>
#endif
#ifdef _WIN32
#include <malloc.h>
#endif
namespace BenchAlloc {
inline std::atomic<bool> enabled{false};
inline std::atomic<unsigned long long> count{0};
struct Site { std::atomic<void*> address{nullptr}; std::atomic<unsigned long long> count{0}; };
inline Site sites[4096];
inline std::atomic<bool> trace{false};
inline std::chrono::steady_clock::time_point traceEnd{};
inline void beginTrace() noexcept { trace.store(false, std::memory_order_release); for (auto& site : sites) { site.count.store(0); site.address.store(nullptr); } traceEnd = std::chrono::steady_clock::now() + std::chrono::seconds(1); trace.store(true, std::memory_order_release); }
inline void record(void* address) noexcept {
    if (!enabled.load(std::memory_order_relaxed)) return;
    count.fetch_add(1, std::memory_order_relaxed);
    if (!trace.load(std::memory_order_acquire) || std::chrono::steady_clock::now() >= traceEnd) return;
    auto index = (reinterpret_cast<std::uintptr_t>(address) >> 4) % 4096;
    for (std::size_t i = 0; i < 4096; ++i) {
        auto& site = sites[(index + i) % 4096];
        void* expected = nullptr;
        if (site.address.compare_exchange_strong(expected, address, std::memory_order_relaxed) || expected == address) {
            site.count.fetch_add(1, std::memory_order_relaxed); return;
        }
    }
}
inline void dump(const char* label, unsigned long long frames) {
    trace.store(false, std::memory_order_release);
    struct Entry { void* address; unsigned long long count; } entries[4096];
    std::size_t n = 0;
    for (auto& site : sites) { auto c = site.count.load(); if (c) entries[n++] = {site.address.load(), c}; }
    std::sort(entries, entries+n, [](const Entry& a, const Entry& b) { return a.count > b.count; });
#ifdef _WIN32
    HANDLE process = GetCurrentProcess(); SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME); SymInitialize(process, nullptr, TRUE);
#endif
    std::fprintf(stderr, "ALLOC_SITES %s frames=%llu\n", label, frames);
    for (std::size_t i = 0; i < std::min(n, std::size_t(15)); ++i) {
        const char* name = "unknown"; const char* file = ""; unsigned line = 0;
#ifdef _WIN32
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer); symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = MAX_SYM_NAME;
        DWORD64 displacement = 0; if (SymFromAddr(process, reinterpret_cast<DWORD64>(entries[i].address), &displacement, symbol)) name = symbol->Name;
        IMAGEHLP_LINE64 source{}; source.SizeOfStruct = sizeof(source); DWORD offset = 0;
        if (SymGetLineFromAddr64(process, reinterpret_cast<DWORD64>(entries[i].address), &offset, &source)) { file = source.FileName; line = source.LineNumber; }
        std::fprintf(stderr, "%p %llu %.4f %s %s:%u\n", entries[i].address, entries[i].count, frames ? double(entries[i].count)/frames : 0.0, name, file, line);
#else
        Dl_info info{}; if (dladdr(entries[i].address, &info) && info.dli_sname) name = info.dli_sname;
        std::fprintf(stderr, "%p %llu %.4f %s\n", entries[i].address, entries[i].count, frames ? double(entries[i].count)/frames : 0.0, name);
#endif
    }
#ifdef _WIN32
    SymCleanup(process);
#endif
}
}
void* operator new(std::size_t n) { BenchAlloc::record(BENCH_RETURN_ADDRESS()); if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t n, std::align_val_t a) {
    BenchAlloc::record(BENCH_RETURN_ADDRESS()); void* p = nullptr;
#ifdef _WIN32
    p = _aligned_malloc(n ? n : 1, static_cast<std::size_t>(a));
#else
    if (posix_memalign(&p, static_cast<std::size_t>(a), n ? n : 1) != 0) p = nullptr;
#endif
    if (!p) throw std::bad_alloc(); return p;
}
void* operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void operator delete(void* p, std::align_val_t) noexcept {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { ::operator delete(p, a); }
