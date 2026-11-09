#include "engine/presentation/PresentationByteLedger.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace graphics::presentation
{
namespace
{
template <typename Visitor>
void forEachStorage(const RangeFrame& frame, Visitor&& visit)
{
    const auto add = [&](const auto& values)
    {
        if (values.empty())
        {
            return;
        }
        using Value = typename std::decay_t<decltype(values)>::value_type;
        visit(static_cast<const void*>(values.data()),
              static_cast<std::uint64_t>(values.capacity() * sizeof(Value)));
    };
    add(frame.zValues);
    add(frame.xValues);
    add(frame.yValues);
    add(frame.validMask);
    add(frame.intensityValidMask);
    add(frame.confidenceValidMask);
    add(frame.intensity);
    add(frame.confidence);
    add(frame.rangeRaw);
    add(frame.intensityRaw);
    add(frame.confidenceRaw);
    add(frame.rgb);
}

template <typename Visitor>
void forEachStorage(const PointCloudData& frame, Visitor&& visit)
{
    const auto add = [&](const auto& values)
    {
        if (values.empty())
        {
            return;
        }
        using Value = typename std::decay_t<decltype(values)>::value_type;
        visit(static_cast<const void*>(values.data()),
              static_cast<std::uint64_t>(values.capacity() * sizeof(Value)));
    };
    add(frame.xyz);
    add(frame.rgb);
    for (const ScalarField& field : frame.scalarFields)
    {
        add(field.values);
    }
}

template <typename Visitor>
void forEachStorage(const SurfaceMeshData& frame, Visitor&& visit)
{
    const auto add = [&](const auto& values)
    {
        if (values.empty())
        {
            return;
        }
        using Value = typename std::decay_t<decltype(values)>::value_type;
        visit(static_cast<const void*>(values.data()),
              static_cast<std::uint64_t>(values.capacity() * sizeof(Value)));
    };
    add(frame.xyz);
    add(frame.triangles);
    add(frame.scalars);
    add(frame.rgb);
    for (const ScalarField& field : frame.scalarFields)
    {
        add(field.values);
    }
}
}

PresentationByteLedger::~PresentationByteLedger() = default;

std::shared_ptr<const void>& PresentationByteLedger::syntheticOwner(const void* key)
{
    auto& owner = m_syntheticOwners[key];
    if (!owner)
    {
        // The frame owns the vector memory. This control block only gives the
        // buffer a stable owner identity while the ledger entry is live.
        owner = std::shared_ptr<const void>(key, [](const void*) {});
    }
    return owner;
}

void PresentationByteLedger::appendVectorRef(
    Storage& storage, const void* data, const std::uint64_t bytes)
{
    if (data == nullptr)
    {
        return;
    }
    for (Storage::Ref& ref : storage.refs)
    {
        if (ref.syntheticKey == data)
        {
            ref.bytes = std::max(ref.bytes, bytes);
            return;
        }
    }
    auto& owner = syntheticOwner(data);
    storage.refs.push_back({owner, bytes, data});
}

PresentationByteLedger::Storage PresentationByteLedger::collect(const GraphicsFrame& frame)
{
    Storage storage;
    OwnerLess less;
    const auto appendImage = [&](const std::weak_ptr<const void>& owner, const std::uint64_t bytes)
    {
        if (bytes == 0U)
        {
            return;
        }
        for (Storage::Ref& ref : storage.refs)
        {
            if (!less(ref.owner, owner) && !less(owner, ref.owner))
            {
                ref.bytes = std::max(ref.bytes, bytes);
                return;
            }
        }
        storage.refs.push_back({owner, bytes, nullptr});
    };
    for (const GraphicsImageResource& resource : frame.images)
    {
        if (resource.payload.storage)
        {
            appendImage(resource.payload.storage, resource.payload.size);
        }
    }

    const auto appendVector = [&](const void* data, const std::uint64_t bytes)
    {
        appendVectorRef(storage, data, bytes);
    };
    for (const GraphicsRangeResource& resource : frame.ranges)
    {
        forEachStorage(resource.payload, appendVector);
    }
    for (const GraphicsPointCloudResource& resource : frame.pointClouds)
    {
        forEachStorage(resource.payload, appendVector);
    }
    for (const GraphicsSurfaceResource& resource : frame.surfaces)
    {
        forEachStorage(resource.payload, appendVector);
    }
    return storage;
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
    OwnerLess less;
    const auto contains = [&](const Storage& candidate, const Owner& owner)
    {
        for (const Storage::Ref& ref : candidate.refs)
        {
            if (!less(ref.owner, owner) && !less(owner, ref.owner))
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

void PresentationByteLedger::addPendingRefs(const Storage& storage)
{
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
            entry->second.syntheticKey = ref.syntheticKey;
        }
        else
        {
            if (ref.bytes > entry->second.bytes)
            {
                if (entry->second.pending > 0U && entry->second.retainedRefs() == 0U)
                {
                    m_pendingBytes += ref.bytes - entry->second.bytes;
                }
                entry->second.bytes = ref.bytes;
            }
            if (entry->second.syntheticKey == nullptr)
            {
                entry->second.syntheticKey = ref.syntheticKey;
            }
        }
        if (entry->second.pending == 0U && entry->second.retainedRefs() == 0U)
        {
            m_pendingBytes += entry->second.bytes;
        }
        ++entry->second.pending;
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
        if (entry->second.pending == 0U && entry->second.retainedRefs() == 0U)
        {
            m_pendingBytes -= std::min(m_pendingBytes, entry->second.bytes);
        }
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
    if (entry->second.syntheticKey != nullptr)
    {
        m_syntheticOwners.erase(entry->second.syntheticKey);
        m_entries.erase(entry);
        return;
    }
    // Retain a zero-reference image identity while its shared owner is alive.
    // Reusing the map node avoids an erase/reinsert for every coalesced frame;
    // retired entries are pruned once the owner expires and the map grows.
    if (entry->first.expired())
    {
        m_entries.erase(entry);
    }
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

void PresentationByteLedger::replaceFrame(const std::uint64_t sequence, Storage&& storage)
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
            entry->second.syntheticKey = ref.syntheticKey;
        }
        else if (ref.bytes > entry->second.bytes)
        {
            entry->second.bytes = ref.bytes;
        }
        ++entry->second.inFlight;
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
        if (entry->second.pending == 0U && entry->second.retainedRefs() == 0U)
        {
            m_pendingBytes -= std::min(m_pendingBytes, entry->second.bytes);
        }
        ++entry->second.inFlight;
    }
    m_inFlightFrames.insert_or_assign(sequence, std::move(storage));
    updatePeaks();
}

void PresentationByteLedger::releaseInFlight(const std::uint64_t sequence)
{
    const auto inFlight = m_inFlightFrames.find(sequence);
    if (inFlight == m_inFlightFrames.end())
    {
        return;
    }
    Storage storage = std::move(inFlight->second);
    m_inFlightFrames.erase(inFlight);
    releaseInFlightRefs(storage);
    updatePeaks();
}

void PresentationByteLedger::markApplied(const std::uint64_t sequence)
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
        if (entry == m_entries.end() || entry->second.inFlight == 0U)
        {
            continue;
        }
        --entry->second.inFlight;
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes += entry->second.bytes;
        }
        ++entry->second.current;
    }

    // Add the new current before releasing the previous one so a shared
    // identity never transiently leaves retainedBytes.
    Storage previous = std::move(m_current);
    m_current = Storage();
    for (const Storage::Ref& ref : previous.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.current == 0U)
        {
            continue;
        }
        --entry->second.current;
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes -= std::min(m_retainedBytes, entry->second.bytes);
        }
        eraseEntryIfUnused(ref.owner);
    }
    m_current = std::move(storage);
    updatePeaks();
}

void PresentationByteLedger::markAppliedDirect(
    const std::uint64_t sequence, const GraphicsFrame& frame)
{
    (void)sequence;
    Storage storage = collect(frame);
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
            entry->second.syntheticKey = ref.syntheticKey;
        }
        else if (ref.bytes > entry->second.bytes)
        {
            entry->second.bytes = ref.bytes;
        }
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes += entry->second.bytes;
        }
        ++entry->second.current;
    }

    Storage previous = std::move(m_current);
    m_current = Storage();
    for (const Storage::Ref& ref : previous.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.current == 0U)
        {
            continue;
        }
        --entry->second.current;
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes -= std::min(m_retainedBytes, entry->second.bytes);
        }
        eraseEntryIfUnused(ref.owner);
    }
    m_current = std::move(storage);
    updatePeaks();
}

void PresentationByteLedger::releaseCurrent()
{
    Storage previous = std::move(m_current);
    m_current = Storage();
    for (const Storage::Ref& ref : previous.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.current == 0U)
        {
            continue;
        }
        --entry->second.current;
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes -= std::min(m_retainedBytes, entry->second.bytes);
        }
        eraseEntryIfUnused(ref.owner);
    }
}

void PresentationByteLedger::retainAnalysis(const GraphicsFrame& frame)
{
    Storage storage = collect(frame);
    for (const Storage::Ref& ref : storage.refs)
    {
        auto [entry, inserted] = m_entries.try_emplace(ref.owner);
        if (inserted)
        {
            entry->second.bytes = ref.bytes;
            entry->second.syntheticKey = ref.syntheticKey;
        }
        else if (ref.bytes > entry->second.bytes)
        {
            entry->second.bytes = ref.bytes;
        }
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes += entry->second.bytes;
        }
        ++entry->second.analysis;
    }
    updatePeaks();
}

void PresentationByteLedger::releaseAnalysis(const GraphicsFrame& frame)
{
    Storage storage = collect(frame);
    for (const Storage::Ref& ref : storage.refs)
    {
        const auto entry = m_entries.find(ref.owner);
        if (entry == m_entries.end() || entry->second.analysis == 0U)
        {
            continue;
        }
        --entry->second.analysis;
        if (entry->second.retainedRefs() == 0U)
        {
            m_retainedBytes -= std::min(m_retainedBytes, entry->second.bytes);
        }
        eraseEntryIfUnused(ref.owner);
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
    m_syntheticOwners.clear();
    m_pendingFrames.clear();
    m_inFlightFrames.clear();
    m_current = Storage();
    m_pendingBytes = 0;
    m_retainedBytes = 0;
    m_peakPendingBytes = 0;
    m_peakRetainedBytes = 0;
}
}
