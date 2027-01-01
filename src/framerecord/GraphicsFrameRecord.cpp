#include "framerecord/GraphicsFrameRecord.h"

#include "framerecord/TaggedRecord.h"

#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

namespace
{
using TaggedRecord::FieldId;
using TaggedRecord::Problem;

using graphics_frame_detail::kMaximumResources;
using graphics_frame_detail::kMaximumScalarFields;

[[nodiscard]] GraphicsFrameError errorOf(const Problem problem) noexcept
{
    if (problem == Problem::None) return GraphicsFrameError::NoError;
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
    void samples(const FieldId id, const GraphicsSpan<T>& span, const std::size_t alignment = alignof(T))
    {
        if (span.empty() || problem() != Problem::None) return;
        const auto found = m_locator.locate(span.data(), span.sizeBytes(), alignment);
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
    GraphicsFrameError m_error = GraphicsFrameError::NoError;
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
    void samples(const FieldId id, GraphicsSpan<T>& span, const std::size_t alignment = alignof(T))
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
        auto found = m_provider.samples(place, bytes, alignment);
        if (!found) return refuse(found.error());
        if (found.value().size() < bytes
            || (alignment > 1U && reinterpret_cast<std::uintptr_t>(found.value().data()) % alignment != 0U))
            return refuse(GraphicsFrameError::InvalidInput);
        // A source byte span may carry a typed alignment stronger than
        // alignof(T). Check that requirement before taking the typed slice.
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
    GraphicsFrameError m_error = GraphicsFrameError::NoError;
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
    io.optional(5U, capture.region, [&io](auto& region) {
        io.value(1U, region.x);
        io.value(2U, region.y);
    });
    io.optional(6U, capture.pose, [&io](auto& pose) {
        io.values(1U, pose.rotation);
        io.values(2U, pose.translation);
    });
    io.text(7U, capture.poseReferenceId);
    io.text(8U, capture.camera.vendor);
    io.text(9U, capture.camera.model);
    io.text(10U, capture.camera.serialNumber);
    io.optional(11U, capture.camera.calibration, [&io](auto& calibration) {
        io.values(1U, calibration.focalLength);
        io.values(2U, calibration.principalPoint);
        io.value(3U, calibration.distortionModel);
        io.values(4U, calibration.distortion);
        io.optional(5U, calibration.stereoBaseline, [&io](auto& baseline) { io.value(1U, baseline); });
    });
    describeAttributes(io, 12U, capture.attributes);
}

template <typename Io, typename References>
void describeDerivedSources(Io& io, const FieldId id, References& sources)
{
    io.list(id, sources, kMaximumResources, [&io](auto& source) {
        io.text(1U, source.sourceComponentId);
        io.optional(2U, source.partIndex, [&io](auto& part) { io.value(1U, part); });
    });
}

// One canonical bounded optional coverage metadata encoding for the
// frame resource and file coverage record. The region budget follows the
// existing documented resource metadata budget.
template <typename Io, typename Report>
[[nodiscard]] bool describeRasterCoverageReport(Io& io, Report& report)
{
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    constexpr auto budget = GraphicsRasterCoverageReport::kMaximumRegions;
    std::uint32_t schema = 1U;
    bool complete = std::holds_alternative<GraphicsCompleteRasterCoverage>(report.coverage);
    io.value(1U, schema);
    io.optional(2U, report.sourcePartIndex, [&io](auto& index) { io.value(1U, index); });
    io.value(3U, complete);
    const auto describeRegion = [&io](auto& region) {
        io.value(1U, region.column);
        io.value(2U, region.row);
        io.value(3U, region.width);
        io.value(4U, region.height);
        io.value(5U, region.state);
    };
    if constexpr (std::is_const_v<Report>)
    {
        const Regions empty;
        const auto* regions = std::get_if<Regions>(&report.coverage);
        io.list(4U, regions ? *regions : empty, budget, describeRegion);
    }
    else
    {
        Regions regions;
        io.list(4U, regions, budget, describeRegion);
        if (complete && !regions.empty()) return false;
        if (complete) report.coverage = GraphicsCompleteRasterCoverage{};
        else report.coverage = std::move(regions);
    }
    return schema == 1U && graphicsRasterCoverageIsValid(report.coverage);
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
    describeDerivedSources(io, 9U, descriptor.derivedFromSources);
    io.optional(10U, descriptor.rasterCoverage, [&io](auto& coverage) {
        if (!describeRasterCoverageReport(io, coverage)) io.invalidLayout();
    });
}

// Source layout: one descriptor encoding for frame records, files and other consumers.
template <typename Io, typename Number>
void describeOptionalNumber(Io& io, const FieldId id, Number& number)
{
    io.optional(id, number, [&io](auto& value) { io.value(1U, value); });
}

template <typename Io, typename Identity>
void describeFormatIdentity(Io& io, Identity& format)
{
    io.text(1U, format.authority);
    io.value(2U, format.code);
    describeOptionalNumber(io, 3U, format.namespaceCode);
    io.text(4U, format.vendorAuthority);
}

template <typename Io, typename Extent>
void describeExtent(Io& io, Extent& extent)
{
    io.value(1U, extent.width);
    describeOptionalNumber(io, 2U, extent.height);
}

template <typename Io, typename Address>
void describeComponentAddress(Io& io, Address& source)
{
    describeOptionalNumber(io, 1U, source.containerId);
    describeOptionalNumber(io, 2U, source.groupId);
    describeOptionalNumber(io, 3U, source.sourceId);
    describeOptionalNumber(io, 4U, source.regionId);
    describeOptionalNumber(io, 5U, source.componentId);
    describeOptionalNumber(io, 6U, source.componentType);
    describeOptionalNumber(io, 7U, source.purposeId);
}

template <typename Io, typename Address>
void describePartAddress(Io& io, Address& source)
{
    describeOptionalNumber(io, 1U, source.partId);
    describeOptionalNumber(io, 2U, source.partType);
    describeOptionalNumber(io, 3U, source.dataOffset);
    describeOptionalNumber(io, 4U, source.flowId);
    describeOptionalNumber(io, 5U, source.flowOffset);
    describeOptionalNumber(io, 6U, source.reportedWidth);
    describeOptionalNumber(io, 7U, source.reportedHeight);
    describeOptionalNumber(io, 8U, source.reportedDeliveredHeight);
    describeOptionalNumber(io, 9U, source.reportedXOffset);
    describeOptionalNumber(io, 10U, source.reportedYOffset);
    describeOptionalNumber(io, 11U, source.reportedXPadding);
    describeOptionalNumber(io, 12U, source.reportedYPadding);
}

template <typename Io, typename Part>
void describePartLayout(Io& io, Part& part)
{
    io.optional(1U, part.format, [&io](auto& format) { describeFormatIdentity(io, format); });
    io.text(2U, part.reportedFormatName);
    io.value(3U, part.kind);
    io.optional(4U, part.extent, [&io](auto& extent) { describeExtent(io, extent); });
    io.optional(5U, part.raster, [&io](auto& raster) {
        io.value(1U, raster.boundary);
        describeOptionalNumber(io, 2U, raster.rowStrideBits);
    });
    io.value(6U, part.firstBitOffset);
    io.value(7U, part.byteOrder);
    io.value(8U, part.bitOrder);
    io.optional(9U, part.encoding, [&io](auto& format) { describeFormatIdentity(io, format); });
    io.record(10U, [&] { describePartAddress(io, part.source); });
    io.optional(11U, part.standardLayoutFormat, [&io](auto& format) { describeFormatIdentity(io, format); });
}

template <typename Io, typename Position>
void describeSamplePosition(Io& io, Position& position)
{
    io.value(1U, position.part);
    io.value(2U, position.firstBit);
    io.value(3U, position.groupStepBits);
    io.value(4U, position.groupColumns);
    io.value(5U, position.rowStepBits);
    io.value(6U, position.wordBits);
    io.value(7U, position.byteOrder);
    io.value(8U, position.bitOrder);
    io.list(9U, position.bitRanges, graphics_frame_detail::kMaximumBitRanges, [&io](auto& range) {
        io.value(1U, range.firstBit);
        io.value(2U, range.bits);
    });
    io.value(10U, position.continuousRows);
}

template <typename Io, typename Channel>
void describeChannel(Io& io, Channel& channel)
{
    io.value(1U, channel.role);
    io.value(2U, channel.type);
    io.value(3U, channel.bits);
    io.value(4U, channel.columnsPerSample);
    io.value(5U, channel.rowsPerSample);
    io.optional(6U, channel.position, [&io](auto& position) { describeSamplePosition(io, position); });
}

template <typename Io, typename Mosaic>
void describeMosaic(Io& io, Mosaic& mosaic)
{
    io.value(1U, mosaic.columns);
    io.value(2U, mosaic.rows);
    io.list(3U, mosaic.colors, graphics_frame_detail::kMaximumMosaicColors,
            [&io](auto& color) { io.value(1U, color); });
}

template <typename Io, typename Layout>
[[nodiscard]] bool describeSourceLayout(Io& io, Layout& layout)
{
    // The same pointer-free record is also consumed independently of a frame.
    std::uint32_t version = 1U;
    io.value(1U, version);
    io.optional(2U, layout.format, [&io](auto& format) { describeFormatIdentity(io, format); });
    io.text(3U, layout.reportedFormatName);
    io.optional(4U, layout.extent, [&io](auto& extent) { describeExtent(io, extent); });
    io.record(5U, [&] { describeComponentAddress(io, layout.source); });
    io.list(6U, layout.parts, GraphicsSampleComponent::kMaximumParts,
            [&io](auto& part) { describePartLayout(io, part); });
    io.optional(7U, layout.standardLayoutFormat, [&io](auto& format) { describeFormatIdentity(io, format); });
    io.list(8U, layout.channels, graphics_frame_detail::kMaximumChannels,
            [&io](auto& channel) { describeChannel(io, channel); });
    io.optional(9U, layout.mosaic, [&io](auto& mosaic) { describeMosaic(io, mosaic); });
    return version == 1U && !graphics_frame_detail::sourceLayoutProblem(layout);
}

template <typename Io, typename Source>
void describeSourceComponent(Io& io, Source& source)
{
    io.record(16U, [&] { if (!describeSourceLayout(io, source.layout)) io.invalidLayout(); });
    // A producer may place a part anywhere.
    io.list(17U, source.partBytes, GraphicsSampleComponent::kMaximumParts, [&](auto& part) {
        io.samples(1U, part, alignof(std::uint8_t));
    });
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

template <typename Io, typename Reference>
void describeChannelRef(Io& io, const FieldId id, Reference& reference)
{
    io.record(id, [&] {
        io.text(1U, reference.componentId);
        io.value(2U, reference.channel);
    });
}

/** At most one of the fields is there; without any, the number is zero. */
template <typename Io, typename Number>
void describeExactNumber(Io& io, Number& number)
{
    auto positive = number.template as<std::uint64_t>().value_or(0U);
    auto negative = positive == 0U ? number.template as<std::int64_t>().value_or(0) : 0;
    auto other = positive == 0U && negative == 0 ? number.toDouble() : 0.0;
    io.value(1U, positive);
    io.value(2U, negative);
    io.value(3U, other);
    if constexpr (!std::is_const_v<Number>)
    {
        if ((positive != 0U) + (negative != 0) + (other != 0.0) > 1) return io.invalidLayout();
        number = positive != 0U ? Number(positive) : negative != 0 ? Number(negative) : Number(other);
    }
}

template <typename Io, typename Field>
void describeCalibratedField(Io& io, const FieldId id, Field& field)
{
    io.record(id, [&] {
        describeChannelRef(io, 1U, field.samples);
        io.value(2U, field.scale);
        io.value(3U, field.offset);
        io.optional(4U, field.invalidValue, [&io](auto& invalid) { describeExactNumber(io, invalid); });
        describeChannelRef(io, 5U, field.validity);
    });
}

template <typename Io, typename Image>
void describeImage(Io& io, Image& image)
{
    io.value(16U, image.width);
    io.value(17U, image.height);
    for (std::size_t i = 0U; i < image.channels.size(); ++i)
        describeChannelRef(io, static_cast<FieldId>(18U + i), image.channels[i]);
    io.record(22U, [&] {
        io.value(1U, image.color.matrix);
        io.value(2U, image.color.range);
        io.value(3U, image.color.chromaPosition);
    });
    io.value(23U, image.significantBits);
    io.optional(24U, image.physicalGrid, [&io](auto& grid) {
        io.values(1U, grid.origin);
        io.values(2U, grid.columnStep);
        io.values(3U, grid.rowStep);
        // The new field requires explicit presence even for millimeters (the legacy enum ordinal is zero).
        std::optional<std::uint8_t> unit;
        if constexpr (std::is_const_v<std::remove_reference_t<decltype(grid)>>)
        {
            switch (grid.lengthUnit)
            {
            case GraphicsLengthUnit::Millimeter: unit = 1U; break;
            case GraphicsLengthUnit::Micrometer: unit = 2U; break;
            case GraphicsLengthUnit::Nanometer: unit = 3U; break;
            default: io.invalidLayout(); break;
            }
        }
        io.optional(4U, unit, [&io](auto& code) { io.value(1U, code); });
        if constexpr (!std::is_const_v<std::remove_reference_t<decltype(grid)>>)
        {
            switch (unit.value_or(0U))
            {
            case 1U: grid.lengthUnit = GraphicsLengthUnit::Millimeter; break;
            case 2U: grid.lengthUnit = GraphicsLengthUnit::Micrometer; break;
            case 3U: grid.lengthUnit = GraphicsLengthUnit::Nanometer; break;
            default: io.invalidLayout(); break;
            }
        }
    });
    if (image.physicalGrid) io.text(25U, image.physicalGridReferenceId);
    else if constexpr (!std::is_const_v<Image>)
    {
        // The orphan field is not a text of this image, even if its bytes would not be valid UTF-8.
        // Like any unknown optional field it is skipped by the record reader.
        image.physicalGridReferenceId.clear();
    }
    io.value(26U, image.channelsUnknown);
}

template <typename Io, typename Color>
void describeColorRefs(Io& io, const FieldId first, Color& color)
{
    describeChannelRef(io, first, color.red);
    describeChannelRef(io, static_cast<FieldId>(first + 1U), color.green);
    describeChannelRef(io, static_cast<FieldId>(first + 2U), color.blue);
}

template <typename Io, typename Fields>
void describeScalarFields(Io& io, const FieldId id, Fields& fields)
{
    io.list(id, fields, kMaximumScalarFields, [&io](auto& field) {
        io.text(1U, field.name);
        describeCalibratedField(io, 2U, field.values);
        describeField(io, 3U, field.descriptor);
    });
}

template <typename Io, typename Range>
void describeRange(Io& io, Range& range)
{
    io.value(16U, range.width);
    io.value(17U, range.height);
    io.value(18U, range.lengthUnit);
    describeCalibratedField(io, 19U, range.z);
    io.value(20U, range.xyCoordinateMode);
    io.value(21U, range.xScale);
    io.value(22U, range.yScale);
    io.value(23U, range.xOffset);
    io.value(24U, range.yOffset);
    io.value(25U, range.xRowStep);
    io.value(26U, range.yColumnStep);
    describeCalibratedField(io, 27U, range.x);
    describeCalibratedField(io, 28U, range.y);
    describeCalibratedField(io, 29U, range.intensity);
    describeCalibratedField(io, 30U, range.confidence);
    describeColorRefs(io, 31U, range.color);
    describeField(io, 34U, range.rangeField);
    describeField(io, 35U, range.intensityField);
    describeField(io, 36U, range.confidenceField);
    io.text(37U, range.sensorType);
    io.text(38U, range.frameId);
    describeScalarFields(io, 39U, range.scalarFields);
}

/** The fields that point clouds and surfaces share. */
template <typename Io, typename Points>
void describePoints(Io& io, Points& points)
{
    io.value(16U, points.pointCount);
    io.value(17U, points.lengthUnit);
    describeCalibratedField(io, 18U, points.x);
    describeCalibratedField(io, 19U, points.y);
    describeCalibratedField(io, 20U, points.z);
    describeColorRefs(io, 21U, points.color);
    describeScalarFields(io, 24U, points.scalarFields);
}

template <typename Io, typename Surface>
void describeSurface(Io& io, Surface& surface)
{
    describePoints(io, surface);
    io.value(25U, surface.triangleCount);
    describeChannelRef(io, 26U, surface.triangles);
}

template <typename Io, typename Payload>
void describePayload(Io& io, Payload& payload)
{
    using Plain = std::remove_const_t<Payload>;
    if constexpr (std::is_same_v<Plain, GraphicsImage>) describeImage(io, payload);
    else if constexpr (std::is_same_v<Plain, RangeFrame>) describeRange(io, payload);
    else if constexpr (std::is_same_v<Plain, SurfaceMeshData>) describeSurface(io, payload);
    else describePoints(io, payload);
}

template <typename Io, typename Resources, typename Describe>
void describeResources(Io& io, const FieldId id, Resources&& resources, Describe&& describePayload)
{
    io.list(id, resources, kMaximumResources, [&](auto& resource) {
        describeResource(io, resource);
        describePayload(resource);
    });
}

template <typename Io, typename Metadata, typename Origin, typename Images, typename Ranges, typename Clouds,
          typename Surfaces, typename Sources>
void describeFrame(Io& io, Metadata& metadata, Origin& origin, Images&& images, Ranges&& ranges, Clouds&& clouds,
                   Surfaces&& surfaces, Sources&& sources)
{
    io.text(1U, metadata.sourceName);
    io.text(2U, metadata.cohortId);
    io.text(3U, metadata.frameId);
    // A record of its own keeps the number 0 apart from no number.
    io.optional(4U, metadata.frameIndex, [&io](auto& number) { io.value(1U, number); });
    describeAttributes(io, 5U, metadata.attributes);
    io.value(6U, origin.loaded);
    io.value(7U, origin.component);
    describeResources(io, 16U, images, [&io](auto& image) { describePayload(io, image.payload); });
    describeResources(io, 17U, ranges, [&io](auto& range) { describePayload(io, range.payload); });
    describeResources(io, 18U, clouds, [&io](auto& cloud) { describePayload(io, cloud.payload); });
    describeResources(io, 19U, surfaces, [&io](auto& surface) { describePayload(io, surface.payload); });
    describeResources(io, 20U, sources, [&io](auto& source) { describeSourceComponent(io, source.payload); });
}

/** Fills @p content; the reason is empty when the text of the error says enough. */
[[nodiscard]] std::pair<GraphicsFrameError, const char*> readContent(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider,
    GraphicsFrameContent& content)
{
    FrameReader reader(data, size, provider);
    describeFrame(reader, content.metadata, content.fileOrigin, content.images, content.ranges, content.pointClouds,
                  content.surfaces, content.sourceComponents);
    if (const Problem problem = reader.finish(); problem != Problem::None)
    {
        if (reader.sampleError() != GraphicsFrameError::NoError) return {reader.sampleError(), ""};
        return {errorOf(problem), textOf(problem)};
    }
    constexpr auto known = static_cast<unsigned>(GraphicsFrameComponent::All);
    if ((static_cast<unsigned>(content.fileOrigin.component) & ~known) != 0U)
        return {GraphicsFrameError::InvalidInput, textOf(Problem::Damaged)};
    content.nameUnknownChannels();
    return {GraphicsFrameError::NoError, ""};
}
} // namespace

GraphicsResult<std::size_t> writeGraphicsFrameRecord(
    const GraphicsFrame& frame, const GraphicsSampleLocator& locator, std::vector<std::uint8_t>& output)
{
    // publish() has checked the content of every frame that has resources, so it is not checked again here.
    if (!frame.hasResources())
        return GraphicsFrameError::InvalidInput;
    FrameWriter writer(output, locator);
    const GraphicsFrameFileOrigin origin = GraphicsFrameAccess::fileOrigin(frame);
    describeFrame(writer, frame.metadata(), origin, frame.images(), frame.ranges(), frame.pointClouds(),
                  frame.surfaces(), frame.sourceComponents());
    if (writer.sampleError() != GraphicsFrameError::NoError) return writer.sampleError();
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    return writer.size();
}

GraphicsResult<GraphicsFrame> readGraphicsFrameRecord(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context)
{
    GraphicsFrameAssembler assembler(context);
    const auto [error, reason] = readContent(data, size, provider, assembler.content());
    if (error != GraphicsFrameError::NoError) return {error, reason};
    return assembler.publish();
}

GraphicsFrameError checkGraphicsFrameRecord(
    const void* const data, const std::size_t size, const GraphicsSampleProvider& provider, GraphicsFrameContext& context)
{
    GraphicsFrameAssembler assembler(context);
    const GraphicsFrameError error = readContent(data, size, provider, assembler.content()).first;
    if (error != GraphicsFrameError::NoError) return error;
    return assembler.content().hasValidStructure() ? GraphicsFrameError::NoError : GraphicsFrameError::InvalidInput;
}

GraphicsResult<std::size_t> writeGraphicsSampleLayoutRecord(
    const GraphicsSampleComponentLayout& layout, std::vector<std::uint8_t>& output)
{
    if (layout.parts.size() > GraphicsSampleComponent::kMaximumParts) return GraphicsFrameError::Capacity;
    if (const char* problem = graphics_frame_detail::sourceLayoutProblem(layout))
        return {GraphicsFrameError::InvalidInput, problem};
    TaggedRecord::RecordWriter writer(output);
    (void)describeSourceLayout(writer, layout);
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    return writer.size();
}

GraphicsResult<GraphicsSampleComponentLayout> readGraphicsSampleLayoutRecord(
    const void* const data, const std::size_t size)
{
    TaggedRecord::RecordReader reader(data, size);
    GraphicsSampleComponentLayout layout;
    const bool valid = describeSourceLayout(reader, layout);
    if (const Problem problem = reader.finish(); problem != Problem::None)
        return {errorOf(problem), textOf(problem)};
    if (!valid) return {GraphicsFrameError::InvalidInput, "The source layout record is not supported."};
    return layout;
}

template <typename Payload>
GraphicsResult<std::size_t> writeGraphicsPayloadRecord(const Payload& payload, std::vector<std::uint8_t>& output)
{
    TaggedRecord::RecordWriter writer(output);
    describePayload(writer, payload);
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    return writer.size();
}

template <typename Payload>
GraphicsResult<Payload> readGraphicsPayloadRecord(const void* const data, const std::size_t size)
{
    TaggedRecord::RecordReader reader(data, size);
    Payload payload;
    describePayload(reader, payload);
    if (const Problem problem = reader.finish(); problem != Problem::None)
        return {errorOf(problem), textOf(problem)};
    if (const char* const problem = graphics_frame_detail::payloadProblem(payload))
        return {GraphicsFrameError::InvalidInput, problem};
    return payload;
}

template GraphicsResult<std::size_t> writeGraphicsPayloadRecord(const GraphicsImage&, std::vector<std::uint8_t>&);
template GraphicsResult<std::size_t> writeGraphicsPayloadRecord(const RangeFrame&, std::vector<std::uint8_t>&);
template GraphicsResult<std::size_t> writeGraphicsPayloadRecord(const PointCloudData&, std::vector<std::uint8_t>&);
template GraphicsResult<std::size_t> writeGraphicsPayloadRecord(const SurfaceMeshData&, std::vector<std::uint8_t>&);
template GraphicsResult<GraphicsImage> readGraphicsPayloadRecord(const void*, std::size_t);
template GraphicsResult<RangeFrame> readGraphicsPayloadRecord(const void*, std::size_t);
template GraphicsResult<PointCloudData> readGraphicsPayloadRecord(const void*, std::size_t);
template GraphicsResult<SurfaceMeshData> readGraphicsPayloadRecord(const void*, std::size_t);

GraphicsResult<std::size_t> writeGraphicsSourceReferencesRecord(
    const std::vector<GraphicsSourceReference>& references, std::vector<std::uint8_t>& output)
{
    TaggedRecord::RecordWriter writer(output);
    describeDerivedSources(writer, 1U, references);
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    return writer.size();
}

GraphicsResult<std::vector<GraphicsSourceReference>> readGraphicsSourceReferencesRecord(
    const void* const data, const std::size_t size)
{
    TaggedRecord::RecordReader reader(data, size);
    std::vector<GraphicsSourceReference> references;
    describeDerivedSources(reader, 1U, references);
    if (const Problem problem = reader.finish(); problem != Problem::None)
        return {errorOf(problem), textOf(problem)};
    return references;
}

GraphicsResult<std::size_t> writeGraphicsRasterCoverageRecord(
    const std::optional<GraphicsRasterCoverageReport>& coverage, std::vector<std::uint8_t>& output)
{
    TaggedRecord::RecordWriter writer(output);
    bool supported = true;
    writer.optional(1U, coverage, [&writer, &supported](const auto& report) {
        supported = describeRasterCoverageReport(writer, report);
    });
    if (writer.problem() != Problem::None) return {errorOf(writer.problem()), textOf(writer.problem())};
    if (!supported) return {GraphicsFrameError::InvalidInput, "The raster coverage record is not supported."};
    return writer.size();
}

GraphicsResult<std::optional<GraphicsRasterCoverageReport>> readGraphicsRasterCoverageRecord(
    const void* const data, const std::size_t size)
{
    TaggedRecord::RecordReader reader(data, size);
    std::optional<GraphicsRasterCoverageReport> coverage;
    bool supported = true;
    reader.optional(1U, coverage, [&reader, &supported](auto& report) {
        supported = describeRasterCoverageReport(reader, report);
    });
    if (const Problem problem = reader.finish(); problem != Problem::None)
        return {errorOf(problem), textOf(problem)};
    if (!supported) return {GraphicsFrameError::InvalidInput, "The raster coverage record is not supported."};
    return coverage;
}
