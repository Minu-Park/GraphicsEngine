#pragma once

/**
 * @file GraphicsFrameAssembler.h
 * @brief Internal: places samples and resources into one GraphicsFrame.
 *
 * GraphicsFrameBuilder is the public way to create a frame and uses this class.
 * GraphicsEngine code uses it directly when it places samples itself. Samples enter a
 * frame in exactly four ways, and only copy() and a Mutable borrow() copy:
 *
 * | Mode   | Call                     | Copies |
 * |--------|--------------------------|--------|
 * | Write  | reserve<T>() + seal()    | none   |
 * | Copy   | copy<T>()                | one    |
 * | Move   | adopt<T>(std::vector&&)  | none   |
 * | Borrow | borrow<T>(backing, ...)  | none   |
 * | Borrow | borrow<T>(owner, ...)    | none for Immutable on Local, one for Mutable |
 *
 * The assembler is neither copyable nor movable, so the write regions it grants can refer
 * to it. Destroying it without publishing releases everything it created while keeping
 * unadded reserved allocations Writable; publish() marks every allocation referenced by
 * the published content as Published, including spans sealed on another assembler and
 * added to this frame.
 *
 * The frame content comes from the context's GraphicsFrameContentPool on first
 * use, or from the counted heap fallback when the context has no pool or the
 * pool is exhausted. publish() hands that content to the frame without a copy.
 */

#include "GraphicsFrameContext.h"
#include "GraphicsFrameTypes.h"
#include "GraphicsSpan.h"
#include "GraphicsWriteRegion.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

class GraphicsSharedAllocation;
namespace GraphicsFramePlane
{
class PrevalidationProvider;
}

namespace graphics_frame_detail
{
/** Whether borrowed producer storage may change after it is handed over. */
enum class GraphicsBorrow : std::uint8_t
{
    /** The owner guarantees the samples never change while referenced. */
    Immutable,
    /** The producer may write again; the context copies. */
    Mutable
};

class GraphicsFrameAssembler final
{
public:
    explicit GraphicsFrameAssembler(GraphicsFrameContext& context = GraphicsFrameContext::local()) noexcept
        : m_context(&context)
    {
    }
    GraphicsFrameAssembler(const GraphicsFrameAssembler&) = delete;
    GraphicsFrameAssembler& operator=(const GraphicsFrameAssembler&) = delete;
    GraphicsFrameAssembler(GraphicsFrameAssembler&&) = delete;
    GraphicsFrameAssembler& operator=(GraphicsFrameAssembler&&) = delete;

    /** Write: grants write authority over @p count new samples of this transaction. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsWriteRegion<T>> reserve(const std::size_t count,
                                                                 const std::size_t alignment = alignof(T))
    {
        static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");
        if (m_published) return GraphicsFrameError::InvalidInput;
        if (alignment < alignof(T) || (alignment & (alignment - 1U)) != 0U || count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        auto allocation = m_context->allocate(count * sizeof(T), alignment);
        if (!allocation) return allocation.error();
        auto slice = std::move(allocation).value();
        GraphicsAllocationRef ref = std::move(slice.backing);
        if (!ref || ref->state() != GraphicsAllocationState::Writable || slice.offset > ref->capacity()
            || slice.size > ref->capacity() - slice.offset || slice.size < count * sizeof(T)
            || slice.offset % alignment != 0U || !ref->base()
            || reinterpret_cast<std::uintptr_t>(ref->base() + slice.offset) % alignment != 0U)
            return GraphicsFrameError::Allocation;
        auto* data = reinterpret_cast<T*>(ref.mutableGet()->writableBase() + slice.offset);
        return GraphicsWriteRegion<T>(std::move(ref), data, count, &m_openRegions);
    }

    /** Ends write authority over @p region and returns its immutable samples. */
    template <typename T>
    [[nodiscard]] GraphicsSpan<T> seal(GraphicsWriteRegion<T>&& region) noexcept
    {
        if (region.m_openRegions != &m_openRegions) return {};
        const T* data = region.m_data;
        const std::size_t size = region.m_size;
        GraphicsAllocationRef allocation = region.close();
        recordReserved(allocation);
        return GraphicsSpan<T>(std::move(allocation), data, size);
    }

    /** Copy: the context allocates and copies while @p data is valid. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> copy(const T* data, const std::size_t count)
    {
        if (count != 0 && data == nullptr) return GraphicsFrameError::InvalidInput;
        auto region = reserve<T>(count);
        if (!region) return region.error();
        if (count != 0) std::memcpy(region.value().data(), data, count * sizeof(T));
        return seal(std::move(region).value());
    }

    /** Move: the vector's heap block becomes frame storage without a copy. */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> adopt(std::vector<T>&& values)
    {
        if (values.empty()) return GraphicsSpan<T>();
        const std::size_t count = values.size();
        if (values.capacity() > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        const std::size_t capacityBytes = values.capacity() * sizeof(T);
        auto refResult = m_context->admitExternal(
            GraphicsAllocationOrigin::Adopted, capacityBytes,
            [](void* state) noexcept -> GraphicsAllocation* {
                auto* vec = static_cast<std::vector<T>*>(state);
                return VectorAllocation<T>::create(std::move(*vec));
            },
            &values);
        if (!refResult) return refResult.error();
        GraphicsAllocationRef ref = std::move(refResult).value();
        const auto* data = reinterpret_cast<const T*>(ref->base());
        return GraphicsSpan<T>(std::move(ref), data, count);
    }

    /**
     * Borrow: references Immutable storage through @p owner on Local contexts, or copies Mutable storage.
     * Managed contexts reject span-only Immutable ownership claims with InvalidInput because a span
     * length alone cannot attribute or deduplicate the whole backing block; use
     * makeGraphicsExternalBacking() with borrow(const GraphicsExternalBacking&, ...) instead.
     * Frame import applies the same rule: a span-only owner borrow is never re-bound into a Managed
     * domain (GraphicsAllocation::attributesWholeBlock() is false) and is copied instead, see
     * importGraphicsFrame().
     */
    template <typename T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> borrow(std::shared_ptr<const void> owner, const T* data,
                                                         const std::size_t count, const GraphicsBorrow mode)
    {
        if (m_published) return GraphicsFrameError::InvalidInput;
        if (mode == GraphicsBorrow::Immutable && owner && m_context->isManaged())
        {
            // Managed contexts reject span-only Immutable ownership claims so capacity is
            // attributed once per GraphicsExternalBacking block rather than per span.
            return GraphicsFrameError::InvalidInput;
        }
        if (count == 0) return GraphicsSpan<T>();
        if (data == nullptr || reinterpret_cast<std::uintptr_t>(data) % alignof(T) != 0
            || count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        if (mode == GraphicsBorrow::Mutable || !owner) return copy(data, count);
        struct BorrowState
        {
            std::shared_ptr<const void> owner;
            const void* data;
            std::size_t bytes;
        } state{std::move(owner), data, count * sizeof(T)};
        auto refResult = m_context->admitExternal(
            GraphicsAllocationOrigin::Borrowed, state.bytes,
            [](void* rawState) noexcept -> GraphicsAllocation* {
                auto* borrowState = static_cast<BorrowState*>(rawState);
                return OwnerAllocation::create(
                    std::move(borrowState->owner), borrowState->data, borrowState->bytes);
            },
            &state);
        if (!refResult) return refResult.error();
        return GraphicsSpan<T>(std::move(refResult).value(), data, count);
    }

    /** Borrow: references an immutable external backing block at @p byteOffset for @p elementCount samples. */
    template <class T>
    [[nodiscard]] GraphicsResult<GraphicsSpan<T>> borrow(const GraphicsExternalBacking& backing,
                                                         const std::size_t byteOffset,
                                                         const std::size_t elementCount)
    {
        static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");
        if (m_published || !backing) return GraphicsFrameError::InvalidInput;
        const GraphicsAllocationRef& backingRef = backing.m_allocation;
        if (!backingRef || !backingRef->base() || backingRef->capacity() == 0U
            || backingRef->state() != GraphicsAllocationState::Published)
        {
            return GraphicsFrameError::InvalidInput;
        }
        if (elementCount > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
        {
            return GraphicsFrameError::InvalidInput;
        }
        const std::size_t byteExtent = elementCount * sizeof(T);
        const std::size_t backingCapacity = backingRef->capacity();
        if (byteOffset > backingCapacity || byteExtent > backingCapacity - byteOffset)
        {
            return GraphicsFrameError::InvalidInput;
        }
        const std::byte* const ptr = backingRef->base() + byteOffset;
        if (reinterpret_cast<std::uintptr_t>(ptr) % alignof(T) != 0U)
        {
            return GraphicsFrameError::InvalidInput;
        }
        if (elementCount == 0U) return GraphicsSpan<T>();
        if (!hasRecordedAllocation(backingRef))
        {
            auto admitted = m_context->admitExternal(backingRef);
            if (!admitted) return admitted.error();
            recordReserved(admitted.value());
            return GraphicsSpan<T>(std::move(admitted).value(), reinterpret_cast<const T*>(ptr), elementCount);
        }
        return GraphicsSpan<T>(backingRef, reinterpret_cast<const T*>(ptr), elementCount);
    }

    /** Slices a typed immutable span out of an existing byte span in the same allocation. */
    template <typename T>
    [[nodiscard]] static GraphicsResult<GraphicsSpan<T>> slice(const GraphicsSpan<std::uint8_t>& block,
                                                               const std::size_t byteOffset,
                                                               const std::size_t count) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>, "frame samples must be trivially copyable");
        if (count == 0U) return GraphicsSpan<T>();
        if (count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            return GraphicsFrameError::InvalidInput;
        const std::size_t bytes = count * sizeof(T);
        if (byteOffset > block.size() || bytes > block.size() - byteOffset)
            return GraphicsFrameError::InvalidInput;
        const std::uint8_t* ptr = block.data() + byteOffset;
        if (reinterpret_cast<std::uintptr_t>(ptr) % alignof(T) != 0U)
            return GraphicsFrameError::InvalidInput;
        return GraphicsSpan<T>(block.allocation(), reinterpret_cast<const T*>(ptr), count);
    }

    /** Reinterprets a typed span as an immutable byte span sharing the same allocation. */
    template <typename T>
    [[nodiscard]] static GraphicsSpan<std::uint8_t> asBytes(const GraphicsSpan<T>& span) noexcept
    {
        if (span.empty()) return {};
        return GraphicsSpan<std::uint8_t>(
            span.allocation(), reinterpret_cast<const std::uint8_t*>(span.data()), span.sizeBytes());
    }

    /** Mutable resources and metadata of this in-progress transaction. */
    [[nodiscard]] GraphicsFrameContent& content() { return ensureContent(); }
    [[nodiscard]] const GraphicsFrameContent& content() const noexcept
    {
        return m_content ? *m_content : defaultValue<GraphicsFrameContent>();
    }

    /** Seeds this transaction from a published frame without copying samples. */
    GraphicsFrameAssembler& revise(const GraphicsFrame& source)
    {
        GraphicsFrameContent& content = ensureContent();
        if (source.m_content) content = *source.m_content;
        else content.reset();
        return *this;
    }

    /**
     * The add*() calls assign into the recycled content (see
     * GraphicsFrameContent::addImage()), so strings and payload descriptors that
     * the caller keeps across frames cost no allocation once the pool is warm.
     * An rvalue payload hands its span references to the content; a const one
     * is copied and the caller keeps its references.
     */
    GraphicsFrameAssembler& addImage(const std::string_view id, const GraphicsImage& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addImage(id, value, displayName, groupId);
        return *this;
    }

    GraphicsFrameAssembler& addImage(const std::string_view id, GraphicsImage&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addImage(id, std::move(value), displayName, groupId);
        return *this;
    }

    GraphicsFrameAssembler& addRange(const std::string_view id, const RangeFrame& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addRange(id, value, displayName, groupId);
        return *this;
    }

    GraphicsFrameAssembler& addRange(const std::string_view id, RangeFrame&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addRange(id, std::move(value), displayName, groupId);
        return *this;
    }

    GraphicsFrameAssembler& addPointCloud(const std::string_view id, const PointCloudData& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addPointCloud(id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameAssembler& addPointCloud(const std::string_view id, PointCloudData&& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addPointCloud(id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameAssembler& addSurface(const std::string_view id, const SurfaceMeshData& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addSurface(id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameAssembler& addSurface(const std::string_view id, SurfaceMeshData&& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addSurface(id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    /** Metadata of this in-progress transaction. */
    [[nodiscard]] GraphicsFrameMetadata& metadata() { return ensureContent().metadata; }

    /**
     * Materializes no sample arrays. Reconstructs immutable typed views after
     * the canonical physical parts have been placed or remapped.
     * The same step is used by frame records before their structure check.
     */
    [[nodiscard]] static bool resolveSourceAliases(GraphicsFrameContent& content) noexcept
    {
        const auto sourcePart = [&](const GraphicsSampleAlias& alias, const SourceViewKind kind,
                                    const int width, const int height, const int stride,
                                    const GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown,
                                    const GraphicsImagePacking packing = GraphicsImagePacking::Packed)
            -> const GraphicsSpan<std::uint8_t>* {
            const auto source = std::find_if(content.sourceComponents.begin(), content.sourceComponents.end(),
                [&](const auto& resource) { return resource.descriptor.id == alias.sourceComponentId; });
            if (source == content.sourceComponents.end() || alias.partIndex >= source->payload.partBytes.size())
                return nullptr;
            const auto shape = sourceViewShape(source->payload.layout, alias.partIndex);
            const auto& bytes = source->payload.partBytes[alias.partIndex];
            if (!shape || shape->kind != kind || shape->width != width || shape->height != height
                || (kind == SourceViewKind::Image && (shape->stride != stride || shape->pixelFormat != pixelFormat
                    || shape->packing != packing)) || !shape->matchesReadableBytes(bytes.size()))
                return nullptr;
            if (reinterpret_cast<std::uintptr_t>(bytes.data()) % shape->alignment != 0U)
                return nullptr;
            return &bytes;
        };
        for (auto& resource : content.images)
        {
            if (resource.descriptor.sampleAliases.empty()) continue;
            const auto& alias = resource.descriptor.sampleAliases.front();
            auto& image = resource.payload;
            if (resource.descriptor.sampleAliases.size() != 1U || alias.sample != GraphicsAliasedSample::ImagePixels)
                return false;
            const auto* bytes = sourcePart(alias, SourceViewKind::Image, image.width, image.height, image.stride,
                                           image.pixelFormat, image.packing);
            if (!bytes) return false;
            if (!image.pixels.empty() && (image.pixels.data() != bytes->data()
                || image.pixels.size() != bytes->size() || image.pixels.allocation() != bytes->allocation())) return false;
            image.pixels = *bytes;
        }
        for (auto& resource : content.ranges)
        {
            if (resource.descriptor.sampleAliases.empty()) continue;
            const auto& alias = resource.descriptor.sampleAliases.front();
            auto& range = resource.payload;
            if (resource.descriptor.sampleAliases.size() != 1U || alias.sample != GraphicsAliasedSample::RangeZ)
                return false;
            const auto* bytes = sourcePart(alias, SourceViewKind::RangeZFloat32, range.width, range.height, 0);
            if (!bytes) return false;
            auto values = slice<float>(*bytes, 0U, bytes->size() / sizeof(float));
            if (!values) return false;
            if (!range.zValues.empty() && (range.zValues.data() != values.value().data()
                || range.zValues.size() != values.value().size()
                || range.zValues.allocation() != values.value().allocation())) return false;
            range.zValues = std::move(values).value();
        }
        const auto noAliases = [](const auto& resources) {
            return std::all_of(resources.begin(), resources.end(),
                               [](const auto& resource) { return resource.descriptor.sampleAliases.empty(); });
        };
        return noAliases(content.sourceComponents) && noAliases(content.pointClouds) && noAliases(content.surfaces);
    }

    /** Publishes once; the write regions and content() must not be used afterwards. */
    [[nodiscard]] GraphicsResult<GraphicsFrame> publish()
    {
        if (m_published) return GraphicsFrameError::InvalidInput;
        if (m_openRegions != 0U) return GraphicsFrameError::UnsealedWrite;
        GraphicsFrameContent& content = ensureContent();
        if (!resolveSourceAliases(content))
            return {GraphicsFrameError::InvalidInput, "A sample alias does not match the original source part."};
        if (!content.isValid()) return {GraphicsFrameError::InvalidInput, content.validationFailureReason()};
        if (m_context->isManaged() && !allSpansBelongToManagedDomain(content))
        {
            // Managed publication-domain rule: reject any frame referencing a backing that is
            // neither admitted in this engine nor reserved by this assembler (for example,
            // foreign or Local spans brought in via revise() or content()).
            return {GraphicsFrameError::InvalidInput, "The frame refers to memory of another owner."};
        }
        // The reserve records live in the content slot; drop them (capacity kept) before the slot becomes the frame.
        m_content->reservedRecords.clear();
        std::shared_ptr<const GraphicsFrameContent> published = std::move(m_content);
        publishContentSpans(*published);
        m_published = true;
        for (std::size_t index = 0; index < m_reservedInlineCount; ++index) m_reservedInline[index] = {};
        m_reservedInlineCount = 0;
        return GraphicsFrame(std::move(published));
    }

    [[nodiscard]] bool isPublished() const noexcept { return m_published; }
    /** Write regions granted by reserve() and not yet sealed or released. */
    [[nodiscard]] std::size_t openWriteRegions() const noexcept { return m_openRegions; }

private:
    friend class ::GraphicsSharedAllocation;
    // Builds the spans of the host's structural validation of a publication transaction over probe storage.
    friend class ::GraphicsFramePlane::PrevalidationProvider;

    [[nodiscard]] GraphicsFrameContent& ensureContent()
    {
        if (!m_content) m_content = GraphicsFrameContentPool::acquire(m_context->contentPool().get());
        return *m_content;
    }

    [[nodiscard]] static GraphicsResult<GraphicsSpan<std::uint8_t>> importPublishedBytes(
        const GraphicsAllocationRef& allocation,
        const std::uint8_t* const data,
        const std::size_t bytes) noexcept
    {
        if (!allocation || allocation->base() == nullptr
            || allocation->state() != GraphicsAllocationState::Published)
        {
            return GraphicsFrameError::InvalidInput;
        }
        if (bytes == 0U) return GraphicsSpan<std::uint8_t>();
        const std::byte* const base = allocation->base();
        const std::byte* const ptr = reinterpret_cast<const std::byte*>(data);
        const std::size_t cap = allocation->capacity();
        if (data == nullptr || ptr < base) return GraphicsFrameError::InvalidInput;
        const std::size_t offset = static_cast<std::size_t>(ptr - base);
        if (offset > cap || bytes > cap - offset) return GraphicsFrameError::InvalidInput;
        return GraphicsSpan<std::uint8_t>(allocation, data, bytes);
    }

    static constexpr std::size_t kInlineReservedCapacity = 4U;

    struct SpanDomainValidator final
    {
        const GraphicsFrameAssembler* assembler = nullptr;
        std::uint64_t expectedDomainId = 0U;
        bool valid = true;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (span.empty() || !valid) return;
            const GraphicsAllocationRef& allocation = span.allocation();
            if (!allocation || expectedDomainId == 0U || allocation->domainId() != expectedDomainId)
            {
                valid = false;
                return;
            }
            const bool isAdmittedPublished = allocation->state() == GraphicsAllocationState::Published;
            const bool isReservedHere = assembler->hasRecordedAllocation(allocation);
            if (!isAdmittedPublished && !isReservedHere)
            {
                valid = false;
            }
        }
    };

    struct SpanPublisher final
    {
        template <typename T>
        void operator()(const GraphicsSpan<T>& span, std::size_t, std::size_t) const noexcept
        {
            const GraphicsAllocationRef& allocation = span.allocation();
            if (allocation && allocation->state() == GraphicsAllocationState::Writable)
            {
                allocation.mutableGet()->publish();
            }
        }
    };

    [[nodiscard]] bool allSpansBelongToManagedDomain(const GraphicsFrameContent& content) const noexcept
    {
        SpanDomainValidator validator{this, m_context->domainId(), true};
        graphics_frame_detail::forEachSpan(content, validator);
        return validator.valid;
    }

    static void publishContentSpans(const GraphicsFrameContent& content) noexcept
    {
        SpanPublisher visitor;
        graphics_frame_detail::forEachSpan(content, visitor);
    }

    [[nodiscard]] bool hasRecordedAllocation(const GraphicsAllocationRef& allocation) const noexcept
    {
        for (std::size_t i = 0; i < m_reservedInlineCount; ++i)
            if (m_reservedInline[i].get() == allocation.get()) return true;
        return m_content && m_content->reservedRecords.contains(allocation.get());
    }

    void recordReserved(const GraphicsAllocationRef& allocation)
    {
        if (hasRecordedAllocation(allocation)) return;
        if (m_reservedInlineCount < kInlineReservedCapacity)
        {
            m_reservedInline[m_reservedInlineCount++] = allocation;
            return;
        }
        // Beyond the inline records the list lives in the pooled content slot, so its capacity is
        // recycled with the slot and a steady frame with any number of reserves allocates nothing.
        ensureContent().reservedRecords.add(allocation);
    }

    GraphicsFrameContext* m_context;
    /** Pool slot or counted heap fallback; acquired on first use and handed to the frame by publish(). */
    std::shared_ptr<GraphicsFrameContent> m_content;
    std::size_t m_openRegions = 0;
    bool m_published = false;
    /** Reserved allocations of this transaction retained until publish() or abort. */
    std::array<GraphicsAllocationRef, kInlineReservedCapacity> m_reservedInline{};
    std::size_t m_reservedInlineCount = 0;
};
} // namespace graphics_frame_detail
