#pragma once

/**
 * @file GraphicsFrameBuilder.h
 * @brief Creates a GraphicsFrame.
 *
 * One builder creates one frame. add*() states the shape of a resource and returns it;
 * the producer then fills its samples and members, and publish() returns the frame. The
 * builder obtains the memory of everything added so far in one block when samples are
 * first accessed, or in publish(). It remembers the first error, so only the result of
 * publish() has to be checked. Samples that the producer does not write have no defined value.
 *
 * The builder is neither copyable nor movable, because the resources that it returns refer
 * to it; they must not outlive it. Destroying it without publishing releases its memory.
 */

#include "GraphicsFrameAssembler.h"
#include "GraphicsFrameContext.h"
#include "GraphicsFrameTypes.h"
#include "GraphicsImageSource.h"
#include "GraphicsRangeLayout.h"
#include "GraphicsSpan.h"
#include "GraphicsWriteLayout.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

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
    using Assembler = graphics_frame_detail::GraphicsFrameAssembler;
    using Access = graphics_frame_detail::GraphicsFrameContextAccess;
    using FrameContent = graphics_frame_detail::GraphicsFrameContent;
    using FrameContext = graphics_frame_detail::GraphicsFrameContext;
    using RangeLayout = graphics_frame_detail::GraphicsRangeFrameLayout;
    using RangePlan = graphics_frame_detail::GraphicsRangeWriteLayout;
    using Component = graphics_frame_detail::GraphicsFrameComponent;

    /**
     * A resource of the frame under construction. `->` reaches the members that a reader of
     * the frame sees. Sample pointers are null after an error, after publish(), and for a
     * channel that was not requested. Changes after publish() have no effect.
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
            auto& resources = GraphicsFrameBuilder::resources<Payload>(m_builder->m_assembler.content());
            // publish() took the content away; what is written now goes into one that is dropped.
            while (resources.size() <= m_index) (void)resources.appendRecycled();
            return resources[m_index];
        }

        [[nodiscard]] GraphicsFrameBuilder& frameBuilder() const noexcept { return *m_builder; }
        [[nodiscard]] std::size_t resourceIndex() const noexcept { return m_index; }

        template <typename T>
        [[nodiscard]] static T* writableSamples(const GraphicsSpan<T>& span)
        {
            // Samples of a published frame can be referenced here but never written.
            const auto& allocation = span.allocation();
            const bool writable = allocation
                && allocation->state() == graphics_frame_detail::GraphicsAllocationState::Writable;
            return writable ? const_cast<T*>(span.data()) : nullptr;
        }

        template <typename T>
        [[nodiscard]] T* samples(GraphicsSpan<T> Payload::*const channel) const
        {
            if (!m_builder->commit()) return nullptr;
            return writableSamples(entry().payload.*channel);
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
        /** Direction and distance of the first 3D view, for a sensor whose range is not seen best from above. */
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return entry().initialView; }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    class PointCloud final : public Resource<PointCloudData>
    {
    public:
        [[nodiscard]] float* xyz() const { return samples(&PointCloudData::xyz); }
        [[nodiscard]] std::uint8_t* rgb() const { return samples(&PointCloudData::rgb); }

        /** Declares a named Float32 value per point. Add all fields before obtaining samples. */
        [[nodiscard]] bool addScalarField(const std::string_view name, MeasurementFieldDescriptor description = {}) const
        {
            return frameBuilder().declarePointScalarField(resourceIndex(), name, std::move(description));
        }

        /** The original writable values of a declared field, or null if absent or unavailable. */
        [[nodiscard]] float* scalarValues(const std::string_view name) const
        {
            if (!frameBuilder().commit()) return nullptr;
            const auto& fields = entry().payload.scalarFields;
            const auto field = std::find_if(fields.begin(), fields.end(),
                [name](const ScalarField& value) { return value.name == name; });
            return field == fields.end() ? nullptr : writableSamples(field->values);
        }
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

    explicit GraphicsFrameBuilder(FrameContext& context = FrameContext::local()) noexcept
        : m_assembler(context)
    {
    }

    /**
     * Creates one frame in the memory of a host. The builder asks @p source once, for the
     * exact size of everything added until then, so all add*() calls come before the first
     * access to samples.
     */
    explicit GraphicsFrameBuilder(GraphicsFrameContextSource& source) noexcept
        : m_source(&source)
        , m_sourceContext(std::in_place, nullptr, Access::contentPool(source))
        , m_assembler(*m_sourceContext)
    {
        if (const std::size_t fixed = Access::fixedBufferBytes(source); fixed != 0U)
        {
            m_fixedBuffer = true;
            try
            {
                (void)commit(fixed);
            }
            catch (...)
            {
                fail(GraphicsFrameError::Allocation);
            }
        }
    }
    GraphicsFrameBuilder(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder& operator=(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder(GraphicsFrameBuilder&&) = delete;
    GraphicsFrameBuilder& operator=(GraphicsFrameBuilder&&) = delete;

    /**
     * Adds a copy of existing samples. They are read when the memory is obtained, so they must
     * stay valid until publish(). Copied rows are stored without padding; samples that are used
     * in place, see reserve(), keep the stride of @p source. Always step from row to row by
     * `stride` of the image.
     */
    Image addImage(const std::string_view id, const GraphicsImageSource& source,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        graphics_image_detail::ImagePlan plan;
        const GraphicsImageFailure failure = source.data == nullptr
            ? GraphicsImageFailure::MissingBytes : graphics_image_detail::planImage(source, plan);
        return addPlannedImage(id, source, plan, failure, displayName, groupId);
    }

    /**
     * Adds an image that the producer fills through the result. The rows follow each other
     * without padding unless @p stride states the bytes from one row to the next. Raw needs a
     * stride. A JPEG has no fixed size: write it into the memory of reserve() and add it from there.
     */
    Image addImage(const std::string_view id, const int width, const int height, const GraphicsImagePixelFormat format,
                   const std::string_view displayName = {}, const std::string_view groupId = {}, const int stride = 0)
    {
        const GraphicsImageSource shape{nullptr, width, height, format, stride};
        graphics_image_detail::ImagePlan plan;
        GraphicsImageFailure failure = graphics_image_detail::planImage(shape, plan);
        if (failure == GraphicsImageFailure::None)
        {
            plan.stride = plan.sourceStride;
            plan.bytes = plan.stride * static_cast<std::size_t>(height);
        }
        return addPlannedImage(id, shape, plan, failure, displayName, groupId);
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
        pending.kind = Component::Range;
        pending.range = rangeLayout(width, height, channels);
        const auto plan = graphics_frame_detail::planGraphicsRangeWrite(pending.range);
        const std::size_t index = append(id, std::move(range), displayName, groupId);
        if (plan)
        {
            pending.bytes = plan.value().totalBytes;
            pending.alignment = plan.value().alignment;
            declare(pending, index);
        }
        else
        {
            failResource("range", id, plan.error() == GraphicsFrameError::Capacity
                ? "the grid is too large" : "width and height must be positive", plan.error());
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
        pending.kind = Component::PointCloud;
        pending.points = pointCount;
        pending.rgb = channels == GraphicsPointCloudChannel::Rgb;
        declareGeometry(pending, id, index);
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
        pending.kind = Component::Surface;
        pending.points = pointCount;
        pending.triangles = triangleCount;
        pending.rgb = has(GraphicsSurfaceChannel::Rgb);
        pending.scalars = has(GraphicsSurfaceChannel::Scalars);
        declareGeometry(pending, id, index);
        return Surface(*this, index);
    }

    /**
     * Obtains @p bytes of frame memory before their layout is known, for a device that
     * writes into its destination first. An image source that points into the latest such
     * memory and needs no conversion is used in place, with its stride. Returns null after
     * an error.
     */
    [[nodiscard]] std::uint8_t* reserve(const std::size_t bytes)
    {
        if (bytes == 0U) fail(GraphicsFrameError::InvalidInput, "reserve() needs a size.");
        return commit(bytes) ? const_cast<std::uint8_t*>(m_reservedMemory.data()) : nullptr;
    }

    /** Identity and attributes of the whole frame. A new frame has none; changes after publish() have no effect. */
    [[nodiscard]] GraphicsFrameMetadata& metadata() { return m_assembler.metadata(); }

    /**
     * Returns the immutable frame, or the first error of this builder with its reason. A
     * builder publishes once. Sample pointers obtained before must not be written afterwards.
     */
    [[nodiscard]] GraphicsResult<GraphicsFrame> publish()
    {
        if (!commit()) return {m_error, m_errorReason};
        m_reservedMemory = {};
        return m_assembler.publish();
    }

private:
    /** A resource whose memory is not obtained yet. */
    struct Pending
    {
        Component kind = Component::None;
        bool rgb = false;
        bool scalars = false;
        /** Position in the resource list of its kind. */
        std::size_t index = 0;
        /** A separate value channel of this point cloud, rather than its XYZ/RGB block. */
        std::optional<std::size_t> pointFieldIndex;
        std::size_t bytes = 0;
        std::size_t alignment = 1;
        std::size_t offset = 0;
        std::size_t points = 0;
        std::size_t triangles = 0;
        GraphicsImageSource image;
        RangeLayout range;
    };
    static constexpr std::size_t kInlinePendingCapacity = 8U;
    /** Alignment of memory whose later samples are not known yet. */
    static constexpr std::size_t kReservedMemoryAlignment = 16U;

    template <typename Payload>
    [[nodiscard]] static graphics_frame_detail::GraphicsResourceList<Payload>& resources(FrameContent& content) noexcept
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
        FrameContent& content = m_assembler.content();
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

    Image addPlannedImage(const std::string_view id, const GraphicsImageSource& source,
                          const graphics_image_detail::ImagePlan& plan, const GraphicsImageFailure failure,
                          const std::string_view displayName, const std::string_view groupId)
    {
        GraphicsImage image;
        image.width = source.width;
        image.height = source.height;
        image.pixelFormat = plan.format;
        image.declaredMonoSourceBits = source.significantBits;
        const bool valid = failure == GraphicsImageFailure::None;
        const char* reservedError = nullptr;
        const ReservedPlacement placement =
            valid ? placeInReservedMemory(source, plan, image, reservedError) : ReservedPlacement::Outside;
        if (valid && placement == ReservedPlacement::Outside) image.stride = static_cast<int>(plan.stride);

        Pending pending;
        pending.kind = Component::Image;
        pending.image = source;
        pending.bytes = plan.bytes;
        pending.alignment = plan.alignment;
        const std::size_t index = append(id, std::move(image), displayName, groupId);
        if (!valid)
            failResource("image", id, graphics_image_detail::failureText(failure),
                         failure == GraphicsImageFailure::ExtentOverflow ? GraphicsFrameError::Capacity
                                                                         : GraphicsFrameError::InvalidInput);
        else if (placement == ReservedPlacement::Invalid)
            failResource("image", id, reservedError ? reservedError : "image samples do not fit in the reserved buffer",
                         GraphicsFrameError::InvalidInput);
        else if (placement == ReservedPlacement::Outside)
            declare(pending, index);
        return Image(*this, index);
    }

    [[nodiscard]] static RangeLayout rangeLayout(const int width, const int height,
                                                 const GraphicsRangeChannel channels) noexcept
    {
        const auto has = [channels](const GraphicsRangeChannel channel) {
            return hasGraphicsRangeChannel(channels, channel);
        };
        RangeLayout layout;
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

    void declareGeometry(Pending& pending, const std::string_view id, const std::size_t index)
    {
        const bool isSurface = pending.kind == Component::Surface;
        const char* const kind = isSurface ? "surface" : "point-cloud";
        if (pending.points == 0U || (isSurface && pending.triangles == 0U))
            return failResource(kind, id, pending.points == 0U ? "there are no points" : "there are no triangles");
        // All channels of one point take 19 bytes at most, and one triangle takes 12.
        constexpr std::size_t maximum = (std::numeric_limits<std::size_t>::max)() / 64U;
        if (pending.points > maximum || pending.triangles > maximum)
            return failResource(kind, id, "it is too large", GraphicsFrameError::Capacity);
        // The four-byte channels come first, so no channel needs padding.
        pending.bytes = pending.points * 3U * sizeof(float) + pending.triangles * 3U * sizeof(std::uint32_t)
            + (pending.scalars ? pending.points * sizeof(float) : 0U) + (pending.rgb ? pending.points * 3U : 0U);
        pending.alignment = alignof(float);
        declare(pending, index);
    }

    bool declarePointScalarField(const std::size_t resourceIndex, const std::string_view name,
                                 MeasurementFieldDescriptor description)
    {
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        if (m_error != GraphicsFrameError::None) return false;
        auto& resource = m_assembler.content().pointClouds[resourceIndex];
        const auto refuse = [&](const char* reason) {
            failResource("point-cloud", resource.descriptor.id, reason);
            return false;
        };
        const Pending* geometry = nullptr;
        forEachPending([&](const Pending& part) {
            if (part.kind == Component::PointCloud && part.index == resourceIndex && !part.pointFieldIndex)
                geometry = &part;
        });
        if (!geometry) return refuse("declare scalar fields before obtaining samples");
        if (name.empty()) return refuse("a scalar field needs a non-empty name");
        auto& fields = resource.payload.scalarFields;
        if (std::any_of(fields.begin(), fields.end(), [name](const ScalarField& field) { return field.name == name; }))
            return refuse("a scalar field name is already declared");
        if (!graphics_frame_detail::isKnown(description))
            return refuse("a scalar field has an unknown domain or sample kind");

        // Like XYZ/RGB, this is one planned part of the frame's single reservation.
        // Point count was checked by declareGeometry; commit sums and aligns every part.
        Pending part;
        part.kind = Component::PointCloud;
        part.pointFieldIndex = fields.size();
        part.bytes = geometry->points * sizeof(float);
        part.alignment = alignof(float);
        fields.push_back({std::string(name), {}, std::move(description)});
        declare(part, resourceIndex);
        return true;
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

    void fail(const GraphicsFrameError error, std::string reason = {}) noexcept
    {
        if (m_error != GraphicsFrameError::None) return;
        m_error = error;
        m_errorReason = std::move(reason);
    }

    void failResource(const char* const kind, const std::string_view id, const char* const problem,
                      const GraphicsFrameError error = GraphicsFrameError::InvalidInput)
    {
        fail(error, std::string(kind) + " resource=" + std::string(id) + ": " + problem);
    }

    struct FixedRange
    {
        std::size_t begin = 0;
        std::size_t end = 0;
    };

    void recordFixedOccupied(const std::size_t begin, const std::size_t end)
    {
        if (begin >= end) return;
        const FixedRange range{begin, end};
        if (m_fixedOccupiedInlineCount < m_fixedOccupiedInline.size())
            m_fixedOccupiedInline[m_fixedOccupiedInlineCount++] = range;
        else
            m_fixedOccupiedOverflow.push_back(range);
    }

    enum class ReservedPlacement : std::uint8_t { Outside, Placed, Invalid };

    /**
     * Points @p image at its samples in the memory of reserve() or of a fixed buffer. Rejects any
     * range that overlaps the reserved memory without fitting inside it cleanly, so an image inside
     * the buffer is never copied onto itself and a partial overlap becomes a clear error.
     */
    [[nodiscard]] ReservedPlacement placeInReservedMemory(const GraphicsImageSource& source,
                                                          const graphics_image_detail::ImagePlan& plan,
                                                          GraphicsImage& image,
                                                          const char*& errorReason) noexcept
    {
        if (m_assembler.isPublished() || source.data == nullptr || m_reservedMemory.empty())
            return ReservedPlacement::Outside;
        const auto first = reinterpret_cast<std::uintptr_t>(m_reservedMemory.data());
        if (first == 0U) return ReservedPlacement::Outside;
        const auto reservedSize = m_reservedMemory.size();
        const auto last = first + reservedSize;
        const auto address = reinterpret_cast<std::uintptr_t>(source.data);
        const bool isJpeg = source.format == GraphicsImagePixelFormat::Jpeg;
        const std::size_t stride = isJpeg ? plan.stride : plan.sourceStride;
        const auto height = static_cast<std::size_t>(source.height);
        if (!isJpeg && stride > 0U && height > (std::numeric_limits<std::size_t>::max)() / stride)
        {
            errorReason = "image extent overflows address space";
            return ReservedPlacement::Invalid;
        }
        const std::size_t bytes = isJpeg ? plan.bytes : stride * height;
        if (bytes == 0U) return ReservedPlacement::Outside;

        // Overlap check without pointer/integer wraparound: [address, address + bytes) vs [first, last).
        const bool startsBeforeEnd = address < last;
        const bool endsAfterStart = address >= first || (first - address) < bytes;
        if (!(startsBeforeEnd && endsAfterStart)) return ReservedPlacement::Outside;

        if (address < first || bytes > last - address)
        {
            if (!m_fixedBuffer) return ReservedPlacement::Outside;
            errorReason = "image samples reach outside the fixed frame buffer";
            return ReservedPlacement::Invalid;
        }
        if (address % plan.alignment != 0U)
        {
            if (!m_fixedBuffer) return ReservedPlacement::Outside;
            errorReason = "image samples in the fixed frame buffer are not aligned";
            return ReservedPlacement::Invalid;
        }
        if (source.conversion != GraphicsImageConversion::Copy)
        {
            if (!m_fixedBuffer) return ReservedPlacement::Outside;
            errorReason = "image samples in the fixed frame buffer cannot be converted in place";
            return ReservedPlacement::Invalid;
        }
        if (stride > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        {
            if (!m_fixedBuffer) return ReservedPlacement::Outside;
            errorReason = "image stride exceeds the maximum supported value";
            return ReservedPlacement::Invalid;
        }
        const auto offset = static_cast<std::size_t>(address - first);
        if (m_fixedBuffer)
        {
            if (m_fixedCommitted)
            {
                errorReason = "add every resource before obtaining samples";
                return ReservedPlacement::Invalid;
            }
            try
            {
                recordFixedOccupied(offset, offset + bytes);
            }
            catch (...)
            {
                errorReason = "could not record fixed buffer placement";
                return ReservedPlacement::Invalid;
            }
        }
        image.stride = static_cast<int>(stride);
        image.pixels = m_reservedMemory.subspan(offset, bytes);
        auto* const writable = const_cast<std::uint8_t*>(image.pixels.data());
        if (source.bytes != 0U && source.bytes < bytes)
            std::memset(writable + source.bytes, 0, bytes - source.bytes);
        if (m_fixedBuffer && !isJpeg && stride > plan.sourceRowBytes)
        {
            const std::size_t pad = stride - plan.sourceRowBytes;
            for (std::size_t row = 0U; row < height; ++row)
                std::memset(writable + row * stride + plan.sourceRowBytes, 0, pad);
        }
        return ReservedPlacement::Placed;
    }

    /** Places additional (copied or filled) resources into free gaps of the fixed buffer without overwriting device bytes. */
    [[nodiscard]] bool commitIntoFixedBuffer()
    {
        if (m_fixedCommitted)
        {
            fail(GraphicsFrameError::InvalidInput,
                 "A resource was added after the memory of the frame was obtained. Add every resource before filling one.");
            return false;
        }
        forEachPending([&](const Pending& pending) {
            if (pending.pointFieldIndex)
            {
                const auto& cloud = m_assembler.content().pointClouds[pending.index];
                if (*pending.pointFieldIndex >= cloud.payload.scalarFields.size())
                    failResource("point-cloud", cloud.descriptor.id, "a declared scalar field was removed");
            }
        });
        if (m_error != GraphicsFrameError::None) return false;

        const std::size_t cap = m_reservedMemory.size();
        std::vector<FixedRange> occupied;
        occupied.reserve(m_fixedOccupiedInlineCount + m_fixedOccupiedOverflow.size());
        for (std::size_t i = 0U; i < m_fixedOccupiedInlineCount; ++i) occupied.push_back(m_fixedOccupiedInline[i]);
        occupied.insert(occupied.end(), m_fixedOccupiedOverflow.begin(), m_fixedOccupiedOverflow.end());
        std::sort(occupied.begin(), occupied.end(), [](const FixedRange& a, const FixedRange& b) {
            return a.begin < b.begin || (a.begin == b.begin && a.end < b.end);
        });

        std::vector<FixedRange> gaps;
        std::size_t cursor = 0U;
        for (const FixedRange& occ : occupied)
        {
            const std::size_t begin = (std::min)(occ.begin, cap);
            const std::size_t end = (std::min)(occ.end, cap);
            if (begin > cursor) gaps.push_back({cursor, begin});
            if (end > cursor) cursor = end;
        }
        if (cursor < cap) gaps.push_back({cursor, cap});

        const auto alignUp = [](const std::size_t value, const std::size_t align, std::size_t& out) noexcept -> bool {
            const std::size_t a = align > 1U ? align : 1U;
            const std::size_t rem = value % a;
            if (rem == 0U) { out = value; return true; }
            const std::size_t add = a - rem;
            if (add > (std::numeric_limits<std::size_t>::max)() - value) return false;
            out = value + add;
            return true;
        };

        bool failedFit = false;
        std::size_t firstShortfall = 0U;
        std::size_t remainingNeeded = 0U;
        forEachPending([&](Pending& pending) {
            if (!failedFit)
            {
                for (FixedRange& gap : gaps)
                {
                    std::size_t aligned = 0U;
                    if (alignUp(gap.begin, pending.alignment, aligned)
                        && aligned <= gap.end && pending.bytes <= gap.end - aligned)
                    {
                        pending.offset = aligned;
                        gap.begin = aligned + pending.bytes;
                        return;
                    }
                }
                failedFit = true;
                std::size_t bestAligned = 0U;
                for (const FixedRange& gap : gaps)
                {
                    std::size_t aligned = 0U;
                    if (alignUp(gap.begin, pending.alignment, aligned) && aligned < gap.end)
                        bestAligned = (std::max)(bestAligned, gap.end - aligned);
                }
                firstShortfall = pending.bytes > bestAligned ? pending.bytes - bestAligned : 1U;
            }
            remainingNeeded = pending.bytes > (std::numeric_limits<std::size_t>::max)() - remainingNeeded
                ? (std::numeric_limits<std::size_t>::max)()
                : remainingNeeded + pending.bytes;
        });

        if (failedFit)
        {
            std::size_t remainingFree = 0U;
            for (const FixedRange& gap : gaps) remainingFree += gap.end - gap.begin;
            const std::size_t totalShortfall = remainingNeeded > remainingFree ? remainingNeeded - remainingFree : 0U;
            const std::size_t missing = (std::max)(firstShortfall, totalShortfall);
            fail(GraphicsFrameError::Capacity,
                 "The fixed frame buffer needs " + std::to_string(missing) + " more bytes for additional resources.");
            return false;
        }

        m_fixedCommitted = true;
        auto* const base = const_cast<std::uint8_t*>(m_reservedMemory.data());
        forEachPending([&](const Pending& pending) { place(pending, m_reservedMemory, base + pending.offset); });
        clearPending();
        return true;
    }

    /** Obtains one block for every pending resource and @p reservedBytes; false after an error. */
    [[nodiscard]] bool commit(const std::size_t reservedBytes = 0U)
    {
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        if (m_error != GraphicsFrameError::None) return false;
        if (reservedBytes == 0U && m_pendingInlineCount == 0U) return true;
        if (m_fixedBuffer && m_sourceOpened)
        {
            if (reservedBytes != 0U)
            {
                fail(GraphicsFrameError::InvalidInput, "reserve() cannot be used with a fixed frame buffer.");
                return false;
            }
            return commitIntoFixedBuffer();
        }

        std::size_t total = reservedBytes;
        std::size_t alignment = reservedBytes != 0U ? kReservedMemoryAlignment : 1U;
        forEachPending([&](Pending& pending) {
            if (pending.pointFieldIndex)
            {
                const auto& cloud = m_assembler.content().pointClouds[pending.index];
                if (*pending.pointFieldIndex >= cloud.payload.scalarFields.size())
                    return failResource("point-cloud", cloud.descriptor.id, "a declared scalar field was removed");
            }
            if (!graphics_frame_detail::appendGraphicsAligned(total, pending.bytes, pending.alignment))
                return fail(GraphicsFrameError::Capacity);
            pending.offset = total - pending.bytes;
            alignment = (std::max)(alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::None || !openSource(total)) return false;

        auto reserved = m_assembler.reserve<std::uint8_t>(total, alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        const GraphicsSpan<std::uint8_t> block = m_assembler.seal(std::move(reserved).value());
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
            fail(GraphicsFrameError::InvalidInput,
                 "A resource was added after the memory of the frame was obtained. Add every resource before filling one.");
            return false;
        }
        m_sourceOpened = true;
        auto context = Access::beginFrame(*m_source, bytes);
        if (!context)
        {
            fail(context.error());
            return false;
        }
        m_sourceContext.emplace(std::move(context).value());
        return true;
    }

    /** Gives one resource its part of @p block, which starts at @p memory. */
    void place(const Pending& pending, const GraphicsSpan<std::uint8_t>& block, std::uint8_t* const memory)
    {
        const auto assign = [&](auto& span, const std::size_t offset, const std::size_t bytes) {
            using T = typename std::remove_reference_t<decltype(span)>::value_type;
            span = Assembler::slice<T>(block, pending.offset + offset, bytes / sizeof(T)).value();
        };
        std::size_t end = 0U;
        const auto assignNext = [&](auto& span, const std::size_t bytes) {
            assign(span, end, bytes);
            end += bytes;
        };
        const std::size_t xyzBytes = pending.points * 3U * sizeof(float);
        const std::size_t rgbBytes = pending.rgb ? pending.points * 3U : 0U;
        if (pending.kind == Component::Image)
        {
            assign(m_assembler.content().images[pending.index].payload.pixels, 0U, pending.bytes);
            graphics_image_detail::ImagePlan plan;
            if (pending.image.data != nullptr
                && graphics_image_detail::planImage(pending.image, plan) == GraphicsImageFailure::None)
                graphics_image_detail::writeImage(pending.image, plan, memory);
        }
        else if (pending.kind == Component::Range)
        {
            const auto layout = graphics_frame_detail::planGraphicsRangeWrite(pending.range);
            if (!layout) return;
            const RangePlan& plan = layout.value();
            RangeFrame& range = m_assembler.content().ranges[pending.index].payload;
            const auto channel = [&](auto& span, const RangePlan::Channel& part) {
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
        else if (pending.kind == Component::PointCloud)
        {
            PointCloudData& cloud = m_assembler.content().pointClouds[pending.index].payload;
            if (pending.pointFieldIndex)
                assign(cloud.scalarFields[*pending.pointFieldIndex].values, 0U, pending.bytes);
            else
            {
                assignNext(cloud.xyz, xyzBytes);
                assignNext(cloud.rgb, rgbBytes);
            }
        }
        else
        {
            SurfaceMeshData& surface = m_assembler.content().surfaces[pending.index].payload;
            assignNext(surface.xyz, xyzBytes);
            assignNext(surface.triangles, pending.triangles * 3U * sizeof(std::uint32_t));
            assignNext(surface.scalars, pending.scalars ? pending.points * sizeof(float) : 0U);
            assignNext(surface.rgb, rgbBytes);
        }
    }

    /** Set for a frame in the memory of a host, whose context replaces the empty one on first use. */
    GraphicsFrameContextSource* m_source = nullptr;
    std::optional<FrameContext> m_sourceContext;
    Assembler m_assembler;
    /** The latest memory of reserve(bytes). */
    GraphicsSpan<std::uint8_t> m_reservedMemory;
    std::array<Pending, kInlinePendingCapacity> m_pendingInline{};
    std::size_t m_pendingInlineCount = 0;
    /** Only a frame that adds more resources at once than fit inline allocates this. */
    std::vector<Pending> m_pendingOverflow;
    bool m_sourceOpened = false;
    bool m_fixedBuffer = false;
    bool m_fixedCommitted = false;
    std::array<FixedRange, 4U> m_fixedOccupiedInline{};
    std::size_t m_fixedOccupiedInlineCount = 0;
    std::vector<FixedRange> m_fixedOccupiedOverflow;
    /** The first error, which publish() returns. */
    GraphicsFrameError m_error = GraphicsFrameError::None;
    /** Empty when the text of the error says enough, so a refusal of memory allocates nothing. */
    std::string m_errorReason;
};

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromImage(const GraphicsImageSource& source)
{
    GraphicsFrameBuilder builder;
    builder.addImage("image", source);
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromRange(const float* const z, const int width, const int height)
{
    if (z == nullptr) return {GraphicsFrameError::InvalidInput, "There are no Z samples."};
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", width, height);
    if (float* const samples = range.z()) std::memcpy(samples, z, range->zValues.sizeBytes());
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromPointCloud(const float* const xyz, const std::size_t pointCount)
{
    if (xyz == nullptr) return {GraphicsFrameError::InvalidInput, "There are no XYZ samples."};
    GraphicsFrameBuilder builder;
    const auto cloud = builder.addPointCloud("point-cloud", pointCount);
    if (float* const samples = cloud.xyz()) std::memcpy(samples, xyz, cloud->xyz.sizeBytes());
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromSurface(
    const float* const xyz, const std::size_t pointCount, const std::uint32_t* const triangles,
    const std::size_t triangleCount)
{
    if (xyz == nullptr || triangles == nullptr)
        return {GraphicsFrameError::InvalidInput, "There are no XYZ samples or no triangles."};
    GraphicsFrameBuilder builder;
    const auto surface = builder.addSurface("surface", pointCount, triangleCount);
    if (surface)
    {
        std::memcpy(surface.xyz(), xyz, surface->xyz.sizeBytes());
        std::memcpy(surface.triangles(), triangles, surface->triangles.sizeBytes());
    }
    return builder.publish();
}
