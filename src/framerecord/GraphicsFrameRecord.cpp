#include "framerecord/GraphicsFrameRecord.h"

#include "framerecord/TaggedRecord.h"

#include <limits>
#include <string>
#include <type_traits>
#include <utility>

namespace
{
using TaggedRecord::FieldId;
using TaggedRecord::Problem;

inline constexpr std::size_t kMaximumResources = 4096U;
inline constexpr std::size_t kMaximumScalarFields = 65535U;

[[nodiscard]] GraphicsFrameError errorOf(const Problem problem) noexcept
{
    if (problem == Problem::None) return GraphicsFrameError::None;
    return problem == Problem::TooLong ? GraphicsFrameError::Capacity : GraphicsFrameError::InvalidInput;
}

[[nodiscard]] const char* textOf(const Problem problem) noexcept
{
    switch (problem)
    {
    case Problem::None: break;
    case Problem::Damaged: return "The description of the frame is damaged.";
    case Problem::TooLong: return "The frame has a text above 64 KiB or too many attributes, resources or fields.";
    case Problem::NotUtf8: return "The frame has a text that is not UTF-8.";
    }
    return "";
}

/** The place of a sample array as a record of its own. */
template <typename Io>
void describePlace(Io& io, GraphicsStoragePlace& place, std::uint64_t& count)
{
    io.value(1U, place.storage);
    io.value(2U, place.offset);
    io.value(3U, count);
}

class FrameWriter final : public TaggedRecord::RecordWriter
{
public:
    FrameWriter(std::vector<std::uint8_t>& output, const GraphicsSampleLocator& locator) noexcept
        : RecordWriter(output)
        , m_locator(locator)
    {
    }

    template <typename T>
    void samples(const FieldId id, const GraphicsSpan<T>& span)
    {
        if (span.empty() || problem() != Problem::None) return;
        const auto found = m_locator.locate(span.data(), span.sizeBytes(), alignof(T));
        if (!found)
        {
            m_error = found.error();
            return fail(Problem::Damaged);
        }
        GraphicsStoragePlace place = found.value();
        std::uint64_t count = span.size();
        record(id, [&] { describePlace(*this, place, count); });
    }

    /** What the locator answered when it refused samples. */
    [[nodiscard]] GraphicsFrameError sampleError() const noexcept { return m_error; }

private:
    const GraphicsSampleLocator& m_locator;
    GraphicsFrameError m_error = GraphicsFrameError::None;
};

class FrameReader final : public TaggedRecord::RecordReader
{
public:
    FrameReader(const void* const data, const std::size_t size, const GraphicsSampleProvider& provider) noexcept
        : RecordReader(data, size)
        , m_provider(provider)
    {
    }

    template <typename T>
    void samples(const FieldId id, GraphicsSpan<T>& span)
    {
        GraphicsStoragePlace place;
        std::uint64_t count = 0;
        record(id, [&] { describePlace(*this, place, count); });
        if (problem() != Problem::None) return;
        span = {};
        if (count == 0U) return;
        constexpr std::uint64_t limit = (std::numeric_limits<std::size_t>::max)() / sizeof(T);
        if (count > limit || place.offset > (std::numeric_limits<std::uint64_t>::max)() - count * sizeof(T))
            return fail(Problem::Damaged);
        const std::uint64_t bytes = count * sizeof(T);
        auto found = m_provider.samples(place, bytes, alignof(T));
        if (!found) return refuse(found.error());
        if (found.value().size() < bytes) return refuse(GraphicsFrameError::InvalidInput);
        // slice() also checks the alignment, so a provider that does not is no danger.
        auto typed = GraphicsFrameAssembler::slice<T>(found.value(), 0U, static_cast<std::size_t>(count));
        if (!typed) return refuse(typed.error());
        span = std::move(typed).value();
    }

    /** What the provider answered when it refused samples. */
    [[nodiscard]] GraphicsFrameError sampleError() const noexcept { return m_error; }

private:
    void refuse(const GraphicsFrameError error) noexcept
    {
        m_error = error;
        fail(Problem::Damaged);
    }

    const GraphicsSampleProvider& m_provider;
    GraphicsFrameError m_error = GraphicsFrameError::None;
};

// The fields ------------------------------------------------------------------------------------------------------
//
// These functions are the format. Each serves both directions: the frame is const for the writer. An id and its type
// never change after 1.0.0. New fields get new ids, and the ids of a function stay in ascending order.

template <typename Io, typename Attributes>
void describeAttributes(Io& io, const FieldId id, Attributes& attributes)
{
    io.list(id, attributes, GraphicsAttributeList::kMaximumCount, [&io](auto& attribute) {
        // All members are stored whatever the type is, so a reader keeps a type that it does not know.
        io.text(1U, attribute.name);
        io.text(2U, attribute.unit);
        io.value(3U, attribute.type);
        io.value(4U, attribute.integer);
        io.value(5U, attribute.real);
        io.text(6U, attribute.text);
    });
}

template <typename Io, typename Capture>
void describeCapture(Io& io, Capture& capture)
{
    io.value(1U, capture.time.ticks);
    io.value(2U, capture.time.ticksPerSecond);
    io.value(3U, capture.time.clock);
    io.value(4U, capture.content);
    io.value(5U, capture.region.x);
    io.value(6U, capture.region.y);
    io.optional(7U, capture.pose, [&io](auto& pose) {
        io.values(1U, pose.rotation);
        io.values(2U, pose.translation);
    });
    io.text(8U, capture.poseReferenceId);
    io.text(9U, capture.camera.vendor);
    io.text(10U, capture.camera.model);
    io.text(11U, capture.camera.serialNumber);
    io.optional(12U, capture.camera.calibration, [&io](auto& calibration) {
        io.values(1U, calibration.focalLength);
        io.values(2U, calibration.principalPoint);
        io.value(3U, calibration.distortionModel);
        io.values(4U, calibration.distortion);
        io.value(5U, calibration.stereoBaseline);
    });
    describeAttributes(io, 13U, capture.attributes);
}

/** The fields 1 to 15 of every resource; the payload follows from 16. */
template <typename Io, typename Resource>
void describeResource(Io& io, Resource& resource)
{
    auto& descriptor = resource.descriptor;
    io.text(1U, descriptor.id);
    io.text(2U, descriptor.displayName);
    io.text(3U, descriptor.groupId);
    io.text(4U, descriptor.registeredResourceId);
    io.value(5U, descriptor.registration);
    io.text(6U, descriptor.sourceGridResourceId);
    io.record(7U, [&] { describeCapture(io, descriptor.capture); });
    io.optional(8U, resource.initialView, [&io](auto& view) {
        io.values(1U, view.lookDirection);
        io.values(2U, view.viewUp);
        io.value(3U, view.distanceScale);
        io.value(4U, view.parallelProjection);
    });
}

template <typename Io, typename Image>
void describeImage(Io& io, Image& image)
{
    io.value(16U, image.width);
    io.value(17U, image.height);
    io.value(18U, image.stride);
    io.value(19U, image.pixelFormat);
    io.value(20U, image.bitAlignment);
    io.value(21U, image.bitsPerPixel);
    io.value(22U, image.declaredMonoSourceBits);
    io.value(23U, image.sourceFormat);
    io.value(24U, image.frameSequence);
    io.samples(25U, image.pixels);
}

template <typename Io, typename Field>
void describeField(Io& io, const FieldId id, Field& field)
{
    io.record(id, [&] {
        io.text(1U, field.id);
        io.text(2U, field.displayName);
        io.text(3U, field.unitSymbol);
        io.value(4U, field.domain);
        io.value(5U, field.sampleKind);
        io.value(6U, field.bitsPerSample);
    });
}

template <typename Io, typename Range>
void describeRange(Io& io, Range& range)
{
    io.value(16U, range.width);
    io.value(17U, range.height);
    io.value(18U, range.lengthUnit);
    io.value(19U, range.xyCoordinateMode);
    io.value(20U, range.xScale);
    io.value(21U, range.yScale);
    io.value(22U, range.zScale);
    io.value(23U, range.xOffset);
    io.value(24U, range.yOffset);
    io.value(25U, range.zOffset);
    io.value(26U, range.rangeBits);
    io.value(27U, range.intensityBits);
    io.value(28U, range.confidenceBits);
    describeField(io, 29U, range.rangeField);
    describeField(io, 30U, range.intensityField);
    describeField(io, 31U, range.confidenceField);
    io.text(32U, range.sensorType);
    io.text(33U, range.frameId);
    io.samples(34U, range.zValues);
    io.samples(35U, range.xValues);
    io.samples(36U, range.yValues);
    io.samples(37U, range.validMask);
    io.samples(38U, range.intensityValidMask);
    io.samples(39U, range.confidenceValidMask);
    io.samples(40U, range.intensity);
    io.samples(41U, range.confidence);
    io.samples(42U, range.rangeRaw);
    io.samples(43U, range.intensityRaw);
    io.samples(44U, range.confidenceRaw);
    io.samples(45U, range.rgb);
}

/** The fields that point clouds and surfaces share. */
template <typename Io, typename Geometry>
void describePoints(Io& io, Geometry& geometry)
{
    io.value(16U, geometry.coordinateUnit);
    io.samples(17U, geometry.xyz);
    io.samples(18U, geometry.rgb);
    io.list(19U, geometry.scalarFields, kMaximumScalarFields, [&io](auto& field) {
        io.text(1U, field.name);
        describeField(io, 2U, field.descriptor);
        io.samples(3U, field.values);
    });
}

template <typename Io, typename Surface>
void describeSurface(Io& io, Surface& surface)
{
    describePoints(io, surface);
    io.samples(20U, surface.triangles);
    io.samples(21U, surface.scalars);
}

template <typename Io, typename Resources, typename Describe>
void describeResources(Io& io, const FieldId id, Resources&& resources, Describe&& describePayload)
{
    io.list(id, resources, kMaximumResources, [&](auto& resource) {
        describeResource(io, resource);
        describePayload(resource.payload);
    });
}

template <typename Io, typename Metadata, typename Origin, typename Images, typename Ranges, typename Clouds,
          typename Surfaces>
void describeFrame(Io& io, Metadata& metadata, Origin& origin, Images&& images, Ranges&& ranges, Clouds&& clouds,
                   Surfaces&& surfaces)
{
    io.text(1U, metadata.sourceName);
    io.text(2U, metadata.cohortId);
    io.text(3U, metadata.frameId);
    // A record of its own keeps the number 0 apart from no number.
    io.optional(4U, metadata.frameIndex, [&io](auto& number) { io.value(1U, number); });
    describeAttributes(io, 5U, metadata.attributes);
    io.value(6U, origin.loaded);
    io.value(7U, origin.component);
    describeResources(io, 16U, images, [&io](auto& image) { describeImage(io, image); });
    describeResources(io, 17U, ranges, [&io](auto& range) { describeRange(io, range); });
    describeResources(io, 18U, clouds, [&io](auto& cloud) { describePoints(io, cloud); });
    describeResources(io, 19U, surfaces, [&io](auto& surface) { describeSurface(io, surface); });
}

/** Fills @p content; the reason is empty when the text of the error says enough. */
[[nodiscard]] std::pair<GraphicsFrameError, const char*> readContent(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider,
    GraphicsFrameContent& content)
{
    FrameReader reader(data, size, provider);
    describeFrame(reader, content.metadata, content.fileOrigin, content.images, content.ranges, content.pointClouds,
                  content.surfaces);
    if (const Problem problem = reader.finish(); problem != Problem::None)
    {
        if (reader.sampleError() != GraphicsFrameError::None) return {reader.sampleError(), ""};
        return {errorOf(problem), textOf(problem)};
    }
    constexpr auto known = static_cast<unsigned>(GraphicsFrameComponent::All);
    if ((static_cast<unsigned>(content.fileOrigin.component) & ~known) != 0U)
        return {GraphicsFrameError::InvalidInput, textOf(Problem::Damaged)};
    return {GraphicsFrameError::None, ""};
}
} // namespace

GraphicsResult<std::size_t> writeGraphicsFrameRecord(
    const GraphicsFrame& frame, const GraphicsSampleLocator& locator, std::vector<std::uint8_t>& output)
{
    // publish() has checked the content of every frame that has resources, so it is not checked again here.
    if (!frame.hasImage() && !frame.hasRangeFrame() && !frame.hasPointCloud() && !frame.hasSurfaceMesh())
        return GraphicsFrameError::InvalidInput;
    FrameWriter writer(output, locator);
    const GraphicsFrameFileOrigin origin = GraphicsFrameAccess::fileOrigin(frame);
    describeFrame(writer, frame.metadata(), origin, frame.images(), frame.ranges(), frame.pointClouds(),
                  frame.surfaces());
    if (writer.sampleError() != GraphicsFrameError::None) return writer.sampleError();
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    return writer.size();
}

GraphicsResult<GraphicsFrame> readGraphicsFrameRecord(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context)
{
    GraphicsFrameAssembler assembler(context);
    const auto [error, reason] = readContent(data, size, provider, assembler.content());
    if (error != GraphicsFrameError::None) return {error, reason};
    return assembler.publish();
}

GraphicsFrameError checkGraphicsFrameRecord(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context)
{
    GraphicsFrameAssembler assembler(context);
    const GraphicsFrameError error = readContent(data, size, provider, assembler.content()).first;
    if (error != GraphicsFrameError::None) return error;
    return assembler.content().hasValidStructure() ? GraphicsFrameError::None : GraphicsFrameError::InvalidInput;
}
