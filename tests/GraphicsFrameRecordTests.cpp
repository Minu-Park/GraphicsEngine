// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsCaptureFixture.h"
#include "GraphicsJpegSourceFixture.h"
#include "GraphicsStandardHighDepthColorFixture.h"
#include "GraphicsStandardWideMonoSourceFixture.h"
#include "GraphicsStandardMono1pSourceFixture.h"
#include "GraphicsStandardRgbAlignedSourceFixture.h"
#include "GraphicsStandardYcbcr422SourceFixture.h"
#include "TaggedRecordFixture.h"
#include "GraphicsImageFixture.h"
#include "data/GraphicsResourceAssembly.h"
#include "data/GraphicsRangeReader.h"
#include "framerecord/GraphicsFrameRecord.h"
#include "framerecord/GraphicsSampleBlock.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace
{
bool countAllocations = false;
std::size_t allocations = 0;
std::size_t allocatedBytes = 0;

void* allocate(const std::size_t size)
{
    if (countAllocations)
    {
        ++allocations;
        allocatedBytes += size;
    }
    if (void* const memory = std::malloc(size == 0U ? 1U : size)) return memory;
    throw std::bad_alloc();
}
} // namespace

void* operator new(const std::size_t size) { return allocate(size); }
void* operator new[](const std::size_t size) { return allocate(size); }
void operator delete(void* const memory) noexcept { std::free(memory); }
void operator delete[](void* const memory) noexcept { std::free(memory); }
void operator delete(void* const memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* const memory, std::size_t) noexcept { std::free(memory); }

namespace
{
using GraphicsCaptureFixture::fill;
using GraphicsCaptureFixture::same;
using TaggedRecordFixture::Bytes;
using TaggedRecordFixture::field;
using TaggedRecordFixture::join;
using TaggedRecordFixture::number;
using TaggedRecordFixture::reals;
using TaggedRecordFixture::record;
using TaggedRecordFixture::text;

/** Two blocks of samples that both sides know, as storage 0 and 1. */
struct Storage final : GraphicsSampleLocator, GraphicsSampleProvider
{
    std::vector<GraphicsSpan<std::uint8_t>> blocks;

    Storage()
    {
        GraphicsFrameAssembler builder;
        for (int block = 0; block < 2; ++block)
        {
            auto region = builder.reserve<std::uint8_t>(1024U, 16U).value();
            std::memset(region.data(), 0, 1024U);
            blocks.push_back(builder.seal(std::move(region)));
        }
        assert(std::move(builder).publish().error() == GraphicsFrameError::InvalidInput);
    }

    template <typename T>
    GraphicsSpan<T> put(const std::size_t block, const std::size_t offset, const std::vector<T>& values) const
    {
        std::memcpy(const_cast<std::uint8_t*>(blocks[block].data()) + offset, values.data(), values.size() * sizeof(T));
        return GraphicsFrameAssembler::slice<T>(blocks[block], offset, values.size()).value();
    }

    GraphicsResult<GraphicsStoragePlace> locate(
        const void* const data, const std::size_t bytes, const std::size_t alignment) const noexcept override
    {
        const auto address = reinterpret_cast<std::uintptr_t>(data);
        for (std::size_t index = 0; index < blocks.size(); ++index)
        {
            const auto base = reinterpret_cast<std::uintptr_t>(blocks[index].data());
            if (address >= base && address + bytes <= base + blocks[index].size() && address % alignment == 0U)
                return GraphicsStoragePlace{static_cast<std::uint32_t>(index), address - base};
        }
        return GraphicsFrameError::InvalidInput;
    }

    GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
        const GraphicsStoragePlace& place, const std::uint64_t bytes, std::size_t) const noexcept override
    {
        if (place.storage >= blocks.size()) return GraphicsFrameError::InvalidInput;
        const auto& block = blocks[place.storage];
        if (place.offset > block.size() || bytes > block.size() - place.offset) return GraphicsFrameError::InvalidInput;
        return GraphicsFrameAssembler::slice<std::uint8_t>(
            block, static_cast<std::size_t>(place.offset), static_cast<std::size_t>(bytes));
    }
};

Bytes write(const GraphicsFrame& frame, const GraphicsSampleLocator& locator)
{
    Bytes bytes;
    const auto written = writeGraphicsFrameRecord(frame, locator, bytes);
    assert(written && written.value() == bytes.size());
    return bytes;
}

GraphicsResult<GraphicsFrame> read(
    const Bytes& bytes, const GraphicsSampleProvider& provider, GraphicsFrameContext& context = GraphicsFrameContext::local())
{
    return readGraphicsFrameRecord(bytes.data(), bytes.size(), provider, context);
}

/** Both ways to take a record agree, except about samples. */
GraphicsFrameError errorOf(const Bytes& bytes, const GraphicsSampleProvider& provider)
{
    const GraphicsFrameError error = read(bytes, provider).error();
    assert(checkGraphicsFrameRecord(bytes.data(), bytes.size(), provider, GraphicsFrameContext::local()) == error);
    return error;
}

/** Adds one Mono8 image whose samples are the stored span, as the original source component that the image names. */
void addStoredMonoImage(GraphicsFrameAssembler& builder, const std::string_view id, const GraphicsSpan<std::uint8_t>& pixels,
                        const GraphicsSampleByteOrder byteOrder = GraphicsSampleByteOrder::NotApplicable)
{
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(pixels.size()), 1U};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                                       static_cast<std::uint64_t>(pixels.size()) * 8U};
    part.byteOrder = byteOrder;
    GraphicsSampleComponent source;
    source.layout = layout;
    source.partBytes.push_back(pixels);
    GraphicsResourceDescriptor sourceDescriptor;
    sourceDescriptor.id = std::string(id) + ".samples";
    builder.content().sourceComponents.push_back({sourceDescriptor, source, std::nullopt});
    GraphicsImage image;
    image.width = static_cast<int>(pixels.size());
    image.height = 1;
    image.channels[0] = {sourceDescriptor.id, 0U};
    GraphicsResourceDescriptor imageDescriptor;
    imageDescriptor.id = std::string(id);
    builder.content().images.push_back({imageDescriptor, image, std::nullopt});
}

GraphicsResourceDescriptor named(const char* const id)
{
    GraphicsResourceDescriptor descriptor;
    descriptor.id = id;
    return descriptor;
}

/** Nearly every field of the format has a value other than zero; affineRangeRoundTrip() has the steps of a Range. */
GraphicsFrame fullFrame(const Storage& storage)
{
    GraphicsFrameAssembler builder;
    GraphicsFrameContent& content = builder.content();
    content.metadata.sourceName = "source \xED\x95\x9C";
    content.metadata.cohortId = "cohort";
    content.metadata.frameId = "frame";
    content.metadata.frameIndex = 42U;
    content.metadata.attributes.setText("Station", "seven");
    content.fileOrigin = {true, GraphicsFrameComponent::All};
    const InitialView3D view{{0.1, 0.2, 0.3}, {0.0, 1.0, 0.0}, 2.5, true};

    const auto pixelBytes = storage.put<std::uint8_t>(0U, 17U,
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    GraphicsSampleComponent pixelSource;
    pixelSource.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x02200016U, std::nullopt, {}};
    pixelSource.layout.extent = GraphicsSampleExtent{2U, 2U};
    pixelSource.layout.parts.resize(1U);
    auto& pixelPart = pixelSource.layout.parts.front();
    pixelPart.kind = GraphicsSampleStorageKind::Raster;
    pixelPart.extent = pixelSource.layout.extent;
    pixelPart.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 64U};
    pixelPart.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    pixelSource.partBytes.push_back(pixelBytes);
    content.sourceComponents.push_back({named("pixels"), pixelSource, std::nullopt});

    GraphicsImage image;
    image.width = 2;
    image.height = 2;
    for (std::size_t channel = 0U; channel < image.channels.size(); ++channel)
        image.channels[channel] = {"pixels", static_cast<std::uint32_t>(channel)};
    image.color = {GraphicsColorMatrix::Bt709, GraphicsColorRange::Full, GraphicsChromaPosition::Centered};
    image.significantBits = 8U;
    GraphicsResourceDescriptor descriptor = named("image");
    descriptor.displayName = "Image";
    descriptor.groupId = "group";
    descriptor.registeredResourceId = "range";
    descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    fill(descriptor.capture, 1U);
    content.images.push_back({descriptor, image, view});

    // The record of a Range names channels and does not depend on how their samples are stored.
    GraphicsSampleComponent samples;
    samples.layout.extent = GraphicsSampleExtent{2U, 1U};
    samples.layout.parts.emplace_back();
    samples.partBytes.push_back(storage.put<std::uint8_t>(1U, 8U, {7, 8, 9}));
    using Role = GraphicsChannelRole;
    for (const Role role : {Role::CoordinateC, Role::CoordinateA, Role::CoordinateB, Role::Intensity, Role::Confidence,
                            Role::Red, Role::Green, Role::Blue, Role::Validity, Role::Validity})
        samples.layout.channels.emplace_back().role = role;
    descriptor = named("samples");
    content.sourceComponents.push_back({descriptor, samples, std::nullopt});

    RangeFrame range;
    range.width = 2;
    range.height = 1;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.z = {{"samples", 0U}, 0.125, 3.0, -999.0, {"samples", 8U}};
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.xScale = 0.5;
    range.yScale = 0.25;
    range.xOffset = -1.0;
    range.yOffset = 2.0;
    range.x = {{"samples", 1U}, 0.5, 0.0, std::nullopt, {}};
    range.y = {{"samples", 2U}, 1.0, -0.5, 0.0, {}};
    range.intensity = {{"samples", 3U}, 1.0, 0.0, (std::numeric_limits<std::uint64_t>::max)(), {"samples", 9U}};
    range.confidence.samples = {"samples", 4U};
    range.color = {{"samples", 5U}, {"samples", 6U}, {"samples", 7U}};
    range.rangeField = {"z", "Height", "\xC2\xB5m", MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 14};
    range.intensityField = {"i", "Intensity", "lx", MeasurementValueDomain::Decoded, MeasurementSampleKind::GridSample, 12};
    range.confidenceField = {"c", "Confidence", "%", MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 8};
    range.sensorType = "sensor";
    range.frameId = "range frame";
    range.scalarFields.push_back({"Reflectance", {{"samples", 3U}, 2.0, 0.0, -1.0, {"samples", 9U}},
        {"r", "Reflectance", "%", MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 16}});
    range.scalarFields.push_back({"Width", {{"samples", 4U}, 1.0, 0.0, std::nullopt, {}}, {}});
    descriptor = named("range");
    descriptor.groupId = "group";
    content.ranges.push_back({descriptor, range, std::nullopt});

    PointCloudData cloud;
    cloud.pointCount = 2U;
    cloud.lengthUnit = GraphicsLengthUnit::Nanometer;
    cloud.x = {{"samples", 1U}, 0.5, 0.0, std::nullopt, {}};
    cloud.y = {{"samples", 2U}, 1.0, -0.5, std::nullopt, {}};
    cloud.z = {{"samples", 0U}, 0.125, 3.0, -999.5, {"samples", 8U}};
    cloud.color = {{"samples", 5U}, {"samples", 6U}, {"samples", 7U}};
    cloud.scalarFields.push_back({"height", {{"samples", 3U}, 2.0, 0.0, std::nullopt, {"samples", 9U}},
        {"h", "Height", "nm", MeasurementValueDomain::Calibrated, MeasurementSampleKind::Point, 32}});
    cloud.scalarFields.push_back({"second", {{"samples", 4U}, 1.0, 0.0, std::nullopt, {}}, {}});
    descriptor = named("cloud");
    descriptor.groupId = "group";
    descriptor.sourceGridResourceId = "range";
    content.pointClouds.push_back({descriptor, cloud, std::nullopt});

    // The frame reads the triangles, so these need a place for each index.
    SurfaceMeshData surface;
    surface.pointCount = 2U;
    surface.lengthUnit = GraphicsLengthUnit::Unspecified;
    surface.x.samples = {"samples", 1U};
    surface.y.samples = {"samples", 2U};
    surface.z.samples = {"samples", 0U};
    addGraphicsTriangles(builder, "surface", {}, storage.put<std::uint32_t>(1U, 128U, {0U, 1U, 1U}), surface);
    content.surfaces.push_back({named("surface"), surface, std::nullopt});

    assert(content.validationFailureReason().empty());
    auto frame = std::move(builder).publish();
    assert(frame);
    return std::move(frame).value();
}

/** The place of @p count samples; the storage and the offset are left out when they are zero. */
Bytes place(const std::uint32_t id, const std::int64_t storage, const std::int64_t offset, const std::int64_t count)
{
    Bytes content;
    if (storage != 0) content = number(1U, storage);
    if (offset != 0) content = join({content, number(2U, offset)});
    return field(id, join({content, number(3U, count)}));
}

/** The layout fields of a standard Mono8 component with line-padded rows. */
Bytes mono8Layout(const int width, const int height = 1, const std::uint64_t rowStrideBits = 0U)
{
    const Bytes extent = record(4U, {number(1U, width), record(2U, {number(1U, height)})});
    return join({number(1U, 1), record(2U, {text(1U, "PFNC"), number(2U, 0x01080001)}), extent,
        record(6U, {extent, record(5U, {record(2U, {number(1U, rowStrideBits != 0U ? rowStrideBits
                                                                               : static_cast<std::uint64_t>(width) * 8U)})}),
                    number(7U, 3)})});
}

/** One source component of standard Mono8 samples. */
Bytes mono8SourceRecord(const char* const id, const int width, const int height, const int storage, const int offset,
                        const int count)
{
    return record(20U, {text(1U, id), field(16U, mono8Layout(width, height)),
                        record(17U, {place(1U, storage, offset, count)})});
}

/** The component with the corners of one triangle. */
Bytes triangleComponent(const int storage, const int offset)
{
    const Bytes extent = record(4U, {number(1U, 3), record(2U, {number(1U, 1)})});
    return record(20U, {
        text(1U, "surface.triangles"),
        record(16U, {number(1U, 1), extent,
                     record(6U, {extent, record(5U, {record(2U, {number(1U, 96)})}), number(7U, 1), number(8U, 1)}),
                     record(8U, {number(1U, 17), number(2U, 1), number(3U, 32), number(4U, 1), number(5U, 1),
                                 record(6U, {number(3U, 32), number(4U, 1), number(5U, 96), number(6U, 32),
                                             number(7U, 1), number(8U, 1)})})}),
        record(17U, {place(1U, storage, offset, 12)})});
}

/** The stored bytes of fullFrame(), written by hand from docs/architecture/frame-record.md, which has one triangle. */
Bytes fullRecord(const int triangles = 1)
{
    const Bytes attributes = join({
        record(12U, {text(1U, "ExposureTime"), text(2U, "us"), reals(5U, {1500.75})}),
        record(12U, {text(1U, "EncoderValue"), number(3U, 1), number(4U, -9'000'000'000'000'000'000)}),
        record(12U, {text(1U, "ReverseX"), number(3U, 2), number(4U, 1)}),
        record(12U, {text(1U, "illumination-recipe-of-this-inspection-step"), number(3U, 3),
                     text(6U, "dark field, \xC2\xB5m, left and right")})});
    const Bytes capture = record(7U, {
        number(1U, 9'000'000'000'000'000'001), number(2U, 125'000'000), number(3U, 2), number(4U, 5),
        record(5U, {number(1U, 4'000'000'000), number(2U, 17)}),
        record(6U, {reals(1U, {0.5, -0.5, 0.5, -0.5}), reals(2U, {1.25, -2.5, 1e-9})}),
        text(7U, "reference-system-of-the-whole-station"), text(8U, "A vendor with a rather long company name"),
        text(9U, "a-model-name-that-is-longer-than-a-small-string"), text(10U, "0123456789-0123456789-0123456789"),
        record(11U, {reals(1U, {1200.5, 1201.25}), reals(2U, {640.125, -3.5}), number(3U, 2),
                     reals(4U, {0.1, -0.2, 0.3, -0.4, 0.5, -0.6, 0.7, -0.8}), record(5U, {reals(1U, {65.5})})}),
        attributes});
    const auto channel = [](const std::uint32_t id, const std::int64_t index) {
        // Channel 0 is left out like any other zero.
        return record(id, {text(1U, "samples"), index != 0 ? number(2U, index) : Bytes{}});
    };
    const auto pixelChannel = [](const std::uint32_t id, const std::int64_t index) {
        return record(id, {text(1U, "pixels"), index != 0 ? number(2U, index) : Bytes{}});
    };
    const Bytes image = record(16U, {
        text(1U, "image"), text(2U, "Image"), text(3U, "group"), text(4U, "range"), number(5U, 2), capture,
        record(8U, {reals(1U, {0.1, 0.2, 0.3}), reals(2U, {0.0, 1.0, 0.0}), reals(3U, {2.5}), number(4U, 1)}),
        number(16U, 2), number(17U, 2),
        pixelChannel(18U, 0), pixelChannel(19U, 1), pixelChannel(20U, 2), pixelChannel(21U, 3),
        record(22U, {number(1U, 2), number(2U, 1), number(3U, 2)}), number(23U, 8)});
    const Bytes range = record(17U, {
        text(1U, "range"), text(3U, "group"), number(16U, 2), number(17U, 1), number(18U, 1),
        record(19U, {channel(1U, 0), reals(2U, {0.125}), reals(3U, {3.0}), record(4U, {number(2U, -999)}), channel(5U, 8)}),
        number(20U, 2), reals(21U, {0.5}), reals(22U, {0.25}), reals(23U, {-1.0}), reals(24U, {2.0}),
        record(27U, {channel(1U, 1), reals(2U, {0.5})}),
        // The number 0 marks invalid samples here, which is not the same as no such number.
        record(28U, {channel(1U, 2), reals(2U, {1.0}), reals(3U, {-0.5}), record(4U, {})}),
        // The bits of 2^64 - 1.
        record(29U, {channel(1U, 3), reals(2U, {1.0}), record(4U, {number(1U, -1)}), channel(5U, 9)}), record(30U, {channel(1U, 4), reals(2U, {1.0})}),
        channel(31U, 5), channel(32U, 6), channel(33U, 7),
        record(34U, {text(1U, "z"), text(2U, "Height"), text(3U, "\xC2\xB5m"), number(4U, 2), number(5U, 1), number(6U, 14)}),
        record(35U, {text(1U, "i"), text(2U, "Intensity"), text(3U, "lx"), number(4U, 1), number(5U, 1), number(6U, 12)}),
        record(36U, {text(1U, "c"), text(2U, "Confidence"), text(3U, "%"), number(4U, 3), number(5U, 3), number(6U, 8)}),
        text(37U, "sensor"), text(38U, "range frame"),
        record(39U, {text(1U, "Reflectance"),
                     record(2U, {channel(1U, 3), reals(2U, {2.0}), record(4U, {number(2U, -1)}), channel(5U, 9)}),
                     record(3U, {text(1U, "r"), text(2U, "Reflectance"), text(3U, "%"), number(4U, 2), number(5U, 1), number(6U, 16)})}),
        record(39U, {text(1U, "Width"), record(2U, {channel(1U, 4), reals(2U, {1.0})}), record(3U, {number(5U, 1)})})});
    Bytes layout = join({number(1U, 1), record(4U, {number(1U, 2), record(2U, {number(1U, 1)})}), record(6U, {number(3U, 3)})});
    for (const int role : {13, 11, 12, 14, 15, 4, 5, 6, 16, 16})
        layout = join({layout, record(8U, {number(1U, role), number(4U, 1), number(5U, 1)})});
    const Bytes pixelsLayout = join({
        number(1U, 1), record(2U, {text(1U, "PFNC"), number(2U, 0x02200016)}),
        record(4U, {number(1U, 2), record(2U, {number(1U, 2)})}),
        record(6U, {record(4U, {number(1U, 2), record(2U, {number(1U, 2)})}),
                    record(5U, {record(2U, {number(1U, 64)})}), number(7U, 3)})});
    const Bytes pixels = record(20U, {text(1U, "pixels"), field(16U, pixelsLayout),
                                        record(17U, {place(1U, 0, 17, 16)})});
    const Bytes samples = record(20U, {text(1U, "samples"), record(16U, {layout}), record(17U, {place(1U, 1, 8, 3)})});
    const Bytes cloud = record(18U, {
        text(1U, "cloud"), text(3U, "group"), text(6U, "range"), number(16U, 2), number(17U, 2),
        record(18U, {channel(1U, 1), reals(2U, {0.5})}), record(19U, {channel(1U, 2), reals(2U, {1.0}), reals(3U, {-0.5})}),
        record(20U, {channel(1U, 0), reals(2U, {0.125}), reals(3U, {3.0}), record(4U, {reals(3U, {-999.5})}), channel(5U, 8)}),
        channel(21U, 5), channel(22U, 6), channel(23U, 7),
        record(24U, {text(1U, "height"), record(2U, {channel(1U, 3), reals(2U, {2.0}), channel(5U, 9)}),
                     record(3U, {text(1U, "h"), text(2U, "Height"), text(3U, "nm"), number(4U, 2), number(5U, 2), number(6U, 32)})}),
        record(24U, {text(1U, "second"), record(2U, {channel(1U, 4), reals(2U, {1.0})}), record(3U, {number(5U, 1)})})});
    const auto plain = [&channel](const std::uint32_t id, const std::int64_t index) {
        return record(id, {channel(1U, index), reals(2U, {1.0})});
    };
    const Bytes surface = record(19U, {
        text(1U, "surface"), number(16U, 2), number(17U, 3), plain(18U, 1), plain(19U, 2), plain(20U, 0), number(25U, triangles),
        record(26U, {text(1U, "surface.triangles")})});
    return join({
        text(1U, "source \xED\x95\x9C"), text(2U, "cohort"), text(3U, "frame"), record(4U, {number(1U, 42)}),
        record(5U, {text(1U, "Station"), number(3U, 3), text(6U, "seven")}), number(6U, 1), number(7U, 31),
        image, range, cloud, surface, pixels, samples, triangleComponent(1, 128)});
}

template <typename T>
bool sameSamples(const GraphicsSpan<T>& a, const GraphicsSpan<T>& b)
{
    return a.data() == b.data() && a.size() == b.size() && a.allocation() == b.allocation();
}

bool sameDescriptor(const GraphicsResourceDescriptor& a, const GraphicsResourceDescriptor& b)
{
    return a.id == b.id && a.displayName == b.displayName && a.groupId == b.groupId
        && a.registeredResourceId == b.registeredResourceId && a.registration == b.registration
        && a.sourceGridResourceId == b.sourceGridResourceId && same(a.capture, b.capture);
}

/** The first frame of a counter that starts at 0 is not a frame without a number. */
void frameNumberZeroIsANumber()
{
    const Storage storage;
    for (const std::optional<std::uint64_t> index : {std::optional<std::uint64_t>(), std::optional<std::uint64_t>(0U)})
    {
        GraphicsFrameAssembler builder;
        builder.content().metadata.frameIndex = index;
        addStoredMonoImage(builder, "image", storage.put<std::uint8_t>(0U, 0U, {1, 2}));
        const auto copy = read(write(std::move(builder).publish().value(), storage), storage);
        assert(copy && copy.value().metadata().frameIndex == index);
    }
}

void storedBytesAreTheFormat()
{
    const Storage storage;
    const GraphicsFrame source = fullFrame(storage);
    const Bytes bytes = write(source, storage);
    assert(bytes == fullRecord());

    const auto result = read(bytes, storage);
    assert(result && errorOf(bytes, storage) == GraphicsFrameError::NoError);
    assert(result.value().firstRange()->payload.intensity.invalidValue == (std::numeric_limits<std::uint64_t>::max)());
    assert(result.value().firstRange()->payload.z.invalidValue == -999 && result.value().firstRange()->payload.y.invalidValue == 0);
    const GraphicsFrame& frame = result.value();
    // Writing the same bytes again proves that every field arrived. The samples are the same memory, not copies.
    assert(write(frame, storage) == bytes);
    assert(frame.metadata().sourceName == source.metadata().sourceName && frame.metadata().frameIndex == 42U);
    assert(same(frame.metadata().attributes, source.metadata().attributes));
    assert(GraphicsFrameAccess::fileOrigin(frame).loaded);
    assert(sameDescriptor(frame.images()[0].descriptor, source.images()[0].descriptor));
    assert(frame.images()[0].initialView == source.images()[0].initialView && !frame.ranges()[0].initialView);
    assert(frame.images()[0].payload.channels == source.images()[0].payload.channels);
    assert(sameSamples(imageBytes(frame, 0U), imageBytes(source, 0U)));
    assert(frame.sourceComponents().size() == 3U && source.sourceComponents().size() == 3U);
    for (std::size_t index = 0U; index < 3U; ++index)
        assert(sameSamples(frame.sourceComponents()[index].payload.partBytes[0],
                           source.sourceComponents()[index].payload.partBytes[0]));
}

// A compact affine grid carries calibration doubles only, not per-sample
// XY storage, and the record resolves the original Z and Intensity spans.
void affineRangeRoundTrip()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    RangeFrame range;
    range.width = 3; range.height = 2;
    range.lengthUnit = GraphicsLengthUnit::Millimeter;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range.xOffset = 17.000000125;
    range.yOffset = -6.25;
    range.xScale = 0.0;
    range.yScale = 0.0;
    range.xRowStep = -1.5;
    range.yColumnStep = 0.25;
    GraphicsResourceSamples samples(builder, "affine", {}, 3, 2);
    samples.add(storage.put<float>(0U, 32U, {10.F, 11.F, 12.F, 13.F, 14.F, 15.F}), GraphicsChannelRole::CoordinateC,
                range.z.samples);
    samples.add(storage.put<float>(0U, 56U, {20.F, 22.F, 24.F, 26.F, 28.F, 30.F}), GraphicsChannelRole::Intensity,
                range.intensity.samples);
    samples.add(storage.put<std::uint8_t>(0U, 80U, {1, 1, 1, 0, 1, 1}), GraphicsChannelRole::Validity, range.z.validity);
    builder.addRange("affine", range);
    const auto source = std::move(builder).publish();
    assert(source);
    const Bytes bytes = write(source.value(), storage);
    const Bytes steps = join({reals(25U, {-1.5}), reals(26U, {0.25})});
    assert(std::search(bytes.begin(), bytes.end(), steps.begin(), steps.end()) != bytes.end());
    const auto copy = read(bytes, storage);
    assert(copy && write(copy.value(), storage) == bytes);
    const auto& actual = copy.value().firstRange()->payload;
    assert(actual.isValid() && actual.hasPhysicalXY() && actual.hasAffinePhysicalXY());
    assert(!actual.hasUniformPhysicalXY() && !actual.usesPixelGridXY());
    assert(actual.lengthUnit == range.lengthUnit && actual.xyCoordinateMode == range.xyCoordinateMode);
    assert(actual.xOffset == range.xOffset && actual.yOffset == range.yOffset);
    assert(actual.xScale == range.xScale && actual.yScale == range.yScale);
    assert(actual.xRowStep == range.xRowStep && actual.yColumnStep == range.yColumnStep);
    assert(!actual.x && !actual.y);
    const auto& stored = source.value().sourceComponents()[0].payload.partBytes;
    const auto& restored = copy.value().sourceComponents()[0].payload.partBytes;
    assert(stored.size() == 3U && std::equal(stored.begin(), stored.end(), restored.begin(), restored.end(), sameSamples<std::uint8_t>));

    const GraphicsRangeReader reader(GraphicsRangeHandle(copy.value(), copy.value().ranges()[0]));
    const auto isAt = [&](const int column, const int row, const GraphicsLengthUnit unit, const double x, const double y) {
        const auto place = reader.physicalXY(column, row, unit);
        return place && place.x == x && place.y == y;
    };
    assert(isAt(0, 0, GraphicsLengthUnit::Millimeter, 17.000000125, -6.25));
    assert(isAt(2, 1, GraphicsLengthUnit::Millimeter, range.xOffset - 1.5, -5.75));
    assert(isAt(2, 1, GraphicsLengthUnit::Micrometer, (range.xOffset - 1.5) * 1000.0, -5750.0));
    // A place without a height has its coordinates and its other values.
    assert(isAt(0, 1, GraphicsLengthUnit::Millimeter, range.xOffset - 1.5, -6.25));
    assert(!reader.value(RangeFrameChannel::Range, 0, 1, GraphicsLengthUnit::Millimeter));
    assert(reader.value(RangeFrameChannel::Intensity, 0, 1, GraphicsLengthUnit::Millimeter) == 26.0);
}

Bytes smallRecord()
{
    return join({
        record(16U, {text(1U, "i"), number(16U, 1), number(17U, 1),
                     record(18U, {text(1U, "i.samples")})}),
        mono8SourceRecord("i.samples", 1, 1, 0, 0, 1)});
}

/** Literal 1.0 image-grid tags: mm is positive code 1, never the absence of a unit. */
void planarImageRecordRoundTrip()
{
    const Storage storage;
    const auto pixels = storage.put<std::uint8_t>(0U, 0U, {17, 0});
    const Bytes basic = join({number(16U, 2), number(17U, 1), record(18U, {text(1U, "i.samples")})});
    const auto gridRecord = [](const Bytes& unit) {
        return record(24U, {reals(1U, {10.0, -5.0}), reals(2U, {0.02, 0.01}),
            reals(3U, {-0.01, 0.03}), unit});
    };
    const auto sourceRecord = [&](const Bytes& payload) {
        return join({field(16U, join({text(1U, "i"), payload})), mono8SourceRecord("i.samples", 2, 1, 0, 0, 2)});
    };
    const auto verify = [&](const Bytes& bytes, const std::optional<GraphicsLengthUnit> unit) {
        const auto result = read(bytes, storage);
        assert(result && checkGraphicsFrameRecord(bytes.data(), bytes.size(), storage, GraphicsFrameContext::local())
            == GraphicsFrameError::NoError);
        const auto& frame = result.value();
        const auto& image = frame.firstImage()->payload;
        assert(image.physicalGrid.has_value() == unit.has_value());
        if (unit)
        {
            assert(image.physicalGrid->lengthUnit == *unit && image.physicalGridReferenceId == "stage-A");
            assert(image.physicalGrid->physicalAt({0,0}) == GraphicsPlanarGrid::Point({10,-5}));
        }
        else assert(image.physicalGridReferenceId.empty());
        assert(frame.sourceComponents()[0].payload.partBytes[0].data() == pixels.data());
        assert(frame.read(image.channels[0]).value(1,0) == 0.0);
        return frame;
    };
    const auto absent = sourceRecord(basic);
    assert(write(verify(absent, std::nullopt), storage) == absent);
    for (const auto unit : {GraphicsLengthUnit::Millimeter, GraphicsLengthUnit::Micrometer, GraphicsLengthUnit::Nanometer})
    {
        GraphicsFrameAssembler builder;
        addStoredMonoImage(builder, "i", pixels);
        auto& image = builder.content().images.front().payload;
        image.physicalGrid = GraphicsPlanarGrid{{10,-5},{.02,.01},{-.01,.03},unit};
        image.physicalGridReferenceId = "stage-A";
        const auto frame = builder.publish().value();
        const auto description = join({basic, gridRecord(record(4U,{number(1U, static_cast<int>(unit)+1)})),
            text(25U,"stage-A")});
        const auto literal = sourceRecord(description);
        assert(literal != absent && write(frame,storage) == literal);
        assert(write(verify(literal,unit), storage) == literal);
        Bytes standalone;
        assert(writeGraphicsPayloadRecord(frame.firstImage()->payload,standalone) && standalone == description);
        const auto readPayload = readGraphicsPayloadRecord<GraphicsImage>(description.data(),description.size());
        assert(readPayload && readPayload.value().physicalGrid->lengthUnit == unit);
    }
    // Only semantic unit values differ: complete, well-framed tagged records with a present grid need a real code.
    for (const auto& missing : {Bytes{}, record(4U,{}), record(4U,{number(1U,0)}), record(4U,{number(1U,4)})})
    {
        const auto description = join({basic,gridRecord(missing)});
        assert(!readGraphicsPayloadRecord<GraphicsImage>(description.data(),description.size()));
        assert(errorOf(sourceRecord(description),storage) == GraphicsFrameError::InvalidInput);
    }
    for (const auto& ref : {std::string("orphan"), std::string(1, char(0xff))})
    {
        const auto description = join({basic,text(25U,ref)});
        const auto parsed = readGraphicsPayloadRecord<GraphicsImage>(description.data(),description.size());
        assert(parsed && !parsed.value().physicalGrid && parsed.value().physicalGridReferenceId.empty());
        assert(write(verify(sourceRecord(description),std::nullopt),storage) == absent);
    }
    const auto invalidRef = join({basic,gridRecord(record(4U,{number(1U,1)})),text(25U,std::string(1,char(0xff)))});
    assert(!readGraphicsPayloadRecord<GraphicsImage>(invalidRef.data(),invalidRef.size()));
    assert(errorOf(sourceRecord(invalidRef),storage) == GraphicsFrameError::InvalidInput);
}

/** Channels that a producer declares cross a record with every fact that a reader needs. */
void declaredChannelsRoundTrip()
{
    const Storage storage;
    GraphicsSampleComponent source;
    source.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 5U, std::nullopt, "Example vendor"};
    source.layout.extent = GraphicsSampleExtent{2U, 2U};
    source.layout.parts.emplace_back();
    GraphicsChannel mosaic;
    mosaic.role = GraphicsChannelRole::Mosaic;
    mosaic.type = GraphicsSampleType::Signed;
    mosaic.bits = 12U;
    GraphicsSamplePosition position;
    position.firstBit = 32U;
    position.groupStepBits = 32U;
    position.groupColumns = 2U;
    position.rowStepBits = -32;
    position.wordBits = 16U;
    position.byteOrder = GraphicsSampleByteOrder::BigEndian;
    position.bitRanges = {{4U, 12U}, {20U, 12U}};
    mosaic.position = position;
    GraphicsChannel unknown;
    unknown.role = GraphicsChannelRole::Confidence;
    source.layout.channels = {mosaic, unknown};
    source.layout.mosaic = GraphicsMosaicPattern{2U, 1U, {GraphicsChannelRole::White, GraphicsChannelRole::Red}};
    source.partBytes.push_back(storage.put<std::uint8_t>(0U, 0U, {0xFFU, 0xF0U, 0x80U, 0x00U, 0x00U, 0x10U, 0x7FU, 0xF0U}));

    // The layout record after its first fields, written independently.
    const Bytes layout = join({
        number(1U, 1), record(2U, {text(1U, "Vendor"), number(2U, 5), text(4U, "Example vendor")}),
        record(4U, {number(1U, 2), record(2U, {number(1U, 2)})}), record(6U, {number(3U, 3)}),
        record(8U, {number(1U, 2), number(2U, 2), number(3U, 12), number(4U, 1), number(5U, 1),
                    record(6U, {number(2U, 32), number(3U, 32), number(4U, 2), number(5U, -32), number(6U, 16),
                                number(7U, 2), number(8U, 1), record(9U, {number(1U, 4), number(2U, 12)}),
                                record(9U, {number(1U, 20), number(2U, 12)})})}),
        record(8U, {number(1U, 15), number(4U, 1), number(5U, 1)}),
        record(9U, {number(1U, 2), number(2U, 1), record(3U, {number(1U, 3)}), record(3U, {number(1U, 4)})})});
    Bytes encoded;
    assert(writeGraphicsSampleLayoutRecord(source.layout, encoded) && encoded == layout);

    GraphicsFrameAssembler builder;
    builder.content().sourceComponents.push_back({named("vendor"), source, std::nullopt});
    const auto published = builder.publish();
    assert(published);
    const auto restored = read(write(published.value(), storage), storage);
    assert(restored);
    for (const GraphicsFrame* const frame : {&published.value(), &restored.value()})
    {
        const auto reader = frame->read(GraphicsChannelRef{"vendor", 0U});
        assert(reader && reader.value(0, 0) == 1.0 && reader.value(1, 0) == 2047.0);
        assert(reader.value(0, 1) == -1.0 && reader.value(1, 1) == -2048.0);
        assert(!frame->read(GraphicsChannelRef{"vendor", 1U}));
        const auto& kept = frame->sourceComponents()[0].payload.layout;
        assert(kept.channels.size() == 2U && kept.channels[1].role == GraphicsChannelRole::Confidence);
        assert(kept.mosaic && kept.mosaic->at(1U, 0U) == GraphicsChannelRole::Red);
    }

    // Rows that share groups of samples stay so.
    auto shared = source.layout;
    shared.channels[0].position->continuousRows = true;
    encoded.clear();
    assert(writeGraphicsSampleLayoutRecord(shared, encoded));
    const auto sharedAgain = readGraphicsSampleLayoutRecord(encoded.data(), encoded.size());
    assert(sharedAgain && sharedAgain.value().channels[0].position->continuousRows);

    // A record with a channel that cannot be read is refused, and so is one that is not a layout.
    auto broken = source.layout;
    broken.channels[0].position->part = 1U;
    assert(!writeGraphicsSampleLayoutRecord(broken, encoded));
    Bytes damaged = join({number(1U, 1), record(6U, {}),
                          record(8U, {number(2U, 1), number(3U, 8), number(4U, 1), number(5U, 1), record(6U, {})})});
    assert(!readGraphicsSampleLayoutRecord(damaged.data(), damaged.size()));
}

/** Original source records describe the bytes, including reported zeros and padding, without interpreting them. */
void sourceLayoutsAndPhysicalPartsRoundTrip()
{
    const Storage storage;
    GraphicsSampleComponent planar;
    auto& layout = planar.layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x02180021U, std::nullopt, {}};
    layout.reportedFormatName = "RGB8_Planar";
    layout.extent = GraphicsSampleExtent{2U, 2U};
    layout.source.containerId = 7U;
    layout.source.groupId = 0U;
    layout.source.sourceId = 9U;
    layout.source.regionId = 0U;
    layout.source.componentId = 3U;
    layout.source.componentType = 1U;
    layout.source.purposeId = 0U;
    for (unsigned i = 0; i < 3U; ++i)
    {
        GraphicsSamplePartLayout part;
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        part.bitOrder = GraphicsSampleBitOrder::NotApplicable;
        part.source.partId = i;
        part.source.partType = 1U;
        part.source.dataOffset = i * 8U;
        part.source.flowId = 9U;
        part.source.flowOffset = i * 8U;
        part.source.reportedWidth = 2U;
        part.source.reportedHeight = 2U;
        part.source.reportedDeliveredHeight = 2U;
        part.source.reportedXOffset = 0U;
        part.source.reportedYOffset = 0U;
        part.source.reportedXPadding = 2U;
        part.source.reportedYPadding = 0U;
        layout.parts.push_back(part);
        const auto value = static_cast<std::uint8_t>(10U * (i + 1U));
        planar.partBytes.push_back(storage.put<std::uint8_t>(i % 2U, i * 16U,
            {value, 2U, 0xA1U, 0xB2U, 3U, 4U, 0xC3U, 0xD4U}));
    }
    GraphicsSampleComponent opaque;
    opaque.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 0xFEDCBA9876543210ULL, 0U, "Example vendor"};
    opaque.layout.reportedFormatName = "Source bytes";
    GraphicsSamplePartLayout opaquePart;
    opaquePart.source.partId = 0U;
    opaquePart.reportedFormatName = "Encoded auxiliary";
    opaquePart.kind = GraphicsSampleStorageKind::Encoded;
    opaquePart.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, 0x123456780001ULL, 1000U, "Example vendor"};
    opaquePart.encoding = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 42U, 1000U, "Example vendor"};
    opaque.layout.parts.push_back(opaquePart);
    opaque.partBytes.push_back(storage.put<std::uint8_t>(1U, 64U, {3U, 1U, 4U, 1U, 5U}));

    using TaggedRecordFixture::bytesOf;
    const auto partRecord = [](const unsigned i) {
        return record(6U, {
            record(4U, {number(1U, 2), record(2U, {number(1U, 2)})}),
            record(5U, {record(2U, {number(1U, 32)})}), number(7U, 3), number(8U, 3),
            record(10U, {
                i == 0U ? record(1U, {}) : record(1U, {number(1U, i)}),
                record(2U, {number(1U, 1)}),
                i == 0U ? record(3U, {}) : record(3U, {number(1U, i * 8U)}),
                record(4U, {number(1U, 9)}),
                i == 0U ? record(5U, {}) : record(5U, {number(1U, i * 8U)}),
                record(6U, {number(1U, 2)}), record(7U, {number(1U, 2)}), record(8U, {number(1U, 2)}),
                record(9U, {}), record(10U, {}), record(11U, {number(1U, 2)}), record(12U, {})})});
    };
    const Bytes planarLayout = join({
        number(1U, 1), record(2U, {text(1U, "PFNC"), number(2U, 0x02180021)}),
        text(3U, "RGB8_Planar"), record(4U, {number(1U, 2), record(2U, {number(1U, 2)})}),
        record(5U, {record(1U, {number(1U, 7)}), record(2U, {}), record(3U, {number(1U, 9)}),
                    record(4U, {}), record(5U, {number(1U, 3)}), record(6U, {number(1U, 1)}), record(7U, {})}),
        partRecord(0U), partRecord(1U), partRecord(2U)});
    const Bytes opaqueLayout = join({
        number(1U, 1), record(2U, {text(1U, "Vendor"), field(2U, bytesOf(0xFEDCBA9876543210ULL)),
                                    record(3U, {}), text(4U, "Example vendor")}),
        text(3U, "Source bytes"),
        record(6U, {record(1U, {text(1U, "GenTL"), number(2U, 0x123456780001ULL),
            record(3U, {number(1U, 1000)}), text(4U, "Example vendor")}),
            text(2U, "Encoded auxiliary"), number(3U, 2),
            record(9U, {text(1U, "Vendor"), number(2U, 42), record(3U, {number(1U, 1000)}),
                        text(4U, "Example vendor")}),
            record(10U, {record(1U, {})})})});

    // Independently written bytes fix every descriptor field's meaning and position.
    for (const auto& pair : {std::make_pair(&layout, &planarLayout), std::make_pair(&opaque.layout, &opaqueLayout)})
    {
        Bytes encoded;
        const auto result = writeGraphicsSampleLayoutRecord(*pair.first, encoded);
        assert(result && result.value() == encoded.size() && encoded == *pair.second);
        const auto decoded = readGraphicsSampleLayoutRecord(encoded.data(), encoded.size());
        assert(decoded && decoded.value().format == pair.first->format);
        assert(decoded.value().parts.size() == pair.first->parts.size());
        Bytes again;
        assert(writeGraphicsSampleLayoutRecord(decoded.value(), again) && again == encoded);
    }

    GraphicsFrameAssembler builder;
    auto& content = builder.content();
    content.metadata.frameIndex = 0U;
    content.sourceComponents.push_back({named("three planes"), planar, std::nullopt});
    content.sourceComponents.push_back({named("auxiliary"), opaque, std::nullopt});
    const auto source = builder.publish();
    assert(source && source.value().hasSourceComponents() && !source.value().hasImage());
    const Bytes expected = join({record(4U, {}),
        record(20U, {text(1U, "three planes"), field(16U, planarLayout),
            record(17U, {place(1U, 0, 0, 8)}), record(17U, {place(1U, 1, 16, 8)}),
            record(17U, {place(1U, 0, 32, 8)})}),
        record(20U, {text(1U, "auxiliary"), field(16U, opaqueLayout), record(17U, {place(1U, 1, 64, 5)})})});
    const Bytes encoded = write(source.value(), storage);
    assert(encoded == expected && errorOf(encoded, storage) == GraphicsFrameError::NoError);
    const auto restored = read(encoded, storage);
    assert(restored && restored.value().metadata().frameIndex == 0U
           && restored.value().sourceComponents().size() == 2U && !restored.value().hasImage());
    assert(write(restored.value(), storage) == expected);
    const auto& first = restored.value().sourceComponents()[0].payload;
    assert(first.layout.source.regionId == 0U && first.layout.parts[0].source.reportedXOffset == 0U);
    for (std::size_t i = 0U; i < first.partBytes.size(); ++i)
    {
        assert(sameSamples(first.partBytes[i], planar.partBytes[i]));
        assert(first.partBytes[i][2] == 0xA1U && first.partBytes[i][7] == 0xD4U);
    }
    const auto& second = restored.value().sourceComponents()[1].payload;
    assert(second.layout.format->code == 0xFEDCBA9876543210ULL && second.layout.format->namespaceCode == 0U);
    assert(!second.layout.extent && !second.layout.parts[0].raster && !second.layout.source.sourceId);
    assert(sameSamples(second.partBytes[0], opaque.partBytes[0]));

    // Each physical source part participates once, even without a typed presentation resource.
    std::size_t spans = 0U;
    auto count = [&spans](const auto& span, std::size_t, std::size_t) { if (!span.empty()) ++spans; };
    graphics_frame_detail::forEachSpan(restored.value(), count);
    assert(spans == 4U);
}

/** The logical rectangle contract is independent of frames and encoded records. */
void rasterCoverageValueGeometry()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;

    assert(graphicsRasterCoverageIsValid(GraphicsCompleteRasterCoverage{}));
    assert(graphicsRasterCoverageIsValid(Regions{}));
    // A nonempty rectangle is a report, but a zero-area rectangle is not.
    assert(graphicsRasterCoverageIsValid(Regions{{2, 1, 3, 2, State::Measured}}));
    assert(!graphicsRasterCoverageIsValid(Regions{{2, 1, 0, 2, State::Measured}}));
    assert(!graphicsRasterCoverageIsValid(Regions{{2, 1, 3, 0, State::Measured}}));

    const GraphicsRasterCoverageRegion left{0, 0, 2, 2, State::Measured};
    const GraphicsRasterCoverageRegion right{2, 0, 2, 2, State::Unavailable};
    const GraphicsRasterCoverageRegion below{0, 2, 2, 2, State::Unknown};
    const GraphicsRasterCoverageRegion crossing{1, 1, 2, 2, State::Measured};
    assert(graphicsRasterCoverageIsValid(Regions{left, right, below}));
    assert(graphicsRasterCoverageIsValid(Regions{below, right, left}));
    assert(!graphicsRasterCoverageIsValid(Regions{left, crossing}));
    assert(!graphicsRasterCoverageIsValid(Regions{crossing, left}));
}

/** The standalone metadata writer reports a logical region conflict to its caller. */
void rasterCoverageStandaloneContract()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    using Report = std::optional<GraphicsRasterCoverageReport>;

    // These are ordinary caller-provided logical annotations, not sample data.
    const GraphicsRasterCoverageRegion first{0, 0, 2, 2, State::Measured};
    const GraphicsRasterCoverageRegion adjacent{2, 0, 2, 2, State::Unavailable};
    const GraphicsRasterCoverageRegion conflicting{1, 1, 2, 2, State::Unavailable};
    std::vector<std::uint8_t> output;
    const Report overlap = GraphicsRasterCoverageReport{std::nullopt, Regions{first, conflicting}};
    const auto rejected = writeGraphicsRasterCoverageRecord(overlap, output);
    assert(!rejected && rejected.error() == GraphicsFrameError::InvalidInput);

    const auto roundTrip = [](const Report& report) {
        std::vector<std::uint8_t> encoded;
        const auto written = writeGraphicsRasterCoverageRecord(report, encoded);
        assert(written && written.value() == encoded.size());
        const auto restored = readGraphicsRasterCoverageRecord(encoded.data(), encoded.size());
        assert(restored && restored.value().has_value() == report.has_value());
        return restored.value();
    };
    const auto restored = roundTrip(GraphicsRasterCoverageReport{std::nullopt, Regions{first, adjacent}});
    assert(restored && !restored->sourcePartIndex);
    assert(graphicsRasterCoverageAt(restored->coverage, 1, 1) == State::Measured);
    assert(graphicsRasterCoverageAt(restored->coverage, 2, 1) == State::Unavailable);
    assert(graphicsRasterCoverageAt(restored->coverage, 4, 1) == State::Unknown);
    const auto complete = roundTrip(GraphicsRasterCoverageReport{0U, GraphicsCompleteRasterCoverage{}});
    assert(complete && complete->sourcePartIndex == 0U);
    assert(std::holds_alternative<GraphicsCompleteRasterCoverage>(complete->coverage));
    const auto unknown = roundTrip(GraphicsRasterCoverageReport{});
    assert(unknown && !unknown->sourcePartIndex && std::get<Regions>(unknown->coverage).empty());
    assert(!roundTrip(std::nullopt));
}

/** Stored coverage that breaks the region contract is refused, in the standalone record and in a frame. */
void damagedRasterCoverageIsRefused()
{
    const Storage storage;
    const auto region = [](const std::int64_t column, const std::int64_t state) {
        return record(4U, {number(1U, column), number(3U, 2), number(4U, 1), number(5U, state)});
    };
    const auto report = [](const std::uint32_t id, const Bytes& regions) {
        return record(id, {number(1U, 1), regions});
    };
    const auto standaloneError = [&report](const Bytes& regions) {
        const Bytes bytes = report(1U, regions);
        return readGraphicsRasterCoverageRecord(bytes.data(), bytes.size()).error();
    };
    const auto frameError = [&report, &storage](const Bytes& regions) {
        return errorOf(join({record(16U, {text(1U, "i"), report(10U, regions), number(16U, 4), number(17U, 1),
                                          record(18U, {text(1U, "i.samples")})}),
                             mono8SourceRecord("i.samples", 4, 1, 0, 0, 4)}), storage);
    };

    // The refused records differ from this one only in a state or a column.
    const Bytes valid = join({region(0, 1), region(2, 2)});
    const Bytes outside = join({region(0, 1), region(3, 2)});
    const Bytes missingPart = join({record(2U, {number(1U, 1)}), valid});
    assert(standaloneError(valid) == GraphicsFrameError::NoError);
    assert(frameError(valid) == GraphicsFrameError::NoError);
    for (const Bytes& damaged : {join({region(0, 1), region(2, 3)}),   // an unknown state
                                 join({region(0, 1), region(1, 2)})})  // overlapping regions
    {
        assert(standaloneError(damaged) == GraphicsFrameError::InvalidInput);
        assert(frameError(damaged) == GraphicsFrameError::InvalidInput);
    }
    // Only a frame knows the grid: four columns here, in an image, which has no parts.
    for (const Bytes& unrelated : {outside, missingPart})
    {
        assert(standaloneError(unrelated) == GraphicsFrameError::NoError);
        assert(frameError(unrelated) == GraphicsFrameError::InvalidInput);
    }
}

/** Real encoded records retain coverage only when it identifies an existing raster grid. */
void storedSourceCoverageMustNameAnExistingRasterGrid()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const Storage storage;
    {
        GraphicsSampleComponent source;
        source.layout.reportedFormatName = "Two raster parts";
        for (std::size_t index = 0; index < 2; ++index)
        {
            auto& part = source.layout.parts.emplace_back();
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = GraphicsSampleExtent{4U, 1U};
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
            source.partBytes.push_back(storage.put<std::uint8_t>(0U, index * 16U, {10, 20, 30, 40}));
        }
        auto descriptor = named("raster");
        descriptor.rasterCoverage = GraphicsRasterCoverageReport{1U, Regions{
            {0, 0, 2, 1, State::Measured}, {2, 0, 2, 1, State::Unavailable}}};
        GraphicsFrameAssembler builder;
        builder.content().sourceComponents.push_back({descriptor, source, std::nullopt});
        const auto published = builder.publish();
        assert(published);
        const auto valid = write(published.value(), storage);
        const auto restored = read(valid, storage);
        assert(restored && errorOf(valid, storage) == GraphicsFrameError::NoError);
        const auto& original = *restored.value().firstSourceComponent();
        const auto& coverage = original.descriptor.rasterCoverage;
        assert(coverage && original.descriptor.id == "raster" && coverage->sourcePartIndex == 1U);
        assert(graphicsRasterCoverageAt(coverage->coverage, 0, 0) == State::Measured);
        assert(graphicsRasterCoverageAt(coverage->coverage, 3, 0) == State::Unavailable);
        assert(original.payload.partBytes.size() == 2U);
        assert(sameSamples(original.payload.partBytes[1], source.partBytes[1]));

        // Leave every other stored value, report geometry and the sample locations untouched.
        const auto regions = join({
            record(4U, {number(3U, 2), number(4U, 1), number(5U, 1)}),
            record(4U, {number(1U, 2), number(3U, 2), number(4U, 1), number(5U, 2)})});
        const auto report = [&](const int part) {
            return record(10U, {number(1U, 1), record(2U, {number(1U, part)}), regions});
        };
        const Bytes validReport = report(1), missingPartReport = report(2);
        auto invalid = valid;
        const auto found = std::search(invalid.begin(), invalid.end(), validReport.begin(), validReport.end());
        assert(found != invalid.end() && validReport.size() == missingPartReport.size());
        assert(std::search(found + validReport.size(), invalid.end(), validReport.begin(), validReport.end()) == invalid.end());
        std::copy(missingPartReport.begin(), missingPartReport.end(), found);
        assert(errorOf(invalid, storage) == GraphicsFrameError::InvalidInput);
        assert(read(invalid, storage).reason().find("the component has no such part") != std::string::npos);
    }
    {
        // Ordinary byte-only source with an existing encoded part but no row/column grid.
        GraphicsSampleComponent source;
        source.layout.reportedFormatName = "Encoded auxiliary";
        auto& part = source.layout.parts.emplace_back();
        part.kind = GraphicsSampleStorageKind::Encoded;
        part.encoding = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 42U, std::nullopt, "Example vendor"};
        source.partBytes.push_back(storage.put<std::uint8_t>(0U, 64U, {3, 1, 4, 1, 5}));
        GraphicsFrameAssembler builder;
        builder.content().sourceComponents.push_back({named("auxiliary"), source, std::nullopt});
        const auto published = builder.publish();
        assert(published);
        const Bytes valid = write(published.value(), storage);
        const auto restored = read(valid, storage);
        assert(restored && errorOf(valid, storage) == GraphicsFrameError::NoError);
        const auto& original = *restored.value().firstSourceComponent();
        assert(!original.descriptor.rasterCoverage && !original.payload.layout.extent
               && original.payload.layout.parts.size() == 1U && !original.payload.layout.parts.front().extent);
        assert(sameSamples(original.payload.partBytes.front(), source.partBytes.front()));

        // Add just the standalone-valid coverage report to the serialized normal resource.
        // The outer tagged field gets the new length; its original fields stay unchanged.
        constexpr std::size_t headerSize = 8U;
        assert(valid.size() > headerSize);
        const Bytes originalFields(valid.begin() + headerSize, valid.end());
        assert(field(20U, originalFields) == valid);
        const Bytes id = text(1U, "auxiliary");
        assert(originalFields.size() > id.size() && std::equal(id.begin(), id.end(), originalFields.begin()));
        const Bytes payload(originalFields.begin() + id.size(), originalFields.end());
        for (const auto& selector : {Bytes{}, record(2U, {})})
        {
            const Bytes report = record(10U, {number(1U, 1), selector, number(3U, 1)});
            const Bytes invalid = field(20U, join({id, report, payload}));
            assert(errorOf(invalid, storage) == GraphicsFrameError::InvalidInput);
            assert(read(invalid, storage).reason().find("the resource declares no grid of rows and columns") != std::string::npos);
        }
    }
}

/** A producer that reports coverage outside the contract learns it when it publishes, not from a reader. */
void publishRefusesInvalidRasterCoverage()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    using Report = GraphicsRasterCoverageReport;
    constexpr int kHeight = Report::kMaximumRegions;
    const Storage storage;
    const auto expect = [](GraphicsFrameAssembler& builder, const std::string& reason) {
        assert(builder.content().validationFailureReason() == reason);
        assert(builder.content().hasValidStructure() == reason.empty());
        const auto published = std::move(builder).publish();
        assert(static_cast<bool>(published) == reason.empty());
        assert(published || published.error() == GraphicsFrameError::InvalidInput);
    };
    const std::string regionRule = "regions must have a size and a known state and must not overlap, and there are at most 256";
    const std::string gridRule = "a region is outside the grid";

    // An image of 4 x 256 samples, and the component that has them.
    const auto image = [&](const std::optional<Report>& ofImage, const std::optional<Report>& ofComponent,
                           const std::string& reason) {
        GraphicsFrameAssembler builder;
        GraphicsSampleComponent source;
        source.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
        source.layout.extent = GraphicsSampleExtent{4U, kHeight};
        source.layout.parts.resize(1U);
        auto& part = source.layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = source.layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        source.partBytes.push_back(storage.put<std::uint8_t>(0U, 0U, std::vector<std::uint8_t>(4U * kHeight)));
        auto samples = named("image.samples");
        samples.rasterCoverage = ofComponent;
        builder.content().sourceComponents.push_back({samples, source, std::nullopt});
        GraphicsImage payload;
        payload.width = 4;
        payload.height = kHeight;
        payload.channels[0] = {"image.samples", 0U};
        auto descriptor = named("image");
        descriptor.rasterCoverage = ofImage;
        builder.content().images.push_back({descriptor, payload, std::nullopt});
        const std::string owner = ofImage ? "image resource=image" : "source-component resource=image.samples";
        expect(builder, reason.empty() ? reason : owner + " has an invalid raster coverage report: " + reason);
    };
    const GraphicsRasterCoverageRegion left{0, 0, 2, 2, State::Measured};
    constexpr auto kLast = std::numeric_limits<std::uint64_t>::max();
    Regions rows;
    for (std::uint32_t row = 0; row < Report::kMaximumRegions; ++row) rows.push_back({0, row, 1, 1, State::Measured});
    Regions tooMany = rows;
    tooMany.push_back({1, 0, 1, 1, State::Measured});
    const std::vector<std::pair<Regions, std::string>> cases{
        {{left, {2, 0, 2, 2, State::Unavailable}}, {}},
        {{}, {}},
        {rows, {}},
        {{{0, 0, 4, kHeight, State::Unavailable}}, {}},
        {{left, {1, 1, 2, 1, State::Unavailable}}, regionRule},
        {{left, {2, 0, 0, 2, State::Unavailable}}, regionRule},
        {{{0, 0, 2, 2, static_cast<State>(9)}}, regionRule},
        {tooMany, regionRule},
        {{{100, 0, 1, 1, State::Unavailable}}, gridRule},
        {{{3, 0, 2, 1, State::Unavailable}}, gridRule},
        {{{0, kHeight, 1, 1, State::Unavailable}}, gridRule},
        {{{0, 1, 1, kHeight, State::Unavailable}}, gridRule},
        {{{1, 0, kLast, 1, State::Unavailable}}, gridRule}};
    for (const auto& [regions, reason] : cases)
    {
        image(Report{std::nullopt, regions}, std::nullopt, reason);
        image(std::nullopt, Report{std::nullopt, regions}, reason);
        image(std::nullopt, Report{0U, regions}, reason);
    }
    image(std::nullopt, Report{1U, GraphicsCompleteRasterCoverage{}}, "the component has no such part");
    image(Report{0U, Regions{left}}, std::nullopt, "only an original source component has parts");

    // Two parts with grids of their own, and a component without one.
    const auto parts = [&](const Report& report, const std::string& reason) {
        GraphicsFrameAssembler builder;
        GraphicsSampleComponent source;
        source.layout.reportedFormatName = "Two grids";
        source.layout.parts.resize(2U);
        for (std::size_t index = 0U; index < 2U; ++index)
        {
            auto& part = source.layout.parts[index];
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = GraphicsSampleExtent{4U, index + 1U};
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
            source.partBytes.push_back(storage.put<std::uint8_t>(1U, 16U * index, std::vector<std::uint8_t>(4U * (index + 1U))));
        }
        auto descriptor = named("parts");
        descriptor.rasterCoverage = report;
        builder.content().sourceComponents.push_back({descriptor, source, std::nullopt});
        expect(builder, reason.empty() ? reason
                                       : "source-component resource=parts has an invalid raster coverage report: " + reason);
    };
    parts({1U, Regions{{0, 1, 4, 1, State::Unavailable}}}, {});
    parts({0U, Regions{{0, 1, 4, 1, State::Unavailable}}}, gridRule);
    parts({2U, Regions{}}, "the component has no such part");
    parts({std::nullopt, GraphicsCompleteRasterCoverage{}}, "the resource declares no grid of rows and columns");
}

/** Explicit normal coverage retains the same authority and physical sample spans. */
void rasterCoverageRoundTrip()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const Storage storage;
    const std::vector<std::uint8_t> rawBytes{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
    const std::vector<std::uint8_t> imageBytes{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    GraphicsSampleComponent source;
    source.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    source.layout.extent = GraphicsSampleExtent{5U, 2U};
    source.layout.source.sourceId = 0U;
    source.layout.parts.resize(1U);
    auto& part = source.layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = source.layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 40U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.source.partId = 0U;
    source.partBytes.push_back(storage.put<std::uint8_t>(0U, 0U, rawBytes));
    auto original = named("native");
    original.rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
        {0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable},
        {3, 0, 1, 1, State::Unknown}}};

    GraphicsFrameAssembler builder;
    auto& content = builder.content();
    content.sourceComponents.push_back({original, source, std::nullopt});
    const auto addImageWithOwnSamples = [&](const std::string_view, const std::size_t offset,
                                            const std::string_view sourceId) {
        GraphicsSampleComponent own;
        own.layout = source.layout;
        own.layout.source.sourceId = 0U;
        own.partBytes.push_back(storage.put<std::uint8_t>(0U, offset, imageBytes));
        const std::string componentId = std::string(sourceId);
        content.sourceComponents.push_back({named(componentId.c_str()), own, std::nullopt});
        GraphicsImage image;
        image.width = 5; image.height = 2;
        image.channels[0] = {componentId, 0U};
        return image;
    };
    GraphicsImage alias;
    alias.width = 5; alias.height = 2;
    alias.channels[0] = {"native", 0U};
    content.images.push_back({named("image"), alias, std::nullopt});

    auto derived = named("derived");
    derived.derivedFromSources.push_back({"native", 0U});
    derived.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
    content.images.push_back({derived, addImageWithOwnSamples("derived", 32U, "derived.samples"), std::nullopt});

    auto unknown = named("unknown");
    unknown.rasterCoverage = GraphicsRasterCoverageReport{};
    content.images.push_back({unknown, addImageWithOwnSamples("unknown", 64U, "unknown.samples"), std::nullopt});
    content.images.push_back({named("plain"), addImageWithOwnSamples("plain", 96U, "plain.samples"), std::nullopt});

    const auto built = builder.publish();
    assert(built && built.value().isValid());
    const auto encoded = write(built.value(), storage);
    const auto restored = read(encoded, storage);
    assert(restored && restored.value().isValid());
    const auto& frame = restored.value();
    assert(write(frame, storage) == encoded);
    assert(frame.sourceComponents().size() == 4U && frame.images().size() == 4U);
    const auto& raw = *frame.firstSourceComponent();
    assert(raw.payload.layout.format == source.layout.format);
    assert(raw.payload.layout.source.sourceId == 0U && raw.payload.layout.parts[0].source.partId == 0U);
    assert(std::equal(rawBytes.begin(), rawBytes.end(), raw.payload.partBytes[0].begin()));
    assert(raw.payload.partBytes[0].data() == imageBytesRef(frame, 0U).data());
    assert(raw.payload.partBytes[0].allocation() == imageBytesRef(frame, 0U).allocation());
    assert(!frame.firstImage()->descriptor.rasterCoverage);
    const auto coverage = frame.imageRasterCoverage("image");
    assert(coverage && coverage->resourceId == "native");
    assert(coverage->report == &*raw.descriptor.rasterCoverage && coverage->report->sourcePartIndex == 0U);
    const auto& regions = std::get<Regions>(coverage->report->coverage);
    std::vector<std::uint8_t> standalone;
    const auto written = writeGraphicsRasterCoverageRecord(raw.descriptor.rasterCoverage, standalone);
    assert(written && written.value() == standalone.size());
    const auto decoded = readGraphicsRasterCoverageRecord(standalone.data(), standalone.size());
    assert(decoded && decoded.value());
    assert(decoded.value()->sourcePartIndex == 0U);
    const auto& standaloneRegions = std::get<Regions>(decoded.value()->coverage);
    assert(standaloneRegions.size() == regions.size());
    assert(graphicsRasterCoverageAt(decoded.value()->coverage, 1, 1) == State::Measured);
    assert(graphicsRasterCoverageAt(decoded.value()->coverage, 2, 1) == State::Unavailable);
    assert(regions.size() == 3U);
    assert(graphicsRasterCoverageIsValid(coverage->report->coverage));
    assert(graphicsRasterCoverageAt(coverage->report->coverage, 1, 1) == State::Measured);
    assert(graphicsRasterCoverageAt(coverage->report->coverage, 2, 1) == State::Unavailable);
    assert(graphicsRasterCoverageAt(coverage->report->coverage, 3, 0) == State::Unknown);
    assert(graphicsRasterCoverageAt(coverage->report->coverage, 4, 1) == State::Unknown);
    assert(regions[0].column == 0U && regions[0].row == 0U && regions[0].width == 2U
        && regions[0].height == 2U && regions[0].state == State::Measured);
    assert(regions[1].column == 2U && regions[1].row == 0U && regions[1].width == 1U
        && regions[1].height == 2U && regions[1].state == State::Unavailable);
    assert(regions[2].column == 3U && regions[2].row == 0U && regions[2].width == 1U
        && regions[2].height == 1U && regions[2].state == State::Unknown);
    const auto complete = frame.imageRasterCoverage("derived");
    assert(complete && complete->resourceId == "derived" && !complete->report->sourcePartIndex);
    assert(std::holds_alternative<GraphicsCompleteRasterCoverage>(complete->report->coverage));
    assert(graphicsRasterCoverageIsValid(complete->report->coverage));
    const auto empty = frame.imageRasterCoverage("unknown");
    assert(empty && empty->resourceId == "unknown" && !empty->report->sourcePartIndex);
    assert(std::get<Regions>(empty->report->coverage).empty());
    assert(graphicsRasterCoverageIsValid(empty->report->coverage));
    assert(!frame.imageRasterCoverage("plain"));
    for (std::size_t index = 1U; index < frame.images().size(); ++index)
        assert(std::equal(imageBytes.begin(), imageBytes.end(), imageBytesRef(frame, index).begin()));
    std::size_t spans = 0U, bytes = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(frame, count);
    assert(spans == 4U && bytes == 42U);
}

/** The report and an evidenced standard layout are independent facts, including absence versus zero. */
void reportedAndStandardLayoutIdentitiesRoundTrip()
{
    const Storage storage;
    const GraphicsFormatIdentity vendorZero{GraphicsFormatAuthority::Vendor, 0U, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity vendorPart{GraphicsFormatAuthority::Vendor, 7U, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity mono16{GraphicsFormatAuthority::Pfnc, 0x01100007U, std::nullopt, {}};
    GraphicsSampleComponent unknown;
    unknown.layout.reportedFormatName = "SDK samples";
    unknown.layout.parts.resize(1U);
    unknown.partBytes.push_back(storage.put<std::uint8_t>(1U, 1U, {17, 29, 41}));
    const auto rasterLayout = [&] {
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{2U, 2U};
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
        part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
        return layout;
    };
    GraphicsSampleComponent vendor;
    vendor.layout = rasterLayout();
    vendor.layout.format = vendorZero;
    vendor.layout.standardLayoutFormat = mono16;
    vendor.layout.parts[0].format = vendorZero;
    vendor.partBytes.push_back(storage.put<std::uint8_t>(0U, 0U, {1, 2, 3, 4, 5, 6, 7, 8}));
    GraphicsSampleComponent partOnly;
    partOnly.layout = rasterLayout();
    partOnly.layout.parts[0].format = vendorPart;
    partOnly.layout.parts[0].standardLayoutFormat = mono16;
    partOnly.partBytes.push_back(storage.put<std::uint8_t>(0U, 16U, {8, 7, 6, 5, 4, 3, 2, 1}));

    const Bytes vendorZeroId = join({text(1U, "Vendor"), text(4U, "Example SDK")});
    const Bytes vendorPartId = join({text(1U, "Vendor"), number(2U, 7), text(4U, "Example SDK")});
    const Bytes standardId = join({text(1U, "PFNC"), number(2U, 0x01100007)});
    const auto extent = record(4U, {number(1U, 2), record(2U, {number(1U, 2)})});
    const auto rowLayout = record(5U, {record(2U, {number(1U, 32)})});
    const Bytes expectedUnknown = join({number(1U, 1), text(3U, "SDK samples"),
        record(6U, {number(3U, 3)})});
    const Bytes expectedVendor = join({number(1U, 1), field(2U, vendorZeroId), extent,
        record(6U, {field(1U, vendorZeroId), extent, rowLayout, number(7U, 1)}),
        field(7U, standardId)});
    const Bytes expectedPart = join({number(1U, 1), extent,
        record(6U, {field(1U, vendorPartId), extent, rowLayout, number(7U, 1), field(11U, standardId)})});
    for (const auto& entry : {std::make_pair(&unknown.layout, &expectedUnknown),
                              std::make_pair(&vendor.layout, &expectedVendor),
                              std::make_pair(&partOnly.layout, &expectedPart)})
    {
        Bytes written;
        assert(writeGraphicsSampleLayoutRecord(*entry.first, written) && written == *entry.second);
        const auto restored = readGraphicsSampleLayoutRecord(written.data(), written.size());
        assert(restored && restored.value().format == entry.first->format);
        assert(restored.value().standardLayoutFormat == entry.first->standardLayoutFormat);
        assert(restored.value().parts[0].format == entry.first->parts[0].format);
        assert(restored.value().parts[0].standardLayoutFormat == entry.first->parts[0].standardLayoutFormat);
    }

    GraphicsFrameAssembler builder;
    auto& content = builder.content();
    content.sourceComponents.push_back({named("unreported"), unknown, std::nullopt});
    content.sourceComponents.push_back({named("vendor"), vendor, std::nullopt});
    content.sourceComponents.push_back({named("part"), partOnly, std::nullopt});
    for (const auto* id : {"vendor", "part"})
    {
        GraphicsImage image;
        image.width = 2; image.height = 2;
        image.channels[0] = {id, 0U};
        content.images.push_back({named(id == std::string_view("vendor") ? "vendor-view" : "part-view"),
                                  image, std::nullopt});
    }
    const auto frame = builder.publish();
    assert(frame && frame.value().images().size() == 2U);
    const auto record = write(frame.value(), storage);
    const auto restored = read(record, storage);
    assert(restored && write(restored.value(), storage) == record);
    const auto sources = restored.value().sourceComponents();
    assert(!sources[0].payload.layout.format && !sources[0].payload.layout.standardLayoutFormat);
    assert(sources[1].payload.layout.format == vendorZero && sources[1].payload.layout.standardLayoutFormat == mono16);
    assert(!sources[2].payload.layout.format && sources[2].payload.layout.parts[0].format == vendorPart
        && sources[2].payload.layout.parts[0].standardLayoutFormat == mono16);
    assert(sameSamples(sources[0].payload.partBytes[0], unknown.partBytes[0]));
    for (std::size_t i = 0; i < 2U; ++i)
    {
        const auto& raw = sources[i + 1U].payload.partBytes[0];
        const auto bytes = imageBytesRef(restored.value(), i);
        assert(bytes.data() == raw.data() && bytes.allocation() == raw.allocation());
        assert(imageFormat(imageHandle(restored.value(), i)) == GraphicsPixelFormat::Mono16);
    }
    std::size_t spans = 0U, bytes = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; bytes += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(restored.value(), count);
    assert(spans == 3U && bytes == 19U);

    // Conflicting standard identities do not describe a standard format.
    auto conflict = vendor.layout;
    conflict.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    assert(graphics_frame_detail::registeredSourceFormat(conflict) == nullptr);
    conflict = vendor.layout;
    conflict.parts[0].standardLayoutFormat = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    assert(graphics_frame_detail::registeredSourceFormat(conflict) == nullptr);
}

/** A standard encoded image stores one byte stream, rather than imaginary pixel rows. */
void encodedSourceJpegAliasesRoundTrip()
{
    using namespace GraphicsJpegSourceFixture;
    const Storage original;
    GraphicsSampleComponent jpeg;
    jpeg.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
    jpeg.layout.extent = GraphicsSampleExtent{width, height};
    jpeg.layout.parts.resize(1U);
    jpeg.layout.parts[0].kind = GraphicsSampleStorageKind::Encoded;
    jpeg.layout.parts[0].encoding = jpeg.layout.format;
    const std::vector<std::uint8_t> encoded(bytes.begin(), bytes.end());
    jpeg.partBytes.push_back(original.put<std::uint8_t>(0U, 0U, encoded));
    GraphicsFrameAssembler builder;
    builder.content().sourceComponents.push_back({named("jpeg-source"), jpeg, std::nullopt});
    GraphicsImage image;
    image.width = width; image.height = height;
    image.channels[0] = {"jpeg-source", 0U};
    builder.content().images.push_back({named("image"), image, std::nullopt});
    const auto frame = builder.publish();
    assert(frame && imageBytesRef(frame.value(), 0).data() == jpeg.partBytes[0].data());

    // Independent golden record: the original standard payload type is NOT a
    // PFNC pixel ID, and only its actual encoded stream has a storage locator.
    const Bytes identity = join({text(1U, "GenTL.PayloadType"), number(2U, 5)});
    const Bytes layout = join({number(1U, 1), field(2U, identity),
        record(4U, {number(1U, 6), record(2U, {number(1U, 4)})}),
        record(6U, {number(3U, 2), field(9U, identity)})});
    const Bytes expected = join({
        record(16U, {text(1U, "image"), number(16U, 6), number(17U, 4),
            record(18U, {text(1U, "jpeg-source")})}),
        record(20U, {text(1U, "jpeg-source"), field(16U, layout),
            record(17U, {place(1U, 0, 0, bytes.size())})})});
    const Bytes actual = write(frame.value(), original);
    assert(actual == expected);

    const Storage relocated;
    const auto stream = relocated.put<std::uint8_t>(0U, 0U, encoded);
    const auto restored = read(actual, relocated);
    assert(restored && write(restored.value(), relocated) == expected);
    const auto& restoredImage = restored.value().firstImage()->payload;
    const auto& restoredSource = restored.value().firstSourceComponent()->payload;
    assert(restoredSource.layout.format == jpeg.layout.format);
    assert(restoredSource.layout.parts[0].encoding == jpeg.layout.parts[0].encoding);
    assert(!restoredSource.layout.parts[0].raster);
    const auto restoredBytes = imageBytesRef(restored.value(), 0);
    assert(restoredImage.width == width && restoredImage.height == height);
    assert(restoredBytes.data() == stream.data()
        && restoredBytes.data() == restoredSource.partBytes[0].data());
    assert(restoredBytes.allocation() == restoredSource.partBytes[0].allocation());
    assert(restoredBytes.size() == bytes.size()
        && std::memcmp(restoredBytes.data(), bytes.data(), bytes.size()) == 0);
    std::size_t spans = 0U, size = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; size += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(restored.value(), count);
    assert(spans == 1U && size == bytes.size());
}

/** A new backing returned by the record provider reconstructs both typed views without a duplicate request. */
void aliasRecordsRequestOnlyPhysicalParts()
{
    Storage original;
    const auto makeLayout = [](const std::uint64_t code, const std::uint64_t stride,
                               const GraphicsSampleByteOrder order) {
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, code, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{2U, 2U};
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride * 8U};
        part.byteOrder = order;
        return layout;
    };
    const auto mono = makeLayout(0x01080001U, 3U, GraphicsSampleByteOrder::NotApplicable);
    const auto height = makeLayout(0x012000BFU, 8U, GraphicsSampleByteOrder::LittleEndian);
    const auto word = makeLayout(0x01100007U, 4U, GraphicsSampleByteOrder::LittleEndian);
    const std::vector<std::uint8_t> wordBytes{1, 2, 3, 4, 5, 6, 7, 8};
    GraphicsFrameAssembler builder;
    auto& content = builder.content();
    GraphicsSampleComponent rawMono{mono, {original.put<std::uint8_t>(0U, 3U, {1, 2, 0xA1, 3, 4, 0xB2})}};
    const auto z = original.put<float>(1U, 12U, {1.5F, 2.0F, -999.0F, 3.5F});
    GraphicsSampleComponent rawZ{height, {GraphicsFrameAssembler::asBytes(z)}};
    content.sourceComponents.push_back({named("mono-source"), rawMono, std::nullopt});
    content.sourceComponents.push_back({named("z-source"), rawZ, std::nullopt});
    GraphicsSampleComponent rawWord{word, {original.put<std::uint8_t>(0U, 64U, wordBytes)}};
    content.sourceComponents.push_back({named("word-source"), rawWord, std::nullopt});
    GraphicsImage image;
    image.width = 2; image.height = 2;
    image.channels[0] = {"mono-source", 0U};
    content.images.push_back({named("image"), image, std::nullopt});
    GraphicsImage wordImage;
    wordImage.width = 2; wordImage.height = 2;
    wordImage.channels[0] = {"word-source", 0U};
    content.images.push_back({named("word-image"), wordImage, std::nullopt});
    RangeFrame range;
    range.width = 2; range.height = 2;
    range.z = {{"z-source", 0U}, 2.0, 10.0, -999.0, {}};
    content.ranges.push_back({named("range"), range, std::nullopt});
    const auto frame = builder.publish();
    assert(frame);

    struct CountedStorage final : GraphicsSampleLocator, GraphicsSampleProvider
    {
        const Storage& storage;
        mutable std::size_t calls = 0U, bytes = 0U;
        explicit CountedStorage(const Storage& value) : storage(value) {}
        GraphicsResult<GraphicsStoragePlace> locate(const void* data, std::size_t size, std::size_t alignment) const noexcept override
        {
            ++calls; bytes += size;
            assert(alignment == 1U); // A part is bytes. Only a view of them can need more.
            return storage.locate(data, size, alignment);
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
            const GraphicsStoragePlace& place, std::uint64_t size, std::size_t alignment) const noexcept override
        {
            ++calls; bytes += static_cast<std::size_t>(size);
            assert(alignment == 1U); // A part is bytes. Only a view of them can need more.
            return storage.samples(place, size, alignment);
        }
    };
    CountedStorage writer(original);
    const Bytes record = write(frame.value(), writer);
    assert(writer.calls == 3U && writer.bytes == 30U);

    Storage relocated;
    relocated.put<std::uint8_t>(0U, 3U, {1, 2, 0xA1, 3, 4, 0xB2});
    relocated.put<float>(1U, 12U, {1.5F, 2.0F, -999.0F, 3.5F});
    relocated.put<std::uint8_t>(0U, 64U, wordBytes);
    CountedStorage receiver(relocated);
    assert(checkGraphicsFrameRecord(record.data(), record.size(), receiver, GraphicsFrameContext::local())
           == GraphicsFrameError::NoError);
    assert(receiver.calls == 3U && receiver.bytes == 30U);
    receiver.calls = receiver.bytes = 0U;
    const auto restored = read(record, receiver);
    assert(restored && receiver.calls == 3U && receiver.bytes == 30U);
    const auto& readImage = imageBytesRef(restored.value(), 0);
    const GraphicsRangeReader readRange(GraphicsRangeHandle(restored.value(), restored.value().ranges()[0]));
    const auto sources = restored.value().sourceComponents();
    assert(readImage.data() != original.blocks[0].data() + 3U);
    assert(readImage.data() == relocated.blocks[0].data() + 3U);
    assert(sameSamples(readImage, sources[0].payload.partBytes[0]));
    assert(readImage[2] == 0xA1 && readImage[5] == 0xB2);
    assert(static_cast<const void*>(sources[1].payload.partBytes[0].data()) != z.data());
    const auto heightAt = [&](const int column, const int row) {
        return readRange.value(RangeFrameChannel::Range, column, row, GraphicsLengthUnit::Unspecified);
    };
    assert(heightAt(0, 0) == 13.0 && !heightAt(0, 1) && heightAt(1, 1) == 17.0);
    const auto restoredWord = imageBytesRef(restored.value(), 1);
    assert(restoredWord.data() == relocated.blocks[0].data() + 64U);
    assert(restoredWord.data() == sources[2].payload.partBytes[0].data());
    assert(restoredWord.allocation() == sources[2].payload.partBytes[0].allocation());
    assert(reinterpret_cast<std::uintptr_t>(restoredWord.data()) % alignof(std::uint16_t) == 0U);
    assert(std::equal(wordBytes.begin(), wordBytes.end(), restoredWord.begin()));
    assert(write(restored.value(), relocated) == record);

    GraphicsFrameAssembler moved;
    moved.revise(frame.value());
    auto remap = [&](auto& span, std::size_t alignment, std::size_t) {
        if (span.empty()) return;
        using Sample = typename std::decay_t<decltype(span)>::value_type;
        const auto place = original.locate(span.data(), span.sizeBytes(), alignment);
        assert(place);
        const auto replacement = relocated.samples(place.value(), span.sizeBytes(), alignment);
        assert(replacement);
        span = GraphicsFrameAssembler::slice<Sample>(replacement.value(), 0U, span.size()).value();
    };
    graphics_frame_detail::forEachSpanMutable(moved.content(), remap);
    const auto movedFrame = moved.publish();
    assert(movedFrame && imageBytesRef(movedFrame.value(), 0).data() == readImage.data());
    assert(movedFrame.value().sourceComponents()[1].payload.partBytes[0].data() == sources[1].payload.partBytes[0].data());
    assert(imageBytesRef(movedFrame.value(), 1).data() == restoredWord.data());
}

/** Each normal high-depth color format resolves the original physical samples
 * once, including a relocated provider and the exact row padding.
 */
void highDepthColorAliasesRoundTrip()
{
    constexpr int width = 3, height = 2;
    for (const auto& fixture : GraphicsStandardHighDepthColorFixture::cases)
    {
        const int storedBits = fixture.bitPacked ? fixture.bits : 16;
        const int active = (width * fixture.channels * storedBits + 7) / 8;
        const int stride = active + 2;
        std::vector<std::uint8_t> bytes(stride * height, 0xA5U);
        for (int y = 0; y < height; ++y)
        {
            auto* row = bytes.data() + y * stride;
            std::fill(row, row + active, std::uint8_t{0});
            for (int component = 0; component < width * fixture.channels; ++component)
            {
                const auto code = (1U << (fixture.bits - 2)) + 7U * component + 3U * y;
                for (int bit = 0; bit < fixture.bits; ++bit)
                    if ((code & (1U << bit)) != 0U)
                        row[(component * storedBits + bit) / 8U] |=
                            static_cast<std::uint8_t>(1U << ((component * storedBits + bit) % 8U));
            }
        }
        const Storage original, relocated;
        const auto samples = original.put<std::uint8_t>(0U, 16U, bytes);
        const auto moved = relocated.put<std::uint8_t>(0U, 16U, bytes);
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, fixture.code, 4U, {}};
        layout.extent = GraphicsSampleExtent{width, height};
        layout.parts.resize(1U);
        auto& part = layout.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(stride) * 8U};
        part.byteOrder = fixture.bitPacked ? GraphicsSampleByteOrder::NotApplicable : GraphicsSampleByteOrder::LittleEndian;
        part.bitOrder = fixture.bitPacked ? GraphicsSampleBitOrder::LeastSignificantFirst : GraphicsSampleBitOrder::NotApplicable;
        assert(graphics_frame_detail::registeredSourceFormat(layout) != nullptr);
        GraphicsFrameAssembler builder;
        builder.content().sourceComponents.push_back({
            named("original"), GraphicsSampleComponent{layout, {samples}}, std::nullopt});
        GraphicsImage image;
        image.width = width; image.height = height;
        for (int channel = 0; channel < fixture.channels; ++channel)
            image.channels[static_cast<std::size_t>(channel)] = {"original", static_cast<std::uint32_t>(channel)};
        builder.content().images.push_back({named("view"), image, std::nullopt});
        const auto frame = builder.publish();
        assert(frame && imageBytesRef(frame.value(), 0).data() == samples.data());
        const auto record = write(frame.value(), original);
        const auto restored = read(record, relocated);
        assert(restored);
        const auto& source = restored.value().firstSourceComponent()->payload;
        const auto& view = restored.value().firstImage()->payload;
        assert(source.layout.format == layout.format && source.layout.parts[0].raster->rowStrideBits == part.raster->rowStrideBits);
        assert(view.width == width && view.height == height);
        assert(imageFormat(imageHandle(restored.value())) == fixture.format);
        const auto viewBytes = imageBytesRef(restored.value(), 0);
        assert(viewBytes.data() == source.partBytes[0].data() && viewBytes.data() == moved.data());
        assert(viewBytes.data() != samples.data() && viewBytes.allocation() == source.partBytes[0].allocation());
        assert(std::memcmp(viewBytes.data(), bytes.data(), bytes.size()) == 0);
        std::size_t spans = 0U, size = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; size += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(restored.value(), count);
        assert(spans == 1U && size == bytes.size());
        assert(write(restored.value(), relocated) == record);
    }
}

void wideMonoAliasesRoundTrip()
{
    using namespace GraphicsStandardWideMonoSourceFixture;
    for (const auto& fixture : cases)
    {
        const auto raw = bytes(fixture);
        const Storage original, relocated;
        const auto samples = original.put<std::uint8_t>(0U, 16U, raw);
        const auto moved = relocated.put<std::uint8_t>(0U, 16U, raw);
        auto descriptor = layout(fixture.code);
        descriptor.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, fixture.code, 4U, {}};
        assert(graphics_frame_detail::registeredSourceFormat(descriptor) != nullptr);
        GraphicsFrameAssembler assembler;
        assembler.content().sourceComponents.push_back({
            named("original"), GraphicsSampleComponent{descriptor, {samples}}, std::nullopt});
        GraphicsImage image;
        image.width = width; image.height = height;
        image.channels[0] = {"original", 0U};
        assembler.content().images.push_back({named("view"), image, std::nullopt});
        const auto frame = assembler.publish();
        assert(frame && imageBytesRef(frame.value(), 0).data() == samples.data());
        const auto recordBytes = write(frame.value(), original);
        const auto restored = read(recordBytes, relocated);
        assert(restored);
        const auto& source = restored.value().firstSourceComponent()->payload;
        const auto& view = restored.value().firstImage()->payload;
        assert(source.layout.format == descriptor.format && source.layout.parts[0].byteOrder == nativeOrder());
        assert(view.width == width && view.height == height);
        assert(imageFormat(imageHandle(restored.value())) == fixture.format);
        const auto viewBytes = imageBytesRef(restored.value(), 0);
        assert(viewBytes.data() == source.partBytes[0].data() && viewBytes.data() == moved.data());
        assert(viewBytes.data() != samples.data() && viewBytes.allocation() == source.partBytes[0].allocation());
        assert(std::memcmp(viewBytes.data(), raw.data(), raw.size()) == 0);
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(restored.value(), count);
        assert(spans == 1U && readable == raw.size());
        assert(write(restored.value(), relocated) == recordBytes);
    }
}

void ycbcr422AliasesRoundTrip()
{
    using namespace GraphicsStandardYcbcr422SourceFixture;
    for (const auto& fixture : cases)
    {
        const auto raw = bytes(fixture);
        const Storage original, relocated;
        const auto samples = original.put<std::uint8_t>(0U, 16U, raw);
        const auto moved = relocated.put<std::uint8_t>(0U, 16U, raw);
        auto descriptor = layout(fixture.code);
        descriptor.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, fixture.code, 4U, {}};
        assert(graphics_frame_detail::registeredSourceFormat(descriptor) != nullptr);
        GraphicsFrameAssembler assembler;
        assembler.content().sourceComponents.push_back({
            named("original"), GraphicsSampleComponent{descriptor, {samples}}, std::nullopt});
        GraphicsImage image;
        image.width = width; image.height = height;
        for (std::uint32_t channel = 0U; channel < 3U; ++channel) image.channels[channel] = {"original", channel};
        assembler.content().images.push_back({named("view"), image, std::nullopt});
        const auto frame = assembler.publish();
        assert(frame && imageBytesRef(frame.value(), 0).data() == samples.data());
        const auto record = write(frame.value(), original);
        const auto restored = read(record, relocated);
        assert(restored);
        const auto& source = restored.value().firstSourceComponent()->payload;
        const auto& view = restored.value().firstImage()->payload;
        assert(source.layout.format == descriptor.format && source.layout.parts[0].raster->rowStrideBits == stride * 8U);
        assert(view.width == width && view.height == height);
        assert(imageFormat(imageHandle(restored.value())) == fixture.format);
        const auto viewBytes = imageBytesRef(restored.value(), 0);
        assert(viewBytes.data() == source.partBytes[0].data() && viewBytes.data() == moved.data());
        assert(viewBytes.data() != samples.data() && viewBytes.allocation() == source.partBytes[0].allocation());
        assert(std::memcmp(viewBytes.data(), raw.data(), raw.size()) == 0);
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(restored.value(), count);
        assert(spans == 1U && readable == raw.size());
        assert(write(restored.value(), relocated) == record);
    }
}

void mono1pAliasRoundTrip()
{
    using namespace GraphicsStandardMono1pSourceFixture;
    for (const int stride : strides)
    {
        const auto raw = bytes(stride);
        const Storage original, relocated;
        const auto samples = original.put<std::uint8_t>(0U, 16U, raw);
        const auto moved = relocated.put<std::uint8_t>(0U, 16U, raw);
        auto descriptor = layout(stride);
        descriptor.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, code, 4U, {}};
        assert(graphics_frame_detail::registeredSourceFormat(descriptor) != nullptr);
        GraphicsFrameAssembler assembler;
        assembler.content().sourceComponents.push_back({
            named("original"), GraphicsSampleComponent{descriptor, {samples}}, std::nullopt});
        GraphicsImage image;
        image.width = width; image.height = height;
        image.channels[0] = {"original", 0U};
        assembler.content().images.push_back({named("view"), image, std::nullopt});
        const auto frame = assembler.publish();
        assert(frame && imageBytesRef(frame.value(), 0).data() == samples.data());
        const auto record = write(frame.value(), original);
        const auto restored = read(record, relocated);
        assert(restored);
        const auto& source = restored.value().firstSourceComponent()->payload;
        const auto& view = restored.value().firstImage()->payload;
        assert(source.layout.format == descriptor.format && source.layout.parts[0].raster->rowStrideBits == stride * 8U);
        assert(view.width == width && view.height == height);
        assert(imageFormat(imageHandle(restored.value())) == GraphicsPixelFormat::Mono1p);
        const auto viewBytes = imageBytesRef(restored.value(), 0);
        assert(viewBytes.data() == source.partBytes[0].data() && viewBytes.data() == moved.data());
        assert(viewBytes.data() != samples.data() && viewBytes.allocation() == source.partBytes[0].allocation());
        assert(std::memcmp(viewBytes.data(), raw.data(), raw.size()) == 0);
        std::size_t spans = 0U, readable = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
        };
        graphics_frame_detail::forEachSpan(restored.value(), count);
        assert(spans == 1U && readable == raw.size());
        assert(write(restored.value(), relocated) == record);
    }
}

void rgb8a32AliasRoundTrip()
{
    using namespace GraphicsStandardRgbAlignedSourceFixture;
    const auto raw = bytes();
    const Storage original, relocated;
    const auto samples = original.put<std::uint8_t>(0U, 16U, raw);
    const auto moved = relocated.put<std::uint8_t>(0U, 16U, raw);
    auto descriptor = layout();
    descriptor.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, rgbCode, 4U, {}};
    assert(graphics_frame_detail::registeredSourceFormat(descriptor) != nullptr);
    GraphicsFrameAssembler assembler;
    assembler.content().sourceComponents.push_back({
        named("original"), GraphicsSampleComponent{descriptor, {samples}}, std::nullopt});
    GraphicsImage image;
    image.width = width; image.height = height;
    for (std::uint32_t channel = 0U; channel < 3U; ++channel) image.channels[channel] = {"original", channel};
    assembler.content().images.push_back({named("view"), image, std::nullopt});
    const auto frame = assembler.publish();
    assert(frame && imageBytesRef(frame.value(), 0).data() == samples.data());
    const auto record = write(frame.value(), original);
    const auto restored = read(record, relocated);
    assert(restored);
    const auto& source = restored.value().firstSourceComponent()->payload;
    const auto& view = restored.value().firstImage()->payload;
    assert(source.layout.format == descriptor.format && source.layout.parts[0].raster->rowStrideBits == stride * 8U);
    assert(view.width == width && view.height == height);
    assert(imageFormat(imageHandle(restored.value())) == GraphicsPixelFormat::RGB8a32);
    const auto viewBytes = imageBytesRef(restored.value(), 0);
    assert(viewBytes.data() == source.partBytes[0].data() && viewBytes.data() == moved.data());
    assert(viewBytes.data() != samples.data() && viewBytes.allocation() == source.partBytes[0].allocation());
    assert(std::memcmp(viewBytes.data(), raw.data(), raw.size()) == 0);
    std::size_t spans = 0U, readable = 0U;
    auto count = [&](const auto& span, std::size_t, std::size_t) {
        if (!span.empty()) { ++spans; readable += span.sizeBytes(); }
    };
    graphics_frame_detail::forEachSpan(restored.value(), count);
    assert(spans == 1U && readable == raw.size());
    assert(write(restored.value(), relocated) == record);
}

/** Converted presentation bytes are separate from original packed samples and retain explicit provenance. */
void derivedSourcesRemainDistinctThroughFrameRecords()
{
    const Storage storage;
    GraphicsSampleComponent original;
    original.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x010C0047U, std::nullopt, {}};
    original.layout.extent = GraphicsSampleExtent{2U, 1U};
    original.layout.parts.resize(1U);
    auto& part = original.layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = original.layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 24U};
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    original.partBytes.push_back(storage.put<std::uint8_t>(0U, 0U, {0x12, 0x50, 0x34}));

    GraphicsSampleComponent decoded;
    decoded.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01100007U, std::nullopt, {}};
    decoded.layout.extent = GraphicsSampleExtent{2U, 1U};
    decoded.layout.parts.resize(1U);
    auto& decodedPart = decoded.layout.parts[0];
    decodedPart.kind = GraphicsSampleStorageKind::Raster;
    decodedPart.extent = decoded.layout.extent;
    decodedPart.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
    decodedPart.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    decoded.partBytes.push_back(GraphicsFrameAssembler::asBytes(
        storage.put<std::uint16_t>(1U, 0U, {0x012, 0x345})));

    GraphicsImage image;
    image.width = 2; image.height = 1;
    image.channels[0] = {"decoded.samples", 0U};
    image.significantBits = 12U;
    auto descriptor = named("decoded");
    descriptor.derivedFromSources.push_back({"packed", 0U});
    GraphicsFrameAssembler assembler;
    assembler.content().sourceComponents.push_back({named("packed"), original, std::nullopt});
    assembler.content().sourceComponents.push_back({named("decoded.samples"), decoded, std::nullopt});
    assembler.content().images.push_back({descriptor, image, std::nullopt});
    const auto frame = assembler.publish();
    assert(frame);
    const auto bytes = write(frame.value(), storage);
    const auto restored = read(bytes, storage);
    assert(restored && errorOf(bytes, storage) == GraphicsFrameError::NoError && write(restored.value(), storage) == bytes);
    const auto& resource = *restored.value().firstImage();
    const auto& source = *restored.value().firstSourceComponent();
    assert(resource.descriptor.derivedFromSources.size() == 1U);
    assert(resource.payload.significantBits == 12U);
    assert(resource.descriptor.derivedFromSources[0].sourceComponentId == source.descriptor.id
           && resource.descriptor.derivedFromSources[0].partIndex == 0U);
    assert(source.payload.layout.format == original.layout.format && sameSamples(source.payload.partBytes[0], original.partBytes[0]));
    const auto imageData = imageBytesRef(restored.value(), 0);
    assert(imageData.data() != source.payload.partBytes[0].data());
    assert(sameSamples(imageData, restored.value().sourceComponents()[1].payload.partBytes[0]));
    auto samples = GraphicsFrameAssembler::slice<std::uint16_t>(imageData, 0U, 2U);
    assert(samples && samples.value()[0] == 0x012 && samples.value()[1] == 0x345);
    Bytes relations;
    assert(writeGraphicsSourceReferencesRecord(resource.descriptor.derivedFromSources, relations));
    const auto relation = readGraphicsSourceReferencesRecord(relations.data(), relations.size());
    assert(relation && relation.value().size() == 1U && relation.value()[0].partIndex == 0U);
}

/** A valid byte-only coordinate source has no typed alignment requirement until a Range is declared. */
void rawOnlySourceRecordDoesNotRequirePotentialTypeAlignment()
{
    Storage storage;
    GraphicsSampleComponent original;
    original.layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x012000BFU, std::nullopt, {}};
    original.layout.extent = GraphicsSampleExtent{2U, 1U};
    original.layout.parts.resize(1U);
    auto& part = original.layout.parts[0];
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = original.layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 64U};
    part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    const std::vector<float> values{1.5F, -2.0F};
    std::vector<std::uint8_t> bytes(sizeof(float) * values.size());
    std::memcpy(bytes.data(), values.data(), bytes.size());
    original.partBytes.push_back(storage.put<std::uint8_t>(0U, 1U, bytes));
    GraphicsFrameAssembler assembler;
    assembler.content().sourceComponents.push_back({named("unaligned-raw"), original, std::nullopt});
    const auto frame = assembler.publish();
    assert(frame && !frame.value().hasRangeFrame());
    const auto record = write(frame.value(), storage); // an unaligned typed request would refuse the locator
    const auto restored = read(record, storage);
    assert(restored && restored.value().hasSourceComponents() && !restored.value().hasRangeFrame());
    assert(sameSamples(restored.value().firstSourceComponent()->payload.partBytes[0], original.partBytes[0]));
}

void smallFrameHasFewBytes()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    addStoredMonoImage(builder, "i", storage.put<std::uint8_t>(0U, 0U, {42}));
    assert(write(std::move(builder).publish().value(), storage) == smallRecord());
    assert(errorOf(smallRecord(), storage) == GraphicsFrameError::NoError);
}

/**
 * A version that knows a format reads the image of one that did not. The record is the same except for the code of the
 * format, which stands for the version of the reader.
 */
void imageOfAFormatThatALaterVersionKnows()
{
    constexpr std::int64_t kUnknown = 0x0220FFFF;
    constexpr std::int64_t kRgb10p32 = 0x0220001D;
    constexpr std::int64_t kCoordinatesAc8 = 0x021000B4;
    const Storage storage;
    const std::uint32_t pixel = 100U | 500U << 10U | 900U << 20U;
    (void)storage.put<std::uint32_t>(0U, 0U, {pixel, pixel});
    const auto frameRecord = [](const std::int64_t code, const int significantBits, const Bytes& mark) {
        const Bytes extent = record(4U, {number(1U, 2), record(2U, {number(1U, 1)})});
        const Bytes layout = join({
            number(1U, 1), record(2U, {text(1U, "PFNC"), number(2U, code)}), extent,
            record(6U, {extent, record(5U, {record(2U, {number(1U, 64)})}), number(7U, 1)})});
        return join({
            record(16U, {text(1U, "i"), number(16U, 2), number(17U, 1), record(18U, {text(1U, "original")}),
                         significantBits != 0 ? number(23U, significantBits) : Bytes{}, mark}),
            record(20U, {text(1U, "original"), field(16U, layout), record(17U, {place(1U, 0, 0, 8)})})});
    };
    const Bytes mark = number(26U, 1);

    // What the producer stores. 12 bits are accepted, because nothing contradicts them yet.
    for (const int bits : {0, 10, 12})
    {
        const Bytes stored = frameRecord(kUnknown, bits, mark);
        assert(errorOf(stored, storage) == GraphicsFrameError::NoError);
        const GraphicsFrame kept = read(stored, storage).value();
        assert(kept.firstImage()->payload.channelsUnknown && !kept.firstImage()->payload.channels[1]);
        assert(!GraphicsImageReader(GraphicsImageHandle(kept, *kept.firstImage())).isValid());
        assert(write(kept, storage) == stored);

        const Bytes later = frameRecord(kRgb10p32, bits, mark);
        assert(errorOf(later, storage) == GraphicsFrameError::NoError);
        const GraphicsFrame frame = read(later, storage).value();
        const GraphicsImage& image = frame.firstImage()->payload;
        assert(!image.channelsUnknown && image.significantBits == (bits == 12 ? 0 : bits));
        const double expected[] = {100.0, 500.0, 900.0};
        for (std::size_t channel = 0U; channel < 3U; ++channel)
            assert(frame.read(image.channels[channel]).value(1, 0) == expected[channel]);
        assert(!image.channels[3] && GraphicsImageReader(GraphicsImageHandle(frame, *frame.firstImage())).isValid());
        // The names of the channels are stored from now on.
        const GraphicsFrame again = read(write(frame, storage), storage).value();
        assert(again.firstImage()->payload.channels == image.channels && !again.firstImage()->payload.channelsUnknown);
    }

    // Channels that do not make up a picture stay unnamed. One of them alone would show a wrong picture.
    const Bytes noPicture = frameRecord(kCoordinatesAc8, 12, mark);
    assert(errorOf(noPicture, storage) == GraphicsFrameError::NoError);
    const GraphicsFrame kept = read(noPicture, storage).value();
    assert(kept.firstImage()->payload.channelsUnknown && !kept.firstImage()->payload.channels[1]);
    assert(!GraphicsImageReader(GraphicsImageHandle(kept, *kept.firstImage())).isValid());
    assert(write(kept, storage) == noPicture);

    // An image without the mark means the one channel that it names, also in a record from before the mark existed.
    const GraphicsFrame red = read(frameRecord(kRgb10p32, 10, {}), storage).value();
    assert(!red.firstImage()->payload.channelsUnknown && !red.firstImage()->payload.channels[1]);
    assert(red.read(red.firstImage()->payload.channels[0]).value(0, 0) == 100.0);
    assert(errorOf(frameRecord(kUnknown, 12, {}), storage) == GraphicsFrameError::NoError);

    assert(errorOf(frameRecord(kUnknown, 0, number(26U, 2)), storage) == GraphicsFrameError::InvalidInput);
    const Bytes twoChannels = join({
        record(16U, {text(1U, "i"), number(16U, 1), number(17U, 1), record(18U, {text(1U, "i.samples")}),
                     record(19U, {text(1U, "i.samples"), number(2U, 1)}), mark}),
        mono8SourceRecord("i.samples", 1, 1, 0, 0, 1)});
    assert(errorOf(twoChannels, storage) == GraphicsFrameError::InvalidInput);
}

/** A record of a later version gives the frame that this version knows. */
void laterFieldsAreSkipped()
{
    const Storage storage;
    const auto later = [](const std::uint32_t id) { return record(id, {text(1U, "later"), number(9U, 1)}); };
    const Bytes image = record(16U, {
        // Resource fields 9 and 10 carry relations and coverage. Use a still
        // unassigned tag between the descriptor and payload fields,
        // preserving the record's ascending tag order.
        text(1U, "i"), record(7U, {number(3U, 1), later(14U)}), later(12U),
        number(16U, 1), number(17U, 1), record(18U, {text(1U, "i.samples")}), later(27U)});
    const Bytes source = mono8SourceRecord("i.samples", 1, 1, 0, 0, 1);
    const Bytes bytes = join({
        record(5U, {text(1U, "Gain"), reals(5U, {2.0}), later(7U)}), later(8U), image, source,
        later(21U), later(900U)});
    const auto result = read(bytes, storage);
    assert(result && result.value().metadata().attributes.find("Gain")->real == 2.0);
    assert(write(result.value(), storage) == join({
        record(5U, {text(1U, "Gain"), reals(5U, {2.0})}),
        record(16U, {text(1U, "i"), record(7U, {number(3U, 1)}), number(16U, 1), number(17U, 1),
                     record(18U, {text(1U, "i.samples")})}),
        source}));

    // Kinds of information that this version does not know pass through; layouts that it cannot read do not.
    const auto withCapture = [&source](const Bytes& captureFields) {
        return join({record(16U, {text(1U, "i"), field(7U, captureFields), number(16U, 1), number(17U, 1),
                                  record(18U, {text(1U, "i.samples")})}),
                     source});
    };
    const Bytes unknownKinds = withCapture(join({number(3U, 200), number(4U, 201)}));
    assert(write(read(unknownKinds, storage).value(), storage) == unknownKinds);
    const Bytes unsupportedLayout = record(20U, {text(1U, "s"), field(16U, number(1U, 2))});
    assert(errorOf(unsupportedLayout, storage) == GraphicsFrameError::InvalidInput);
}

/** What a device did not report stays different from a reported zero. */
void unreportedFactsStayUnreported()
{
    const Storage storage;
    const auto captures = GraphicsCaptureFixture::unreportedAndZero();
    for (std::size_t index = 0; index < captures.size(); ++index)
    {
        GraphicsFrameAssembler builder;
        addStoredMonoImage(builder, "i", storage.put<std::uint8_t>(0U, 0U, {42}));
        builder.content().images.back().descriptor.capture = captures[index];
        const auto result = read(write(std::move(builder).publish().value(), storage), storage);
        assert(result);
        const auto& kept = result.value().images().front().descriptor.capture;
        for (std::size_t other = 0; other < captures.size(); ++other) assert(same(kept, captures[other]) == (index == other));
    }
}

void contradictingNumbersAreRefused()
{
    const Storage storage;
    const auto error = [&storage](const Bytes& invalid) {
        return errorOf(join({
            record(17U, {text(1U, "r"), number(16U, 1), number(17U, 1),
                         record(19U, {record(1U, {text(1U, "s")}), reals(2U, {1.0}), record(4U, {invalid})}),
                         reals(21U, {1.0}), reals(22U, {1.0})}),
            record(20U, {text(1U, "s"), field(16U, mono8Layout(1, 1)), record(17U, {place(1U, 0, 1, 1)})})}), storage);
    };
    assert(error(number(1U, 7)) == GraphicsFrameError::NoError && error({}) == GraphicsFrameError::NoError);
    assert(error(join({number(1U, 7), number(2U, -7)})) == GraphicsFrameError::InvalidInput);
    assert(error(join({number(1U, 7), reals(3U, {0.5})})) == GraphicsFrameError::InvalidInput);
    assert(error(join({number(2U, -7), reals(3U, {0.5})})) == GraphicsFrameError::InvalidInput);
}

void damagedRecordsAreRefused()
{
    const Storage storage;
    const auto refused = [&storage](const Bytes& bytes) { return errorOf(bytes, storage) == GraphicsFrameError::InvalidInput; };
    const auto source = [](const Bytes& samples) {
        return record(20U, {text(1U, "i.samples"), field(16U, mono8Layout(4, 1)), record(17U, {samples})});
    };
    const auto image = [](const std::int64_t width = 4, const std::int64_t height = 1, const Bytes& extra = {}) {
        return record(16U, {text(1U, "i"), extra, number(16U, width), number(17U, height),
                            record(18U, {text(1U, "i.samples")})});
    };
    const auto frame = [&source, &image](const Bytes& samples) { return join({image(), source(samples)}); };
    constexpr std::int64_t maximum = (std::numeric_limits<std::int64_t>::max)();
    assert(errorOf(frame(place(1U, 0, 0, 4)), storage) == GraphicsFrameError::NoError);
    assert(refused({}));
    assert(refused(text(1U, "a source without a resource")));
    assert(refused(join({frame(place(1U, 0, 0, 4)), frame(place(1U, 0, 0, 4))}))); // the same id twice
    assert(refused(join({record(16U, {number(16U, 1), number(17U, 1), record(18U, {text(1U, "i.samples")})}),
                         source(place(1U, 0, 0, 1))})));
    assert(refused(join({image(1, 1), record(20U, {text(1U, "i.samples"), field(16U, mono8Layout(1, 1))})})));
    assert(errorOf(frame(place(1U, 0, 0, 3)), storage) == GraphicsFrameError::NoError);
    assert(refused(frame(place(1U, 2, 0, 4))));
    assert(refused(frame(place(1U, 0, 1021, 4))));
    assert(refused(frame(place(1U, 0, -2, 4))));
    assert(refused(frame(place(1U, 0, maximum, 4))));
    assert(refused(frame(place(1U, 0, 0, -1))));
    assert(refused(frame(place(1U, 0, 0, maximum))));
    assert(refused(frame(place(1U, std::int64_t{1} << 32U, 0, 4))));
    assert(refused(join({image(-4, 1), source(place(1U, 0, 0, 4))})));
    assert(refused(join({image(4, -4), source(place(1U, 0, 0, 4))})));
    assert(refused(join({image(0x7FFFFFFF, 1), source(place(1U, 0, 0, 4))})));
    assert(refused(join({record(16U, {text(1U, "i"), number(16U, 1), number(17U, 1)}),
                         source(place(1U, 0, 0, 1))})));
    assert(refused(join({number(7U, 32), smallRecord()}))); // an unknown component of a file
    assert(refused(join({text(1U, "\xC0\xAF"), smallRecord()})));

    // A Range of one sample whose coordinates are channels of a component with samples of @p bytes.
    const auto range = [](const std::int64_t width = 1, const std::int64_t coordinates = 3, const char* const source = "s",
                          const Bytes& bytes = place(1U, 0, 32, 12)) {
        Bytes layout = join({number(1U, 1), record(4U, {number(1U, 1), record(2U, {number(1U, 1)})}), record(6U, {number(3U, 3)})});
        Bytes fields;
        for (std::int64_t axis = 0; axis < coordinates; ++axis)
        {
            constexpr std::uint32_t kFields[]{19U, 27U, 28U};
            constexpr std::int64_t kRoles[]{13, 11, 12};
            layout = join({layout, record(8U, {number(1U, kRoles[axis]), number(4U, 1), number(5U, 1)})});
            const Bytes reference = record(1U, {text(1U, source), axis != 0 ? number(2U, axis) : Bytes{}});
            const Bytes field = record(kFields[axis], {reference, reals(2U, {1.0})});
            fields = axis == 0 ? join({field, number(20U, 2)}) : join({fields, field});
        }
        return join({record(17U, {text(1U, "r"), number(16U, width), number(17U, 1), fields}),
                     record(20U, {text(1U, "s"), record(16U, {layout}), record(17U, {bytes})})});
    };
    assert(errorOf(range(), storage) == GraphicsFrameError::NoError);
    assert(refused(range(1, 1)));      // no coordinates
    assert(refused(range(1, 2)));      // no Y
    assert(refused(range(2)));         // not the size of the channels
    assert(refused(range(1, 3, "t"))); // no such component
    assert(refused(range(1, 3, "s", place(1U, 0, 0, maximum / 2))));

    // Relations between the resources.
    const auto registered = [&image](const char* const target) {
        return image(1, 1, join({text(4U, target), number(5U, 2)}));
    };
    const Bytes sourceRecord = mono8SourceRecord("i.samples", 1, 1, 0, 0, 1);
    assert(errorOf(join({registered("r"), range(), sourceRecord}), storage) == GraphicsFrameError::NoError);
    assert(refused(join({registered("x"), range(), sourceRecord})));

    // Too many of something, or a text that is too long.
    const auto repeated = [](const Bytes& part, const std::size_t count) {
        Bytes bytes;
        for (std::size_t index = 0; index < count; ++index) bytes.insert(bytes.end(), part.begin(), part.end());
        return bytes;
    };
    assert(errorOf(repeated(record(5U, {}), 257U), storage) == GraphicsFrameError::Capacity);
    assert(errorOf(repeated(record(16U, {}), 4097U), storage) == GraphicsFrameError::Capacity);
    assert(errorOf(text(1U, std::string(65537U, 'x')), storage) == GraphicsFrameError::Capacity);

    // Any single damaged byte gives a refusal or a frame that keeps the rules, never a crash.
    const Bytes whole = fullRecord();
    (void)fullFrame(storage);
    std::size_t taken = 0;
    for (std::size_t at = 0; at < whole.size(); ++at)
        for (const std::uint8_t value : {std::uint8_t{0U}, std::uint8_t{0xFFU}, static_cast<std::uint8_t>(whole[at] ^ 0x80U),
                                         static_cast<std::uint8_t>(whole[at] + 1U)})
        {
            Bytes damaged = whole;
            damaged[at] = value;
            const auto result = read(damaged, storage);
            assert(!result || result.value().isValid());
            taken += result ? 1U : 0U;
        }
    assert(taken > 0U && taken < whole.size() * 4U);
}

void triangleRuleNeedsTheSamples()
{
    const Storage storage;
    (void)fullFrame(storage);
    storage.put<std::uint32_t>(1U, 128U, {0U, 1U, 2U}); // The surface has two points.
    const Bytes bytes = fullRecord();
    assert(read(bytes, storage).error() == GraphicsFrameError::InvalidInput);
    assert(checkGraphicsFrameRecord(bytes.data(), bytes.size(), storage, GraphicsFrameContext::local())
           == GraphicsFrameError::NoError);

    const Bytes damaged = fullRecord(2);
    assert(checkGraphicsFrameRecord(damaged.data(), damaged.size(), storage, GraphicsFrameContext::local())
           == GraphicsFrameError::InvalidInput);
}

void refusalsOfTheStorageArePassedOn()
{
    struct Failing final : GraphicsSampleProvider, GraphicsSampleLocator
    {
        const Storage& storage;
        GraphicsFrameError error;
        int working;
        mutable int calls = 0;

        Failing(const Storage& inner, const GraphicsFrameError refusal, const int before)
            : storage(inner), error(refusal), working(before)
        {
        }
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
            const GraphicsStoragePlace& place, const std::uint64_t bytes, const std::size_t alignment) const noexcept override
        {
            if (calls++ == working) return error;
            return storage.samples(place, bytes, alignment);
        }
        GraphicsResult<GraphicsStoragePlace> locate(
            const void* const data, const std::size_t bytes, const std::size_t alignment) const noexcept override
        {
            if (calls++ == working) return error;
            return storage.locate(data, bytes, alignment);
        }
    };
    const Storage storage;
    const GraphicsFrame frame = fullFrame(storage);
    const Bytes bytes = write(frame, storage);
    for (const GraphicsFrameError error : {GraphicsFrameError::StaleGeneration, GraphicsFrameError::Disconnected})
        for (int before = 0; before < 3; ++before) // The image, the samples and the triangles.
        {
            assert(read(bytes, Failing(storage, error, before)).error() == error);
            Bytes output{5U, 6U};
            assert(writeGraphicsFrameRecord(frame, Failing(storage, error, before), output).error() == error);
            assert((output == Bytes{5U, 6U}));
        }

    // A provider with less than asked is no danger, and a part may lie at any address.
    struct Fixed final : GraphicsSampleProvider
    {
        GraphicsSpan<std::uint8_t> block;
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
            const GraphicsStoragePlace&, std::uint64_t, std::size_t) const noexcept override
        {
            return block;
        }
    };
    const Bytes good = triangleComponent(0, 0);
    Fixed fixed;
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 16U, 12U).value();
    assert(read(good, fixed));
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 17U, 12U).value();
    assert(read(good, fixed));
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 16U, 11U).value();
    assert(read(good, fixed).error() == GraphicsFrameError::InvalidInput);
}

/** Neither a file nor another process would take these texts, so no frame has them. */
void everyTextIsCheckedWhenPublishing()
{
    const Storage storage;
    const auto refusal = [&storage](const auto& change) {
        GraphicsFrameAssembler builder;
        addStoredMonoImage(builder, "i", storage.put<std::uint8_t>(0U, 0U, {42}));
        GraphicsFrameContent& content = builder.content();
        content.metadata.attributes.setText("Station", "seven");
        content.images[0].descriptor.capture.attributes.setReal("Gain", 1.0, "dB");
        GraphicsSampleComponent& source = content.sourceComponents[0].payload;
        const std::string sourceId = content.sourceComponents[0].descriptor.id;
        source.layout.parts[0].format = source.layout.format;
        RangeFrame range;
        range.width = range.height = 1;
        range.z.samples = {sourceId, 0U};
        range.scalarFields.push_back({"Width", range.z, {}});
        content.ranges.push_back({named("r"), range, std::nullopt});
        PointCloudData cloud;
        cloud.pointCount = 1U;
        cloud.x = cloud.y = cloud.z = range.z;
        cloud.scalarFields.push_back({"Width", range.z, {}});
        content.pointClouds.push_back({named("c"), cloud, std::nullopt});
        change(content);
        const auto frame = std::move(builder).publish();
        if (frame) return std::string();
        assert(frame.error() == GraphicsFrameError::InvalidInput);
        return std::string(frame.reason());
    };
    assert(refusal([](GraphicsFrameContent&) {}).empty());
    const auto check = [&](const std::string& subject, const auto& textOf) {
        const std::string longest(65536U, 'x');
        const auto with = [&](const std::string& text) {
            return refusal([&](GraphicsFrameContent& content) { const_cast<std::string&>(textOf(content)) = text; });
        };
        assert(with("\xED\xA0\x80") == subject + " is not UTF-8");
        assert(with(longest + "x") == subject + " is longer than 64 KiB");
        assert(with(longest) != subject + " is longer than 64 KiB");
    };
    using Content = GraphicsFrameContent;
    using Text = const std::string&;
    check("frame: the source name", [](Content& c) -> Text { return c.metadata.sourceName; });
    check("frame: the cohort id", [](Content& c) -> Text { return c.metadata.cohortId; });
    check("frame: the frame id", [](Content& c) -> Text { return c.metadata.frameId; });
    check("frame: the name of an attribute", [](Content& c) -> Text { return c.metadata.attributes[0].name; });
    check("frame: the text of an attribute", [](Content& c) -> Text { return c.metadata.attributes[0].text; });

    check("image resource: the id", [](Content& c) -> Text { return c.images[0].descriptor.id; });
    for (const std::string& id : {std::string("a\0b", 3U), std::string("a\nb"), std::string("\x7F")})
        assert(refusal([&](Content& c) { c.images[0].descriptor.id = id; })
               == "image resource: the id has a control character");
    // A name for people can have more than one line.
    assert(refusal([](Content& c) { c.images[0].descriptor.displayName = "Camera\nleft"; }).empty());
    const std::string image = "image resource=i: ";
    check(image + "the display name", [](Content& c) -> Text { return c.images[0].descriptor.displayName; });
    check(image + "the group id", [](Content& c) -> Text { return c.images[0].descriptor.groupId; });
    check(image + "the id of the registered resource",
          [](Content& c) -> Text { return c.images[0].descriptor.registeredResourceId; });
    check(image + "the id of the source grid", [](Content& c) -> Text { return c.images[0].descriptor.sourceGridResourceId; });
    check(image + "the pose reference id", [](Content& c) -> Text { return c.images[0].descriptor.capture.poseReferenceId; });
    check(image + "the camera vendor", [](Content& c) -> Text { return c.images[0].descriptor.capture.camera.vendor; });
    check(image + "the camera model", [](Content& c) -> Text { return c.images[0].descriptor.capture.camera.model; });
    check(image + "the camera serial number",
          [](Content& c) -> Text { return c.images[0].descriptor.capture.camera.serialNumber; });
    check(image + "the unit of an attribute",
          [](Content& c) -> Text { return c.images[0].descriptor.capture.attributes[0].unit; });

    const std::string range = "range resource=r: ";
    check(range + "the sensor type", [](Content& c) -> Text { return c.ranges[0].payload.sensorType; });
    check(range + "the frame id", [](Content& c) -> Text { return c.ranges[0].payload.frameId; });
    check(range + "the id of a field", [](Content& c) -> Text { return c.ranges[0].payload.rangeField.id; });
    check(range + "the display name of a field", [](Content& c) -> Text { return c.ranges[0].payload.intensityField.displayName; });
    check(range + "the unit of a field", [](Content& c) -> Text { return c.ranges[0].payload.confidenceField.unitSymbol; });
    check(range + "the name of a scalar field", [](Content& c) -> Text { return c.ranges[0].payload.scalarFields[0].name; });
    check(range + "the unit of a field",
          [](Content& c) -> Text { return c.ranges[0].payload.scalarFields[0].descriptor.unitSymbol; });
    check("point-cloud resource=c: the name of a scalar field",
          [](Content& c) -> Text { return c.pointClouds[0].payload.scalarFields[0].name; });
    check("point-cloud resource=c: the display name of a field",
          [](Content& c) -> Text { return c.pointClouds[0].payload.scalarFields[0].descriptor.displayName; });

    const std::string source = "source-component resource=i.samples: ";
    check(source + "the name of a format", [](Content& c) -> Text { return c.sourceComponents[0].payload.layout.reportedFormatName; });
    check(source + "the vendor of a format",
          [](Content& c) -> Text { return c.sourceComponents[0].payload.layout.format->vendorAuthority; });
    check(source + "the authority of a format",
          [](Content& c) -> Text { return c.sourceComponents[0].payload.layout.parts[0].format->authority; });
    check(source + "the name of a format",
          [](Content& c) -> Text { return c.sourceComponents[0].payload.layout.parts[0].reportedFormatName; });

    assert(refusal([](GraphicsFrameContent& c) {
        while (c.images.size() <= 4096U)
        {
            auto next = c.images[0];
            next.descriptor.id = "i" + std::to_string(c.images.size());
            c.images.push_back(std::move(next));
        }
    }) == "frame has too many image resources");

    Bytes output;
    assert(writeGraphicsFrameRecord(GraphicsFrame{}, storage, output).error() == GraphicsFrameError::InvalidInput);
}

/** Records of a later version: one resource that this version cannot interpret does not cost the others. */
void laterDescriptionsCrossARecord()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    addStoredMonoImage(builder, "i", storage.put<std::uint8_t>(0U, 0U, {42}));
    GraphicsSampleComponent later = builder.content().sourceComponents[0].payload;
    later.layout.parts[0].kind = static_cast<GraphicsSampleStorageKind>(200);
    builder.content().sourceComponents.push_back({named("later"), later, std::nullopt});
    GraphicsSampleComponent declared = builder.content().sourceComponents[0].payload;
    declared.layout.channels = graphicsChannelLayout(declared.layout).channels;
    declared.layout.channels[0].role = static_cast<GraphicsChannelRole>(200);
    builder.content().sourceComponents.push_back({named("role"), declared, std::nullopt});
    builder.content().images[0].payload.color.chromaPosition = static_cast<GraphicsChromaPosition>(200);
    const auto published = builder.publish();
    assert(published);
    const Bytes bytes = write(published.value(), storage);
    assert(errorOf(bytes, storage) == GraphicsFrameError::NoError);
    const auto restored = read(bytes, storage);
    assert(restored && write(restored.value(), storage) == bytes);
    const GraphicsFrame& frame = restored.value();
    assert(frame.read(frame.images()[0].payload.channels[0]).value(0, 0) == 42.0);
    assert(!frame.read(GraphicsChannelRef{"later", 0U}));
    assert(frame.sourceComponents()[1].payload.partBytes[0][0] == 42U);
    // A role says what is measured. It does not matter for reading the samples, also of a standard format.
    assert(frame.read(GraphicsChannelRef{"role", 0U}).value(0, 0) == 42.0);
}

/** A part that was not received has no samples in the record and keeps its place. */
void absentPartsCrossARecord()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    addStoredMonoImage(builder, "i", storage.put<std::uint8_t>(0U, 0U, {42}));
    GraphicsSampleComponent planes = builder.content().sourceComponents[0].payload;
    planes.layout.format.reset();
    planes.layout.standardLayoutFormat.reset();
    planes.layout.parts.resize(3U, planes.layout.parts[0]);
    planes.partBytes = {{}, {}, planes.partBytes[0]};
    builder.content().sourceComponents.push_back({named("planes"), planes, std::nullopt});
    const auto published = builder.publish();
    assert(published);
    const Bytes bytes = write(published.value(), storage);
    const auto restored = read(bytes, storage);
    assert(restored && write(restored.value(), storage) == bytes);
    const auto& parts = restored.value().sourceComponents()[1].payload.partBytes;
    assert(parts.size() == 3U && parts[0].empty() && parts[1].empty() && parts[2].size() == 1U && parts[2][0] == 42U);
}

/** A steady stream reuses the storage of earlier frames, and the size of the samples plays no role. */
/** A cloud and a surface of a device that measured nothing are results like any other. */
void emptyGeometryCrossesARecord()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    PointCloudData cloud;
    cloud.lengthUnit = GraphicsLengthUnit::Millimeter;
    cloud.scalarFields.push_back({"Intensity", {}, {}});
    builder.addPointCloud("cloud", std::move(cloud));
    builder.addSurface("surface", SurfaceMeshData{});
    const auto published = builder.publish();
    assert(published);
    const Bytes bytes = write(published.value(), storage);
    const auto restored = read(bytes, storage);
    assert(restored && write(restored.value(), storage) == bytes);
    assert(errorOf(bytes, storage) == GraphicsFrameError::NoError);
    const auto& points = restored.value().pointClouds().front().payload;
    assert(points.isValid() && points.pointCount == 0U && points.lengthUnit == GraphicsLengthUnit::Millimeter);
    assert(points.scalarFields.size() == 1U && points.scalarFields[0].name == "Intensity" && !points.scalarFields[0].values);
    assert(restored.value().surfaces().front().payload.isValid());
}

void steadyStreamAllocatesNothing()
{
    const Storage storage;
    const GraphicsFrame source = fullFrame(storage);
    const Bytes bytes = write(source, storage);
    auto pool = GraphicsFrameContentPool::create(2U);
    GraphicsFrameContext context = GraphicsFrameContext::local().withContentPool(pool);
    Bytes output;
    const auto once = [&] {
        output.clear();
        assert(writeGraphicsFrameRecord(source, storage, output));
        assert(checkGraphicsFrameRecord(output.data(), output.size(), storage, context) == GraphicsFrameError::NoError);
        assert(read(output, storage, context));
    };
    for (int index = 0; index < 4; ++index) once();
    countAllocations = true;
    for (int index = 0; index < 32; ++index) once();
    countAllocations = false;
    assert(allocations == 0U && output == bytes);
    const auto stats = pool->stats();
    assert(stats.inUse == 0U && stats.fallbacks == 0U);

    // A refused record returns its content, and a small frame after a full one shows nothing of it.
    Bytes cut(bytes.begin(), bytes.end() - 8);
    assert(!read(cut, storage, context) && pool->stats().inUse == 0U);
    const auto small = read(smallRecord(), storage, context);
    assert(small && write(small.value(), storage) == smallRecord());
}

// A record holds the numbers of the enumerators. A new one goes to the end of its line here, and of the enumeration.
template <typename Enum>
constexpr std::int64_t numberOf(const Enum enumerator) noexcept { return static_cast<std::int64_t>(enumerator); }
/** Whether @p all have the numbers from zero on, in this order. */
template <typename Enum>
constexpr bool numbered(const std::initializer_list<Enum> all) noexcept
{
    std::int64_t next = 0;
    for (const Enum enumerator : all)
        if (numberOf(enumerator) != next++) return false;
    return true;
}
// Pixel format identities are the official PFNC and GigE Vision codes.
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Mono8) == 0x01080001U);
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Mono12p) == 0x010C0047U);
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::RGB8a32) == 0x0220012DU);
// Record field enumerations that the frame-format reader keeps as numbers.
static_assert(numbered({GraphicsImageRegistration::Unspecified, GraphicsImageRegistration::Unregistered,
    GraphicsImageRegistration::RegisteredToRange, GraphicsImageRegistration::RangeRegisteredToImage}));
static_assert(numbered({GraphicsLengthUnit::Millimeter, GraphicsLengthUnit::Micrometer, GraphicsLengthUnit::Nanometer,
    GraphicsLengthUnit::Unspecified}));
static_assert(numbered({RangeFrameXYCoordinateMode::PixelGrid, RangeFrameXYCoordinateMode::UniformPhysical,
    RangeFrameXYCoordinateMode::ExplicitXY, RangeFrameXYCoordinateMode::AffinePhysical}));
static_assert(numbered({MeasurementValueDomain::Native, MeasurementValueDomain::Decoded,
    MeasurementValueDomain::Calibrated, MeasurementValueDomain::Derived, MeasurementValueDomain::Displayed}));
static_assert(numbered({MeasurementSampleKind::Pixel, MeasurementSampleKind::GridSample, MeasurementSampleKind::Point,
    MeasurementSampleKind::Scalar}));
static_assert(numbered({GraphicsClock::NoClock, GraphicsClock::Device, GraphicsClock::Tai, GraphicsClock::Utc}));
static_assert(numbered({GraphicsContentKind::Unspecified, GraphicsContentKind::Intensity,
    GraphicsContentKind::Infrared, GraphicsContentKind::Ultraviolet, GraphicsContentKind::Range,
    GraphicsContentKind::Reflectance, GraphicsContentKind::Confidence, GraphicsContentKind::Scatter,
    GraphicsContentKind::Disparity, GraphicsContentKind::Multispectral, GraphicsContentKind::DisparityError}));
static_assert(numbered({GraphicsDistortionModel::Unspecified, GraphicsDistortionModel::NoDistortion,
    GraphicsDistortionModel::BrownConrady}));
static_assert(numbered({GraphicsAttributeType::Real, GraphicsAttributeType::Integer, GraphicsAttributeType::Boolean,
    GraphicsAttributeType::Text}));
static_assert(numberOf(graphics_frame_detail::GraphicsFrameComponent::Image) == 1
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::Range) == 2
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::PointCloud) == 4
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::Surface) == 8
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::SourceComponent) == 16);

/** @p bytes writable bytes that begin @p shift bytes after an address aligned to 64. */
class ShiftedMemory final : public GraphicsAllocation
{
public:
    [[nodiscard]] static GraphicsAllocationRef create(const std::size_t bytes, const std::size_t shift = 0U)
    {
        auto memory = std::make_unique<Bytes>();
        assert(shift + bytes <= sizeof(memory->values));
        auto* const allocation = new ShiftedMemory(std::move(memory), bytes, shift);
        return GraphicsAllocationRef::adoptNew(allocation);
    }

private:
    struct Bytes
    {
        // The test's operator new gives no more than the fundamental alignment.
        std::byte values[512]{};
        [[nodiscard]] std::byte* aligned() noexcept
        {
            return values + (64U - reinterpret_cast<std::uintptr_t>(values) % 64U) % 64U;
        }
    };
    ShiftedMemory(std::unique_ptr<Bytes> memory, const std::size_t bytes, const std::size_t shift) noexcept
        : GraphicsAllocation(memory->aligned() + shift, bytes, GraphicsAllocationOrigin::Managed, 0U,
                             GraphicsAllocationState::Writable)
        , m_memory(std::move(memory))
    {
    }
    void destroy() noexcept override { delete this; }

    std::unique_ptr<Bytes> m_memory;
};

struct WritableBlock
{
    GraphicsSpan<std::uint8_t> samples;
    std::uint8_t* memory = nullptr;
};

[[nodiscard]] WritableBlock writableBlock(const std::size_t bytes, const std::size_t shift = 0U)
{
    GraphicsFrameContext context(std::make_shared<GraphicsBlockAllocator>(ShiftedMemory::create(bytes, shift)));
    GraphicsFrameAssembler assembler(context);
    auto region = assembler.reserve<std::uint8_t>(bytes, 1U);
    assert(region);
    std::uint8_t* const memory = region.value().data();
    return {assembler.seal(std::move(region).value()), memory};
}

void oneBlockHoldsTheArraysOfAFrame()
{
    GraphicsFrameContext context(std::make_shared<GraphicsBlockAllocator>(ShiftedMemory::create(32U)));
    GraphicsFrameAssembler assembler(context);
    auto bytes = assembler.reserve<std::uint8_t>(3U, 1U);
    auto numbers = assembler.reserve<double>(2U, alignof(double));
    assert(bytes && numbers);
    assert(reinterpret_cast<std::uint8_t*>(numbers.value().data()) - bytes.value().data() == 8);
    assert(assembler.reserve<std::uint8_t>(9U, 1U).error() == GraphicsFrameError::Capacity);
    // A refused array takes nothing away.
    assert(assembler.reserve<std::uint8_t>(8U, 1U));

    GraphicsFrameContext shiftedContext(std::make_shared<GraphicsBlockAllocator>(ShiftedMemory::create(32U, 4U)));
    GraphicsFrameAssembler shifted(shiftedContext);
    assert(shifted.reserve<double>(1U, alignof(double)).error() == GraphicsFrameError::InvalidInput);
    assert(shifted.reserve<float>(1U, alignof(float)));
}

void samplesMoveIntoOneBlock()
{
    GraphicsFrameBuilder builder;
    const auto small = builder.addImage("small", 3, 1, GraphicsPixelFormat::Mono8);
    const auto wide = builder.addImage("wide", 2, 1, GraphicsPixelFormat::Mono16);
    std::memcpy(small.data(), "\x01\x02\x03", 3U);
    std::memcpy(wide.data(), "\x04\x05\x06\x07", 4U);
    const auto published = builder.publish();
    assert(published);
    const GraphicsFrame& frame = published.value();
    const auto part = [](const GraphicsFrameContent& content, const std::size_t index) -> const auto& {
        return content.sourceComponents[index].payload.partBytes.front();
    };
    const auto all = [](const auto&) { return true; };

    GraphicsSampleMove move(all);
    assert(move.measure(frame) && move.alignment() == alignof(std::uint16_t));
    const std::size_t second = 4U; // The three bytes before it are followed by one for the alignment.
    assert(move.bytes() == second + 4U);
    {
        GraphicsFrameAssembler result;
        result.revise(frame);
        const WritableBlock block = writableBlock(move.bytes());
        assert(move.move(result.content(), block.samples, block.memory));
        assert(part(result.content(), 0U).data() == block.memory
               && part(result.content(), 1U).data() == block.memory + second);
        assert(std::memcmp(block.memory, "\x01\x02\x03", 3U) == 0
               && std::memcmp(block.memory + second, "\x04\x05\x06\x07", 4U) == 0);
        assert(result.publish());
    }
    {
        // Too small or not aligned: nothing changes.
        GraphicsFrameAssembler result;
        result.revise(frame);
        const auto* const before = part(result.content(), 0U).data();
        const WritableBlock little = writableBlock(move.bytes() - 1U);
        assert(!move.move(result.content(), little.samples, little.memory));
        const WritableBlock shifted = writableBlock(move.bytes(), 1U);
        assert(!move.move(result.content(), shifted.samples, shifted.memory));
        assert(part(result.content(), 0U).data() == before);
    }

    // Other parts than the measured ones: fewer, and more although the block has room.
    std::size_t largest = 3U;
    GraphicsSampleMove changing([&](const GraphicsSpan<std::uint8_t>& samples) { return samples.size() <= largest; });
    for (const bool grows : {false, true})
    {
        largest = grows ? 3U : 4U;
        assert(changing.measure(frame));
        largest = grows ? 4U : 3U;
        GraphicsFrameAssembler result;
        result.revise(frame);
        const WritableBlock block = writableBlock(64U);
        assert(!changing.move(result.content(), block.samples, block.memory));
    }

    GraphicsSampleMove none([](const auto&) { return false; });
    assert(none.measure(frame) && none.bytes() == 0U);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--raster-coverage")
    {
        rasterCoverageValueGeometry();
        rasterCoverageStandaloneContract();
        damagedRasterCoverageIsRefused();
        storedSourceCoverageMustNameAnExistingRasterGrid();
        publishRefusesInvalidRasterCoverage();
        rasterCoverageRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--planar-grid")
    {
        planarImageRecordRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--affine-range")
    {
        affineRangeRoundTrip();
        storedBytesAreTheFormat();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--standard-rgb8a32")
    {
        rgb8a32AliasRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--standard-mono1p")
    {
        mono1pAliasRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--standard-ycbcr422")
    {
        ycbcr422AliasesRoundTrip();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--source-layout")
    {
        sourceLayoutsAndPhysicalPartsRoundTrip();
        declaredChannelsRoundTrip();
        reportedAndStandardLayoutIdentitiesRoundTrip();
        encodedSourceJpegAliasesRoundTrip();
        aliasRecordsRequestOnlyPhysicalParts();
        highDepthColorAliasesRoundTrip();
        wideMonoAliasesRoundTrip();
        ycbcr422AliasesRoundTrip();
        mono1pAliasRoundTrip();
        rgb8a32AliasRoundTrip();
        derivedSourcesRemainDistinctThroughFrameRecords();
        rawOnlySourceRecordDoesNotRequirePotentialTypeAlignment();
        storedBytesAreTheFormat();
        frameNumberZeroIsANumber();
        smallFrameHasFewBytes();
        laterFieldsAreSkipped();
        return 0;
    }
    planarImageRecordRoundTrip();
    rasterCoverageValueGeometry();
    rasterCoverageStandaloneContract();
    damagedRasterCoverageIsRefused();
    storedSourceCoverageMustNameAnExistingRasterGrid();
    publishRefusesInvalidRasterCoverage();
    rasterCoverageRoundTrip();
    affineRangeRoundTrip();
    sourceLayoutsAndPhysicalPartsRoundTrip();
    declaredChannelsRoundTrip();
    reportedAndStandardLayoutIdentitiesRoundTrip();
    encodedSourceJpegAliasesRoundTrip();
    aliasRecordsRequestOnlyPhysicalParts();
    highDepthColorAliasesRoundTrip();
    wideMonoAliasesRoundTrip();
    ycbcr422AliasesRoundTrip();
    mono1pAliasRoundTrip();
    rgb8a32AliasRoundTrip();
    derivedSourcesRemainDistinctThroughFrameRecords();
    rawOnlySourceRecordDoesNotRequirePotentialTypeAlignment();
    storedBytesAreTheFormat();
    frameNumberZeroIsANumber();
    smallFrameHasFewBytes();
    laterFieldsAreSkipped();
    imageOfAFormatThatALaterVersionKnows();
    unreportedFactsStayUnreported();
    contradictingNumbersAreRefused();
    damagedRecordsAreRefused();
    triangleRuleNeedsTheSamples();
    refusalsOfTheStorageArePassedOn();
    everyTextIsCheckedWhenPublishing();
    laterDescriptionsCrossARecord();
    absentPartsCrossARecord();
    emptyGeometryCrossesARecord();
    steadyStreamAllocatesNothing();
    oneBlockHoldsTheArraysOfAFrame();
    samplesMoveIntoOneBlock();
    return 0;
}
