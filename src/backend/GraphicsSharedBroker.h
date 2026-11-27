#pragma once

/**
 * @file GraphicsSharedBroker.h
 * @brief Backend-private broker and lease lifecycle for shared-memory backings.
 *
 * GraphicsSharedBroker is the sole grant authority for GraphicsSharedAllocation
 * backings owned through GraphicsEngine's ManagedArena. It manages size/alignment
 * credit classes, explicit Writer/Reader leases, per-backing state transitions
 * (Installed -> Granted -> Published -> Shared -> Idle | Retiring -> Freed),
 * generation sealing/verification, and quarantine on uncertain disconnect.
 */

#include "GraphicsEngineBackendExport.h"
#include "backend/GraphicsEngine.h"
#include "engine/GraphicsAllocation.h"
#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsSpan.h"
#include "ipc/RegionDescriptor.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class GraphicsFrame;

using GraphicsPeerId = std::uint64_t;
using GraphicsConnectionEpoch = std::uint64_t;
using GraphicsAllocationId = std::uint64_t;
using GraphicsLeaseId = std::uint64_t;

enum class GraphicsLeaseRole : std::uint8_t
{
    Writer = 1,
    Reader = 2
};

enum class GraphicsBackingState : std::uint8_t
{
    Installed = 1,
    Granted = 2,
    Published = 3,
    Shared = 4,
    Idle = 5,
    Retiring = 6,
    Freed = 7
};

enum class GraphicsLeaseError : std::uint8_t
{
    None = 0,
    InvalidInput,
    Disconnected,
    Capacity,
    Allocation,
    UnknownBacking,
    UnknownLease,
    InvalidState,
    StaleGeneration,
    WrongEpoch,
    WrongPeer,
    AlreadyReleased,
    EpochReused,
    WriterEpochConflict,
    OutstandingHolders
};

template <typename T>
class GraphicsBrokerResult final
{
public:
    GraphicsBrokerResult(T value) : m_value(std::move(value)) {}
    GraphicsBrokerResult(const GraphicsLeaseError error) noexcept : m_error(error) {}

    [[nodiscard]] bool hasValue() const noexcept { return m_value.has_value(); }
    explicit operator bool() const noexcept { return hasValue(); }
    [[nodiscard]] GraphicsLeaseError error() const noexcept { return m_error; }
    [[nodiscard]] T& value() & { return *m_value; }
    [[nodiscard]] const T& value() const& { return *m_value; }
    [[nodiscard]] T&& value() && { return std::move(*m_value); }

private:
    std::optional<T> m_value;
    GraphicsLeaseError m_error = GraphicsLeaseError::None;
};

template <>
class GraphicsBrokerResult<void> final
{
public:
    GraphicsBrokerResult() noexcept : m_ok(true) {}
    GraphicsBrokerResult(const GraphicsLeaseError error) noexcept : m_ok(false), m_error(error) {}

    [[nodiscard]] bool hasValue() const noexcept { return m_ok; }
    explicit operator bool() const noexcept { return m_ok; }
    [[nodiscard]] GraphicsLeaseError error() const noexcept { return m_error; }

private:
    bool m_ok = false;
    GraphicsLeaseError m_error = GraphicsLeaseError::None;
};

struct GraphicsBackingClass
{
    std::size_t bytes = 0;
    std::size_t alignment = alignof(std::max_align_t);
    std::size_t slotCount = 0;
};

enum class GraphicsEpochDeathReason : std::uint8_t
{
    ProcessExited = 1,
    ProcessTerminated = 2,
    ExplicitPeerShutdownProof = 3
};

struct GraphicsDeadEpochProof
{
    GraphicsEpochDeathReason reason = GraphicsEpochDeathReason::ProcessExited;
    std::uint64_t osProcessId = 0;
    std::int64_t exitCode = 0;
    bool verified = false;

    [[nodiscard]] bool isValid() const noexcept
    {
        return verified && osProcessId != 0U;
    }
};

struct GraphicsWriterGrant
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t classBytes = 0;
    std::size_t alignment = 0;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    bool needsInstall = false;
};

struct GraphicsReaderLease
{
    GraphicsLeaseId leaseId = 0;
    GraphicsAllocationId allocationId = 0;
    std::uint32_t generation = 0;
    GraphicsPeerId peerId = 0;
    GraphicsConnectionEpoch epoch = 0;
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadCapacity = 0;
    std::size_t alignment = 0;
    bool needsInstall = false;
};

struct GraphicsSubmittedLease
{
    GraphicsAllocationId allocationId = 0;
    GraphicsLeaseId leaseId = 0;
    std::uint32_t generation = 0;
};

struct GraphicsWritableView
{
    GraphicsAllocationRef backing;
    std::byte* data = nullptr;
    std::size_t size = 0;

    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(backing) && data != nullptr; }
};

/**
 * Producer-side pre-granted credit wallet and GraphicsFrameContext source.
 * Holds no reference to GraphicsSharedBroker so reserve() and publish()/submit()
 * never perform a synchronous round trip to the broker.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedCreditWallet final
{
public:
    using CreditRequestCallback = std::function<void(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment)>;

    GraphicsSharedCreditWallet(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::uint64_t domainId,
        std::vector<GraphicsBackingClass> classes,
        CreditRequestCallback requestCallback = {});
    ~GraphicsSharedCreditWallet();

    GraphicsSharedCreditWallet(const GraphicsSharedCreditWallet&) = delete;
    GraphicsSharedCreditWallet& operator=(const GraphicsSharedCreditWallet&) = delete;
    GraphicsSharedCreditWallet(GraphicsSharedCreditWallet&&) = delete;
    GraphicsSharedCreditWallet& operator=(GraphicsSharedCreditWallet&&) = delete;

    [[nodiscard]] GraphicsPeerId peerId() const noexcept;
    [[nodiscard]] GraphicsConnectionEpoch epoch() const noexcept;
    [[nodiscard]] GraphicsFrameContext& context() noexcept { return m_context; }
    [[nodiscard]] const GraphicsFrameContext& context() const noexcept { return m_context; }

    /** Deposits one asynchronously granted credit and its writable allocation into the wallet. */
    [[nodiscard]] bool depositCredit(const GraphicsWriterGrant& grant, GraphicsAllocationRef writableBacking);

    /** Returns available pre-granted credits across all classes or for the smallest fitting class. */
    [[nodiscard]] std::size_t availableCredits() const noexcept;
    [[nodiscard]] std::size_t availableCreditsFor(std::size_t bytes, std::size_t alignment) const noexcept;
    [[nodiscard]] std::size_t asyncRequestCount() const noexcept;

    /** Extracts lease metadata for every backing referenced by a locally published frame. */
    [[nodiscard]] std::vector<GraphicsSubmittedLease> takeSubmittedLeases(const GraphicsFrame& frame);

    void shutdown() noexcept;

private:
    friend class GraphicsSharedWalletAllocator;
    struct Impl;
    std::shared_ptr<Impl> m_impl;
    GraphicsFrameContext m_context{nullptr};
};

/**
 * Headless, transport-agnostic shared-backing broker over GraphicsEngine's ManagedArena.
 */
class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedBroker final
{
public:
    explicit GraphicsSharedBroker(GraphicsEngine& engine);
    ~GraphicsSharedBroker();

    GraphicsSharedBroker(const GraphicsSharedBroker&) = delete;
    GraphicsSharedBroker& operator=(const GraphicsSharedBroker&) = delete;
    GraphicsSharedBroker(GraphicsSharedBroker&&) = delete;
    GraphicsSharedBroker& operator=(GraphicsSharedBroker&&) = delete;

    [[nodiscard]] GraphicsBrokerResult<void> registerPeer(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        const GraphicsProducer& producer,
        std::vector<GraphicsBackingClass> classes);

    [[nodiscard]] GraphicsBrokerResult<void> registerReaderPeer(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    [[nodiscard]] GraphicsBrokerResult<GraphicsAllocationId> installBacking(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment = alignof(std::max_align_t));

    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> grantWriter(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment = alignof(std::max_align_t));

    [[nodiscard]] GraphicsBrokerResult<std::size_t> grantWriterCredits(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment,
        std::size_t maxToGrant,
        std::vector<GraphicsWriterGrant>& outGrants);

    [[nodiscard]] GraphicsBrokerResult<GraphicsWriterGrant> deliverWriterCredit(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        std::size_t requestedBytes,
        std::size_t alignment,
        GraphicsSharedCreditWallet& wallet);

    [[nodiscard]] GraphicsBrokerResult<Ipc::RegionDescriptor> borrowWritableDescriptor(
        GraphicsAllocationId allocationId,
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch) const;

    [[nodiscard]] GraphicsBrokerResult<Ipc::RegionDescriptor> exportReadOnlyDescriptor(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration) const;

    [[nodiscard]] GraphicsBrokerResult<GraphicsWritableView> writableView(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t expectedGeneration);

    [[nodiscard]] GraphicsBrokerResult<GraphicsAllocationRef> acquireWritableAllocation(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t expectedGeneration);

    [[nodiscard]] GraphicsBrokerResult<void> publish(
        GraphicsLeaseId writerLeaseId,
        std::uint32_t generation,
        GraphicsPeerId peerId = 0,
        GraphicsConnectionEpoch epoch = 0);

    [[nodiscard]] GraphicsBrokerResult<void> releasePublished(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration);

    [[nodiscard]] GraphicsBrokerResult<GraphicsReaderLease> share(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId readerPeerId,
        GraphicsConnectionEpoch readerEpoch);

    [[nodiscard]] GraphicsBrokerResult<GraphicsAllocationRef> createLocalReaderView(
        GraphicsAllocationId allocationId,
        std::uint32_t expectedGeneration);

    [[nodiscard]] GraphicsBrokerResult<void> releaseLease(
        GraphicsLeaseId leaseId,
        std::uint32_t expectedGeneration,
        GraphicsPeerId peerId = 0,
        GraphicsConnectionEpoch epoch = 0);

    [[nodiscard]] GraphicsBrokerResult<void> markEpochDisconnectedUncertain(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch);

    [[nodiscard]] GraphicsBrokerResult<void> declareEpochDead(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch,
        const GraphicsDeadEpochProof& proof);

    [[nodiscard]] GraphicsBrokerResult<GraphicsBackingState> backingState(
        GraphicsAllocationId allocationId) const;
    [[nodiscard]] GraphicsBrokerResult<std::uint32_t> backingGeneration(
        GraphicsAllocationId allocationId) const;
    [[nodiscard]] std::size_t activeLeaseCount(GraphicsAllocationId allocationId) const;
    [[nodiscard]] std::size_t grantedCredits(
        GraphicsPeerId peerId,
        GraphicsConnectionEpoch epoch) const;
    [[nodiscard]] std::size_t totalGrantedCredits() const;
    [[nodiscard]] std::size_t quarantinedBackingCount() const;

    void shutdown() noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
