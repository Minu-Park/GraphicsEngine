#include "engine/presentation/PresentationByteLedger.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <utility>

namespace graphics::presentation
{
namespace
{
struct VectorToken
{
    explicit VectorToken(std::shared_ptr<std::atomic<std::size_t>> counter)
        : counter(std::move(counter))
    {
        this->counter->fetch_add(1, std::memory_order_relaxed);
    }

    ~VectorToken()
    {
        counter->fetch_sub(1, std::memory_order_relaxed);
    }

    std::shared_ptr<std::atomic<std::size_t>> counter;
};

template <typename Container, typename Visitor>
void addStorage(const Container& values, Visitor& visit)
{
    if (values.empty())
    {
        return;
    }
    // capacity() is the retained allocation. It can exceed size(), so the
    // ledger intentionally uses the conservative byte estimate. A borrowed
    // sample buffer reports its sample count, which is the retained span.
    visit(static_cast<std::uint64_t>(values.capacity()
        * sizeof(typename Container::value_type)));
}

template <typename Visitor>
void forEachStorage(const RangeFrame& frame, Visitor&& visit)
{
    addStorage(frame.zValues, visit);
    addStorage(frame.xValues, visit);
    addStorage(frame.yValues, visit);
    addStorage(frame.validMask, visit);
    addStorage(frame.intensityValidMask, visit);
    addStorage(frame.confidenceValidMask, visit);
    addStorage(frame.intensity, visit);
    addStorage(frame.confidence, visit);
    addStorage(frame.rangeRaw, visit);
    addStorage(frame.intensityRaw, visit);
    addStorage(frame.confidenceRaw, visit);
    addStorage(frame.rgb, visit);
}

template <typename Visitor>
void forEachStorage(const PointCloudData& frame, Visitor&& visit)
{
    addStorage(frame.xyz, visit);
    addStorage(frame.rgb, visit);
    for (const ScalarField& field : frame.scalarFields)
    {
        addStorage(field.values, visit);
    }
}

template <typename Visitor>
void forEachStorage(const SurfaceMeshData& frame, Visitor&& visit)
{
    addStorage(frame.xyz, visit);
    addStorage(frame.triangles, visit);
    addStorage(frame.scalars, visit);
    addStorage(frame.rgb, visit);
    for (const ScalarField& field : frame.scalarFields)
    {
        addStorage(field.values, visit);
    }
}
}

PresentationByteLedger::~PresentationByteLedger()
{
    // The adapter releases every Live retention before the retained frame is
    // destroyed. An entry left here would alias a reused frame address.
    assert(m_analysis.empty());
}

void PresentationByteLedger::appendVectorRef(
    Storage& storage, const std::uint64_t bytes)
{
    auto token = std::make_shared<VectorToken>(m_vectorTokenCount);
    std::shared_ptr<const void> strong = token;
    std::weak_ptr<const void> owner = strong;
    storage.refs.push_back({std::move(strong), std::move(owner), bytes});
}

PresentationByteLedger::Storage PresentationByteLedger::collect(const GraphicsFrame& frame)
{
    Storage storage;
    OwnerLess less;
    const auto appendImage = [&](const std::shared_ptr<const std::uint8_t>& image,
                                 const std::uint64_t bytes)
    {
        if (bytes == 0U || !image)
        {
            return;
        }
        // Image storage is owned by the frame/backend, not by the ledger. A
        // weak key is enough for identity: while the allocation is alive its
        // control block is stable, and a new allocation cannot alias it.
        std::weak_ptr<const void> owner = image;
        for (Storage::Ref& ref : storage.refs)
        {
            if (!less(ref.owner, owner) && !less(owner, ref.owner))
            {
                ref.bytes = std::max(ref.bytes, bytes);
                return;
            }
        }
        storage.refs.push_back({nullptr, std::move(owner), bytes});
    };
    for (const GraphicsImageResource& resource : frame.images)
    {
        appendImage(resource.payload.storage, resource.payload.size);
    }

    const auto appendVector = [&](const std::uint64_t bytes)
    {
        appendVectorRef(storage, bytes);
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

void PresentationByteLedger::setCurrent(Storage&& storage)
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
    releaseCurrentRefs();
    m_current = std::move(storage);
    updatePeaks();
}

void PresentationByteLedger::releaseCurrentRefs()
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
        if (entry != m_entries.end() && entry->second.inFlight > 0U)
        {
            --entry->second.inFlight;
        }
    }
    setCurrent(std::move(storage));
}

void PresentationByteLedger::releaseCurrent()
{
    releaseCurrentRefs();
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

#ifdef GRAPHICSENGINE_TESTING
std::size_t PresentationByteLedger::syntheticOwnerCount() const noexcept
{
    return m_vectorTokenCount->load(std::memory_order_relaxed);
}
#endif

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
    m_current = Storage();
    m_pendingBytes = 0;
    m_retainedBytes = 0;
    m_peakPendingBytes = 0;
    m_peakRetainedBytes = 0;
}
}
