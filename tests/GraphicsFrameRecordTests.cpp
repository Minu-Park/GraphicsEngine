// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsCaptureFixture.h"
#include "TaggedRecordFixture.h"
#include "framerecord/GraphicsFrameRecord.h"

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

GraphicsImage monoImage(const GraphicsSpan<std::uint8_t>& pixels)
{
    GraphicsImage image;
    image.pixels = pixels;
    image.width = image.stride = static_cast<int>(pixels.size());
    image.height = 1;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    return image;
}

GraphicsResourceDescriptor named(const char* const id)
{
    GraphicsResourceDescriptor descriptor;
    descriptor.id = id;
    return descriptor;
}

/** A frame in which every field of the format has a value other than zero. */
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

    GraphicsImage image;
    image.pixels = storage.put<std::uint8_t>(0U, 17U, {1, 2, 3, 4, 5, 6});
    image.width = 2;
    image.height = 2;
    image.stride = 3;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    image.bitAlignment = GraphicsImageBitAlignment::MostSignificant;
    image.bitsPerPixel = 12;
    image.declaredMonoSourceBits = 10;
    image.sourceFormat = -7;
    image.frameSequence = 9'876'543'210U;
    GraphicsResourceDescriptor descriptor = named("image");
    descriptor.displayName = "Image";
    descriptor.groupId = "group";
    descriptor.registeredResourceId = "range";
    descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    fill(descriptor.capture, 1U);
    content.images.push_back({descriptor, image, view});

    RangeFrame range;
    range.width = 2;
    range.height = 1;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY;
    range.xScale = 0.5;
    range.yScale = 0.25;
    range.zScale = 0.125;
    range.xOffset = -1.0;
    range.yOffset = 2.0;
    range.zOffset = 3.0;
    range.rangeBits = 14;
    range.intensityBits = 12;
    range.confidenceBits = 8;
    range.rangeField = {"z", "Height", "\xC2\xB5m", MeasurementValueDomain::Calibrated, MeasurementSampleKind::GridSample, 14};
    range.intensityField = {"i", "Intensity", "lx", MeasurementValueDomain::Decoded, MeasurementSampleKind::GridSample, 12};
    range.confidenceField = {"c", "Confidence", "%", MeasurementValueDomain::Derived, MeasurementSampleKind::Scalar, 8};
    range.sensorType = "sensor";
    range.frameId = "range frame";
    range.zValues = storage.put<float>(0U, 32U, {1.F, 2.F});
    range.xValues = storage.put<float>(0U, 40U, {3.F, 4.F});
    range.yValues = storage.put<float>(0U, 48U, {5.F, 6.F});
    range.validMask = storage.put<std::uint8_t>(0U, 56U, {1, 0});
    range.intensityValidMask = storage.put<std::uint8_t>(0U, 58U, {1, 1});
    range.confidenceValidMask = storage.put<std::uint8_t>(0U, 60U, {0, 1});
    range.intensity = storage.put<float>(1U, 0U, {7.F, 8.F});
    range.confidence = storage.put<float>(1U, 8U, {9.F, 10.F});
    range.rangeRaw = storage.put<std::uint16_t>(1U, 16U, {11, 12});
    range.intensityRaw = storage.put<std::uint16_t>(1U, 20U, {13, 14});
    range.confidenceRaw = storage.put<std::uint16_t>(1U, 24U, {15, 16});
    range.rgb = storage.put<std::uint8_t>(1U, 28U, {1, 2, 3, 4, 5, 6});
    descriptor = named("range");
    descriptor.groupId = "group";
    content.ranges.push_back({descriptor, range, std::nullopt});

    const auto points = storage.put<float>(1U, 64U, {0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F});
    const auto colors = storage.put<std::uint8_t>(1U, 100U, {1, 2, 3, 4, 5, 6, 7, 8, 9});
    const auto values = storage.put<float>(1U, 112U, {1.F, 2.F, 3.F});
    PointCloudData cloud;
    cloud.coordinateUnit = GraphicsLengthUnit::Nanometer;
    cloud.xyz = points;
    cloud.rgb = colors;
    cloud.scalarFields.push_back(
        {"height", values, {"h", "Height", "nm", MeasurementValueDomain::Calibrated, MeasurementSampleKind::Point, 32}});
    cloud.scalarFields.push_back({"second", values, {}});
    descriptor = named("cloud");
    descriptor.groupId = "group";
    descriptor.sourceGridResourceId = "range";
    content.pointClouds.push_back({descriptor, cloud, std::nullopt});

    SurfaceMeshData surface;
    surface.coordinateUnit = GraphicsLengthUnit::Unspecified;
    surface.xyz = points;
    surface.rgb = colors;
    surface.triangles = storage.put<std::uint32_t>(1U, 128U, {0U, 1U, 2U});
    surface.scalars = values;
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

/** The stored bytes of fullFrame(), written by hand from docs/architecture/frame-record.md. */
Bytes fullRecord()
{
    const Bytes attributes = join({
        record(13U, {text(1U, "ExposureTime"), text(2U, "us"), reals(5U, {1500.75})}),
        record(13U, {text(1U, "EncoderValue"), number(3U, 1), number(4U, -9'000'000'000'000'000'000)}),
        record(13U, {text(1U, "ReverseX"), number(3U, 2), number(4U, 1)}),
        record(13U, {text(1U, "illumination-recipe-of-this-inspection-step"), number(3U, 3),
                     text(6U, "dark field, \xC2\xB5m, left and right")})});
    const Bytes capture = record(7U, {
        number(1U, 9'000'000'000'000'000'001), number(2U, 125'000'000), number(3U, 2), number(4U, 5),
        number(5U, 4'000'000'000), number(6U, 17),
        record(7U, {reals(1U, {0.5, -0.5, 0.5, -0.5}), reals(2U, {1.25, -2.5, 1e-9})}),
        text(8U, "reference-system-of-the-whole-station"), text(9U, "A vendor with a rather long company name"),
        text(10U, "a-model-name-that-is-longer-than-a-small-string"), text(11U, "0123456789-0123456789-0123456789"),
        record(12U, {reals(1U, {1200.5, 1201.25}), reals(2U, {640.125, -3.5}), number(3U, 1),
                     reals(4U, {0.1, -0.2, 0.3, -0.4, 0.5, -0.6, 0.7, -0.8}), reals(5U, {65.5})}),
        attributes});
    const Bytes image = record(16U, {
        text(1U, "image"), text(2U, "Image"), text(3U, "group"), text(4U, "range"), number(5U, 2), capture,
        record(8U, {reals(1U, {0.1, 0.2, 0.3}), reals(2U, {0.0, 1.0, 0.0}), reals(3U, {2.5}), number(4U, 1)}),
        number(16U, 2), number(17U, 2), number(18U, 3), number(19U, 1), number(20U, 2), number(21U, 12),
        number(22U, 10), number(23U, -7), number(24U, 9'876'543'210), place(25U, 0, 17, 6)});
    const Bytes range = record(17U, {
        text(1U, "range"), text(3U, "group"), number(16U, 2), number(17U, 1), number(18U, 1), number(19U, 2), reals(20U, {0.5}),
        reals(21U, {0.25}), reals(22U, {0.125}), reals(23U, {-1.0}), reals(24U, {2.0}), reals(25U, {3.0}),
        number(26U, 14), number(27U, 12), number(28U, 8),
        record(29U, {text(1U, "z"), text(2U, "Height"), text(3U, "\xC2\xB5m"), number(4U, 2), number(5U, 1), number(6U, 14)}),
        record(30U, {text(1U, "i"), text(2U, "Intensity"), text(3U, "lx"), number(4U, 1), number(5U, 1), number(6U, 12)}),
        record(31U, {text(1U, "c"), text(2U, "Confidence"), text(3U, "%"), number(4U, 3), number(5U, 3), number(6U, 8)}),
        text(32U, "sensor"), text(33U, "range frame"), place(34U, 0, 32, 2), place(35U, 0, 40, 2), place(36U, 0, 48, 2),
        place(37U, 0, 56, 2), place(38U, 0, 58, 2), place(39U, 0, 60, 2), place(40U, 1, 0, 2), place(41U, 1, 8, 2),
        place(42U, 1, 16, 2), place(43U, 1, 20, 2), place(44U, 1, 24, 2), place(45U, 1, 28, 6)});
    const Bytes cloud = record(18U, {
        text(1U, "cloud"), text(3U, "group"), text(6U, "range"), number(16U, 2), place(17U, 1, 64, 9), place(18U, 1, 100, 9),
        record(19U, {text(1U, "height"),
                     record(2U, {text(1U, "h"), text(2U, "Height"), text(3U, "nm"), number(4U, 2), number(5U, 2), number(6U, 32)}),
                     place(3U, 1, 112, 3)}),
        record(19U, {text(1U, "second"), record(2U, {number(5U, 1)}), place(3U, 1, 112, 3)})});
    const Bytes surface = record(19U, {
        text(1U, "surface"), number(16U, 3), place(17U, 1, 64, 9), place(18U, 1, 100, 9), place(20U, 1, 128, 3),
        place(21U, 1, 112, 3)});
    return join({
        text(1U, "source \xED\x95\x9C"), text(2U, "cohort"), text(3U, "frame"), record(4U, {number(1U, 42)}),
        record(5U, {text(1U, "Station"), number(3U, 3), text(6U, "seven")}), number(6U, 1), number(7U, 15),
        image, range, cloud, surface});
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
        builder.addImage("image", monoImage(storage.put<std::uint8_t>(0U, 0U, {1, 2})));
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
    assert(result && errorOf(bytes, storage) == GraphicsFrameError::None);
    const GraphicsFrame& frame = result.value();
    // Writing the same bytes again proves that every field arrived. The samples are the same memory, not copies.
    assert(write(frame, storage) == bytes);
    assert(frame.metadata().sourceName == source.metadata().sourceName && frame.metadata().frameIndex == 42U);
    assert(same(frame.metadata().attributes, source.metadata().attributes));
    assert(GraphicsFrameAccess::fileOrigin(frame).loaded);
    assert(sameDescriptor(frame.images()[0].descriptor, source.images()[0].descriptor));
    assert(frame.images()[0].initialView == source.images()[0].initialView && !frame.ranges()[0].initialView);
    assert(sameSamples(frame.images()[0].payload.pixels, source.images()[0].payload.pixels));
    assert(sameSamples(frame.ranges()[0].payload.rangeRaw, source.ranges()[0].payload.rangeRaw));
    assert(sameSamples(frame.pointClouds()[0].payload.scalarFields[1].values,
                       source.pointClouds()[0].payload.scalarFields[1].values));
    assert(sameSamples(frame.surfaces()[0].payload.triangles, source.surfaces()[0].payload.triangles));
}

Bytes smallRecord() { return record(16U, {text(1U, "i"), number(16U, 1), number(17U, 1), number(18U, 1), number(19U, 1), place(25U, 0, 0, 1)}); }

void smallFrameHasFewBytes()
{
    const Storage storage;
    GraphicsFrameAssembler builder;
    builder.addImage("i", monoImage(storage.put<std::uint8_t>(0U, 0U, {42})));
    assert(write(std::move(builder).publish().value(), storage) == smallRecord());
    assert(errorOf(smallRecord(), storage) == GraphicsFrameError::None);
}

/** A record of a later version gives the frame that this version knows. */
void laterFieldsAreSkipped()
{
    const Storage storage;
    const auto later = [](const std::uint32_t id) { return record(id, {text(1U, "later"), number(9U, 1)}); };
    const Bytes image = record(16U, {
        text(1U, "i"), record(7U, {number(3U, 1), later(14U)}), later(9U),
        number(16U, 1), number(17U, 1), number(18U, 1), number(19U, 1),
        record(25U, {number(3U, 1), number(4U, 77)}), later(26U)});
    const Bytes bytes = join({
        record(5U, {text(1U, "Gain"), reals(5U, {2.0}), later(7U)}), later(8U), image, later(20U), later(20U), later(900U)});
    const auto result = read(bytes, storage);
    assert(result && result.value().metadata().attributes.find("Gain")->real == 2.0);
    assert(write(result.value(), storage) == join({
        record(5U, {text(1U, "Gain"), reals(5U, {2.0})}),
        record(16U, {text(1U, "i"), record(7U, {number(3U, 1)}), number(16U, 1), number(17U, 1), number(18U, 1),
                     number(19U, 1), place(25U, 0, 0, 1)})}));

    // Kinds of information that this version does not know pass through; layouts that it cannot read do not.
    const auto withImage = [](const Bytes& captureFields, const std::int64_t format) {
        return record(16U, {text(1U, "i"), field(7U, captureFields), number(16U, 1), number(17U, 1), number(18U, 1),
                            number(19U, format), place(25U, 0, 0, 1)});
    };
    const Bytes unknownKinds = withImage(join({number(3U, 200), number(4U, 201)}), 1);
    assert(write(read(unknownKinds, storage).value(), storage) == unknownKinds);
    assert(errorOf(withImage({}, 999), storage) == GraphicsFrameError::InvalidInput);
}

void damagedRecordsAreRefused()
{
    const Storage storage;
    const auto refused = [&storage](const Bytes& bytes) { return errorOf(bytes, storage) == GraphicsFrameError::InvalidInput; };
    // One image with the given place and format fields.
    const auto image = [](const Bytes& pixels, const std::int64_t width = 4, const std::int64_t height = 1) {
        return record(16U, {text(1U, "i"), number(16U, width), number(17U, height), number(18U, width), number(19U, 1), pixels});
    };
    constexpr std::int64_t maximum = (std::numeric_limits<std::int64_t>::max)();
    assert(errorOf(image(place(25U, 0, 0, 4)), storage) == GraphicsFrameError::None);
    assert(refused({}));
    assert(refused(text(1U, "a source without a resource")));
    assert(refused(join({image(place(25U, 0, 0, 4)), image(place(25U, 0, 0, 4))}))); // the same id twice
    assert(refused(record(16U, {number(16U, 1), number(17U, 1), number(18U, 1), number(19U, 1), place(25U, 0, 0, 1)})));
    assert(refused(image({})));
    assert(refused(image(place(25U, 0, 0, 3))));
    assert(refused(image(place(25U, 2, 0, 4))));
    assert(refused(image(place(25U, 0, 1021, 4))));
    assert(refused(image(place(25U, 0, -2, 4))));
    assert(refused(image(place(25U, 0, maximum, 4))));
    assert(refused(image(place(25U, 0, 0, -1))));
    assert(refused(image(place(25U, 0, 0, maximum))));
    assert(refused(image(place(25U, std::int64_t{1} << 32U, 0, 4))));
    assert(refused(image(place(25U, 0, 0, 4), std::int64_t{1} << 31U)));
    assert(refused(image(place(25U, 0, 0, 4), -4)));
    assert(refused(image(place(25U, 0, 0, 4), 0x7FFFFFFF, 0x7FFFFFFF)));
    assert(refused(join({number(7U, 16), smallRecord()}))); // an unknown component of a file
    assert(refused(join({text(1U, "\xC0\xAF"), smallRecord()})));

    const auto range = [](const Bytes& samples, const std::int64_t width = 1, const std::int64_t height = 1) {
        return record(17U, {text(1U, "r"), number(16U, width), number(17U, height), number(19U, 2), samples});
    };
    const Bytes xyz = join({place(34U, 0, 32, 1), place(35U, 0, 36, 1), place(36U, 0, 40, 1)});
    assert(errorOf(range(xyz), storage) == GraphicsFrameError::None);
    assert(refused(range(place(34U, 0, 32, 1))));
    assert(refused(range(join({place(34U, 0, 32, 1), place(35U, 0, 36, 1)}))));
    assert(refused(range(join({place(34U, 0, 34, 1), place(35U, 0, 36, 1), place(36U, 0, 40, 1)})))); // not aligned
    assert(refused(range(xyz, 0x10000, 0x10000)));
    assert(refused(range(place(34U, 0, 0, maximum / 2))));

    // Relations between the resources.
    const auto registered = [](const char* const target) {
        return record(16U, {text(1U, "i"), text(4U, target), number(5U, 2), number(16U, 1), number(17U, 1), number(18U, 1),
                            number(19U, 1), place(25U, 0, 0, 1)});
    };
    assert(errorOf(join({registered("r"), range(xyz)}), storage) == GraphicsFrameError::None);
    assert(refused(join({registered("x"), range(xyz)})));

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
    storage.put<std::uint32_t>(1U, 128U, {0U, 1U, 3U});
    const Bytes bytes = record(19U, {text(1U, "s"), place(17U, 1, 64, 9), place(20U, 1, 128, 3)});
    assert(read(bytes, storage).error() == GraphicsFrameError::InvalidInput);
    assert(checkGraphicsFrameRecord(bytes.data(), bytes.size(), storage, GraphicsFrameContext::local())
           == GraphicsFrameError::None);

    const Bytes damaged = record(19U, {text(1U, "s"), place(17U, 1, 64, 9), place(20U, 1, 128, 4)});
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
        for (int before = 0; before < 21; ++before)
        {
            assert(read(bytes, Failing(storage, error, before)).error() == error);
            Bytes output{5U, 6U};
            assert(writeGraphicsFrameRecord(frame, Failing(storage, error, before), output).error() == error);
            assert((output == Bytes{5U, 6U}));
        }

    // A provider with less than asked, or at a bad address, is no danger.
    struct Fixed final : GraphicsSampleProvider
    {
        GraphicsSpan<std::uint8_t> block;
        GraphicsResult<GraphicsSpan<std::uint8_t>> samples(
            const GraphicsStoragePlace&, std::uint64_t, std::size_t) const noexcept override
        {
            return block;
        }
    };
    const Bytes good = record(17U, {text(1U, "r"), number(16U, 1), number(17U, 1), reals(20U, {1.0}), reals(21U, {1.0}),
                                    place(34U, 0, 0, 1)});
    Fixed fixed;
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 16U, 4U).value();
    assert(read(good, fixed));
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 17U, 4U).value();
    assert(read(good, fixed).error() == GraphicsFrameError::InvalidInput);
    fixed.block = GraphicsFrameAssembler::slice<std::uint8_t>(storage.blocks[0], 16U, 3U).value();
    assert(read(good, fixed).error() == GraphicsFrameError::InvalidInput);
}

void writerTellsWhyItRefuses()
{
    const Storage storage;
    const auto refusal = [&storage](const auto& change) {
        GraphicsFrameAssembler builder;
        builder.addImage("i", monoImage(storage.put<std::uint8_t>(0U, 0U, {42})));
        change(builder.content());
        const auto frame = std::move(builder).publish();
        assert(frame);
        Bytes output{5U, 6U};
        const auto written = writeGraphicsFrameRecord(frame.value(), storage, output);
        assert(!written && (output == Bytes{5U, 6U}) && !written.reason().empty());
        return written.error();
    };
    assert(refusal([](GraphicsFrameContent& c) { c.metadata.sourceName = "\xED\xA0\x80"; }) == GraphicsFrameError::InvalidInput);
    assert(refusal([](GraphicsFrameContent& c) { c.images[0].descriptor.displayName.assign(65537U, 'x'); })
           == GraphicsFrameError::Capacity);
    Bytes output;
    assert(writeGraphicsFrameRecord(GraphicsFrame{}, storage, output).error() == GraphicsFrameError::InvalidInput);
}

/** A steady stream reuses the storage of earlier frames, and the size of the samples plays no role. */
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
        assert(checkGraphicsFrameRecord(output.data(), output.size(), storage, context) == GraphicsFrameError::None);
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
using F = GraphicsImagePixelFormat;
static_assert(numbered({
    F::Unknown, F::Mono8, F::Mono10Packed, F::Mono12Packed, F::Mono14Packed, F::Mono16, F::Mono32, F::Binary,
    F::RGB24, F::BGR24, F::YCbCr422_8, F::YCbCr422_8_CbYCrY, F::RGBA32, F::RGB30, F::RGB48, F::BGR48,
    F::RGB10Packed, F::RGB12Packed, F::RGB14Packed, F::BGR10Packed, F::BGR12Packed, F::BGR14Packed, F::RGBA10Packed,
    F::RGBA12Packed, F::RGBA14Packed, F::RGBA64, F::BGRA32, F::BGRA10Packed, F::BGRA12Packed, F::BGRA14Packed,
    F::BGRA64, F::RGBX32, F::RGBX10Packed, F::RGBX12Packed, F::RGBX14Packed, F::RGBX64, F::BayerGR8, F::BayerGR10,
    F::BayerGR12, F::BayerGR14, F::BayerGR16, F::BayerRG8, F::BayerRG10, F::BayerRG12, F::BayerRG14, F::BayerRG16,
    F::BayerGB8, F::BayerGB10, F::BayerGB12, F::BayerGB14, F::BayerGB16, F::BayerBG8, F::BayerBG10, F::BayerBG12,
    F::BayerBG14, F::BayerBG16, F::BiColorRGBG8, F::BiColorRGBG10, F::BiColorRGBG12, F::BiColorGRGB8,
    F::BiColorGRGB10, F::BiColorGRGB12, F::BiColorBGRG8, F::BiColorBGRG10, F::BiColorBGRG12, F::BiColorGBGR8,
    F::BiColorGBGR10, F::BiColorGBGR12, F::Raw, F::Jpeg, F::Mono32Signed, F::Mono32Float}));
static_assert(numbered({GraphicsImageBitAlignment::Packed, GraphicsImageBitAlignment::LeastSignificant,
    GraphicsImageBitAlignment::MostSignificant}));
static_assert(numbered({GraphicsImageRegistration::Unspecified, GraphicsImageRegistration::Unregistered,
    GraphicsImageRegistration::RegisteredToRange, GraphicsImageRegistration::RangeRegisteredToImage}));
static_assert(numbered({GraphicsLengthUnit::Millimeter, GraphicsLengthUnit::Micrometer, GraphicsLengthUnit::Nanometer,
    GraphicsLengthUnit::Unspecified}));
static_assert(numbered({RangeFrameXYCoordinateMode::PixelGrid, RangeFrameXYCoordinateMode::UniformPhysical,
    RangeFrameXYCoordinateMode::ExplicitXY}));
static_assert(numbered({MeasurementValueDomain::Native, MeasurementValueDomain::Decoded,
    MeasurementValueDomain::Calibrated, MeasurementValueDomain::Derived, MeasurementValueDomain::Displayed}));
static_assert(numbered({MeasurementSampleKind::Pixel, MeasurementSampleKind::GridSample, MeasurementSampleKind::Point,
    MeasurementSampleKind::Scalar}));
static_assert(numbered({GraphicsClock::None, GraphicsClock::Device, GraphicsClock::Tai, GraphicsClock::Utc}));
static_assert(numbered({GraphicsContentKind::Unspecified, GraphicsContentKind::Intensity,
    GraphicsContentKind::Infrared, GraphicsContentKind::Ultraviolet, GraphicsContentKind::Range,
    GraphicsContentKind::Reflectance, GraphicsContentKind::Confidence, GraphicsContentKind::Scatter,
    GraphicsContentKind::Disparity, GraphicsContentKind::Multispectral}));
static_assert(numbered({GraphicsDistortionModel::None, GraphicsDistortionModel::BrownConrady}));
static_assert(numbered({GraphicsAttributeType::Real, GraphicsAttributeType::Integer, GraphicsAttributeType::Boolean,
    GraphicsAttributeType::Text}));
static_assert(numberOf(graphics_frame_detail::GraphicsFrameComponent::Image) == 1
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::Range) == 2
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::PointCloud) == 4
              && numberOf(graphics_frame_detail::GraphicsFrameComponent::Surface) == 8);
} // namespace

int main()
{
    storedBytesAreTheFormat();
    frameNumberZeroIsANumber();
    smallFrameHasFewBytes();
    laterFieldsAreSkipped();
    damagedRecordsAreRefused();
    triangleRuleNeedsTheSamples();
    refusalsOfTheStorageArePassedOn();
    writerTellsWhyItRefuses();
    steadyStreamAllocatesNothing();
    return 0;
}
