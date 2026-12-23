#pragma once

/**
 * @file GraphicsFrameBuilder.h
 * @brief Creates a GraphicsFrame.
 *
 * One builder creates one frame. add*() states the shape of a resource and returns it;
 * the producer then fills its samples and members, and publish() returns the frame. The
 * builder obtains the memory of everything added so far in one block when samples are
 * first accessed, or in publish(). It remembers the first error, so only the result of
 * publish() has to be checked.
 *
 * GraphicsEngine code can also place samples itself. They enter the frame in exactly four
 * ways, and only copy() and a Mutable borrow() copy:
 *
 * | Mode   | Call                     | Copies |
 * |--------|--------------------------|--------|
 * | Write  | reserve<T>() + seal()    | none   |
 * | Copy   | copy<T>()                | one    |
 * | Move   | adopt<T>(std::vector&&)  | none   |
 * | Borrow | borrow<T>(backing, ...)  | none   |
 * | Borrow | borrow<T>(owner, ...)    | none for Immutable on Local, one for Mutable |
 *
 * The builder is neither copyable nor movable, so the resources and write regions it
 * grants can refer to it. Destroying it without publishing releases everything it
 * created while keeping unadded reserved allocations Writable; publish() marks
 * every allocation referenced by the published content as Published, including
 * spans sealed on another builder and added to this frame.
 *
 * The frame content comes from the context's GraphicsFrameContentPool on first
 * use, or from the counted heap fallback when the context has no pool or the
 * pool is exhausted. publish() hands that content to the frame without a copy.
 */

#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsImageSource.h"
#include "engine/GraphicsSpan.h"
#include "engine/GraphicsWriteLayout.h"
#include "engine/GraphicsWriteRegion.h"
#include "graphics/data/GraphicsRangeLayout.h"

#include <algorithm>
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
namespace GraphicsFramePlane {
class PrevalidationImporter;
}

/** Whether borrowed producer storage may change after it is handed over. */
enum class GraphicsBorrow : std::uint8_t
{
    /** The owner guarantees the samples never change while referenced. */
    Immutable,
    /** The producer may write again; the context copies. */
    Mutable
};

/** @brief Channels a point cloud has besides its coordinates. */
enum class GraphicsPointCloudChannel : std::uint8_t
{
    None = 0U,
    /** Three bytes per point. */
    Rgb = 1U << 0U
};

/** @brief Channels a surface has besides its coordinates and triangles; combine them with `|`. */
enum class GraphicsSurfaceChannel : std::uint8_t
{
    None = 0U,
    /** Three bytes per point. */
    Rgb = 1U << 0U,
    /** One value per point. */
    Scalars = 1U << 1U
};

[[nodiscard]] constexpr GraphicsSurfaceChannel operator|(
    const GraphicsSurfaceChannel left, const GraphicsSurfaceChannel right) noexcept
{
    return static_cast<GraphicsSurfaceChannel>(static_cast<std::uint8_t>(left) | static_cast<std::uint8_t>(right));
}

class GraphicsFrameBuilder final
{
    /**
     * A resource of the frame under construction, valid until publish(). `->` reaches the
     * members that a reader of the frame sees. Sample pointers are null after an error, and
     * for a channel that was not requested.
     */
    template <typename Payload>
    class Resource
    {
    public:
        [[nodiscard]] Payload* operator->() const noexcept { return &entry().payload; }
        [[nodiscard]] Payload& operator*() const noexcept { return entry().payload; }
        [[nodiscard]] GraphicsResourceDescriptor& descriptor() const noexcept { return entry().descriptor; }
        [[nodiscard]] GraphicsCaptureInfo& capture() const noexcept { return entry().descriptor.capture; }
        /** Obtains the memory if needed; false after an error, which publish() returns. */
        [[nodiscard]] explicit operator bool() const { return m_builder->commit(); }

    protected:
        Resource(GraphicsFrameBuilder& builder, const std::size_t index) noexcept
            : m_builder(&builder), m_index(index)
        {
        }

        [[nodiscard]] GraphicsResource<Payload>& entry() const noexcept
        {
            return GraphicsFrameBuilder::resources<Payload>(*m_builder->m_content)[m_index];
        }

        template <typename T>
        [[nodiscard]] T* samples(GraphicsSpan<T> Payload::*const channel) const
        {
            if (!m_builder->commit()) return nullptr;
            const GraphicsSpan<T>& span = entry().payload.*channel;
            // Samples of a published frame can be referenced here but never written.
            const GraphicsAllocationRef& allocation = span.allocation();
            const bool writable = allocation && allocation->state() == GraphicsAllocationState::Writable;
            return writable ? const_cast<T*>(span.data()) : nullptr;
        }

    private:
        GraphicsFrameBuilder* m_builder;
        std::size_t m_index;
    };

public:
    class Image final : public Resource<GraphicsImage>
    {
    public:
        /** First byte of the rows, which are `stride` bytes apart. */
        [[nodiscard]] std::uint8_t* data() const { return samples(&GraphicsImage::pixels); }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    /** All channels hold `width * height` samples, row by row. */
    class Range final : public Resource<RangeFrame>
    {
    public:
        [[nodiscard]] float* z() const { return samples(&RangeFrame::zValues); }
        [[nodiscard]] float* x() const { return samples(&RangeFrame::xValues); }
        [[nodiscard]] float* y() const { return samples(&RangeFrame::yValues); }
        [[nodiscard]] std::uint8_t* validMask() const { return samples(&RangeFrame::validMask); }
        [[nodiscard]] float* intensity() const { return samples(&RangeFrame::intensity); }
        [[nodiscard]] std::uint8_t* intensityValidMask() const { return samples(&RangeFrame::intensityValidMask); }
        [[nodiscard]] float* confidence() const { return samples(&RangeFrame::confidence); }
        [[nodiscard]] std::uint8_t* confidenceValidMask() const { return samples(&RangeFrame::confidenceValidMask); }
        [[nodiscard]] std::uint16_t* rangeRaw() const { return samples(&RangeFrame::rangeRaw); }
        [[nodiscard]] std::uint16_t* intensityRaw() const { return samples(&RangeFrame::intensityRaw); }
        [[nodiscard]] std::uint16_t* confidenceRaw() const { return samples(&RangeFrame::confidenceRaw); }
        [[nodiscard]] std::uint8_t* rgb() const { return samples(&RangeFrame::rgb); }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    class PointCloud final : public Resource<PointCloudData>
    {
    public:
        [[nodiscard]] float* xyz() const { return samples(&PointCloudData::xyz); }
        [[nodiscard]] std::uint8_t* rgb() const { return samples(&PointCloudData::rgb); }
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return entry().initialView; }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    class Surface final : public Resource<SurfaceMeshData>
    {
    public:
        [[nodiscard]] float* xyz() const { return samples(&SurfaceMeshData::xyz); }
        [[nodiscard]] std::uint32_t* triangles() const { return samples(&SurfaceMeshData::triangles); }
        [[nodiscard]] float* scalars() const { return samples(&SurfaceMeshData::scalars); }
        [[nodiscard]] std::uint8_t* rgb() const { return samples(&SurfaceMeshData::rgb); }
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return entry().initialView; }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    explicit GraphicsFrameBuilder(GraphicsFrameContext& context = GraphicsFrameContext::local()) noexcept
        : m_context(&context)
    {
    }

    /**
     * Creates one frame in the memory of a host. The builder asks @p source once, for the
     * exact size of everything added until then, so all add*() calls come before the first
     * access to samples.
     */
    explicit GraphicsFrameBuilder(GraphicsFrameContextSource& source) noexcept
        : m_source(&source)
        , m_sourceContext(std::in_place, nullptr, source.contentPool())
        , m_context(&*m_sourceContext)
    {
    }
    GraphicsFrameBuilder(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder& operator=(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder(GraphicsFrameBuilder&&) = delete;
    GraphicsFrameBuilder& operator=(GraphicsFrameBuilder&&) = delete;

    /**
     * Adds an image. The samples of @p source are read when the memory is obtained, so they
     * must stay valid until publish(). Rows are stored without padding. Without samples the
     * producer fills the returned image.
     */
    Image addImage(const std::string_view id, const GraphicsImageSource& source,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        graphics_image_detail::ImagePlan plan;
        const GraphicsImageFailure failure = graphics_image_detail::planImage(source, plan);
        GraphicsImage image;
        image.width = source.width;
        image.height = source.height;
        image.pixelFormat = plan.format;
        image.declaredMonoSourceBits = source.significantBits;
        const bool valid = failure == GraphicsImageFailure::None;
        const bool placed = valid && useReservedMemory(source, plan, image);
        if (valid && !placed) image.stride = static_cast<int>(plan.stride);

        Pending pending;
        pending.kind = GraphicsFrameComponent::Image;
        pending.image = source;
        pending.bytes = plan.bytes;
        pending.alignment = plan.alignment;
        const std::size_t index = append(id, std::move(image), displayName, groupId);
        if (!valid)
            fail(failure == GraphicsImageFailure::ExtentOverflow ? GraphicsFrameError::Capacity
                                                                 : GraphicsFrameError::InvalidInput);
        else if (!placed)
            declare(pending, index);
        return Image(*this, index);
    }

    /** Adds a Range with Z samples and @p channels. */
    Range addRange(const std::string_view id, const int width, const int height,
                   const GraphicsRangeChannel channels = GraphicsRangeChannel::None,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        RangeFrame range;
        range.width = width;
        range.height = height;
        if (hasGraphicsRangeChannel(channels, GraphicsRangeChannel::XY))
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;

        Pending pending;
        pending.kind = GraphicsFrameComponent::Range;
        pending.range = rangeLayout(width, height, channels);
        const auto plan = planGraphicsRangeWrite(pending.range);
        const std::size_t index = append(id, std::move(range), displayName, groupId);
        if (plan)
        {
            pending.bytes = plan.value().totalBytes;
            pending.alignment = plan.value().alignment;
            declare(pending, index);
        }
        else
        {
            fail(plan.error());
        }
        return Range(*this, index);
    }

    /** Adds a point cloud with three coordinates for each point and @p channels. */
    PointCloud addPointCloud(const std::string_view id, const std::size_t pointCount,
                             const GraphicsPointCloudChannel channels = GraphicsPointCloudChannel::None,
                             const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        const std::size_t index = append(id, PointCloudData{}, displayName, groupId);
        Pending pending;
        pending.kind = GraphicsFrameComponent::PointCloud;
        pending.points = pointCount;
        pending.rgb = channels == GraphicsPointCloudChannel::Rgb;
        declareGeometry(pending, index);
        return PointCloud(*this, index);
    }

    /** Adds a surface with three point indices for each triangle and @p channels. */
    Surface addSurface(const std::string_view id, const std::size_t pointCount, const std::size_t triangleCount,
                       const GraphicsSurfaceChannel channels = GraphicsSurfaceChannel::None,
                       const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        const auto has = [channels](const GraphicsSurfaceChannel channel) {
            return (static_cast<std::uint8_t>(channels) & static_cast<std::uint8_t>(channel)) != 0U;
        };
        const std::size_t index = append(id, SurfaceMeshData{}, displayName, groupId);
        Pending pending;
        pending.kind = GraphicsFrameComponent::Surface;
        pending.points = pointCount;
        pending.triangles = triangleCount;
        pending.rgb = has(GraphicsSurfaceChannel::Rgb);
        pending.scalars = has(GraphicsSurfaceChannel::Scalars);
        declareGeometry(pending, index);
        return Surface(*this, index);
    }

    /**
     * Obtains @p bytes of frame memory before their layout is known, for a device that
     * writes into its destination first. An image source that points into the latest such
     * memory and needs no conversion is used in place. Returns null after an error.
     */
    [[nodiscard]] std::uint8_t* reserve(const std::size_t bytes)
    {
        if (bytes == 0U) fail(GraphicsFrameError::InvalidInput);
        return commit(bytes) ? const_cast<std::uint8_t*>(m_reservedMemory.data()) : nullptr;
    }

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
                return graphics_allocation_detail::VectorAllocation<T>::create(std::move(*vec));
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
                return graphics_allocation_detail::OwnerAllocation::create(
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
        static const GraphicsFrameContent empty;
        return m_content ? *m_content : empty;
    }

    /** Seeds this transaction from a published frame without copying samples. */
    GraphicsFrameBuilder& revise(const GraphicsFrame& source)
    {
        GraphicsFrameContent& content = ensureContent();
        clearPending();
        if (source.m_content) content = *source.m_content;
        else content.reset();
        return *this;
    }

    /**
     * The add*() calls and setMetadata() assign into the recycled content (see
     * GraphicsFrameContent::addImage()), so strings and payload descriptors that
     * the caller keeps across frames cost no allocation once the pool is warm.
     * An rvalue payload hands its span references to the content; a const one
     * is copied and the caller keeps its references.
     */
    GraphicsFrameBuilder& addImage(const std::string_view id, const GraphicsImage& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addImage(id, value, displayName, groupId);
        return *this;
    }

    GraphicsFrameBuilder& addImage(const std::string_view id, GraphicsImage&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addImage(id, std::move(value), displayName, groupId);
        return *this;
    }

    GraphicsFrameBuilder& addRange(const std::string_view id, const RangeFrame& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addRange(id, value, displayName, groupId);
        return *this;
    }

    GraphicsFrameBuilder& addRange(const std::string_view id, RangeFrame&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        ensureContent().addRange(id, std::move(value), displayName, groupId);
        return *this;
    }

    GraphicsFrameBuilder& addPointCloud(const std::string_view id, const PointCloudData& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addPointCloud(id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameBuilder& addPointCloud(const std::string_view id, PointCloudData&& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addPointCloud(id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameBuilder& addSurface(const std::string_view id, const SurfaceMeshData& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addSurface(id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameBuilder& addSurface(const std::string_view id, SurfaceMeshData&& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        ensureContent().addSurface(id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameBuilder& setMetadata(const GraphicsFrameMetadata& value)
    {
        ensureContent().setMetadata(value);
        return *this;
    }

    /**
     * Returns the immutable frame, or the first error of this builder. A builder publishes
     * once; its resources and their sample pointers must not be used afterwards.
     */
    [[nodiscard]] GraphicsResult<GraphicsFrame> publish()
    {
        if (m_published) return GraphicsFrameError::InvalidInput;
        if (!commit()) return m_error;
        if (m_openRegions != 0U) return GraphicsFrameError::UnsealedWrite;
        const GraphicsFrameContent& content = ensureContent();
        if (!content.isValid()) return GraphicsFrameError::InvalidInput;
        if (m_context->isManaged() && !allSpansBelongToManagedDomain(content))
        {
            // Managed publication-domain rule: reject any frame referencing a backing that is
            // neither admitted in this engine nor reserved by this builder (for example,
            // foreign or Local spans brought in via revise() or content()).
            return GraphicsFrameError::InvalidInput;
        }
        // The reserve records live in the content slot; drop them (capacity kept) before the slot becomes the frame.
        m_content->reservedRecords.clear();
        std::shared_ptr<const GraphicsFrameContent> published = std::move(m_content);
        publishContentSpans(*published);
        m_published = true;
        for (std::size_t index = 0; index < m_reservedInlineCount; ++index) m_reservedInline[index] = {};
        m_reservedInlineCount = 0;
        m_reservedMemory = {};
        return GraphicsFrame(std::move(published));
    }

    /** Write regions granted by reserve() and not yet sealed or released. */
    [[nodiscard]] std::size_t openWriteRegions() const noexcept { return m_openRegions; }

private:
    friend class GraphicsSharedAllocation;
    // Builds the spans of the host's structural validation of a publication transaction over probe storage.
    friend class GraphicsFramePlane::PrevalidationImporter;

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
        const GraphicsFrameBuilder* builder = nullptr;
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
            const bool isReservedByBuilder = builder->hasRecordedAllocation(allocation);
            if (!isAdmittedPublished && !isReservedByBuilder)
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

    /** A resource whose memory is not obtained yet. */
    struct Pending
    {
        GraphicsFrameComponent kind = GraphicsFrameComponent::None;
        bool rgb = false;
        bool scalars = false;
        /** Position in the resource list of its kind. */
        std::size_t index = 0;
        std::size_t bytes = 0;
        std::size_t alignment = 1;
        std::size_t offset = 0;
        std::size_t points = 0;
        std::size_t triangles = 0;
        GraphicsImageSource image;
        GraphicsRangeFrameLayout range;
    };
    static constexpr std::size_t kInlinePendingCapacity = 8U;
    /** Alignment of memory whose later samples are not known yet. */
    static constexpr std::size_t kReservedMemoryAlignment = 16U;

    template <typename Payload>
    [[nodiscard]] static GraphicsResourceList<Payload>& resources(GraphicsFrameContent& content) noexcept
    {
        if constexpr (std::is_same_v<Payload, GraphicsImage>) return content.images;
        else if constexpr (std::is_same_v<Payload, RangeFrame>) return content.ranges;
        else if constexpr (std::is_same_v<Payload, PointCloudData>) return content.pointClouds;
        else return content.surfaces;
    }

    /** Adds the resource even after an error, so that its caller can always use the result. */
    template <typename Payload>
    [[nodiscard]] std::size_t append(const std::string_view id, Payload&& payload, const std::string_view displayName,
                                     const std::string_view groupId)
    {
        if (m_published) fail(GraphicsFrameError::InvalidInput);
        GraphicsFrameContent& content = ensureContent();
        if constexpr (std::is_same_v<Payload, GraphicsImage>)
            content.addImage(id, std::move(payload), displayName, groupId);
        else if constexpr (std::is_same_v<Payload, RangeFrame>)
            content.addRange(id, std::move(payload), displayName, groupId);
        else if constexpr (std::is_same_v<Payload, PointCloudData>)
            content.addPointCloud(id, std::move(payload), displayName, groupId);
        else
            content.addSurface(id, std::move(payload), displayName, groupId);
        return resources<Payload>(content).size() - 1U;
    }

    [[nodiscard]] static GraphicsRangeFrameLayout rangeLayout(const int width, const int height,
                                                              const GraphicsRangeChannel channels) noexcept
    {
        const auto has = [channels](const GraphicsRangeChannel channel) {
            return hasGraphicsRangeChannel(channels, channel);
        };
        GraphicsRangeFrameLayout layout;
        layout.width = width;
        layout.height = height;
        layout.channels.x = has(GraphicsRangeChannel::XY);
        layout.channels.y = has(GraphicsRangeChannel::XY);
        layout.channels.validMask = has(GraphicsRangeChannel::ValidMask);
        layout.channels.intensity = has(GraphicsRangeChannel::Intensity);
        layout.channels.intensityValidMask = has(GraphicsRangeChannel::IntensityValidMask);
        layout.channels.confidence = has(GraphicsRangeChannel::Confidence);
        layout.channels.confidenceValidMask = has(GraphicsRangeChannel::ConfidenceValidMask);
        layout.channels.rangeRaw = has(GraphicsRangeChannel::RangeRaw);
        layout.channels.intensityRaw = has(GraphicsRangeChannel::IntensityRaw);
        layout.channels.confidenceRaw = has(GraphicsRangeChannel::ConfidenceRaw);
        layout.channels.rgb = has(GraphicsRangeChannel::Rgb);
        return layout;
    }

    void declareGeometry(Pending& pending, const std::size_t index)
    {
        const bool isSurface = pending.kind == GraphicsFrameComponent::Surface;
        if (pending.points == 0U || (isSurface && pending.triangles == 0U))
            return fail(GraphicsFrameError::InvalidInput);
        // All channels of one point take 19 bytes at most, and one triangle takes 12.
        constexpr std::size_t maximum = (std::numeric_limits<std::size_t>::max)() / 64U;
        if (pending.points > maximum || pending.triangles > maximum) return fail(GraphicsFrameError::Capacity);
        // The four-byte channels come first, so no channel needs padding.
        pending.bytes = pending.points * 3U * sizeof(float) + pending.triangles * 3U * sizeof(std::uint32_t)
            + (pending.scalars ? pending.points * sizeof(float) : 0U) + (pending.rgb ? pending.points * 3U : 0U);
        pending.alignment = alignof(float);
        declare(pending, index);
    }

    void declare(Pending& pending, const std::size_t index)
    {
        pending.index = index;
        if (m_error != GraphicsFrameError::None) return;
        if (m_pendingInlineCount < kInlinePendingCapacity) m_pendingInline[m_pendingInlineCount++] = pending;
        else m_pendingOverflow.push_back(pending);
    }

    void clearPending() noexcept
    {
        m_pendingInlineCount = 0U;
        m_pendingOverflow.clear();
    }

    template <typename Visit>
    void forEachPending(Visit&& visit)
    {
        for (std::size_t index = 0U; index < m_pendingInlineCount; ++index) visit(m_pendingInline[index]);
        for (Pending& pending : m_pendingOverflow) visit(pending);
    }

    void fail(const GraphicsFrameError error) noexcept
    {
        if (m_error == GraphicsFrameError::None) m_error = error;
    }

    /** Points @p image at its samples in the memory of reserve(); false when they have to be copied. */
    [[nodiscard]] bool useReservedMemory(const GraphicsImageSource& source, const graphics_image_detail::ImagePlan& plan,
                                         GraphicsImage& image) const noexcept
    {
        const auto address = reinterpret_cast<std::uintptr_t>(source.data);
        const auto first = reinterpret_cast<std::uintptr_t>(m_reservedMemory.data());
        if (m_published || source.data == nullptr || first == 0U || address < first
            || address - first >= m_reservedMemory.size() || address % plan.alignment != 0U
            || source.conversion != GraphicsImageConversion::Copy)
            return false;
        const auto offset = static_cast<std::size_t>(address - first);
        const bool isJpeg = source.format == GraphicsImagePixelFormat::Jpeg;
        const std::size_t stride = isJpeg ? plan.stride : plan.sourceStride;
        const std::size_t bytes = isJpeg ? plan.bytes : stride * static_cast<std::size_t>(source.height);
        if (stride > static_cast<std::size_t>((std::numeric_limits<int>::max)())
            || bytes > m_reservedMemory.size() - offset)
            return false;
        image.stride = static_cast<int>(stride);
        image.pixels = m_reservedMemory.subspan(offset, bytes);
        if (source.bytes != 0U && source.bytes < bytes)
            std::memset(const_cast<std::uint8_t*>(image.pixels.data()) + source.bytes, 0, bytes - source.bytes);
        return true;
    }

    /** Obtains one block for every pending resource and @p reservedBytes; false after an error. */
    [[nodiscard]] bool commit(const std::size_t reservedBytes = 0U)
    {
        if (m_published) fail(GraphicsFrameError::InvalidInput);
        if (m_error != GraphicsFrameError::None) return false;
        if (reservedBytes == 0U && m_pendingInlineCount == 0U) return true;

        std::size_t total = reservedBytes;
        std::size_t alignment = reservedBytes != 0U ? kReservedMemoryAlignment : 1U;
        forEachPending([&](Pending& pending) {
            if (!holds(pending)) return fail(GraphicsFrameError::InvalidInput);
            if (!appendGraphicsAligned(total, pending.bytes, pending.alignment))
                return fail(GraphicsFrameError::Capacity);
            pending.offset = total - pending.bytes;
            alignment = (std::max)(alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::None || !openSource(total)) return false;

        auto reserved = reserve<std::uint8_t>(total, alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        const GraphicsSpan<std::uint8_t> block = seal(std::move(reserved).value());
        if (reservedBytes != 0U) m_reservedMemory = block.subspan(0U, reservedBytes);
        forEachPending([&](const Pending& pending) { place(pending, block, memory + pending.offset); });
        clearPending();
        return true;
    }

    /** A source gives the memory of a frame once. */
    [[nodiscard]] bool openSource(const std::size_t bytes)
    {
        if (m_source == nullptr) return true;
        if (m_sourceOpened)
        {
            fail(GraphicsFrameError::InvalidInput);
            return false;
        }
        m_sourceOpened = true;
        auto context = m_source->beginFrame(bytes);
        if (!context)
        {
            fail(context.error());
            return false;
        }
        m_sourceContext.emplace(std::move(context).value());
        return true;
    }

    /** False when content() was used to remove the resource. */
    [[nodiscard]] bool holds(const Pending& pending) const noexcept
    {
        if (!m_content) return false;
        switch (pending.kind)
        {
        case GraphicsFrameComponent::Image: return pending.index < m_content->images.size();
        case GraphicsFrameComponent::Range: return pending.index < m_content->ranges.size();
        case GraphicsFrameComponent::PointCloud: return pending.index < m_content->pointClouds.size();
        case GraphicsFrameComponent::Surface: return pending.index < m_content->surfaces.size();
        default: return false;
        }
    }

    /** Gives one resource its part of @p block, which starts at @p memory. */
    void place(const Pending& pending, const GraphicsSpan<std::uint8_t>& block, std::uint8_t* const memory)
    {
        const auto assign = [&](auto& span, const std::size_t offset, const std::size_t bytes) {
            using T = typename std::remove_reference_t<decltype(span)>::value_type;
            span = GraphicsSpan<T>(block.allocation(), reinterpret_cast<const T*>(memory + offset), bytes / sizeof(T));
        };
        std::size_t end = 0U;
        const auto assignNext = [&](auto& span, const std::size_t bytes) {
            assign(span, end, bytes);
            end += bytes;
        };
        const std::size_t xyzBytes = pending.points * 3U * sizeof(float);
        const std::size_t rgbBytes = pending.rgb ? pending.points * 3U : 0U;
        if (pending.kind == GraphicsFrameComponent::Image)
        {
            assign(m_content->images[pending.index].payload.pixels, 0U, pending.bytes);
            graphics_image_detail::ImagePlan plan;
            if (pending.image.data != nullptr
                && graphics_image_detail::planImage(pending.image, plan) == GraphicsImageFailure::None)
                graphics_image_detail::writeImage(pending.image, plan, memory);
        }
        else if (pending.kind == GraphicsFrameComponent::Range)
        {
            const auto layout = planGraphicsRangeWrite(pending.range);
            if (!layout) return;
            const GraphicsRangeWriteLayout& plan = layout.value();
            RangeFrame& range = m_content->ranges[pending.index].payload;
            const auto channel = [&](auto& span, const GraphicsRangeWriteLayout::Channel& part) {
                assign(span, part.offset, part.bytes);
            };
            channel(range.zValues, plan.z);
            channel(range.xValues, plan.x);
            channel(range.yValues, plan.y);
            channel(range.validMask, plan.validMask);
            channel(range.intensityValidMask, plan.intensityValidMask);
            channel(range.confidenceValidMask, plan.confidenceValidMask);
            channel(range.intensity, plan.intensity);
            channel(range.confidence, plan.confidence);
            channel(range.rangeRaw, plan.rangeRaw);
            channel(range.intensityRaw, plan.intensityRaw);
            channel(range.confidenceRaw, plan.confidenceRaw);
            channel(range.rgb, plan.rgb);
        }
        else if (pending.kind == GraphicsFrameComponent::PointCloud)
        {
            PointCloudData& cloud = m_content->pointClouds[pending.index].payload;
            assignNext(cloud.xyz, xyzBytes);
            assignNext(cloud.rgb, rgbBytes);
        }
        else
        {
            SurfaceMeshData& surface = m_content->surfaces[pending.index].payload;
            assignNext(surface.xyz, xyzBytes);
            assignNext(surface.triangles, pending.triangles * 3U * sizeof(std::uint32_t));
            assignNext(surface.scalars, pending.scalars ? pending.points * sizeof(float) : 0U);
            assignNext(surface.rgb, rgbBytes);
        }
    }

    /** Set for a frame in the memory of a host, whose context replaces the empty one on first use. */
    GraphicsFrameContextSource* m_source = nullptr;
    std::optional<GraphicsFrameContext> m_sourceContext;
    GraphicsFrameContext* m_context;
    /** Pool slot or counted heap fallback; acquired on first use and handed to the frame by publish(). */
    std::shared_ptr<GraphicsFrameContent> m_content;
    std::size_t m_openRegions = 0;
    bool m_published = false;
    /** Reserved allocations of this transaction retained until publish() or abort. */
    std::array<GraphicsAllocationRef, kInlineReservedCapacity> m_reservedInline{};
    std::size_t m_reservedInlineCount = 0;
    /** The latest memory of reserve(bytes). */
    GraphicsSpan<std::uint8_t> m_reservedMemory;
    std::array<Pending, kInlinePendingCapacity> m_pendingInline{};
    std::size_t m_pendingInlineCount = 0;
    /** Only a frame that adds more resources at once than fit inline allocates this. */
    std::vector<Pending> m_pendingOverflow;
    bool m_sourceOpened = false;
    /** The first error, which publish() returns. */
    GraphicsFrameError m_error = GraphicsFrameError::None;
};

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromImage(const GraphicsImageSource& source)
{
    if (source.data == nullptr) return GraphicsFrameError::InvalidInput;
    GraphicsFrameBuilder builder;
    builder.addImage("image", source);
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromRange(const float* const z, const int width, const int height)
{
    if (z == nullptr) return GraphicsFrameError::InvalidInput;
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", width, height);
    if (float* const samples = range.z()) std::memcpy(samples, z, range->zValues.sizeBytes());
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromPointCloud(const float* const xyz, const std::size_t pointCount)
{
    if (xyz == nullptr) return GraphicsFrameError::InvalidInput;
    GraphicsFrameBuilder builder;
    const auto cloud = builder.addPointCloud("point-cloud", pointCount);
    if (float* const samples = cloud.xyz()) std::memcpy(samples, xyz, cloud->xyz.sizeBytes());
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromSurface(
    const float* const xyz, const std::size_t pointCount, const std::uint32_t* const triangles,
    const std::size_t triangleCount)
{
    if (xyz == nullptr || triangles == nullptr) return GraphicsFrameError::InvalidInput;
    GraphicsFrameBuilder builder;
    const auto surface = builder.addSurface("surface", pointCount, triangleCount);
    if (surface)
    {
        std::memcpy(surface.xyz(), xyz, surface->xyz.sizeBytes());
        std::memcpy(surface.triangles(), triangles, surface->triangles.sizeBytes());
    }
    return builder.publish();
}
