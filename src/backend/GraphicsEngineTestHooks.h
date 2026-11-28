#pragma once

/**
 * @file GraphicsEngineTestHooks.h
 * @brief Internal deterministic fault-injection hook for backend unit tests.
 */

#include "GraphicsEngineBackendExport.h"

#include <cstddef>

namespace graphics_backend_testing {

class GRAPHICSENGINEBACKEND_EXPORT ScopedAllocationFailure final
{
public:
    explicit ScopedAllocationFailure(bool enabled = true) noexcept;
    ~ScopedAllocationFailure();
    ScopedAllocationFailure(const ScopedAllocationFailure&) = delete;
    ScopedAllocationFailure& operator=(const ScopedAllocationFailure&) = delete;

private:
    bool m_previous = false;
};

/**
 * Makes shared backing creation fail for one payload size on every thread (the Host grants on its
 * own I/O thread, so the thread-local ScopedAllocationFailure cannot reach it). Other sizes are unaffected.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedSharedClassFailure final
{
public:
    explicit ScopedSharedClassFailure(std::size_t payloadBytes) noexcept;
    ~ScopedSharedClassFailure();
    ScopedSharedClassFailure(const ScopedSharedClassFailure&) = delete;
    ScopedSharedClassFailure& operator=(const ScopedSharedClassFailure&) = delete;

private:
    std::size_t m_previous = 0;
};

} // namespace graphics_backend_testing
