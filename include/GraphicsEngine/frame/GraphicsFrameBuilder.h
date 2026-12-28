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

    enum class RangePart : std::uint8_t
    {
        None, Z, X, Y, ValidMask, IntensityValidMask, ConfidenceValidMask,
        Intensity, Confidence, RangeRaw, IntensityRaw, ConfidenceRaw, Rgb
    };
    [[nodiscard]] static constexpr std::uint16_t rangePartBit(const RangePart part) noexcept
    {
        return static_cast<std::uint16_t>(1U << static_cast<unsigned>(part));
    }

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
        [[nodiscard]] std::uint8_t* data() const
        {
            return graphics_frame_detail::hasSampleAlias(descriptor(), GraphicsAliasedSample::ImagePixels)
                ? nullptr : samples(&GraphicsImage::pixels);
        }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    /** All channels hold `width * height` samples, row by row; supplied source planes are read-only. */
    class Range final : public Resource<RangeFrame>
    {
    public:
        [[nodiscard]] float* z() const { return writablePlane(RangePart::Z, &RangeFrame::zValues); }
        [[nodiscard]] float* x() const { return writablePlane(RangePart::X, &RangeFrame::xValues); }
        [[nodiscard]] float* y() const { return writablePlane(RangePart::Y, &RangeFrame::yValues); }
        [[nodiscard]] std::uint8_t* validMask() const { return samples(&RangeFrame::validMask); }
        [[nodiscard]] float* intensity() const { return writablePlane(RangePart::Intensity, &RangeFrame::intensity); }
        [[nodiscard]] std::uint8_t* intensityValidMask() const { return samples(&RangeFrame::intensityValidMask); }
        [[nodiscard]] float* confidence() const { return writablePlane(RangePart::Confidence, &RangeFrame::confidence); }
        [[nodiscard]] std::uint8_t* confidenceValidMask() const { return samples(&RangeFrame::confidenceValidMask); }
        [[nodiscard]] std::uint16_t* rangeRaw() const { return samples(&RangeFrame::rangeRaw); }
        [[nodiscard]] std::uint16_t* intensityRaw() const { return samples(&RangeFrame::intensityRaw); }
        [[nodiscard]] std::uint16_t* confidenceRaw() const { return samples(&RangeFrame::confidenceRaw); }
        [[nodiscard]] std::uint8_t* rgb() const { return samples(&RangeFrame::rgb); }
        /** Direction and distance of the first 3D view, for a sensor whose range is not seen best from above. */
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return entry().initialView; }

    private:
        friend class GraphicsFrameBuilder;
        Range(GraphicsFrameBuilder& builder, const std::size_t index, const std::uint16_t inputPlanes = 0U) noexcept
            : Resource(builder, index), m_inputPlanes(inputPlanes)
        {
        }

        [[nodiscard]] float* writablePlane(const RangePart part, GraphicsSpan<float> RangeFrame::*const channel) const
        {
            // Supplied planes are inputs, not destinations, even when the backing is still writable.
            return (m_inputPlanes & rangePartBit(part)) != 0U ? nullptr : samples(channel);
        }

        std::uint16_t m_inputPlanes;
    };

    /** Source parts are immutable inputs; only resource and capture metadata are editable. */
    class SourceComponent final : private Resource<GraphicsSampleComponent>
    {
    public:
        using Resource::capture;
        using Resource::descriptor;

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
     * `stride` of the image. Samples behind GraphicsImageSource::bytes become zero in publish();
     * when another resource of the frame holds those bytes, the image is copied instead.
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
     * @p packing states how the producer writes samples of 10, 12 and 14 bits.
     */
    Image addImage(const std::string_view id, const int width, const int height, const GraphicsImagePixelFormat format,
                   const std::string_view displayName = {}, const std::string_view groupId = {}, const int stride = 0,
                   const GraphicsImagePacking packing = GraphicsImagePacking::Packed)
    {
        GraphicsImageSource shape{nullptr, width, height, format, stride};
        shape.packing = packing;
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

    /**
     * Adds existing Float32 planes, plus any channels to be filled through the result.
     * Supplied planes imply their channels and have no writable accessor. An X or Y
     * source implies ExplicitXY (fill the other coordinate if it is not supplied).
     * Aligned planes inside a fixed buffer or the latest reserve() stay in place.
     * Other planes are copied into final frame memory; the producer keeps the source
     * alive until publish(). Calibration, masks and metadata have the same meaning as
     * with the shape-only overload.
     */
    Range addRange(const std::string_view id, const GraphicsRangeSource& source,
                   GraphicsRangeChannel channels = GraphicsRangeChannel::None,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        return addRangeInputs(id, source, channels, displayName, groupId, nullptr);
    }

    /**
     * Adds one canonical source component. Each input is an exact readable byte
     * extent, with no repacking, padding changes, or format interpretation.
     * Bytes wholly inside the current fixed buffer or reserve() stay there;
     * other bytes are copied directly into final frame storage and must remain
     * readable through publish().
     */
    SourceComponent addSourceComponent(const std::string_view id, const GraphicsSampleComponentLayout& layout,
                                       const GraphicsSamplePartSource* const parts, const std::size_t partCount,
                                       const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        auto& content = m_assembler.content();
        const bool validLayout = partCount <= GraphicsSampleComponent::kMaximumParts
            && parts && partCount != 0U && partCount == layout.parts.size();
        const auto index = content.sourceComponents.size();
        content.addSourceLayout(id, validLayout ? &layout : nullptr, displayName, groupId);
        auto& resource = content.sourceComponents[index].payload;
        if (partCount > GraphicsSampleComponent::kMaximumParts)
        {
            failResource("source-component", id, "there are too many source parts", GraphicsFrameError::Capacity);
            return SourceComponent(*this, index);
        }
        if (!parts || partCount == 0U || partCount != layout.parts.size())
        {
            failResource("source-component", id, "the source parts and readable spans do not agree");
            return SourceComponent(*this, index);
        }
        resource.partBytes.resize(partCount);
        for (std::size_t part = 0U; part < partCount && m_error == GraphicsFrameError::None; ++part)
        {
            const auto& source = parts[part];
            if (!source.data || source.bytes == 0U)
            {
                failResource("source-component", id, "a source part has no readable bytes");
                break;
            }
            if (placeInput(source.data, source.bytes, resource.partBytes[part], "source-component", id))
                continue;

            Pending pending;
            pending.kind = Component::SourceComponent;
            pending.sourcePartIndex = part;
            pending.inputSamples = source.data;
            pending.bytes = source.bytes;
            pending.alignment = alignof(std::uint8_t);
            declare(pending, index);
        }
        return SourceComponent(*this, index);
    }

    SourceComponent addSourceComponent(const std::string_view id, const GraphicsSampleComponentLayout& layout,
                                       const std::vector<GraphicsSamplePartSource>& parts,
                                       const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        return addSourceComponent(id, layout, parts.data(), parts.size(), displayName, groupId);
    }

    /**
     * Adds an exact typed image presentation of an already declared standard source part,
     * retaining its stride, readable bytes and original identity without a copy.
     * The result does not grant write access to those pixels.
     */
    Image addSourceImageView(const std::string_view id, const std::string_view sourceComponentId,
                             const std::uint32_t partIndex, const std::string_view displayName = {},
                             const std::string_view groupId = {})
    {
        const auto shape = sourceView(sourceComponentId, partIndex, graphics_frame_detail::SourceViewKind::Image);
        GraphicsImage image;
        if (shape)
        {
            image.width = shape->width;
            image.height = shape->height;
            image.stride = shape->stride;
            image.pixelFormat = shape->pixelFormat;
            image.packing = shape->packing;
        }
        else failResource("image", id, "the source part has no exact supported image view");
        const auto index = append(id, std::move(image), displayName, groupId);
        m_assembler.content().images[index].descriptor.sampleAliases.push_back(
            {GraphicsAliasedSample::ImagePixels, std::string(sourceComponentId), partIndex});
        return Image(*this, index);
    }

    /**
     * Adds a Range view of a previously declared dense native-endian Coord3D_C32f
     * source part. Z is a read-only alias; calibration and additional writable
     * channels have the same contract as addRange().
     */
    Range addSourceRangeView(const std::string_view id, const std::string_view sourceComponentId,
                             const std::uint32_t partIndex, const GraphicsRangeChannel channels = GraphicsRangeChannel::None,
                             const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        const auto shape = sourceView(sourceComponentId, partIndex, graphics_frame_detail::SourceViewKind::RangeZFloat32);
        const GraphicsSampleAlias alias{GraphicsAliasedSample::RangeZ, std::string(sourceComponentId), partIndex};
        if (!shape)
        {
            failResource("range", id, "the source part has no exact native Float32 Z view");
            return addRangeInputs(id, {}, channels, displayName, groupId, &alias);
        }
        return addRangeInputs(id, {shape->width, shape->height}, channels, displayName, groupId, &alias);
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
     * memory and needs no conversion is used in place, with its stride. Dense aligned Range
     * input planes in this memory also stay in place. Returns null after an error.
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
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        if (m_error != GraphicsFrameError::None) return {m_error, m_errorReason};
        if (!settleInPlaceImages()) return {m_error, m_errorReason};
        if (m_fixedBuffer)
        {
            if (!finalizeFixedBufferFrame()) return {m_error, m_errorReason};
        }
        else if (!commit())
        {
            return {m_error, m_errorReason};
        }
        m_fixedScratch.reset();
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
        /** A separate plane of a Range declared with GraphicsRangeSource. */
        RangePart rangePart = RangePart::None;
        /** Read-only source whose samples are copied when placed, rather than filled by the producer. */
        const void* inputSamples = nullptr;
        std::size_t sourcePartIndex = 0U;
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
        else if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>) return content.sourceComponents;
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
        else if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>)
            content.addSourceComponent(id, payload, displayName, groupId);
        else
            content.addSurface(id, std::move(payload), displayName, groupId);
        return resources<Payload>(content).size() - 1U;
    }

    [[nodiscard]] std::optional<graphics_frame_detail::SourceViewShape> sourceView(
        const std::string_view id, const std::size_t partIndex, const graphics_frame_detail::SourceViewKind kind)
    {
        auto& sources = m_assembler.content().sourceComponents;
        for (std::size_t index = 0U; index < sources.size(); ++index)
        {
            auto& source = sources[index];
            if (source.descriptor.id != id) continue;
            const auto shape = graphics_frame_detail::sourceViewShape(source.payload.layout, partIndex);
            if (!shape || shape->kind != kind || partIndex >= source.payload.partBytes.size()) return std::nullopt;
            const auto& span = source.payload.partBytes[partIndex];
            std::size_t bytes = span.size();
            Pending* input = nullptr;
            forEachPending([&](Pending& pending) {
                if (pending.kind == Component::SourceComponent && pending.index == index
                    && pending.sourcePartIndex == partIndex) { bytes = pending.bytes; input = &pending; }
            });
            if (!shape->matchesReadableBytes(bytes)) return std::nullopt;
            const auto alignment = shape->alignment;
            if (input)
            {
                input->alignment = (std::max)(input->alignment, alignment);
            }
            else if (!span.empty() && reinterpret_cast<std::uintptr_t>(span.data()) % alignment != 0U)
            {
                // A raw source can be unaligned and stay in its slot. Only the
                // requested typed view warrants a move; keep the usual single
                // whole-frame fallback for fixed frames.
                if (m_fixedBuffer) m_fixedNeedsFallback = true;
                else if (m_sourceOpened)
                {
                    failResource("source-component", id, "declare typed views before obtaining the frame memory");
                    return std::nullopt;
                }
                else
                {
                    Pending pending;
                    pending.kind = Component::SourceComponent;
                    pending.sourcePartIndex = partIndex;
                    pending.inputSamples = span.data();
                    pending.bytes = span.size();
                    pending.alignment = alignment;
                    declare(pending, index);
                }
            }
            return shape;
        }
        return std::nullopt;
    }

    Range addRangeInputs(const std::string_view id, const GraphicsRangeSource& source,
                         GraphicsRangeChannel channels, const std::string_view displayName,
                         const std::string_view groupId, const GraphicsSampleAlias* const alias)
    {
        if (source.x || source.y) channels |= GraphicsRangeChannel::XY;
        if (source.intensity) channels |= GraphicsRangeChannel::Intensity;
        if (source.confidence) channels |= GraphicsRangeChannel::Confidence;
        if (!alias && !source.z && !source.x && !source.y && !source.intensity && !source.confidence)
            return addRange(id, source.width, source.height, channels, displayName, groupId);

        RangeFrame range;
        range.width = source.width;
        range.height = source.height;
        if (hasGraphicsRangeChannel(channels, GraphicsRangeChannel::XY))
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
        const auto planned = graphics_frame_detail::planGraphicsRangeWrite(rangeLayout(source.width, source.height, channels));
        const std::size_t index = append(id, std::move(range), displayName, groupId);
        if (!planned)
        {
            failResource("range", id, planned.error() == GraphicsFrameError::Capacity
                ? "the grid is too large" : "width and height must be positive", planned.error());
            return Range(*this, index);
        }

        const RangePlan& plan = planned.value();
        RangeFrame& payload = m_assembler.content().ranges[index].payload;
        std::uint16_t inputs = 0U;
        if (alias)
        {
            inputs |= rangePartBit(RangePart::Z);
            m_assembler.content().ranges[index].descriptor.sampleAliases.push_back(*alias);
        }
        const auto channel = [&](const RangePart part, const RangePlan::Channel& layout, auto& span,
                                 const void* const samples = nullptr) {
            if (!layout.present || m_error != GraphicsFrameError::None) return;
            if (samples)
            {
                inputs |= rangePartBit(part);
                if (placeInput(samples, layout.bytes, span, "range", id)) return;
            }

            Pending pending;
            pending.kind = Component::Range;
            pending.rangePart = part;
            pending.inputSamples = samples;
            pending.bytes = layout.bytes;
            pending.alignment = layout.alignment;
            declare(pending, index);
        };
        if (!alias) channel(RangePart::Z, plan.z, payload.zValues, source.z);
        channel(RangePart::X, plan.x, payload.xValues, source.x);
        channel(RangePart::Y, plan.y, payload.yValues, source.y);
        channel(RangePart::ValidMask, plan.validMask, payload.validMask);
        channel(RangePart::IntensityValidMask, plan.intensityValidMask, payload.intensityValidMask);
        channel(RangePart::ConfidenceValidMask, plan.confidenceValidMask, payload.confidenceValidMask);
        channel(RangePart::Intensity, plan.intensity, payload.intensity, source.intensity);
        channel(RangePart::Confidence, plan.confidence, payload.confidence, source.confidence);
        channel(RangePart::RangeRaw, plan.rangeRaw, payload.rangeRaw);
        channel(RangePart::IntensityRaw, plan.intensityRaw, payload.intensityRaw);
        channel(RangePart::ConfidenceRaw, plan.confidenceRaw, payload.confidenceRaw);
        channel(RangePart::Rgb, plan.rgb, payload.rgb);
        return Range(*this, index, inputs);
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
        image.packing = source.packing;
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
        {
            if (m_fixedBuffer && source.conversion != GraphicsImageConversion::Copy) m_fixedNeedsFallback = true;
            declare(pending, index);
        }
        else if (placement == ReservedPlacement::Placed && source.format != GraphicsImagePixelFormat::Jpeg
                 && source.bytes != 0U)
        {
            const auto& pixels = m_assembler.content().images[index].payload.pixels;
            if (source.bytes < pixels.sizeBytes())
            {
                pending.index = index;
                m_shortImages.push_back({pending, static_cast<int>(plan.stride), pixels.byteOffset() + source.bytes});
            }
        }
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
        if (address % plan.alignment != 0U
            || source.conversion != GraphicsImageConversion::Copy
            || stride > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        {
            if (m_fixedBuffer) m_fixedNeedsFallback = true;
            return ReservedPlacement::Outside;
        }
        const auto offset = static_cast<std::size_t>(address - first);
        if (m_fixedBuffer)
        {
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
        // Row padding and missing samples are cleared at publication, when every resource
        // that may hold those bytes is declared (in either declaration order).
        return ReservedPlacement::Placed;
    }

    /** Uses the already-owned backing, never a separate borrow of producer memory. */
    template<typename T>
    [[nodiscard]] bool placeInput(const void* const samples, const std::size_t bytes,
                                       GraphicsSpan<T>& span, const char* const kind, const std::string_view id)
    {
        if (m_assembler.isPublished() || m_reservedMemory.empty()) return false;
        const auto first = reinterpret_cast<std::uintptr_t>(m_reservedMemory.data());
        const auto address = reinterpret_cast<std::uintptr_t>(samples);
        const auto size = m_reservedMemory.size();
        if (address < first)
        {
            if (first - address < bytes)
                failResource(kind, id, "samples reach outside the reserved frame buffer");
            return false;
        }
        const auto offset = static_cast<std::size_t>(address - first);
        if (offset >= size) return false;
        if (bytes > size - offset)
        {
            failResource(kind, id, "samples reach outside the reserved frame buffer");
            return false;
        }
        if (address % alignof(T) != 0U)
        {
            if (m_fixedBuffer) m_fixedNeedsFallback = true;
            return false;
        }
        auto placed = Assembler::slice<T>(m_reservedMemory, offset, bytes / sizeof(T));
        if (!placed)
        {
            failResource(kind, id, "could not place samples inside the reserved buffer");
            return false;
        }
        if (m_fixedBuffer) recordFixedOccupied(offset, offset + bytes);
        span = std::move(placed).value();
        return true;
    }

    /**
     * Writable extras may be requested before publish. Keep any input planes waiting
     * for final placement, instead of copying them to scratch and then copying again.
     */
    void keepDeferredInputsPending()
    {
        std::size_t count = 0U;
        for (std::size_t i = 0U; i < m_pendingInlineCount; ++i)
            if (m_pendingInline[i].inputSamples) m_pendingInline[count++] = m_pendingInline[i];
        m_pendingOverflow.erase(std::remove_if(m_pendingOverflow.begin(), m_pendingOverflow.end(),
            [](const Pending& pending) { return pending.inputSamples == nullptr; }), m_pendingOverflow.end());
        const std::size_t take = (std::min)(m_pendingInline.size() - count, m_pendingOverflow.size());
        for (std::size_t i = 0U; i < take; ++i) m_pendingInline[count++] = m_pendingOverflow[i];
        m_pendingOverflow.erase(m_pendingOverflow.begin(), m_pendingOverflow.begin() + take);
        m_pendingInlineCount = count;
    }

    /** Allocates zero-initialized scratch memory for extra resources added to a fixed-buffer frame. */
    [[nodiscard]] bool commitFixedScratch()
    {
        std::size_t total = 0U;
        std::size_t alignment = 1U;
        bool hasDeferredInputs = false;
        forEachPending([&](Pending& pending) {
            if (pending.inputSamples)
            {
                hasDeferredInputs = true;
                return;
            }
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
        if (m_error != GraphicsFrameError::None || total == 0U) return m_error == GraphicsFrameError::None;

        if (!m_fixedScratch) m_fixedScratch.emplace(FrameContext::local());
        auto reserved = m_fixedScratch->reserve<std::uint8_t>(total, alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        // Zero-fill scratch so unwritten bytes and image row padding never carry stale data.
        std::memset(memory, 0, total);
        const GraphicsSpan<std::uint8_t> block = m_fixedScratch->seal(std::move(reserved).value());
        forEachPending([&](const Pending& pending) {
            if (!pending.inputSamples) place(pending, block, memory + pending.offset);
        });
        if (hasDeferredInputs) keepDeferredInputsPending();
        else clearPending();
        return true;
    }

    [[nodiscard]] static bool alignFixedOffset(
        const std::uintptr_t baseAddr, const std::size_t value, const std::size_t align, std::size_t& out) noexcept
    {
        const std::size_t a = align > 1U ? align : 1U;
        const std::size_t rem = static_cast<std::size_t>((baseAddr + value) % a);
        if (rem == 0U) { out = value; return true; }
        const std::size_t add = a - rem;
        if (add > (std::numeric_limits<std::size_t>::max)() - value) return false;
        out = value + add;
        return true;
    }

    struct FixedScratchPlanner final
    {
        const graphics_frame_detail::GraphicsAllocation* fixedAlloc;
        std::uintptr_t fixedBaseAddr;
        std::vector<FixedRange>& gaps;
        std::vector<std::size_t> offsets;
        bool failedFit = false;

        [[nodiscard]] bool tryReserve(const std::size_t bytes, const std::size_t spanAlignment, std::size_t& outOffset)
        {
            if (failedFit) return false;
            for (FixedRange& gap : gaps)
            {
                std::size_t aligned = 0U;
                if (alignFixedOffset(fixedBaseAddr, gap.begin, spanAlignment, aligned)
                    && aligned <= gap.end && bytes <= gap.end - aligned)
                {
                    outOffset = aligned;
                    gap.begin = aligned + bytes;
                    return true;
                }
            }
            failedFit = true;
            return false;
        }

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, const std::size_t spanAlignment, std::size_t)
        {
            if (span.empty() || span.allocation().get() == fixedAlloc) return;
            std::size_t aligned = 0U;
            if (tryReserve(span.sizeBytes(), spanAlignment, aligned)) offsets.push_back(aligned);
        }
    };

    struct FixedScratchCopier final
    {
        const graphics_frame_detail::GraphicsAllocation* fixedAlloc;
        const GraphicsSpan<std::uint8_t>& fixedSpan;
        std::uint8_t* fixedBase;
        const std::vector<std::size_t>& offsets;
        std::size_t index = 0U;
        bool ok = true;

        template <typename T>
        void operator()(GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (!ok || span.empty() || span.allocation().get() == fixedAlloc) return;
            if (index >= offsets.size()) { ok = false; return; }
            const std::size_t offset = offsets[index++];
            std::memcpy(fixedBase + offset, span.data(), span.sizeBytes());
            auto moved = Assembler::slice<T>(fixedSpan, offset, span.size());
            if (!moved) { ok = false; return; }
            span = std::move(moved).value();
        }
    };

    struct FallbackSizePlanner final
    {
        std::size_t total = 0U;
        std::size_t alignment = 1U;
        std::vector<std::size_t> offsets;
        bool valid = true;

        template <typename T>
        void operator()(const GraphicsSpan<T>& span, const std::size_t spanAlignment, std::size_t)
        {
            if (span.empty() || !valid) return;
            const std::size_t bytes = span.sizeBytes();
            valid = graphics_frame_detail::appendGraphicsAligned(total, bytes, spanAlignment);
            if (!valid) return;
            offsets.push_back(total - bytes);
            alignment = (std::max)(alignment, spanAlignment);
        }
    };

    struct FallbackSpanCopier final
    {
        const GraphicsSpan<std::uint8_t>& block;
        std::uint8_t* memory;
        const std::vector<std::size_t>& offsets;
        std::size_t index = 0U;
        bool ok = true;

        template <typename T>
        void operator()(GraphicsSpan<T>& span, std::size_t, std::size_t) noexcept
        {
            if (!ok || span.empty()) return;
            if (index >= offsets.size()) { ok = false; return; }
            const std::size_t offset = offsets[index++];
            std::memcpy(memory + offset, span.data(), span.sizeBytes());
            auto moved = Assembler::slice<T>(block, offset, span.size());
            if (!moved) { ok = false; return; }
            span = std::move(moved).value();
        }
    };

    /** An image used in place whose source has fewer bytes than its rows span. */
    struct ShortImage
    {
        /** Copies the delivered samples when the image cannot stay. */
        Pending copy;
        int copyStride = 0;
        /** Offset in the allocation behind the last delivered byte. */
        std::size_t deliveredEnd = 0;
        bool moves = false;
    };

    /** Where the samples of an image lie in its allocation: @p rows runs of @p rowBytes, @p stride apart. */
    struct SampleRows
    {
        std::size_t begin = 0;
        std::size_t end = 0;
        std::size_t stride = 1;
        std::size_t rowBytes = 1;
        std::size_t rows = 0;
    };

    /** Rows without padding, or of a layout without known samples, count as one run. */
    [[nodiscard]] static SampleRows sampleRows(const GraphicsImage& image) noexcept
    {
        const std::size_t bytes = image.pixels.sizeBytes();
        SampleRows result{image.pixels.byteOffset(), image.pixels.byteOffset() + bytes, bytes, bytes, 1U};
        if (image.pixelFormat == GraphicsImagePixelFormat::Jpeg || image.stride <= 0 || image.height <= 0)
            return result;
        const auto rowBytes = GraphicsImageValidation::minimumRowBytes(image.pixelFormat, image.packing, image.width);
        const auto stride = static_cast<std::size_t>(image.stride);
        if (rowBytes == 0U || rowBytes >= stride) return result;
        result.stride = stride;
        result.rowBytes = rowBytes;
        result.rows = (std::min)(static_cast<std::size_t>(image.height), bytes / stride);
        return result;
    }

    /** Calls @p visit with the bounds of every original part and Range plane in @p allocation. */
    template <typename Visit>
    void forEachPartAndPlane(const graphics_frame_detail::GraphicsAllocation* const allocation, Visit&& visit) noexcept
    {
        const auto visitSpan = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty() && span.allocation().get() == allocation)
                visit(span.byteOffset(), span.byteOffset() + span.sizeBytes());
        };
        auto& content = m_assembler.content();
        for (const auto& source : content.sourceComponents)
            for (const auto& part : source.payload.partBytes) visitSpan(part, 0U, 0U);
        for (const auto& range : content.ranges) graphics_frame_detail::forEachSpan(range.payload, visitSpan);
    }

    /** Whether another resource has bytes between the first and the last byte of @p image. */
    [[nodiscard]] bool sharesBytes(const GraphicsImage& image) noexcept
    {
        const auto* const allocation = image.pixels.allocation().get();
        const std::size_t begin = image.pixels.byteOffset();
        const std::size_t end = begin + image.pixels.sizeBytes();
        bool shares = false;
        const auto check = [&](const std::size_t first, const std::size_t last) {
            shares |= first < end && last > begin;
        };
        forEachPartAndPlane(allocation, check);
        for (const auto& other : m_assembler.content().images)
        {
            const auto& pixels = other.payload.pixels;
            if (&other.payload != &image && !pixels.empty() && pixels.allocation().get() == allocation)
                check(pixels.byteOffset(), pixels.byteOffset() + pixels.sizeBytes());
        }
        return shares;
    }

    /**
     * The first bytes in [@p begin, @p end) of @p allocation that a resource holds: every byte of
     * an original part, the samples of a Range plane, and the delivered samples of an image.
     * Starts at @p end when there are none. Allocates nothing.
     */
    [[nodiscard]] FixedRange nextHeld(const graphics_frame_detail::GraphicsAllocation* const allocation,
                                      const std::size_t begin, const std::size_t end) noexcept
    {
        FixedRange found{end, end};
        const auto offer = [&](std::size_t first, std::size_t last) {
            first = (std::max)(first, begin);
            last = (std::min)(last, end);
            if (first >= last) return;
            if (first < found.begin) found = {first, last};
            else if (first == found.begin) found.end = (std::max)(found.end, last);
        };
        forEachPartAndPlane(allocation, offer);
        const auto& content = m_assembler.content();
        for (std::size_t index = 0U; index < content.images.size(); ++index)
        {
            const GraphicsImage& image = content.images[index].payload;
            if (image.pixels.empty() || image.pixels.allocation().get() != allocation) continue;
            const SampleRows samples = sampleRows(image);
            std::size_t deliveredEnd = samples.end;
            for (const ShortImage& shortImage : m_shortImages)
                if (shortImage.copy.index == index) deliveredEnd = shortImage.deliveredEnd;
            // Only the row at or behind begin can hold the first bytes.
            std::size_t row = begin > samples.begin ? (begin - samples.begin) / samples.stride : 0U;
            if (begin >= samples.begin + row * samples.stride + samples.rowBytes) ++row;
            if (row >= samples.rows) continue;
            const std::size_t first = samples.begin + row * samples.stride;
            offer(first, (std::min)(first + samples.rowBytes, deliveredEnd));
        }
        return found;
    }

    /** Zeroes [@p begin, @p end) of the allocation of @p image, except for bytes that a resource holds. */
    void clearUnheld(const GraphicsImage& image, const std::size_t begin, const std::size_t end) noexcept
    {
        auto* const memory = const_cast<std::uint8_t*>(image.pixels.data());
        const std::size_t origin = image.pixels.byteOffset();
        for (std::size_t next = begin; next < end;)
        {
            const FixedRange held = nextHeld(image.pixels.allocation().get(), next, end);
            std::memset(memory + (next - origin), 0, held.begin - next);
            next = held.end;
        }
    }

    /** Clears the row padding of an image in the fixed buffer. */
    void clearRowPadding(const GraphicsImage& image) noexcept
    {
        const SampleRows samples = sampleRows(image);
        if (samples.rowBytes >= samples.stride) return;
        if (!sharesBytes(image))
        {
            auto* const memory = const_cast<std::uint8_t*>(image.pixels.data());
            for (std::size_t row = 0U; row < samples.rows; ++row)
                std::memset(memory + row * samples.stride + samples.rowBytes, 0, samples.stride - samples.rowBytes);
            return;
        }
        // An original of the same rows holds all of their padding.
        const FixedRange held = nextHeld(image.pixels.allocation().get(), samples.begin, samples.end);
        if (held.begin == samples.begin && held.end == samples.end) return;
        for (std::size_t row = 0U; row < samples.rows; ++row)
        {
            const std::size_t first = samples.begin + row * samples.stride;
            clearUnheld(image, first + samples.rowBytes, first + samples.stride);
        }
    }

    [[nodiscard]] bool missingSamplesAreHeld(const ShortImage& shortImage) noexcept
    {
        const GraphicsImage& image = m_assembler.content().images[shortImage.copy.index].payload;
        const SampleRows samples = sampleRows(image);
        for (std::size_t row = (shortImage.deliveredEnd - samples.begin) / samples.stride; row < samples.rows; ++row)
        {
            const std::size_t first = samples.begin + row * samples.stride;
            const std::size_t begin = (std::max)(first, shortImage.deliveredEnd);
            const std::size_t end = first + samples.rowBytes;
            if (begin < end && nextHeld(image.pixels.allocation().get(), begin, end).begin != end) return true;
        }
        return false;
    }

    /**
     * Clears what the images used in place leave over: missing samples, and in a fixed buffer
     * also row padding. No byte that a resource of the frame holds is written. An image whose
     * missing samples lie in such bytes would show them as its own, so it becomes a copy.
     */
    [[nodiscard]] bool settleInPlaceImages()
    {
        auto& images = m_assembler.content().images;
        // A caller may have given the image other pixels since it was added.
        m_shortImages.erase(std::remove_if(m_shortImages.begin(), m_shortImages.end(),
            [&](const ShortImage& shortImage) {
                return images[shortImage.copy.index].payload.pixels.data() != shortImage.copy.image.data;
            }), m_shortImages.end());
        // Decide while every resource still has its place, and clear before a copy is placed.
        for (ShortImage& shortImage : m_shortImages) shortImage.moves = missingSamplesAreHeld(shortImage);
        for (const ShortImage& shortImage : m_shortImages)
        {
            const GraphicsImage& image = images[shortImage.copy.index].payload;
            if (!shortImage.moves)
                clearUnheld(image, shortImage.deliveredEnd, image.pixels.byteOffset() + image.pixels.sizeBytes());
        }
        if (m_fixedBuffer)
            for (const auto& image : images)
                if (!image.payload.pixels.empty()
                    && image.payload.pixels.allocation().get() == m_reservedMemory.allocation().get())
                    clearRowPadding(image.payload);
        for (ShortImage& shortImage : m_shortImages)
        {
            if (!shortImage.moves) continue;
            auto& image = images[shortImage.copy.index];
            if (m_source && !m_fixedBuffer)
            {
                failResource("image", image.descriptor.id,
                             "its missing samples lie in bytes of another resource, and the host gives memory once");
                return false;
            }
            image.payload.pixels = {};
            image.payload.stride = shortImage.copyStride;
            declare(shortImage.copy, shortImage.copy.index);
        }
        m_shortImages.clear();
        return true;
    }

    /**
     * Completes a frame built on a fixed buffer. In-place images and Range input planes stay
     * in place; additional resources that fit into free bytes are packed without touching device bytes.
     * Conversions, misaligned in-buffer samples, frames with no in-place samples, or additional
     * resources that do not fit fall back cleanly into ordinary frame memory with one copy.
     */
    [[nodiscard]] bool finalizeFixedBufferFrame()
    {
        if (!m_fixedNeedsFallback && !m_fixedScratch && m_pendingInlineCount == 0U) return true;

        forEachPending([&](Pending& pending) {
            if (pending.pointFieldIndex)
            {
                const auto& cloud = m_assembler.content().pointClouds[pending.index];
                if (*pending.pointFieldIndex >= cloud.payload.scalarFields.size())
                    failResource("point-cloud", cloud.descriptor.id, "a declared scalar field was removed");
            }
        });
        if (m_error != GraphicsFrameError::None) return false;

        const auto* const fixedAlloc = m_reservedMemory.allocation().get();
        // Clear any row padding the caller might have touched on scratch images before packing or copying.
        for (auto& entry : m_assembler.content().images)
        {
            GraphicsImage& img = entry.payload;
            if (img.pixels.empty() || img.pixels.allocation().get() == fixedAlloc) continue;
            if (img.pixelFormat == GraphicsImagePixelFormat::Jpeg || img.stride <= 0 || img.height <= 0) continue;
            const std::size_t minRow = GraphicsImageValidation::minimumRowBytes(img.pixelFormat, img.packing, img.width);
            const auto stride = static_cast<std::size_t>(img.stride);
            if (minRow == 0U || stride <= minRow) continue;
            auto* const writable = const_cast<std::uint8_t*>(img.pixels.data());
            const std::size_t pad = stride - minRow;
            const auto rows = static_cast<std::size_t>(img.height);
            for (std::size_t row = 0U; row < rows; ++row)
            {
                if (row * stride + stride <= img.pixels.sizeBytes())
                    std::memset(writable + row * stride + minRow, 0, pad);
            }
        }

        const bool hasInPlace = m_fixedOccupiedInlineCount != 0U || !m_fixedOccupiedOverflow.empty();
        if (!m_fixedNeedsFallback && hasInPlace && fixedAlloc)
        {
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

            auto* const fixedBase = const_cast<std::uint8_t*>(m_reservedMemory.data());
            FixedScratchPlanner planner{fixedAlloc, reinterpret_cast<std::uintptr_t>(fixedBase), gaps};
            graphics_frame_detail::forEachSpan(m_assembler.content(), planner);

            std::vector<std::size_t> pendingOffsets;
            pendingOffsets.reserve(m_pendingInlineCount + m_pendingOverflow.size());
            forEachPending([&](const Pending& pending) {
                std::size_t aligned = 0U;
                if (planner.tryReserve(pending.bytes, pending.alignment, aligned)) pendingOffsets.push_back(aligned);
            });

            if (!planner.failedFit)
            {
                FixedScratchCopier copier{fixedAlloc, m_reservedMemory, fixedBase, planner.offsets};
                graphics_frame_detail::forEachSpanMutable(m_assembler.content(), copier);
                if (copier.ok)
                {
                    std::size_t pendingIndex = 0U;
                    forEachPending([&](Pending& pending) {
                        const std::size_t offset = pendingOffsets[pendingIndex++];
                        pending.offset = offset;
                        if (!(pending.kind == Component::Image && pending.image.data != nullptr)
                            && !pending.inputSamples && pending.bytes != 0U)
                            std::memset(fixedBase + offset, 0, pending.bytes);
                        place(pending, m_reservedMemory, fixedBase + offset);
                    });
                    clearPending();
                    return true;
                }
            }
        }

        return fallbackFixedToOrdinaryMemory();
    }

    /** Moves all spans and pending resources of a fixed-buffer frame into ordinary frame memory in one block. */
    [[nodiscard]] bool fallbackFixedToOrdinaryMemory()
    {
        FallbackSizePlanner planner;
        graphics_frame_detail::forEachSpan(m_assembler.content(), planner);
        if (!planner.valid)
        {
            fail(GraphicsFrameError::Capacity);
            return false;
        }
        forEachPending([&](Pending& pending) {
            if (!graphics_frame_detail::appendGraphicsAligned(planner.total, pending.bytes, pending.alignment))
            {
                fail(GraphicsFrameError::Capacity);
                return;
            }
            pending.offset = planner.total - pending.bytes;
            planner.alignment = (std::max)(planner.alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::None) return false;
        if (planner.total == 0U)
        {
            clearPending();
            return true;
        }

        auto fallback = m_source ? Access::beginFallbackFrame(*m_source, planner.total)
                                 : GraphicsResult<FrameContext>(FrameContext::local());
        if (!fallback)
        {
            fail(fallback.error(), fallback.reason());
            return false;
        }
        *m_sourceContext = std::move(fallback).value();

        auto reserved = m_assembler.reserve<std::uint8_t>(planner.total, planner.alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        const GraphicsSpan<std::uint8_t> block = m_assembler.seal(std::move(reserved).value());

        FallbackSpanCopier copier{block, memory, planner.offsets};
        graphics_frame_detail::forEachSpanMutable(m_assembler.content(), copier);
        if (!copier.ok)
        {
            fail(GraphicsFrameError::Allocation, "Could not copy frame samples into fallback memory.");
            return false;
        }
        forEachPending([&](const Pending& pending) {
            if (!(pending.kind == Component::Image && pending.image.data != nullptr)
                && !pending.inputSamples && pending.bytes != 0U)
                std::memset(memory + pending.offset, 0, pending.bytes);
            place(pending, block, memory + pending.offset);
        });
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
            return commitFixedScratch();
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
        else if (pending.kind == Component::SourceComponent)
        {
            auto& source = m_assembler.content().sourceComponents[pending.index].payload;
            std::memcpy(memory, pending.inputSamples, pending.bytes);
            assign(source.partBytes[pending.sourcePartIndex], 0U, pending.bytes);
        }
        else if (pending.kind == Component::Range && pending.rangePart != RangePart::None)
        {
            RangeFrame& range = m_assembler.content().ranges[pending.index].payload;
            const auto channel = [&](auto& span) { assign(span, 0U, pending.bytes); };
            switch (pending.rangePart)
            {
            case RangePart::Z: channel(range.zValues); break;
            case RangePart::X: channel(range.xValues); break;
            case RangePart::Y: channel(range.yValues); break;
            case RangePart::ValidMask: channel(range.validMask); break;
            case RangePart::IntensityValidMask: channel(range.intensityValidMask); break;
            case RangePart::ConfidenceValidMask: channel(range.confidenceValidMask); break;
            case RangePart::Intensity: channel(range.intensity); break;
            case RangePart::Confidence: channel(range.confidence); break;
            case RangePart::RangeRaw: channel(range.rangeRaw); break;
            case RangePart::IntensityRaw: channel(range.intensityRaw); break;
            case RangePart::ConfidenceRaw: channel(range.confidenceRaw); break;
            case RangePart::Rgb: channel(range.rgb); break;
            case RangePart::None: break;
            }
            if (pending.inputSamples) std::memcpy(memory, pending.inputSamples, pending.bytes);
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
    bool m_fixedNeedsFallback = false;
    std::optional<Assembler> m_fixedScratch;
    std::array<FixedRange, 4U> m_fixedOccupiedInline{};
    std::size_t m_fixedOccupiedInlineCount = 0;
    std::vector<FixedRange> m_fixedOccupiedOverflow;
    /** Only a frame with an incomplete image used in place allocates this. */
    std::vector<ShortImage> m_shortImages;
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
