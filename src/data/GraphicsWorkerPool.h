#pragma once

#include "GraphicsEngineCpuExport.h"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace GraphicsCpu {

/** Below this number of samples the geometry of a Range is calculated on the calling thread alone. */
inline constexpr std::size_t kParallelGeometrySamples = 65536U;

namespace detail {
using PartFunction = void (*)(void* body, std::ptrdiff_t begin, std::ptrdiff_t end);
GRAPHICSENGINECPU_EXPORT void runParts(std::ptrdiff_t count, int threadLimit, PartFunction call, void* body);
} // namespace detail

/** The number of threads that one parallelParts() call can use, the calling thread included. */
[[nodiscard]] GRAPHICSENGINECPU_EXPORT int workerPoolThreads() noexcept;

/**
 * Calls `body(begin, end)` for parts of [0, count) that cover every index exactly once, and returns when all are done.
 *
 * The calling thread works as well, and the sleeping workers of the process help it. A call therefore finishes even
 * if every worker is busy with another one, and idle workers use no processor time. Parts run at the same time and in
 * no particular order, so the result must not depend on how the indices are divided.
 *
 * `threadLimit` bounds the threads of this call, the calling one included; 0 is no limit and 1 stays on the calling
 * thread. A call from inside a body also stays on its thread. The first exception of a body ends the call: parts that
 * have not started are left out and the exception reaches the caller.
 */
template <class Body>
void parallelParts(const std::ptrdiff_t count, const int threadLimit, Body&& body)
{
    using Callable = std::remove_reference_t<Body>;
    detail::runParts(count, threadLimit, [](void* const target, const std::ptrdiff_t begin, const std::ptrdiff_t end) {
        (*static_cast<Callable*>(target))(begin, end);
    }, const_cast<void*>(static_cast<const void*>(&body)));
}

/**
 * parallelParts() with one call of `body(row)` for each row. The type of `rows` is the type of the row.
 *
 * A body that writes bytes captures its sizes, strides and pointers by value. A byte can alias any object, so with
 * captures by reference the compiler reads them again after each write and does not vectorize the loop.
 */
template <class Row, class Body>
void parallelRows(const Row rows, const int threadLimit, Body&& body)
{
    parallelParts(static_cast<std::ptrdiff_t>(rows), threadLimit, [&body](std::ptrdiff_t row, const std::ptrdiff_t end) {
        for (; row < end; ++row) body(static_cast<Row>(row));
    });
}

} // namespace GraphicsCpu
