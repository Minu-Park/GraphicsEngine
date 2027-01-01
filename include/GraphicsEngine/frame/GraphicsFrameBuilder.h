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
 * A builder can begin with an existing frame. It refers to the samples of that frame, and edit*() replaces some of
 * them by a copy that can be written. The existing frame does not change.
 *
 * The builder is neither copyable nor movable, because the resources that it returns refer
 * to it; they must not outlive it. Destroying it without publishing releases its memory.
 */

#include "GraphicsAddedSamples.h"
#include "GraphicsFrameAssembler.h"
#include "GraphicsFrameContext.h"
#include "GraphicsFrameTypes.h"
#include "GraphicsImageSource.h"
#include "GraphicsSpan.h"
#include "GraphicsWriteLayout.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

class GraphicsFrameBuilder final
{
    using Assembler = graphics_frame_detail::GraphicsFrameAssembler;
    using Access = graphics_frame_detail::GraphicsFrameContextAccess;
    using FrameContent = graphics_frame_detail::GraphicsFrameContent;
    using FrameContext = graphics_frame_detail::GraphicsFrameContext;
    using Component = graphics_frame_detail::GraphicsFrameComponent;
    using AddedChannel = graphics_frame_detail::AddedChannel;

    template <typename T>
    [[nodiscard]] static T* writableSamples(const GraphicsSpan<T>& span)
    {
        // Samples of a published frame can be referenced here but never written.
        const auto& allocation = span.allocation();
        const bool writable = allocation
            && allocation->state() == graphics_frame_detail::GraphicsAllocationState::Writable;
        return writable ? const_cast<T*>(span.data()) : nullptr;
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

        /** Appends a scalar field and returns the reference to its samples, which is valid until the next one. */
        [[nodiscard]] GraphicsChannelRef& newScalarField(const char* const kind, const std::string_view name,
                                                         MeasurementFieldDescriptor&& description) const
        {
            auto& fields = entry().payload.scalarFields;
            const auto fail = [&](const char* const problem) { m_builder->failResource(kind, descriptor().id, problem); };
            if (name.empty()) fail("a scalar field needs a non-empty name");
            for (const ScalarField& field : fields)
                if (field.name == name) fail("a scalar field name is already used");
            fields.push_back({std::string(name), {}, std::move(description)});
            return fields.back().values.samples;
        }

        [[nodiscard]] GraphicsFrameBuilder& frameBuilder() const noexcept { return *m_builder; }
        [[nodiscard]] std::size_t resourceIndex() const noexcept { return m_index; }

    private:
        GraphicsFrameBuilder* m_builder;
        std::size_t m_index;
    };

public:
    /** An image, whose samples the producer writes here, or which refers to samples that exist already. */
    class Image final : public Resource<GraphicsImage>
    {
    public:
        /** First byte of the new samples, whose rows are stride() apart. Null if the samples existed already. */
        [[nodiscard]] std::uint8_t* data() const
        {
            return m_component == kNone ? nullptr : frameBuilder().template writablePart<std::uint8_t>(m_component, 0U);
        }
        /** First byte of a row of new samples. */
        [[nodiscard]] std::uint8_t* row(const int y) const
        {
            std::uint8_t* const first = data();
            return first == nullptr ? nullptr : first + static_cast<std::size_t>(y) * m_stride;
        }
        /** Bytes from one row of new samples to the next. */
        [[nodiscard]] std::size_t stride() const noexcept { return m_stride; }

        /** Change this resource's coordinate mapping; the source samples remain unchanged. */
        void setPhysicalGrid(const GraphicsPlanarGrid& grid, const std::string_view referenceId = {}) const
        {
            entry().payload.physicalGrid = grid;
            entry().payload.physicalGridReferenceId.assign(referenceId);
        }

        /** A spatial edit with no known calibrated grid must remove the old calibration. */
        void clearPhysicalGrid() const noexcept { entry().payload.clearPhysicalGrid(); }

    private:
        friend class GraphicsFrameBuilder;
        static constexpr std::size_t kNone = (std::numeric_limits<std::size_t>::max)();

        Image(GraphicsFrameBuilder& builder, const std::size_t index, const std::size_t component = kNone,
              const std::size_t stride = 0U) noexcept
            : Resource(builder, index), m_component(component), m_stride(stride)
        {
        }

        std::size_t m_component;
        std::size_t m_stride;
    };

    /**
     * New samples of one field, row by row without padding. They have no defined value until they are written. All
     * add*() calls come before the first access, because the frame obtains its memory once.
     */
    template <typename T>
    class Samples final
    {
    public:
        /**
         * The first sample. Null after an error, which publish() returns, after publish(), and if there are no samples
         * because the resource has no points or no triangles.
         */
        [[nodiscard]] T* data() const
        {
            return m_rowSamples == 0U ? nullptr : m_builder->template writablePart<T>(m_component, m_part);
        }
        /** The first sample of a row. */
        [[nodiscard]] T* row(const int y) const
        {
            T* const first = data();
            return first == nullptr ? nullptr : first + static_cast<std::size_t>(y) * m_rowSamples;
        }

    private:
        friend class GraphicsFrameBuilder;
        Samples(GraphicsFrameBuilder& builder, const std::size_t component, const std::size_t part,
                const std::size_t rowSamples) noexcept
            : m_builder(&builder), m_component(component), m_part(part), m_rowSamples(rowSamples)
        {
        }

        GraphicsFrameBuilder* m_builder;
        std::size_t m_component;
        std::size_t m_part;
        std::size_t m_rowSamples;
    };

    /**
     * A Range, whose fields refer to their samples. Set them to channels of a source component, or add samples here:
     * new ones, which the result of the call writes, or existing ones, `width * height` numbers row by row. Existing
     * samples must stay valid until publish(). They stay in place inside a fixed buffer and the latest reserve(), if
     * they are aligned; others are copied once into the memory of the frame.
     *
     * T is the type of the stored numbers: an integer of up to 64 bits, float or double. `scale` and `offset` of the
     * field tell what they mean.
     */
    class Range final : public Resource<RangeFrame>
    {
    public:
        template <typename T>
        Samples<T> addZ() const { return add<T>(GraphicsChannelRole::CoordinateC, entry().payload.z); }
        template <typename T>
        void addZ(const T* const samples) const { add(GraphicsChannelRole::CoordinateC, entry().payload.z, samples); }

        /** X and Y for each sample. They select the ExplicitXY mode. */
        template <typename T>
        Samples<T> addX() const { return add<T>(GraphicsChannelRole::CoordinateA, explicitXY().x); }
        template <typename T>
        void addX(const T* const samples) const { add(GraphicsChannelRole::CoordinateA, explicitXY().x, samples); }
        template <typename T>
        Samples<T> addY() const { return add<T>(GraphicsChannelRole::CoordinateB, explicitXY().y); }
        template <typename T>
        void addY(const T* const samples) const { add(GraphicsChannelRole::CoordinateB, explicitXY().y, samples); }

        template <typename T>
        Samples<T> addIntensity() const { return add<T>(GraphicsChannelRole::Intensity, entry().payload.intensity); }
        template <typename T>
        void addIntensity(const T* const samples) const
        {
            add(GraphicsChannelRole::Intensity, entry().payload.intensity, samples);
        }
        template <typename T>
        Samples<T> addConfidence() const { return add<T>(GraphicsChannelRole::Confidence, entry().payload.confidence); }
        template <typename T>
        void addConfidence(const T* const samples) const
        {
            add(GraphicsChannelRole::Confidence, entry().payload.confidence, samples);
        }

        /** Red, green and blue of each sample, one after the other. */
        template <typename T>
        Samples<T> addColor() const { return addColorPart<T>(nullptr); }
        template <typename T>
        void addColor(const T* const samples) const
        {
            if (hasSamples(samples)) (void)addColorPart<T>(samples);
        }

        /**
         * Another value for each sample, for example a reflectance. Each name can be used once. `scalarFields.back()` is
         * its description then.
         */
        template <typename T>
        Samples<T> addScalarField(const std::string_view name, MeasurementFieldDescriptor description = {}) const
        {
            return addPart<T>(GraphicsChannelRole::Unknown, this->newScalarField("range", name, std::move(description)), nullptr);
        }
        template <typename T>
        void addScalarField(const std::string_view name, const T* const samples,
                            MeasurementFieldDescriptor description = {}) const
        {
            if (hasSamples(samples))
                (void)addPart<T>(GraphicsChannelRole::Unknown, this->newScalarField("range", name, std::move(description)), samples);
        }

        /**
         * A byte for each sample of a field of this Range, for example `addValidity(range->z)`. Zero marks an invalid
         * one. It is only needed if `invalidValue` cannot tell; a sample that is not finite is invalid anyway.
         */
        Samples<std::uint8_t> addValidity(GraphicsField& field) const
        {
            return addPart<std::uint8_t>(GraphicsChannelRole::Validity, field.validity, nullptr);
        }
        void addValidity(GraphicsField& field, const std::uint8_t* const samples) const
        {
            if (hasSamples(samples))
                (void)addPart<std::uint8_t>(GraphicsChannelRole::Validity, field.validity, samples);
        }

        /** Direction and distance of the first 3D view, for a sensor whose range is not seen best from above. */
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return entry().initialView; }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;

        [[nodiscard]] RangeFrame& explicitXY() const noexcept
        {
            auto& range = entry().payload;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
            return range;
        }
        [[nodiscard]] bool hasSamples(const void* const samples) const
        {
            if (samples == nullptr) frameBuilder().failResource("range", descriptor().id, "there are no samples to add");
            return samples != nullptr;
        }
        template <typename T>
        [[nodiscard]] Samples<T> add(const GraphicsChannelRole role, GraphicsField& field) const
        {
            return addPart<T>(role, field.samples, nullptr);
        }
        template <typename T>
        void add(const GraphicsChannelRole role, GraphicsField& field, const T* const samples) const
        {
            if (hasSamples(samples)) (void)addPart<T>(role, field.samples, samples);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addPart(const GraphicsChannelRole role, GraphicsChannelRef& reference,
                                         const T* const existing) const
        {
            return addParts<T>({{role, &reference}}, existing);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addColorPart(const T* const existing) const
        {
            auto& color = entry().payload.color;
            return addParts<T>({{GraphicsChannelRole::Red, &color.red}, {GraphicsChannelRole::Green, &color.green},
                                {GraphicsChannelRole::Blue, &color.blue}}, existing);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addParts(const std::initializer_list<AddedChannel> channels, const T* const existing) const
        {
            const auto& range = entry().payload;
            return frameBuilder().template addSamples<T>(Component::Range, resourceIndex(), descriptor(), range.width,
                                                         range.height, channels, existing);
        }
    };

    /** Source parts are immutable inputs; only resource and capture metadata are editable. */
    class SourceComponent final : private Resource<GraphicsSampleComponent>
    {
    public:
        using Resource::capture;
        using Resource::descriptor;

        /** One of its channels, for a field that uses these samples. */
        [[nodiscard]] GraphicsChannelRef channel(const std::uint32_t index) const { return {descriptor().id, index}; }

    private:
        friend class GraphicsFrameBuilder;
        using Resource::Resource;
    };

    /**
     * What a point cloud and a surface have in common. Their fields refer to samples like those of a Range: set them to
     * channels of a source component, or add new or existing samples here, with one entry for each point. Without points
     * the same calls add nothing.
     */
    template <typename Payload>
    class PointResource : public Resource<Payload>
    {
    public:
        /** X, Y and Z of each point, one after the other. */
        template <typename T>
        Samples<T> addXyz() const { return addXyzPart<T>(nullptr); }
        template <typename T>
        void addXyz(const T* const samples) const
        {
            if (hasSamples(samples)) (void)addXyzPart<T>(samples);
        }

        /** Red, green and blue of each point, one after the other. */
        template <typename T>
        Samples<T> addColor() const { return addColorPart<T>(nullptr); }
        template <typename T>
        void addColor(const T* const samples) const
        {
            if (hasSamples(samples)) (void)addColorPart<T>(samples);
        }

        /** Another value for each point. Each name can be used once. `scalarFields.back()` is its description then. */
        template <typename T>
        Samples<T> addScalarField(const std::string_view name, MeasurementFieldDescriptor description = {}) const
        {
            return addScalarPart<T>(name, std::move(description), nullptr);
        }
        template <typename T>
        void addScalarField(const std::string_view name, const T* const samples,
                            MeasurementFieldDescriptor description = {}) const
        {
            if (hasSamples(samples)) (void)addScalarPart<T>(name, std::move(description), samples);
        }

        /** Like Range::addValidity(), for example `addValidity(cloud->z)`. */
        Samples<std::uint8_t> addValidity(GraphicsField& field) const
        {
            return addParts<std::uint8_t>({{GraphicsChannelRole::Validity, &field.validity}}, nullptr);
        }
        void addValidity(GraphicsField& field, const std::uint8_t* const samples) const
        {
            if (hasSamples(samples))
                (void)addParts<std::uint8_t>({{GraphicsChannelRole::Validity, &field.validity}}, samples);
        }

        /** Direction and distance of the first 3D view. */
        [[nodiscard]] std::optional<InitialView3D>& initialView() const noexcept { return this->entry().initialView; }

    protected:
        using Resource<Payload>::Resource;

        /** Whether there are samples. An empty container has none to point to, so nothing needs no address. */
        [[nodiscard]] bool hasSamples(const void* const samples, const std::size_t count) const
        {
            if (samples == nullptr && count != 0U) fail("there are no samples to add");
            return samples != nullptr || count == 0U;
        }
        [[nodiscard]] bool hasSamples(const void* const samples) const
        {
            return hasSamples(samples, this->entry().payload.pointCount);
        }
        void fail(const char* const problem) const
        {
            this->frameBuilder().failResource(kindName(kKind), this->descriptor().id, problem);
        }

        static constexpr Component kKind =
            std::is_same_v<Payload, PointCloudData> ? Component::PointCloud : Component::Surface;

    private:
        template <typename T>
        [[nodiscard]] Samples<T> addXyzPart(const T* const existing) const
        {
            auto& points = this->entry().payload;
            return addParts<T>({{GraphicsChannelRole::CoordinateA, &points.x.samples},
                                {GraphicsChannelRole::CoordinateB, &points.y.samples},
                                {GraphicsChannelRole::CoordinateC, &points.z.samples}}, existing);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addColorPart(const T* const existing) const
        {
            auto& color = this->entry().payload.color;
            return addParts<T>({{GraphicsChannelRole::Red, &color.red}, {GraphicsChannelRole::Green, &color.green},
                                {GraphicsChannelRole::Blue, &color.blue}}, existing);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addScalarPart(const std::string_view name, MeasurementFieldDescriptor&& description,
                                               const T* const existing) const
        {
            auto& reference = this->newScalarField(kindName(kKind), name, std::move(description));
            return addParts<T>({{GraphicsChannelRole::Unknown, &reference}}, existing);
        }
        template <typename T>
        [[nodiscard]] Samples<T> addParts(const std::initializer_list<AddedChannel> channels, const T* const existing) const
        {
            return this->frameBuilder().template addSamples<T>(
                kKind, this->resourceIndex(), this->descriptor(), static_cast<int>(this->entry().payload.pointCount), 1,
                channels, existing);
        }
    };

    class PointCloud final : public PointResource<PointCloudData>
    {
        friend class GraphicsFrameBuilder;
        using PointResource::PointResource;
    };

    class Surface final : public PointResource<SurfaceMeshData>
    {
    public:
        /** The three points of each triangle, one triangle after the other. The first point has the index 0. */
        Samples<std::uint32_t> addTriangles() const { return addTrianglePart(nullptr); }
        void addTriangles(const std::uint32_t* const samples) const
        {
            if (hasSamples(samples, entry().payload.triangleCount)) (void)addTrianglePart(samples);
        }

    private:
        friend class GraphicsFrameBuilder;
        using PointResource::PointResource;

        [[nodiscard]] Samples<std::uint32_t> addTrianglePart(const std::uint32_t* const existing) const
        {
            auto& surface = entry().payload;
            return frameBuilder().template addSamples<std::uint32_t>(
                kKind, resourceIndex(), descriptor(), 3, static_cast<int>(surface.triangleCount),
                {{GraphicsChannelRole::Index, &surface.triangles}}, existing, graphics_frame_detail::kAddedTriangles);
        }
    };

    explicit GraphicsFrameBuilder(FrameContext& context = FrameContext::local()) noexcept
        : m_assembler(context)
    {
    }

    /** Begins with everything that @p base has. No samples are copied. */
    explicit GraphicsFrameBuilder(const GraphicsFrame& base, FrameContext& context = FrameContext::local())
        : GraphicsFrameBuilder(context)
    {
        beginWith(base);
    }

    /**
     * Creates one frame in the memory of a host. The builder asks @p source once, for the
     * exact size of everything added until then, so all add*() calls come before the first
     * access to samples.
     *
     * A source with a fixed buffer is asked for it here. An error is then reported here too, so
     * the constructor throws what @p source throws from onFrameError().
     */
    explicit GraphicsFrameBuilder(GraphicsFrameContextSource& source)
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
                // With an error already recorded, it is the source that throws.
                if (m_error != GraphicsFrameError::NoError) throw;
                fail(GraphicsFrameError::Allocation);
            }
        }
    }

    /** Begins with everything that @p base has, and uses the memory of a host for what is added or edited. */
    GraphicsFrameBuilder(const GraphicsFrame& base, GraphicsFrameContextSource& source)
        : GraphicsFrameBuilder(source)
    {
        beginWith(base);
    }
    GraphicsFrameBuilder(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder& operator=(const GraphicsFrameBuilder&) = delete;
    GraphicsFrameBuilder(GraphicsFrameBuilder&&) = delete;
    GraphicsFrameBuilder& operator=(GraphicsFrameBuilder&&) = delete;

    /**
     * Adds existing samples. They stay in place inside a fixed buffer and the latest reserve(), if they are aligned.
     * Others are copied when the memory is obtained, without the padding of their rows, so they must stay valid until
     * publish().
     */
    Image addImage(const std::string_view id, const GraphicsImageSource& source,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        const char* problem = nullptr;
        graphics_frame_detail::StandardImagePlan plan;
        const std::size_t index = appendImage(id, source, plan, problem, displayName, groupId);
        if (problem == nullptr && source.data == nullptr) problem = "there are no samples to add";
        if (problem == nullptr && source.bytes == std::size_t{0U}) problem = graphics_frame_detail::kNoReceivedBytes;
        if (problem != nullptr) failResource("image", id, problem);
        if (m_error != GraphicsFrameError::NoError) return Image(*this, index);

        auto& content = m_assembler.content();
        const std::size_t stride = source.stride != 0 ? static_cast<std::size_t>(source.stride) : plan.rowBytes;
        const auto rows = static_cast<std::size_t>(source.height);
        std::size_t bytes = stride * (rows - 1U) + plan.rowBytes;
        if (source.bytes) bytes = (std::min)(bytes, *source.bytes);
        const std::size_t component = graphics_frame_detail::appendAddedSamples(content, id, groupId);
        auto& target = content.sourceComponents[component];
        graphics_frame_detail::declareStandardImage(target, plan, source.format, stride, source.byteOrder, content.images[index].payload);
        if (placeInput(source.data, bytes, plan.alignment, target.payload.partBytes.front(), "image", id))
            return Image(*this, index);

        Pending pending;
        pending.inputSamples = source.data;
        pending.bytes = bytes;
        pending.alignment = plan.alignment;
        if (plan.described && stride != plan.rowBytes)
        {
            // Without the padding. An incomplete last row stays incomplete.
            pending.rowBytes = plan.rowBytes;
            pending.rowStride = stride;
            pending.bytes = bytes / stride * plan.rowBytes + (std::min)(bytes % stride, plan.rowBytes);
            target.payload.layout.parts.front().raster->rowStrideBits = std::uint64_t{plan.rowBytes} * 8U;
        }
        declare(pending, component);
        return Image(*this, index);
    }

    /**
     * Adds an image that the producer fills through the result. The rows follow each other without padding unless
     * @p stride states the bytes from one row to the next. Numbers have the byte order of this computer.
     */
    Image addImage(const std::string_view id, const int width, const int height, const GraphicsPixelFormat format,
                   const std::string_view displayName = {}, const std::string_view groupId = {}, const int stride = 0)
    {
        const char* problem = nullptr;
        graphics_frame_detail::StandardImagePlan plan;
        const std::size_t index = appendImage(id, {nullptr, width, height, format, stride}, plan, problem, displayName, groupId);
        if (problem != nullptr) failResource("image", id, problem);
        if (m_error != GraphicsFrameError::NoError) return Image(*this, index);

        auto& content = m_assembler.content();
        const std::size_t rowStep = stride != 0 ? static_cast<std::size_t>(stride) : plan.rowBytes;
        const std::size_t component = graphics_frame_detail::appendAddedSamples(content, id, groupId);
        graphics_frame_detail::declareStandardImage(content.sourceComponents[component], plan, format, rowStep,
                                                    GraphicsSampleByteOrder::Unspecified, content.images[index].payload);
        Pending pending;
        pending.bytes = rowStep * static_cast<std::size_t>(height);
        // The producer may write words of any size in a format that this version does not know.
        pending.alignment = plan.described ? plan.alignment : alignof(std::uint64_t);
        declare(pending, component);
        return Image(*this, index, component, rowStep);
    }

    /**
     * Adds an image of the samples of a source component, all of its channels. Nothing is copied. For some of the
     * channels, or for channels of several components, set the `channels` of the result.
     */
    Image addImage(const std::string_view id, const SourceComponent& samples, const std::string_view displayName = {},
                   const std::string_view groupId = {})
    {
        const std::size_t index = append(id, GraphicsImage{}, displayName, groupId);
        auto& content = m_assembler.content();
        const auto& component = content.sourceComponents[samples.resourceIndex()];
        auto& image = content.images[index].payload;
        std::uint64_t width = 0U;
        std::uint64_t height = 0U;
        const char* problem = graphics_frame_detail::componentSize(component.payload.layout, width, height);
        constexpr auto kLimit = static_cast<std::uint64_t>((std::numeric_limits<int>::max)());
        if (problem == nullptr && (width > kLimit || height > kLimit)) problem = "it is too large";
        if (problem == nullptr) problem = graphics_frame_detail::referToAllChannels(component, image);
        if (problem != nullptr)
        {
            failResource("image", id, problem);
            return Image(*this, index);
        }
        image.width = static_cast<int>(width);
        image.height = static_cast<int>(height);
        return Image(*this, index);
    }

    /** Adds a Range. Give it Z samples with addZ(), or let `range->z` refer to a channel of a source component. */
    Range addRange(const std::string_view id, const int width, const int height,
                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        RangeFrame range;
        range.width = width;
        range.height = height;
        const std::size_t index = append(id, std::move(range), displayName, groupId);
        if (width <= 0 || height <= 0) failResource("range", id, "width and height must be positive");
        else if (height > (std::numeric_limits<int>::max)() / width)
            failResource("range", id, "the grid is too large", GraphicsFrameError::Capacity);
        return Range(*this, index);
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
        if (std::all_of(parts, parts + partCount, [](const GraphicsSamplePartSource& part) { return part.bytes == 0U; }))
            failResource("source-component", id, graphics_frame_detail::kNoReceivedBytes);
        resource.partBytes.resize(partCount);
        for (std::size_t part = 0U; part < partCount && m_error == GraphicsFrameError::NoError; ++part)
        {
            const auto& source = parts[part];
            // The part keeps its place among the others, and its samples are missing.
            if (source.bytes == 0U) continue;
            if (!source.data)
            {
                failResource("source-component", id, "a source part has a size but no bytes");
                break;
            }
            if (placeInput(source.data, source.bytes, 1U, resource.partBytes[part], "source-component", id))
                continue;

            Pending pending;
            pending.part = part;
            pending.inputSamples = source.data;
            pending.bytes = source.bytes;
            pending.alignment = graphics_frame_detail::naturalPartAlignment(layout, part);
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

    /** Adds a point cloud. Give it coordinates with addXyz(), or let its fields refer to channels of a source component. */
    PointCloud addPointCloud(const std::string_view id, const std::size_t pointCount,
                             const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        PointCloudData cloud;
        cloud.pointCount = pointCount;
        const std::size_t index = append(id, std::move(cloud), displayName, groupId);
        checkCount(Component::PointCloud, id, pointCount);
        return PointCloud(*this, index);
    }

    /** Adds a surface. It needs coordinates like a point cloud, and triangles with addTriangles() or from a source component. */
    Surface addSurface(const std::string_view id, const std::size_t pointCount, const std::size_t triangleCount,
                       const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        SurfaceMeshData surface;
        surface.pointCount = pointCount;
        surface.triangleCount = triangleCount;
        const std::size_t index = append(id, std::move(surface), displayName, groupId);
        checkCount(Component::Surface, id, pointCount);
        checkCount(Component::Surface, id, triangleCount);
        return Surface(*this, index);
    }

    /** A resource of the frame that the builder began with, or that was added before. Without an id, the first one. */
    [[nodiscard]] Image image(const std::string_view id = {}) { return Image(*this, find<GraphicsImage>("image", id)); }
    [[nodiscard]] Range range(const std::string_view id = {}) { return Range(*this, find<RangeFrame>("range", id)); }
    [[nodiscard]] PointCloud pointCloud(const std::string_view id = {})
    {
        return PointCloud(*this, find<PointCloudData>("point-cloud", id));
    }
    [[nodiscard]] Surface surface(const std::string_view id = {})
    {
        return Surface(*this, find<SurfaceMeshData>("surface", id));
    }

    /**
     * Replaces the samples of one channel of the frame that the builder began with by a copy, which the result writes.
     * Everything that refers to the channel refers to the copy afterwards and names the original in
     * `derivedFromSources`. The original samples and all other channels stay where they are. An image keeps its colors and
     * the raster coverage that applied to it. It also keeps its explicit physical grid and reference: this is a
     * same-grid sample edit. A spatial transformation must update or clear the physical grid explicitly.
     *
     * The copy holds the stored numbers, without the calibration of a field. T is the type of its samples and must be
     * able to hold every number of the channel. Missing samples need float or double, where they become NaN. Like
     * add*(), call it before the first access to samples.
     */
    template <typename T>
    Samples<T> edit(const GraphicsChannelRef& channel)
    {
        return editChannels<T>(&channel, 1U);
    }
    template <typename T>
    Samples<T> edit(const GraphicsField& field)
    {
        return editChannels<T>(&field.samples, 1U);
    }
    /** The same for all channels of an image, whose copy has them side by side in the order of `image.channels`. */
    template <typename T>
    Samples<T> edit(const GraphicsImage& image)
    {
        std::size_t count = 0U;
        while (count < image.channels.size() && image.channels[count]) ++count;
        return editChannels<T>(image.channels.data(), count);
    }

    /**
     * Obtains @p bytes of frame memory before their layout is known, for a device that
     * writes into its destination first. Aligned samples that are added to a resource from the latest such memory stay
     * in place, and an image keeps its stride. Returns null after an error.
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
        if (m_error != GraphicsFrameError::NoError) return {m_error, m_errorReason};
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
        m_assembler.content().forgetUnknownChannels();
        return m_assembler.publish();
    }

private:
    /** A part of a source component whose memory is not obtained yet. All other resources refer to such parts. */
    struct Pending
    {
        std::size_t component = 0U;
        std::size_t part = 0U;
        std::size_t bytes = 0U;
        std::size_t alignment = 1U;
        std::size_t offset = 0U;
        /** Existing samples that are copied when the part gets its memory. Null if the producer writes them. */
        const void* inputSamples = nullptr;
        /** Set if the padding between the rows of the existing samples is left out. */
        std::size_t rowBytes = 0U;
        std::size_t rowStride = 0U;
        /** Index in m_edits if the part begins as a copy of other channels. */
        std::size_t edit = kNoEdit;
    };
    static constexpr std::size_t kNoEdit = (std::numeric_limits<std::size_t>::max)();

    /** Up to N elements without memory of their own; only a frame that needs more allocates. */
    template <typename T, std::size_t N>
    class InlineList
    {
    public:
        [[nodiscard]] std::size_t size() const noexcept { return m_count + m_overflow.size(); }
        [[nodiscard]] bool empty() const noexcept { return m_count == 0U; }
        void add(const T& value)
        {
            if (m_count < N) m_inline[m_count++] = value;
            else m_overflow.push_back(value);
        }
        void clear() noexcept
        {
            m_count = 0U;
            m_overflow.clear();
        }
        template <typename Visit>
        void forEach(Visit&& visit)
        {
            for (std::size_t index = 0U; index < m_count; ++index) visit(m_inline[index]);
            for (T& value : m_overflow) visit(value);
        }

    private:
        std::array<T, N> m_inline{};
        std::size_t m_count = 0U;
        std::vector<T> m_overflow;
    };

    /** The source component with the samples that were added to a resource. */
    struct AddedSamples
    {
        Component kind = Component::NoComponent;
        std::size_t resource = 0U;
        /** One of the names in GraphicsAddedSamples.h. */
        std::string_view suffix;
        std::size_t component = 0U;
    };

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

    /** Adds the image without samples, even after an error. Sets @p problem if there is no such image. */
    [[nodiscard]] std::size_t appendImage(const std::string_view id, const GraphicsImageSource& source,
                                          graphics_frame_detail::StandardImagePlan& plan, const char*& problem,
                                          const std::string_view displayName, const std::string_view groupId)
    {
        problem = graphics_frame_detail::planStandardImage(source.format, source.width, source.height, source.stride, plan);
        const std::size_t stride = source.stride != 0 ? static_cast<std::size_t>(source.stride) : plan.rowBytes;
        if (problem == nullptr
            && static_cast<std::size_t>(source.height) > (std::numeric_limits<std::ptrdiff_t>::max)() / stride)
            problem = "the image is too large";
        GraphicsImage image;
        image.width = source.width;
        image.height = source.height;
        image.significantBits = source.significantBits;
        return append(id, std::move(image), displayName, groupId);
    }

    /** Index of the source component with the samples that are added to a resource. Creates it for the first ones. */
    [[nodiscard]] std::size_t addedSamplesOf(const Component kind, const std::size_t resource,
                                             const GraphicsResourceDescriptor& owner, const std::string_view suffix)
    {
        std::optional<std::size_t> found;
        m_addedSamples.forEach([&](const AddedSamples& added) {
            if (added.kind == kind && added.resource == resource && added.suffix == suffix) found = added.component;
        });
        if (found) return *found;
        const std::size_t component =
            graphics_frame_detail::appendAddedSamples(m_assembler.content(), owner.id, owner.groupId, suffix);
        m_addedSamples.add({kind, resource, suffix, component});
        return component;
    }

    /** Declares one part with `channels` side by side, and lets their references name them. */
    template <typename T>
    [[nodiscard]] Samples<T> addSamples(const Component kind, const std::size_t resource,
                                        const GraphicsResourceDescriptor& owner, const int width, const int height,
                                        const std::initializer_list<AddedChannel> channels, const T* const existing,
                                        const std::string_view suffix = graphics_frame_detail::kAddedSamples)
    {
        const char* const name = kindName(kind);
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        const bool isEmpty = width == 0 || height == 0;
        if (width < 0 || height < 0 || (isEmpty && kind != Component::PointCloud && kind != Component::Surface))
            failResource(name, owner.id, "width and height must be positive");
        for (const AddedChannel& channel : channels)
            if (*channel.reference) failResource(name, owner.id, "a field already has samples");
        if (isEmpty || m_error != GraphicsFrameError::NoError) return Samples<T>(*this, 0U, 0U, 0U);

        const std::size_t component = addedSamplesOf(kind, resource, owner, suffix);
        auto& target = m_assembler.content().sourceComponents[component];
        const std::size_t part = graphics_frame_detail::declareAddedPart<T>(target, width, height, channels);
        auto& bytes = target.payload.partBytes[part];
        const std::size_t rowSamples = static_cast<std::size_t>(width) * channels.size();
        const std::size_t samples = rowSamples * static_cast<std::size_t>(height);
        if (samples / static_cast<std::size_t>(height) != rowSamples
            || samples > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            failResource(name, owner.id, "it is too large", GraphicsFrameError::Capacity);
        else if (existing == nullptr
                 || !placeInput(existing, samples * sizeof(T), alignof(T), bytes, name, owner.id))
        {
            Pending pending;
            pending.part = part;
            pending.inputSamples = existing;
            pending.bytes = samples * sizeof(T);
            pending.alignment = alignof(T);
            declare(pending, component);
        }
        return Samples<T>(*this, component, part, rowSamples);
    }

    /** The new samples of a part, or null. Samples that already existed are not writable here. */
    template <typename T>
    [[nodiscard]] T* writablePart(const std::size_t component, const std::size_t part)
    {
        if (!commit()) return nullptr;
        return reinterpret_cast<T*>(
            writableSamples(m_assembler.content().sourceComponents[component].payload.partBytes[part]));
    }

    void beginWith(const GraphicsFrame& base)
    {
        if (!base.hasResources()) fail(GraphicsFrameError::InvalidInput, "The frame to begin with is empty.");
        else m_assembler.revise(base);
    }

    /** Index of a resource. After an error it is one that does not exist, which Resource::entry() creates. */
    template <typename Payload>
    [[nodiscard]] std::size_t find(const char* const kind, const std::string_view id)
    {
        const auto& candidates = resources<Payload>(m_assembler.content());
        for (std::size_t index = 0U; index < candidates.size(); ++index)
            if (id.empty() || candidates[index].descriptor.id == id) return index;
        failResource(kind, id, "the frame has no such resource");
        return candidates.size();
    }

    /**
     * Gives every image that uses one of the channels what only the originals say about it, before a copy with the same
     * grid takes their place: the colors that the name of the format means, and the coverage report that applies.
     * Neither depends on the values of the pixels.
     */
    void keepImageMeaning(const GraphicsChannelRef* const edited, const std::size_t count)
    {
        auto& content = m_assembler.content();
        for (auto& image : content.images)
        {
            const auto& channels = image.payload.channels;
            const bool changes = std::any_of(edited, edited + count, [&](const GraphicsChannelRef& reference) {
                return std::any_of(channels.begin(), channels.end(), [&](const GraphicsChannelRef& channel) {
                    return channel.channel == reference.channel && channel.componentId == reference.componentId;
                });
            });
            if (!changes) continue;
            for (const auto& component : content.sourceComponents)
            {
                if (component.descriptor.id != channels[0U].componentId) continue;
                if (const auto* const format = graphics_frame_detail::registeredSourceFormat(component.payload.layout))
                    image.payload.color = graphics_frame_detail::namedColor(format->name, image.payload.color);
            }
            if (image.descriptor.rasterCoverage) continue;
            if (const auto applies = graphics_frame_detail::rasterCoverage(image, content.sourceComponents))
                image.descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, applies->report->coverage};
        }
    }

    /** Lets every resource of one kind refer to the copy of a channel. Returns whether one did. */
    template <typename Payload>
    [[nodiscard]] bool redirect(const GraphicsChannelRef& from, const GraphicsChannelRef& to)
    {
        bool any = false;
        for (auto& resource : resources<Payload>(m_assembler.content()))
        {
            bool changed = false;
            graphics_frame_detail::forEachChannelRef(resource.payload, [&](GraphicsChannelRef& reference) {
                if (reference.channel != from.channel || reference.componentId != from.componentId) return;
                reference = to;
                changed = true;
            });
            if (!changed) continue;
            any = true;
            auto& origins = resource.descriptor.derivedFromSources;
            const bool known = std::any_of(origins.begin(), origins.end(), [&](const GraphicsSourceReference& origin) {
                return origin.sourceComponentId == from.componentId && !origin.partIndex;
            });
            if (!known) origins.push_back({from.componentId, std::nullopt});
        }
        return any;
    }

    template <typename T>
    [[nodiscard]] Samples<T> editChannels(const GraphicsChannelRef* const references, const std::size_t count)
    {
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        if (count == 0U || !references[0]) fail(GraphicsFrameError::InvalidInput, "There are no samples to edit.");
        if (m_error != GraphicsFrameError::NoError) return Samples<T>(*this, 0U, 0U, 0U);

        auto& content = m_assembler.content();
        graphics_frame_detail::EditedChannels edited;
        edited.count = count;
        edited.copy = &graphics_frame_detail::copyChannels<T>;
        std::array<GraphicsChannelRef, 4U> originals;
        std::array<GraphicsChannelRef, 4U> copies;
        std::array<GraphicsChannel, 4U> channels;
        std::optional<GraphicsMosaicPattern> mosaic;
        int width = 0;
        int height = 0;
        for (std::size_t i = 0U; i < count; ++i)
        {
            // The caller's references can be those that are redirected below.
            originals[i] = references[i];
            const char* problem = "the frame has no such samples";
            std::size_t component = 0U;
            while (component < content.sourceComponents.size()
                   && content.sourceComponents[component].descriptor.id != originals[i].componentId)
                ++component;
            if (component < content.sourceComponents.size())
            {
                const auto& source = content.sourceComponents[component].payload;
                const auto reader = graphics_frame_detail::readChannel(source, originals[i].channel);
                T none{};
                problem = reader.problem();
                if (problem == nullptr && i != 0U && (reader.width() != width || reader.height() != height))
                    problem = "the channels have different sizes";
                if (problem == nullptr && !reader.readRow(0, 0, &none, 0))
                    problem = "this type cannot hold every stored value";
                if (problem == nullptr && std::is_integral_v<T> && !reader.isComplete())
                    problem = "samples are missing, which only float and double can express";
                if (problem == nullptr)
                {
                    width = reader.width();
                    height = reader.height();
                    channels[i] = reader.channel();
                    edited.sources[i] = {component, originals[i].channel};
                    if (channels[i].role == GraphicsChannelRole::Mosaic) mosaic = graphicsChannelLayout(source.layout).mosaic;
                }
            }
            if (problem != nullptr)
            {
                failResource("source-component", originals[i].componentId, problem);
                return Samples<T>(*this, 0U, 0U, 0U);
            }
        }

        const std::string groupId = content.sourceComponents[edited.sources[0U].component].descriptor.groupId;
        const std::size_t target = graphics_frame_detail::appendAddedSamples(
            content, originals[0U].componentId, groupId, graphics_frame_detail::kEditedSamples);
        auto& component = content.sourceComponents[target];
        const std::size_t part = graphics_frame_detail::declareCopiedPart<T>(component, width, height, channels.data(),
                                                                             copies.data(), count);
        component.payload.layout.mosaic = std::move(mosaic);
        keepImageMeaning(originals.data(), count);
        for (std::size_t i = 0U; i < count; ++i)
        {
            const bool images = redirect<GraphicsImage>(originals[i], copies[i]);
            const bool ranges = redirect<RangeFrame>(originals[i], copies[i]);
            const bool pointClouds = redirect<PointCloudData>(originals[i], copies[i]);
            const bool surfaces = redirect<SurfaceMeshData>(originals[i], copies[i]);
            if (!images && !ranges && !pointClouds && !surfaces)
                failResource("source-component", originals[i].componentId, "no resource uses the samples to edit");
        }

        const std::size_t rowSamples = static_cast<std::size_t>(width) * count;
        Pending pending;
        pending.part = part;
        pending.bytes = rowSamples * static_cast<std::size_t>(height) * sizeof(T);
        pending.alignment = alignof(T);
        pending.edit = m_edits.size();
        m_edits.push_back(edited);
        declare(pending, target);
        return Samples<T>(*this, target, part, rowSamples);
    }

    [[nodiscard]] static constexpr const char* kindName(const Component kind) noexcept
    {
        return kind == Component::Range ? "range" : kind == Component::PointCloud ? "point-cloud" : "surface";
    }

    void checkCount(const Component kind, const std::string_view id, const std::size_t count)
    {
        if (count > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
            failResource(kindName(kind), id, "it is too large", GraphicsFrameError::Capacity);
    }

    void declare(Pending& pending, const std::size_t component)
    {
        pending.component = component;
        if (m_error != GraphicsFrameError::NoError) return;
        m_pending.add(pending);
    }

    void fail(const GraphicsFrameError error, std::string reason = {})
    {
        if (m_error != GraphicsFrameError::NoError) return;
        m_error = error;
        m_errorReason = std::move(reason);
        if (m_source != nullptr)
            Access::reportError(*m_source, error,
                                m_errorReason.empty() ? graphics_frame_detail::errorText(error) : m_errorReason);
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
        if (begin < end) m_fixedOccupied.add({begin, end});
    }

    /** Uses the already-owned backing, never a separate borrow of producer memory. */
    [[nodiscard]] bool placeInput(const void* const samples, const std::size_t bytes, const std::size_t alignment,
                                  GraphicsSpan<std::uint8_t>& span, const char* const kind, const std::string_view id)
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
        if (address % alignment != 0U)
        {
            if (m_fixedBuffer) m_fixedNeedsFallback = true;
            return false;
        }
        if (m_fixedBuffer) recordFixedOccupied(offset, offset + bytes);
        span = m_reservedMemory.subspan(offset, bytes);
        return true;
    }

    /**
     * Writable extras may be requested before publish. Keep any input planes waiting
     * for final placement, instead of copying them to scratch and then copying again.
     */
    void keepDeferredInputsPending()
    {
        auto all = std::move(m_pending);
        m_pending.clear();
        all.forEach([this](const Pending& pending) {
            if (pending.inputSamples) m_pending.add(pending);
        });
    }

    /** Allocates zero-initialized scratch memory for extra resources added to a fixed-buffer frame. */
    [[nodiscard]] bool commitFixedScratch()
    {
        std::size_t total = 0U;
        std::size_t alignment = 1U;
        bool hasDeferredInputs = false;
        m_pending.forEach([&](Pending& pending) {
            if (pending.inputSamples)
            {
                hasDeferredInputs = true;
                return;
            }
            if (!graphics_frame_detail::appendGraphicsAligned(total, pending.bytes, pending.alignment))
                return fail(GraphicsFrameError::Capacity);
            pending.offset = total - pending.bytes;
            alignment = (std::max)(alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::NoError || total == 0U) return m_error == GraphicsFrameError::NoError;

        if (!m_fixedScratch) m_fixedScratch.emplace(FrameContext::local());
        auto reserved = m_fixedScratch->reserve<std::uint8_t>(total, alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        // Bytes that the producer does not write never carry stale data.
        std::memset(memory, 0, total);
        const GraphicsSpan<std::uint8_t> block = m_fixedScratch->seal(std::move(reserved).value());
        m_pending.forEach([&](const Pending& pending) {
            if (!pending.inputSamples) place(pending, block, memory + pending.offset);
        });
        if (hasDeferredInputs) keepDeferredInputsPending();
        else m_pending.clear();
        return m_error == GraphicsFrameError::NoError;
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
        std::vector<std::size_t> offsets = {};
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

    /**
     * Completes a frame built on a fixed buffer. Samples that are already in the buffer stay in place, and additional
     * ones that fit into free bytes are packed without touching device bytes. Misaligned samples in the buffer, frames
     * without samples in place, and additional samples that do not fit go into ordinary frame memory with one copy.
     */
    [[nodiscard]] bool finalizeFixedBufferFrame()
    {
        if (!m_fixedNeedsFallback && !m_fixedScratch && m_pending.empty()) return true;

        const auto* const fixedAlloc = m_reservedMemory.allocation().get();
        const bool hasInPlace = !m_fixedOccupied.empty();
        if (!m_fixedNeedsFallback && hasInPlace && fixedAlloc)
        {
            const std::size_t cap = m_reservedMemory.size();
            std::vector<FixedRange> occupied;
            occupied.reserve(m_fixedOccupied.size());
            m_fixedOccupied.forEach([&](const FixedRange& range) { occupied.push_back(range); });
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
            pendingOffsets.reserve(m_pending.size());
            m_pending.forEach([&](const Pending& pending) {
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
                    m_pending.forEach([&](Pending& pending) {
                        const std::size_t offset = pendingOffsets[pendingIndex++];
                        pending.offset = offset;
                        if (!pending.inputSamples && pending.bytes != 0U)
                            std::memset(fixedBase + offset, 0, pending.bytes);
                        place(pending, m_reservedMemory, fixedBase + offset);
                    });
                    m_pending.clear();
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
        m_pending.forEach([&](Pending& pending) {
            if (!graphics_frame_detail::appendGraphicsAligned(planner.total, pending.bytes, pending.alignment))
            {
                fail(GraphicsFrameError::Capacity);
                return;
            }
            pending.offset = planner.total - pending.bytes;
            planner.alignment = (std::max)(planner.alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::NoError) return false;
        if (planner.total == 0U)
        {
            m_pending.clear();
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
        m_pending.forEach([&](const Pending& pending) {
            if (!pending.inputSamples && pending.bytes != 0U)
                std::memset(memory + pending.offset, 0, pending.bytes);
            place(pending, block, memory + pending.offset);
        });
        m_pending.clear();
        return true;
    }

    /** Obtains one block for every pending resource and @p reservedBytes; false after an error. */
    [[nodiscard]] bool commit(const std::size_t reservedBytes = 0U)
    {
        if (m_assembler.isPublished())
            fail(GraphicsFrameError::InvalidInput, "The builder has already published its frame.");
        if (m_error != GraphicsFrameError::NoError) return false;
        if (reservedBytes == 0U && m_pending.empty()) return true;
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
        m_pending.forEach([&](Pending& pending) {
            if (!graphics_frame_detail::appendGraphicsAligned(total, pending.bytes, pending.alignment))
                return fail(GraphicsFrameError::Capacity);
            pending.offset = total - pending.bytes;
            alignment = (std::max)(alignment, pending.alignment);
        });
        if (m_error != GraphicsFrameError::NoError || !openSource(total)) return false;

        auto reserved = m_assembler.reserve<std::uint8_t>(total, alignment);
        if (!reserved)
        {
            fail(reserved.error());
            return false;
        }
        std::uint8_t* const memory = reserved.value().data();
        const GraphicsSpan<std::uint8_t> block = m_assembler.seal(std::move(reserved).value());
        if (reservedBytes != 0U) m_reservedMemory = block.subspan(0U, reservedBytes);
        m_pending.forEach([&](const Pending& pending) { place(pending, block, memory + pending.offset); });
        m_pending.clear();
        return m_error == GraphicsFrameError::NoError;
    }

    /** A source gives the memory of a frame once, unless it allows more. */
    [[nodiscard]] bool openSource(const std::size_t bytes)
    {
        if (m_source == nullptr) return true;
        const bool more = std::exchange(m_sourceOpened, true);
        auto context = more ? Access::beginMoreMemory(*m_source, bytes) : Access::beginFrame(*m_source, bytes);
        if (!context)
        {
            if (more && context.error() == GraphicsFrameError::InvalidInput)
                fail(context.error(), "A resource was added after the memory of the frame was obtained. "
                                      "Add every resource before filling one.");
            else fail(context.error());
            return false;
        }
        m_sourceContext.emplace(std::move(context).value());
        return true;
    }

    /** Gives a part of a source component its place in @p block, which starts at @p memory. */
    void place(const Pending& pending, const GraphicsSpan<std::uint8_t>& block, std::uint8_t* const memory)
    {
        const auto* const input = static_cast<const std::uint8_t*>(pending.inputSamples);
        if (pending.edit != kNoEdit)
        {
            const auto& edited = m_edits[pending.edit];
            if (const char* const problem = edited.copy(m_assembler.content(), edited, memory); problem != nullptr)
                failResource("source-component",
                             m_assembler.content().sourceComponents[pending.component].descriptor.id, problem);
        }
        else if (input != nullptr && pending.rowStride == 0U) std::memcpy(memory, input, pending.bytes);
        else if (input != nullptr)
            for (std::size_t row = 0U; row * pending.rowBytes < pending.bytes; ++row)
                std::memcpy(memory + row * pending.rowBytes, input + row * pending.rowStride,
                            (std::min)(pending.rowBytes, pending.bytes - row * pending.rowBytes));
        m_assembler.content().sourceComponents[pending.component].payload.partBytes[pending.part] =
            Assembler::slice<std::uint8_t>(block, pending.offset, pending.bytes).value();
    }

    /** Set for a frame in the memory of a host, whose context replaces the empty one on first use. */
    GraphicsFrameContextSource* m_source = nullptr;
    std::optional<FrameContext> m_sourceContext;
    Assembler m_assembler;
    /** The latest memory of reserve(bytes). */
    GraphicsSpan<std::uint8_t> m_reservedMemory;
    InlineList<Pending, 8U> m_pending;
    InlineList<AddedSamples, 4U> m_addedSamples;
    std::vector<graphics_frame_detail::EditedChannels> m_edits;
    bool m_sourceOpened = false;
    bool m_fixedBuffer = false;
    bool m_fixedNeedsFallback = false;
    std::optional<Assembler> m_fixedScratch;
    InlineList<FixedRange, 4U> m_fixedOccupied;
    /** The first error, which publish() returns. */
    GraphicsFrameError m_error = GraphicsFrameError::NoError;
    /** Empty when the text of the error says enough, so a refusal of memory allocates nothing. */
    std::string m_errorReason;
};

/**
 * Opens a channel of received samples that are in no published frame, for a producer that calculates from them.
 * `layout` and `parts` are those of addSourceComponent(). Nothing is copied: the bytes must stay readable and unchanged
 * while the reader is used.
 */
[[nodiscard]] inline GraphicsChannelReader readGraphicsSamples(const GraphicsSampleComponentLayout& layout,
                                                               const std::vector<GraphicsSamplePartSource>& parts,
                                                               const std::size_t channel)
{
    using namespace graphics_frame_detail;
    GraphicsFrameContext context = GraphicsFrameContext::local();
    GraphicsFrameAssembler assembler(context);
    GraphicsSampleComponent component;
    component.layout = layout;
    component.partBytes.reserve(parts.size());
    bool received = false;
    for (const auto& part : parts)
    {
        received = received || part.bytes != 0U;
        if (part.bytes == 0U)
        {
            component.partBytes.emplace_back();
            continue;
        }
        // The caller owns the bytes. A span needs an owner nevertheless.
        const std::shared_ptr<const void> bytes(part.data, [](const void*) {});
        auto span = assembler.borrow(bytes, static_cast<const std::uint8_t*>(part.data), part.bytes,
                                     GraphicsBorrow::Immutable);
        if (!span) return {};
        component.partBytes.push_back(std::move(span).value());
    }
    if (!received) return {};
    return GraphicsChannelReader(component, graphicsChannelLayout(layout), channel);
}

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
    builder.addRange("range", width, height).addZ(z);
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromPointCloud(const float* const xyz, const std::size_t pointCount)
{
    if (xyz == nullptr && pointCount != 0U) return {GraphicsFrameError::InvalidInput, "There are no XYZ samples."};
    GraphicsFrameBuilder builder;
    const auto cloud = builder.addPointCloud("point-cloud", pointCount);
    cloud.addXyz(xyz);
    return builder.publish();
}

inline GraphicsResult<GraphicsFrame> GraphicsFrame::fromSurface(
    const float* const xyz, const std::size_t pointCount, const std::uint32_t* const triangles,
    const std::size_t triangleCount)
{
    if ((xyz == nullptr && pointCount != 0U) || (triangles == nullptr && triangleCount != 0U))
        return {GraphicsFrameError::InvalidInput, "There are no XYZ samples or no triangles."};
    GraphicsFrameBuilder builder;
    const auto surface = builder.addSurface("surface", pointCount, triangleCount);
    surface.addXyz(xyz);
    surface.addTriangles(triangles);
    return builder.publish();
}
