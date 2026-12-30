#include "engine/presentation/PresentationByteLedger.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <utility>

namespace graphics::presentation
{
namespace
{
template <typename T, typename Visitor>
void visitSpan(const GraphicsSpan<T>& span, Visitor& visit)
{
    if (span.empty())
    {
        return;
    }
    const GraphicsAllocationRef& allocation = span.allocation();
    if (!allocation)
    {
        return;
    }
    visit(allocation, static_cast<std::uint64_t>(allocation->capacity()));
}
}

PresentationByteLedger::~PresentationByteLedger()
{
    // The adapter releases every Live retention before the retained frame is
    // destroyed. An entry left here would alias a reused frame address.
    assert(m_analysis.empty());
}

PresentationByteLedger::Storage PresentationByteLedger::collect(const GraphicsFrame& frame)
{
    Storage storage;
    collectInto(storage, frame);
    return storage;
}

void PresentationByteLedger::collectInto(Storage& storage, const GraphicsFrame& frame)
{
    const auto appendAllocation = [&](const GraphicsAllocationRef& allocation,
                                      const std::uint64_t bytes)
    {
        if (!allocation || bytes == 0U)
        {
            return;
        }
        Storage::AllocationKey owner{allocation.get(), allocation->generation(), {}};
        // Only published read-only broker view wrappers can supply a
        // canonical backing identity. Ordinary local and managed heap
        // allocations stay on the original control-block path.
        if (allocation->origin() == GraphicsAllocationOrigin::Borrowed
            && allocation->domainId() != 0U && allocation->generation() != 0U)
        {
            const auto* provider = dynamic_cast<const graphics::storage::BackingAccountingIdentityProvider*>(allocation.get());
            graphics::storage::BrokerBackingIdentity identity;
            if (provider && provider->brokerBackingIdentity(identity)
                && identity.domain == allocation->domainId()
                && identity.issuer != 0U && identity.allocation != 0U
                && identity.generation == allocation->generation()
                && identity.payloadCapacity == bytes
                && identity.alignment != 0U
                && identity.payloadOffset <= identity.mappedBytes
                && identity.payloadCapacity <= identity.mappedBytes - identity.payloadOffset)
            {
                owner = {nullptr, 0U, identity};
            }
        }
        for (Storage::Ref& ref : storage.refs)
        {
            if (ref.owner == owner)
            {
                ref.bytes = std::max(ref.bytes, bytes);
                // Count one backing group in this role; retain every
                // distinct wrapper so its specific lease stays alive.
                if (ref.allocation.get() != allocation.get()
                    && std::none_of(ref.aliases.begin(), ref.aliases.end(),
                        [&](const auto& alias) { return alias.get() == allocation.get(); }))
                {
                    ref.aliases.push_back(allocation);
                }
                return;
            }
        }
        storage.refs.push_back({allocation, owner, bytes, {}});
    };
    auto visit = [&](const auto& span, std::size_t, std::size_t) { visitSpan(span, appendAllocation); };
    graphics_frame_detail::forEachSpan(frame, visit);
}

bool PresentationByteLedger::belongsToDomain(const Storage& storage, const std::uint64_t domain) const noexcept
{
    for (const auto& ref : storage.refs)
    {
        if (!ref.allocation || ref.allocation->domainId() != domain) return false;
        for (const auto& alias : ref.aliases)
            if (!alias || alias->domainId() != domain) return false;
    }
    return true;
}

std::uint64_t PresentationByteLedger::physicalBytes() const noexcept
{
    std::uint64_t total = 0;
    for (const auto& entry : m_entries) total += entry.second.bytes;
    return total;
}

std::uint64_t PresentationByteLedger::frameBytes(const Storage& storage) const
{
    std::uint64_t total = 0;
    for (const Storage::Ref& ref : storage.refs)
    {
        total += ref.bytes;
    }
    return total;
}

std::uint64_t PresentationByteLedger::distinctDelta(const Storage& storage) const
{
    std::uint64_t delta = 0;
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.refs() == 0U)
        {
            delta += ref.bytes;
        }
    }
    return delta;
}

std::uint64_t PresentationByteLedger::distinctAfterReplace(
    const std::uint64_t oldSequence, const Storage& storage) const
{
    const auto oldFrame = m_pendingFrames.find(oldSequence);
    if (oldFrame == m_pendingFrames.end())
    {
        return distinctDelta(storage);
    }
    const Storage& oldStorage = oldFrame->second;
    const auto contains = [&](const Storage& candidate, const Owner& owner)
    {
        for (const Storage::Ref& ref : candidate.refs)
        {
            if (ref.owner == owner)
            {
                return true;
            }
        }
        return false;
    };

    std::uint64_t after = m_pendingBytes;
    for (const Storage::Ref& ref : oldStorage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.pending != 1U)
        {
            continue;
        }
        // Only subtract storage that was actually counted in pendingBytes.
        // A pending frame may share an identity with the current applied
        // frame or Live analysis; those bytes are retained, not pending.
        if (!entry->second.pendingCounted)
        {
            continue;
        }
        if (!contains(storage, ref.owner))
        {
            after -= std::min(after, entry->second.bytes);
        }
    }
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.refs() == 0U)
        {
            after += ref.bytes;
        }
    }
    return after;
}

void PresentationByteLedger::growEntry(Entry& entry, const std::uint64_t bytes)
{
    if (bytes <= entry.bytes)
    {
        return;
    }
    const std::uint64_t delta = bytes - entry.bytes;
    entry.bytes = bytes;
    if (entry.pendingCounted)
    {
        m_pendingBytes += delta;
    }
    if (entry.retainedCounted)
    {
        m_retainedBytes += delta;
    }
}

void PresentationByteLedger::refreshEntry(Entry& entry)
{
    // An entry contributes to at most one reported bucket. Pending wins until
    // the frame becomes current. In-flight-only storage has no reported bucket;
    // a Live retention of that same storage must not add retained bytes a
    // second time.
    const bool wantPending = entry.pending > 0U && entry.current == 0U;
    const bool wantRetained = entry.current > 0U
        || (entry.analysis > 0U && entry.pending == 0U && entry.inFlight == 0U);
    if (entry.pendingCounted != wantPending)
    {
        if (wantPending)
        {
            m_pendingBytes += entry.bytes;
        }
        else
        {
            m_pendingBytes -= std::min(m_pendingBytes, entry.bytes);
        }
        entry.pendingCounted = wantPending;
    }
    if (entry.retainedCounted != wantRetained)
    {
        if (wantRetained)
        {
            m_retainedBytes += entry.bytes;
        }
        else
        {
            m_retainedBytes -= std::min(m_retainedBytes, entry.bytes);
        }
        entry.retainedCounted = wantRetained;
    }
}

void PresentationByteLedger::addPendingRefs(const Storage& storage)
{
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
        }
        else
        {
            growEntry(entry->second, ref.bytes);
        }
        ++entry->second.pending;
        refreshEntry(entry->second);
    }
}

void PresentationByteLedger::releasePendingRefs(const Storage& storage)
{
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.pending == 0U)
        {
            continue;
        }
        --entry->second.pending;
        refreshEntry(entry->second);
        eraseEntryIfUnused(ref.owner);
    }
}

void PresentationByteLedger::releaseInFlightRefs(const Storage& storage)
{
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.inFlight == 0U)
        {
            continue;
        }
        --entry->second.inFlight;
        refreshEntry(entry->second);
        eraseEntryIfUnused(ref.owner);
    }
}

void PresentationByteLedger::setCurrent(const std::string& sourceId, Storage&& storage)
{
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
        }
        else
        {
            growEntry(entry->second, ref.bytes);
        }
        ++entry->second.current;
        refreshEntry(entry->second);
    }

    // Add the new current before releasing the previous one so a shared
    // identity never transiently leaves retainedBytes.
    Storage& current = m_current[sourceId];
    releaseCurrentRefs(current);
    current = std::move(storage);
    updatePeaks();
}

void PresentationByteLedger::releaseCurrentRefs(Storage& current)
{
    Storage previous = std::move(current);
    for (const Storage::Ref& ref : previous.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.current == 0U)
        {
            continue;
        }
        --entry->second.current;
        refreshEntry(entry->second);
        eraseEntryIfUnused(ref.owner);
    }
}

void PresentationByteLedger::eraseEntryIfUnused(const Owner owner)
{
    const auto entry = m_entries.find(owner);
    if (entry == m_entries.end() || entry->second.refs() != 0U)
    {
        return;
    }
    m_entries.erase(entry);
}

void PresentationByteLedger::updatePeaks() noexcept
{
    m_peakPendingBytes = std::max(m_peakPendingBytes, m_pendingBytes);
    m_peakRetainedBytes = std::max(m_peakRetainedBytes, m_retainedBytes);
}

void PresentationByteLedger::addFrame(const std::uint64_t sequence, Storage&& storage)
{
    const auto pending = m_pendingFrames.find(sequence);
    if (pending != m_pendingFrames.end())
    {
        Storage old = std::move(pending->second);
        releasePendingRefs(old);
        addPendingRefs(storage);
        pending->second = std::move(storage);
    }
    else
    {
        addPendingRefs(storage);
        m_pendingFrames.emplace(sequence, std::move(storage));
    }
    updatePeaks();
}

void PresentationByteLedger::replaceFrame(
    const std::uint64_t oldSequence, const std::uint64_t newSequence, Storage&& storage)
{
    const auto pending = m_pendingFrames.find(oldSequence);
    assert(pending != m_pendingFrames.end());
    if (pending != m_pendingFrames.end())
    {
        Storage old = std::move(pending->second);
        m_pendingFrames.erase(pending);
        releasePendingRefs(old);
    }
    addPendingRefs(storage);
    m_pendingFrames.insert_or_assign(newSequence, std::move(storage));
    updatePeaks();
}

void PresentationByteLedger::addDirectInFlight(
    const std::uint64_t sequence, Storage&& storage)
{
    releaseInFlight(sequence);
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
        }
        else
        {
            growEntry(entry->second, ref.bytes);
        }
        ++entry->second.inFlight;
        refreshEntry(entry->second);
    }
    m_inFlightFrames.insert_or_assign(sequence, std::move(storage));
}

void PresentationByteLedger::removeFrame(const std::uint64_t sequence)
{
    const auto pending = m_pendingFrames.find(sequence);
    if (pending == m_pendingFrames.end())
    {
        return;
    }
    Storage storage = std::move(pending->second);
    m_pendingFrames.erase(pending);
    releasePendingRefs(storage);
    updatePeaks();
}

void PresentationByteLedger::markTaken(const std::uint64_t sequence)
{
    const auto pending = m_pendingFrames.find(sequence);
    if (pending == m_pendingFrames.end())
    {
        return;
    }
    Storage storage = std::move(pending->second);
    m_pendingFrames.erase(pending);
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.pending == 0U)
        {
            continue;
        }
        --entry->second.pending;
        ++entry->second.inFlight;
        refreshEntry(entry->second);
    }
    m_inFlightFrames.insert_or_assign(sequence, std::move(storage));
    updatePeaks();
}

PresentationByteLedger::Storage PresentationByteLedger::takeInFlight(const std::uint64_t sequence)
{
    const auto inFlight = m_inFlightFrames.find(sequence);
    if (inFlight == m_inFlightFrames.end())
    {
        return {};
    }
    Storage storage = std::move(inFlight->second);
    m_inFlightFrames.erase(inFlight);
    releaseInFlightRefs(storage);
    updatePeaks();
    return storage;
}

void PresentationByteLedger::releaseInFlight(const std::uint64_t sequence)
{
    (void)takeInFlight(sequence);
}

void PresentationByteLedger::markApplied(const std::uint64_t sequence, const std::string& sourceId)
{
    const auto inFlight = m_inFlightFrames.find(sequence);
    if (inFlight == m_inFlightFrames.end())
    {
        return;
    }
    Storage storage = std::move(inFlight->second);
    m_inFlightFrames.erase(inFlight);
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry != m_entries.end() && entry->second.inFlight > 0U)
        {
            --entry->second.inFlight;
        }
    }
    setCurrent(sourceId, std::move(storage));
}

void PresentationByteLedger::markAppliedScene(
    const std::uint64_t sequence, std::vector<std::pair<std::string, Storage>>&& roots)
{
    const auto inFlight = m_inFlightFrames.find(sequence);
    if (inFlight == m_inFlightFrames.end())
    {
        return;
    }
    Storage storage = std::move(inFlight->second);
    m_inFlightFrames.erase(inFlight);
    // The in-flight document keeps every shared identity alive while the old
    // current set is released.
    releaseCurrent();
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry != m_entries.end() && entry->second.inFlight > 0U)
        {
            --entry->second.inFlight;
        }
    }
    for (auto& root : roots)
    {
        setCurrent(root.first, std::move(root.second));
    }
    updatePeaks();
}

void PresentationByteLedger::releaseCurrent()
{
    for (auto& entry : m_current) releaseCurrentRefs(entry.second);
    m_current.clear();
    updatePeaks();
}

void PresentationByteLedger::releaseCurrentSource(const std::string& sourceId)
{
    const auto found = m_current.find(sourceId);
    if (found == m_current.end())
    {
        return;
    }
    releaseCurrentRefs(found->second);
    m_current.erase(found);
    updatePeaks();
}

void PresentationByteLedger::retainAnalysis(
    const GraphicsFrame& frame, const std::uint64_t admissionSequence)
{
    const auto existing = m_analysis.find(&frame);
    if (existing != m_analysis.end())
    {
        ++existing->second.count;
        for (const Storage::Ref& ref : existing->second.storage.refs)
        {
            const auto entry = m_entries.find(ref.owner);
            if (entry != m_entries.end())
            {
                ++entry->second.analysis;
                refreshEntry(entry->second);
            }
        }
        updatePeaks();
        return;
    }

    const auto inFlight = admissionSequence != 0U
        ? m_inFlightFrames.find(admissionSequence)
        : m_inFlightFrames.end();
    Storage storage = inFlight != m_inFlightFrames.end()
        ? inFlight->second
        : collect(frame);
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
        }
        else
        {
            growEntry(entry->second, ref.bytes);
        }
        ++entry->second.analysis;
        refreshEntry(entry->second);
    }
    m_analysis.emplace(&frame, AnalysisRetention{std::move(storage), 1});
    updatePeaks();
}

void PresentationByteLedger::releaseAnalysis(const GraphicsFrame& frame)
{
    const auto existing = m_analysis.find(&frame);
    if (existing == m_analysis.end())
    {
        return;
    }
    for (const Storage::Ref& ref : existing->second.storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.analysis == 0U)
        {
            continue;
        }
        --entry->second.analysis;
        refreshEntry(entry->second);
        eraseEntryIfUnused(ref.owner);
    }
    if (--existing->second.count == 0U)
    {
        m_analysis.erase(existing);
    }
    updatePeaks();
}

void PresentationByteLedger::resetPeaks() noexcept
{
    m_peakPendingBytes = m_pendingBytes;
    m_peakRetainedBytes = m_retainedBytes;
}

void PresentationByteLedger::releaseAll()
{
    m_entries.clear();
    m_pendingFrames.clear();
    m_inFlightFrames.clear();
    m_analysis.clear();
    m_current.clear();
    m_pendingBytes = 0;
    m_retainedBytes = 0;
    m_peakPendingBytes = 0;
    m_peakRetainedBytes = 0;
}
}
