#pragma once
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#ifdef _WIN32
#include <malloc.h>
#endif
namespace BenchAlloc {
inline std::atomic<bool> enabled{false};
inline std::atomic<unsigned long long> count{0};
inline void record() noexcept { if (enabled.load(std::memory_order_relaxed)) count.fetch_add(1, std::memory_order_relaxed); }
}
void* operator new(std::size_t n) { BenchAlloc::record(); if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void* operator new(std::size_t n, std::align_val_t a) {
    BenchAlloc::record(); void* p = nullptr;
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
