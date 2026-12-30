#pragma once

/**
 * @file PresentationByteLedger.h
 * @brief Internal distinct-allocation accounting for presentation admission.
 *
 * The ledger tracks distinct backing capacities. An allocation with a
 * trusted private broker-local backing identity is counted by that identity;
 * every other allocation keeps its exact (address, generation) identity.
 * Each pending, in-flight, current and Live-analysis Storage entry retains
 * every distinct allocation wrapper, even when several share one backing.
 * That keeps each original lease alive and prevents control-block ABA reuse.
 *
 * `collect()` enumerates one frame once; admission then reuses the returned
 * `Storage` for the byte total, the distinct delta and the queue transition.
 * This keeps the hot ingress path to one storage walk per submission.
 *
 * This class is internal. It is not installed and is not part of the public
 * API. It is used under the PresentationScheduler mutex.
 */

#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsBackingAccountingIdentity.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace graphics::presentation
{
class PresentationByteLedger final
{
public:
    /** One frame's distinct backing groups and their wrapper refs, collected once at admission. */
    class Storage final
    {
    public:
        Storage() = default;
        ~Storage() = default;
        Storage(Storage&&) noexcept = default;
        Storage& operator=(Storage&&) noexcept = default;
        Storage(const Storage&) = default;
        Storage& operator=(const Storage&) = default;

    private:
        friend class PresentationByteLedger;
        struct AllocationKey
        {
            const GraphicsAllocation* address = nullptr;
            std::uint32_t generation = 0;
            std::optional<graphics::storage::BrokerBackingIdentity> broker;

            friend bool operator==(const AllocationKey& lhs, const AllocationKey& rhs) noexcept
            {
                if (lhs.broker || rhs.broker) return lhs.broker == rhs.broker;
                return lhs.address == rhs.address && lhs.generation == rhs.generation;
            }
            friend bool operator<(const AllocationKey& lhs, const AllocationKey& rhs) noexcept
            {
                if (lhs.broker || rhs.broker) return lhs.broker < rhs.broker;
                if (lhs.address != rhs.address) return std::less<const GraphicsAllocation*>{}(lhs.address, rhs.address);
                return lhs.generation < rhs.generation;
            }
        };
        struct Ref
        {
            GraphicsAllocationRef allocation;
            AllocationKey owner;
            std::uint64_t bytes = 0;
            /** Additional distinct wrappers for the same physical key; ordinary storage allocates none. */
            std::vector<GraphicsAllocationRef> aliases;
        };
        std::vector<Ref> refs;
    };

    PresentationByteLedger() = default;
    ~PresentationByteLedger();

    PresentationByteLedger(const PresentationByteLedger&) = delete;
    PresentationByteLedger& operator=(const PresentationByteLedger&) = delete;

    /** Enumerates one frame's distinct storage once. */
    [[nodiscard]] Storage collect(const GraphicsFrame& frame);
    /** Adds one more frame's distinct storage into `storage`, deduplicating shared allocations. */
    void collectInto(Storage& storage, const GraphicsFrame& frame);
    [[nodiscard]] bool belongsToDomain(const Storage& storage, std::uint64_t domain) const noexcept;
    [[nodiscard]] std::uint64_t physicalBytes() const noexcept;
    /** Total distinct storage bytes inside one collected frame. */
    [[nodiscard]] std::uint64_t frameBytes(const Storage& storage) const;
    /** Bytes this frame would add to the current pending set. */
    [[nodiscard]] std::uint64_t distinctDelta(const Storage& storage) const;
    /** Resulting pending bytes if the frame at `oldSequence` is replaced. */
    [[nodiscard]] std::uint64_t distinctAfterReplace(
        std::uint64_t oldSequence, const Storage& storage) const;

    /** Adds one pending frame. Replaces an existing sequence atomically. */
    void addFrame(std::uint64_t sequence, Storage&& storage);
    /**
     * Replaces the pending frame at `oldSequence` with a new frame stored under
     * `newSequence`; a replacement is a newer admission.
     */
    void replaceFrame(std::uint64_t oldSequence, std::uint64_t newSequence, Storage&& storage);
    /** Adds a direct GUI apply as in-flight without entering the pending set. */
    void addDirectInFlight(std::uint64_t sequence, Storage&& storage);
    /** Removes one pending frame (cancel or rejection cleanup). */
    void removeFrame(std::uint64_t sequence);

    /** Moves one pending frame to the in-flight set (the GUI is applying it). */
    void markTaken(std::uint64_t sequence);
    /** Removes one in-flight frame from accounting, returning its owners for release by the caller. */
    [[nodiscard]] Storage takeInFlight(std::uint64_t sequence);
    /** Releases one in-flight frame without making it current. */
    void releaseInFlight(std::uint64_t sequence);
    /** Moves one in-flight frame to current and releases the previous current. */
    void markApplied(std::uint64_t sequence, const std::string& sourceId);
    /**
     * Moves one in-flight scene document to current: every previous current
     * entry is released and each root is attributed to its own source key.
     */
    void markAppliedScene(std::uint64_t sequence,
                          std::vector<std::pair<std::string, Storage>>&& roots);
    /** Releases the current applied frame. */
    void releaseCurrent();
    /** Releases one source's current applied frame attribution. */
    void releaseCurrentSource(const std::string& sourceId);

    /**
     * Retains one frame for Live analysis; counted only in retainedBytes.
     * When `admissionSequence` names the in-flight frame, its collected
     * storage is reused instead of collecting a second copy of the same
     * vector buffers. That keeps an in-flight frame and its Live retention on
     * one identity, so retained bytes do not double-count them.
     */
    void retainAnalysis(const GraphicsFrame& frame, std::uint64_t admissionSequence = 0);
    /** Releases one Live-analysis retention. */
    void releaseAnalysis(const GraphicsFrame& frame);

    [[nodiscard]] std::uint64_t pendingBytes() const noexcept { return m_pendingBytes; }
    [[nodiscard]] std::uint64_t retainedBytes() const noexcept { return m_retainedBytes; }
    [[nodiscard]] std::uint64_t pendingCount() const noexcept
    {
        return static_cast<std::uint64_t>(m_pendingFrames.size());
    }
    [[nodiscard]] std::uint64_t inFlightCount() const noexcept
    {
        return static_cast<std::uint64_t>(m_inFlightFrames.size());
    }
    [[nodiscard]] std::uint64_t peakPendingBytes() const noexcept { return m_peakPendingBytes; }
    [[nodiscard]] std::uint64_t peakRetainedBytes() const noexcept { return m_peakRetainedBytes; }

    void resetPeaks() noexcept;
    /** Drops all accounting. Used by shutdown after queues are drained. */
    void releaseAll();

private:
    using Owner = Storage::AllocationKey;
    struct Entry
    {
        std::uint64_t bytes = 0;
        std::uint32_t pending = 0;
        std::uint32_t inFlight = 0;
        std::uint32_t current = 0;
        std::uint32_t analysis = 0;
        /** This entry currently contributes its bytes to the pending total. */
        bool pendingCounted = false;
        /** This entry currently contributes its bytes to the retained total. */
        bool retainedCounted = false;

        [[nodiscard]] std::uint32_t refs() const noexcept
        {
            return pending + inFlight + current + analysis;
        }
    };

    struct AnalysisRetention
    {
        Storage storage;
        std::uint32_t count = 0;
    };

    void addPendingRefs(const Storage& storage);
    void releasePendingRefs(const Storage& storage);
    void releaseInFlightRefs(const Storage& storage);
    void setCurrent(const std::string& sourceId, Storage&& storage);
    void releaseCurrentRefs(Storage& storage);
    void eraseEntryIfUnused(Owner owner);
    void growEntry(Entry& entry, std::uint64_t bytes);
    void refreshEntry(Entry& entry);
    void updatePeaks() noexcept;

    std::map<Owner, Entry> m_entries;
    std::unordered_map<std::uint64_t, Storage> m_pendingFrames;
    std::unordered_map<std::uint64_t, Storage> m_inFlightFrames;
    /** Keyed by frame address; the adapter releases before frame destruction. */
    std::unordered_map<const GraphicsFrame*, AnalysisRetention> m_analysis;
    std::map<std::string, Storage> m_current;
    // Note: keep m_entries declared before m_pendingFrames/m_inFlightFrames/m_analysis/m_current.
    std::uint64_t m_pendingBytes = 0;
    std::uint64_t m_retainedBytes = 0;
    std::uint64_t m_peakPendingBytes = 0;
    std::uint64_t m_peakRetainedBytes = 0;
};
}
