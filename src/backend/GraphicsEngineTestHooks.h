#pragma once

/**
 * @file GraphicsEngineTestHooks.h
 * @brief Internal deterministic fault-injection hook for backend unit tests.
 */

#include "GraphicsEngineBackendExport.h"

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

} // namespace graphics_backend_testing
