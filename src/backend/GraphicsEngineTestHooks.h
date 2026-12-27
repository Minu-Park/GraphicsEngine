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
 * Makes the Nth (1-based) broker registration point of a fixed buffer set creation fail once with
 * std::bad_alloc on the calling thread, then disarms, so tests can stop registration at the first,
 * a middle or the last insertion and observe the rollback. Other registration points are unaffected.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedRegistrationFailure final
{
public:
    /** Injects the failure at registration point @p callNumber (1-based; 0 disables) until it fires or this guard ends. */
    explicit ScopedRegistrationFailure(std::size_t callNumber) noexcept;
    ~ScopedRegistrationFailure();
    ScopedRegistrationFailure(const ScopedRegistrationFailure&) = delete;
    ScopedRegistrationFailure& operator=(const ScopedRegistrationFailure&) = delete;

private:
    std::ptrdiff_t m_previous = -1;
};

/**
 * Makes the arena refuse a grant with Capacity after its evictions ran, on the calling thread. The arena's
 * own accounting prechecks make that state unreachable by sizing alone, so tests use it to prove that blocks
 * evicted before a refusal are still destroyed.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedCapacityRefusalAfterEviction final
{
public:
    explicit ScopedCapacityRefusalAfterEviction(bool enabled = true) noexcept;
    ~ScopedCapacityRefusalAfterEviction();
    ScopedCapacityRefusalAfterEviction(const ScopedCapacityRefusalAfterEviction&) = delete;
    ScopedCapacityRefusalAfterEviction& operator=(const ScopedCapacityRefusalAfterEviction&) = delete;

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
    /** Selects the injected shared backing failure. */
    enum class Kind { Allocation, BackingStoreCapacity, CommitmentCapacity };
    /** Injects the selected failure for the lifetime of this guard. */
    explicit ScopedSharedClassFailure(std::size_t payloadBytes, Kind kind = Kind::Allocation) noexcept;
    ~ScopedSharedClassFailure();
    ScopedSharedClassFailure(const ScopedSharedClassFailure&) = delete;
    ScopedSharedClassFailure& operator=(const ScopedSharedClassFailure&) = delete;

private:
    std::size_t m_previous = 0;
    Kind m_previousKind = Kind::Allocation;
};

/**
 * Makes the Nth mapBacking() call for one payload size fail with Allocation on every thread until it goes out of
 * scope (later calls for that size succeed), so a peer install mapping failure is deterministic without exhausting
 * real OS resources. Other sizes are unaffected.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedMapBackingFailure final
{
public:
    /** Injects the failure for the lifetime of this guard. */
    ScopedMapBackingFailure(std::size_t payloadBytes, std::size_t nthCall) noexcept;
    ~ScopedMapBackingFailure();
    ScopedMapBackingFailure(const ScopedMapBackingFailure&) = delete;
    ScopedMapBackingFailure& operator=(const ScopedMapBackingFailure&) = delete;

private:
    std::size_t m_previousPayloadBytes = 0;
    std::size_t m_previousNthCall = 0;
};

/**
 * Makes the broker refuse writableView() (View) or publish() (Publish) with Allocation on every thread until it goes out
 * of scope, so the failure handling of a host copy into a granted backing is reachable. Other stages are unaffected.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedWriteStageFailure final
{
public:
    enum class Stage : int
    {
        None = 0,
        View = 1,
        Publish = 2
    };

    explicit ScopedWriteStageFailure(Stage stage) noexcept;
    ~ScopedWriteStageFailure();
    ScopedWriteStageFailure(const ScopedWriteStageFailure&) = delete;
    ScopedWriteStageFailure& operator=(const ScopedWriteStageFailure&) = delete;

private:
    int m_previous = 0;
};

/**
 * Calls back on the granting thread after the arena regranted an Idle backing and before the broker commits the
 * grant. No broker or arena lock is held, so a test can change the peer or its classes inside that gap.
 */
class GRAPHICSENGINEBACKEND_EXPORT ScopedRegrantGap final
{
public:
    using Callback = void (*)(void* context);
    ScopedRegrantGap(Callback callback, void* context) noexcept;
    ~ScopedRegrantGap();
    ScopedRegrantGap(const ScopedRegrantGap&) = delete;
    ScopedRegrantGap& operator=(const ScopedRegrantGap&) = delete;
};

} // namespace graphics_backend_testing
