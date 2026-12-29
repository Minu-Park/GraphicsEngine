#include "engine/io/GraphicsFixedFrameDetach.h"

#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsSaveSnapshot.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace
{

/**
 * Local copies of the fixed-buffer spans of one snapshot. A snapshot names the same samples in
 * several places, such as its frame, its scene and its selection; they are copied once and stay
 * shared between those places.
 */
class LocalSpanCopies final
{
public:
    enum class Outcome
    {
        /** No span belongs to a fixed buffer set. */
        Unchanged,
        Moved,
        /** No memory: the content still names the fixed buffers. */
        Failed
    };

    /** Points every fixed-buffer span of the content of @p assembler to its local copy. */
    [[nodiscard]] Outcome moveSpans(GraphicsFrameAssembler& assembler)
    {
        const std::size_t known = m_copies.size();
        Collector collector{*this};
        graphics_frame_detail::forEachSpan(assembler.content(), collector);
        if (!collector.found) return Outcome::Unchanged;
        if (!collector.valid || !copyFrom(known, collector.totalBytes, assembler))
        {
            m_copies.resize(known);
            return Outcome::Failed;
        }
        Mover mover{*this};
        graphics_frame_detail::forEachSpanMutable(assembler.content(), mover);
        return mover.valid ? Outcome::Moved : Outcome::Failed;
    }

private:
    /** Alignment of every copy; it covers each sample type and the vector width of the readers. */
    static constexpr std::size_t kAlignment = 64U;

    struct Copy
    {
        const void* source = nullptr;
        std::size_t bytes = 0;
        std::size_t offset = 0;
        GraphicsSpan<std::uint8_t> block;
    };

    [[nodiscard]] const Copy* find(const void* const source, const std::size_t bytes) const noexcept
    {
        const auto found = std::find_if(m_copies.begin(), m_copies.end(), [&](const Copy& copy) {
            return copy.source == source && copy.bytes == bytes;
        });
        return found == m_copies.end() ? nullptr : &*found;
    }

    template <typename T>
    [[nodiscard]] static bool isFixed(const GraphicsSpan<T>& span) noexcept
    {
        return !span.empty() && span.allocation()->isFixedBufferSet();
    }

    struct Collector final
    {
        LocalSpanCopies& copies;
        std::size_t totalBytes = 0;
        bool found = false;
        bool valid = true;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, const std::size_t alignment, std::size_t)
        {
            if (!valid || !isFixed(span)) return;
            found = true;
            const std::size_t bytes = span.sizeBytes();
            if (copies.find(span.data(), bytes) != nullptr) return;
            valid = alignment <= kAlignment
                && graphics_frame_detail::appendGraphicsAligned(totalBytes, bytes, kAlignment);
            if (valid) copies.m_copies.push_back({span.data(), bytes, totalBytes - bytes, {}});
        }
    };

    struct Mover final
    {
        const LocalSpanCopies& copies;
        bool valid = true;

        template <typename T>
        void operator()(GraphicsSpan<T>& span, std::size_t, std::size_t)
        {
            if (!valid || !isFixed(span)) return;
            const Copy* const copy = copies.find(span.data(), span.sizeBytes());
            valid = copy != nullptr;
            if (!valid) return;
            auto moved = GraphicsFrameAssembler::slice<T>(copy->block, copy->offset, span.size());
            valid = moved.hasValue();
            if (valid) span = std::move(moved).value();
        }
    };

    /** Fills the copies from @p first on, all in one block of @p totalBytes. */
    [[nodiscard]] bool copyFrom(const std::size_t first, const std::size_t totalBytes,
                                GraphicsFrameAssembler& assembler)
    {
        if (first == m_copies.size()) return true;
        auto reserved = assembler.reserve<std::uint8_t>(totalBytes, kAlignment);
        if (!reserved) return false;
        for (std::size_t index = first; index < m_copies.size(); ++index)
        {
            const Copy& copy = m_copies[index];
            std::memcpy(reserved.value().data() + copy.offset, copy.source, copy.bytes);
        }
        const GraphicsSpan<std::uint8_t> block = assembler.seal(std::move(reserved).value());
        for (std::size_t index = first; index < m_copies.size(); ++index) m_copies[index].block = block;
        return true;
    }

    std::vector<Copy> m_copies;
};

/** The frame with local copies, the frame itself without fixed buffers, or null without memory. */
[[nodiscard]] std::shared_ptr<const GraphicsFrame> detachFrame(const std::shared_ptr<const GraphicsFrame>& frame,
                                                               LocalSpanCopies& copies)
{
    if (!frame || !frame->isValid()) return frame;
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    assembler.revise(*frame);
    switch (copies.moveSpans(assembler))
    {
    case LocalSpanCopies::Outcome::Unchanged:
        return frame;
    case LocalSpanCopies::Outcome::Failed:
        return {};
    case LocalSpanCopies::Outcome::Moved:
        break;
    }
    auto detached = std::move(assembler).publish();
    if (!detached) return {};
    return std::make_shared<const GraphicsFrame>(std::move(detached).value());
}

/** The payload with local copies, or nothing when it stays as it is. */
template <typename Payload, typename Add, typename Extract>
[[nodiscard]] std::optional<Payload> detachPayload(const Payload& payload, LocalSpanCopies& copies, Add&& add,
                                                   Extract&& extract)
{
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    add(assembler, payload);
    if (copies.moveSpans(assembler) != LocalSpanCopies::Outcome::Moved) return std::nullopt;
    const auto published = std::move(assembler).publish();
    if (!published) return std::nullopt;
    return extract(published.value());
}

void detach(GraphicsRangeHandle& range, LocalSpanCopies& copies)
{
    if (!range) return;
    const GraphicsRangeResource* original = nullptr;
    for (const auto& resource : range.frame().ranges())
        if (&resource.payload == &*range)
        {
            original = &resource;
            break;
        }
    const GraphicsResourceDescriptor& descriptor = original ? original->descriptor : range.descriptor();
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    assembler.addRange(descriptor.id, *range, descriptor.displayName, descriptor.groupId);
    auto& added = assembler.content().ranges.back();
    added.descriptor = descriptor;
    if (original) added.initialView = original->initialView;
    for (const auto& source : range.frame().sourceComponents())
    {
        const bool referenced = std::any_of(descriptor.sampleAliases.begin(), descriptor.sampleAliases.end(),
            [&](const auto& alias) { return alias.sourceComponentId == source.descriptor.id; })
            || std::any_of(descriptor.derivedFromSources.begin(), descriptor.derivedFromSources.end(),
            [&](const auto& reference) { return reference.sourceComponentId == source.descriptor.id; });
        if (referenced) assembler.content().sourceComponents.push_back(source);
    }
    if (copies.moveSpans(assembler) != LocalSpanCopies::Outcome::Moved) return;
    auto published = std::move(assembler).publish();
    if (!published) return;
    range = GraphicsRangeHandle(published.value(), published.value().ranges().front());
}

void detach(std::shared_ptr<const PointCloudData>& cloud, LocalSpanCopies& copies)
{
    if (!cloud) return;
    auto detached = detachPayload(
        *cloud, copies, [](GraphicsFrameAssembler& a, const PointCloudData& p) { a.addPointCloud("cloud", p); },
        [](const GraphicsFrame& f) { return f.pointClouds().front().payload; });
    if (detached) cloud = std::make_shared<const PointCloudData>(std::move(*detached));
}

void detach(std::shared_ptr<const SurfaceMeshData>& surface, LocalSpanCopies& copies)
{
    if (!surface) return;
    auto detached = detachPayload(
        *surface, copies, [](GraphicsFrameAssembler& a, const SurfaceMeshData& s) { a.addSurface("surface", s); },
        [](const GraphicsFrame& f) { return f.surfaces().front().payload; });
    if (detached) surface = std::make_shared<const SurfaceMeshData>(std::move(*detached));
}

void detach(std::optional<GraphicsImage>& image, LocalSpanCopies& copies)
{
    if (!image) return;
    auto detached = detachPayload(
        *image, copies, [](GraphicsFrameAssembler& a, const GraphicsImage& i) { a.addImage("image", i); },
        [](const GraphicsFrame& f) { return f.images().front().payload; });
    if (detached) image = std::move(detached);
}

} // namespace

std::shared_ptr<const GraphicsFrame> detachFixedBufferFrame(const std::shared_ptr<const GraphicsFrame>& frame)
{
    LocalSpanCopies copies;
    return detachFrame(frame, copies);
}

void detachFixedBufferSaveSnapshot(GraphicsSaveSnapshot& snapshot)
{
    // Keeps every fixed buffer until the end: a buffer that the device could fill again in between
    // must not be taken for one that was copied already.
    const GraphicsSaveSnapshot original = snapshot;
    LocalSpanCopies copies;
    // The frame is usually one of the scene roots; both stay the same frame.
    const auto detachRoot = [&](std::shared_ptr<const GraphicsFrame>& root) {
        if (auto detached = detachFrame(root, copies)) root = std::move(detached);
    };
    detachRoot(snapshot.frame);
    for (auto& source : snapshot.scene.sources)
    {
        if (source.root == original.frame)
            source.root = snapshot.frame;
        else
            detachRoot(source.root);
    }
    detach(snapshot.selected.range, copies);
    detach(snapshot.selected.pointCloud, copies);
    detach(snapshot.selected.surface, copies);
    detach(snapshot.image.nativeImage, copies);
    detach(snapshot.image.rangeFrame, copies);
}
