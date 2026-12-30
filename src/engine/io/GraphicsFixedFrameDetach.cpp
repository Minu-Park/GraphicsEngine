#include "engine/io/GraphicsFixedFrameDetach.h"

#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsSaveSnapshot.h"

#include <QCoreApplication>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
#ifdef GRAPHICSENGINE_TESTING
thread_local GraphicsFrameContext* g_saveCopyContext = nullptr;
#endif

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
                                                               LocalSpanCopies& copies,
                                                               GraphicsFrameContext& copyContext)
{
    if (!frame || !frame->isValid()) return frame;
    GraphicsFrameAssembler assembler(copyContext);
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

/** Replaces a handle by one to a frame with only this resource and the components that it refers to. */
template <typename Payload>
[[nodiscard]] bool detach(GraphicsResourceHandle<Payload>& handle,
                          const GraphicsResourceHandle<Payload>& source,
                          graphics_frame_detail::GraphicsResourceList<Payload> graphics_frame_detail::GraphicsFrameContent::* const list,
                          LocalSpanCopies& copies, GraphicsFrameContext& copyContext)
{
    handle = {};
    if (!source) return true;
    GraphicsFrameAssembler assembler(copyContext);
    auto& content = assembler.content();
    (content.*list).push_back(source.resource());
    if constexpr (std::is_same_v<Payload, GraphicsImage>)
    {
        // An image that names a registration target publishes only with that range.
        const std::string& targetId = source.descriptor().registeredResourceId;
        if (!targetId.empty())
        {
            const auto target = std::find_if(source.frame().ranges().begin(), source.frame().ranges().end(),
                [&targetId](const GraphicsRangeResource& range) { return range.descriptor.id == targetId; });
            if (target == source.frame().ranges().end()) return false;
            content.ranges.push_back(*target);
        }
    }
    const auto uses = [&content](const GraphicsSampleComponentResource& component) {
        for (const auto& image : content.images)
            if (refersToGraphicsSource(image, component.descriptor.id)) return true;
        for (const auto& range : content.ranges)
            if (refersToGraphicsSource(range, component.descriptor.id)) return true;
        return false;
    };
    for (const auto& component : source.frame().sourceComponents())
        if (uses(component)) content.sourceComponents.push_back(component);
    // Also succeeds without copies when every kept sample is local or shared elastic memory:
    // only the selected resource and its target range stay in the snapshot.
    if (copies.moveSpans(assembler) == LocalSpanCopies::Outcome::Failed) return false;
    auto published = std::move(assembler).publish();
    if (!published) return false;
    const GraphicsFrame& frame = published.value();
    if constexpr (std::is_same_v<Payload, RangeFrame>) handle = {frame, frame.ranges().front()};
    else handle = {frame, frame.images().front()};
    return true;
}

} // namespace

#ifdef GRAPHICSENGINE_TESTING
graphics_fixed_detach_testing::ScopedSaveCopyContext::ScopedSaveCopyContext(GraphicsFrameContext& context) noexcept
    : m_previous(std::exchange(g_saveCopyContext, &context))
{
}

graphics_fixed_detach_testing::ScopedSaveCopyContext::~ScopedSaveCopyContext()
{
    g_saveCopyContext = m_previous;
}
#endif

std::shared_ptr<const GraphicsFrame> detachFixedBufferFrame(const std::shared_ptr<const GraphicsFrame>& frame)
{
    LocalSpanCopies copies;
    return detachFrame(frame, copies, GraphicsFrameContext::local());
}

bool detachFixedBufferSaveSnapshot(GraphicsSaveSnapshot& snapshot)
{
    // Keeps every fixed buffer until the end: a buffer that the device could fill again in between
    // must not be taken for one that was copied already.
    const GraphicsSaveSnapshot original = snapshot;
    snapshot.captureError.clear();
    LocalSpanCopies copies;
#ifdef GRAPHICSENGINE_TESTING
    auto& copyContext = g_saveCopyContext != nullptr ? *g_saveCopyContext : GraphicsFrameContext::local();
#else
    auto& copyContext = GraphicsFrameContext::local();
#endif
    const auto fail = [&snapshot](const char* const reason) {
        // Never leave a handle that still holds a device buffer after a reported failure.
        snapshot.frame.reset();
        for (auto& source : snapshot.scene.sources) source.root.reset();
        snapshot.image.nativeImage.reset();
        snapshot.image.rangeFrame.reset();
        snapshot.captureError = QCoreApplication::translate("GraphicsEngine", reason);
        return false;
    };
    constexpr const char* kCopyFailure = "The data to save could not be copied out of the device buffer.";
    // The frame is usually one of the scene roots; both stay the same frame.
    std::shared_ptr<const GraphicsFrame> detachedFrame;
    if (original.frame)
    {
        detachedFrame = detachFrame(original.frame, copies, copyContext);
        if (!detachedFrame) return fail(kCopyFailure);
    }
    snapshot.frame = detachedFrame;
    for (std::size_t index = 0U; index < snapshot.scene.sources.size(); ++index)
    {
        const std::shared_ptr<const GraphicsFrame>& originalRoot = original.scene.sources[index].root;
        if (original.frame && originalRoot == original.frame)
        {
            snapshot.scene.sources[index].root = detachedFrame;
            continue;
        }
        if (!originalRoot)
        {
            snapshot.scene.sources[index].root.reset();
            continue;
        }
        auto detached = detachFrame(originalRoot, copies, copyContext);
        if (!detached) return fail(kCopyFailure);
        snapshot.scene.sources[index].root = std::move(detached);
    }
    if (!detach(snapshot.image.nativeImage, original.image.nativeImage,
                &graphics_frame_detail::GraphicsFrameContent::images, copies, copyContext))
        return fail(kCopyFailure);
    if (!detach(snapshot.image.rangeFrame, original.image.rangeFrame,
                &graphics_frame_detail::GraphicsFrameContent::ranges, copies, copyContext))
        return fail(kCopyFailure);
    return true;
}
