// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

// The creation API must be complete behind this one header. Only the host side of these
// tests, which supplies memory and inspects it, uses names of graphics_frame_detail.
#include <GraphicsEngine/GraphicsFrame.h>
#include "GraphicsFixedSourceFixture.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace {
bool countAllocations = false;
std::size_t allocations = 0;

void* allocate(const std::size_t size)
{
    if (countAllocations) ++allocations;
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

namespace {
using namespace graphics_frame_detail;
using Format = GraphicsImagePixelFormat;
using Error = GraphicsFrameError;
using graphics_test::FixedSource;
using graphics_test::SharedOriginalImageFixture;

static_assert(!std::is_copy_constructible_v<GraphicsFrameBuilder>);
static_assert(!std::is_default_constructible_v<GraphicsFrameBuilder::Range>);
static_assert(std::is_aggregate_v<GraphicsImageSource>);
static_assert(std::is_aggregate_v<RangeFrame> && std::is_aggregate_v<GraphicsField>);
// A view comes only from a frame.
static_assert(!std::is_constructible_v<GraphicsResourceView<GraphicsImageResource>, const GraphicsImageResource*, std::size_t>);

/** Host memory of a limited size for each frame, which counts every request. */
class HostSource final : public GraphicsFrameContextSource
{
    class Allocator final : public GraphicsFrameAllocator
    {
    public:
        GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                       const std::size_t alignment) noexcept override
        {
            ++blocks;
            if (bytes > limit) return Error::Capacity;
            limit -= bytes;
            return GraphicsFrameContext::local().allocate(bytes, alignment);
        }
        std::size_t limit = 0;
        int blocks = 0;
    };

public:
    GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t bytes) noexcept override
    {
        ++requests;
        requestedBytes = bytes;
        if (refusal != Error::None) return refusal;
        allocator->limit = bytes;
        return GraphicsFrameContext(allocator, pool);
    }
    std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override { return pool; }

    std::shared_ptr<Allocator> allocator = std::make_shared<Allocator>();
    std::shared_ptr<GraphicsFrameContentPool> pool = GraphicsFrameContentPool::create(4U);
    Error refusal = Error::None;
    int requests = 0;
    std::size_t requestedBytes = 0;
};

GraphicsFrame published(GraphicsFrameBuilder& builder)
{
    auto frame = builder.publish();
    assert(frame && frame.value().isValid());
    return std::move(frame).value();
}

/** The bytes of the part with this channel. */
const GraphicsSpan<std::uint8_t>& part(const GraphicsFrame& frame, const GraphicsChannelRef& reference)
{
    for (const auto& source : frame.sourceComponents())
        if (source.descriptor.id == reference.componentId)
            return source.payload.partBytes[frame.read(reference).channel().position->part];
    assert(false);
    return frame.sourceComponents()[0].payload.partBytes[0];
}

/** Samples that the frame holds as numbers of type T; valid while the frame exists. */
template <typename T>
GraphicsChannelView<T> samples(const GraphicsFrame& frame, const GraphicsChannelRef& reference)
{
    const auto view = frame.read(reference).view<T>();
    assert(view);
    return *view;
}

template <typename T, std::size_t N>
bool holds(const GraphicsFrame& frame, const GraphicsChannelRef& reference, const std::array<T, N>& expected)
{
    const auto& bytes = part(frame, reference);
    return bytes.sizeBytes() == sizeof(expected) && std::memcmp(bytes.data(), expected.data(), sizeof(expected)) == 0;
}

GraphicsImage copied(const GraphicsImageSource& source)
{
    assert(source.failure() == GraphicsImageFailure::None);
    auto frame = GraphicsFrame::fromImage(source);
    assert(frame && frame.value().isValid());
    return frame.value().firstImage()->payload;
}

std::vector<std::uint16_t> samples16(const GraphicsImage& image)
{
    std::vector<std::uint16_t> samples(image.pixels.size() / 2U);
    std::memcpy(samples.data(), image.data(), samples.size() * 2U);
    return samples;
}

void oneCallCreatesAFrame()
{
    const std::array<std::uint8_t, 6> pixels{1, 2, 3, 4, 5, 6};
    const auto image = GraphicsFrame::fromImage({pixels.data(), 3, 2, Format::Mono8});
    assert(image && image.value().firstImage()->descriptor.id == "image");
    const GraphicsImage& payload = image.value().firstImage()->payload;
    assert(payload.stride == 3 && std::memcmp(payload.data(), pixels.data(), pixels.size()) == 0);

    const std::array<float, 6> z{1, 2, 3, 4, 5, 6};
    const auto range = GraphicsFrame::fromRange(z.data(), 2, 3);
    assert(range && range.value().firstRange()->descriptor.id == "range");
    assert(holds(range.value(), range.value().firstRange()->payload.z.samples, z));
    assert(range.value().firstRange()->payload.lengthUnit == GraphicsLengthUnit::Unspecified);
    assert(range.value().firstRange()->payload.xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid);

    const std::array<float, 9> xyz{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const auto cloud = GraphicsFrame::fromPointCloud(xyz.data(), 3U);
    assert(cloud && cloud.value().firstPointCloud()->descriptor.id == "point-cloud");
    assert(cloud.value().firstPointCloud()->payload.xyz[3] == 1.0F);

    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    const auto surface = GraphicsFrame::fromSurface(xyz.data(), 3U, triangle.data(), 1U);
    assert(surface && surface.value().firstSurface()->descriptor.id == "surface");
    assert(surface.value().firstSurface()->payload.triangles[2] == 2U);

    // Point indices are checked like in any other frame.
    const std::array<std::uint32_t, 3> outside{0, 1, 3};
    assert(GraphicsFrame::fromSurface(xyz.data(), 3U, outside.data(), 1U).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromImage({nullptr, 3, 2, Format::Mono8}).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromRange(nullptr, 2, 3).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromRange(z.data(), 0, 3).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromPointCloud(xyz.data(), 0U).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromPointCloud(xyz.data(), (std::numeric_limits<std::size_t>::max)()).error()
           == Error::Capacity);
    assert(GraphicsFrame::fromSurface(xyz.data(), 3U, triangle.data(), 0U).error() == Error::InvalidInput);
}

void everyResourceSharesOneBlock()
{
    const std::array<std::uint8_t, 8> pixels{1, 2, 3, 99, 4, 5, 6, 99};
    HostSource host;
    GraphicsFrameBuilder builder(host);
    builder.addImage("image", {pixels.data(), 3, 2, Format::Mono8, 4, pixels.size()}, "Camera", "primary");
    const auto range = builder.addRange("range", 2, 2, "Depth", "primary");
    const auto z = range.addZ<std::uint16_t>();
    const auto valid = range.addValidity(range->z);
    const auto x = range.addX<float>();
    const auto y = range.addY<double>();
    const auto intensity = range.addIntensity<std::int32_t>();
    const auto intensityValid = range.addValidity(range->intensity);
    const auto confidence = range.addConfidence<std::uint8_t>();
    const auto color = range.addColor<std::uint8_t>();
    const auto cloud = builder.addPointCloud("cloud", 5U, GraphicsPointCloudChannel::Rgb);
    const auto surface = builder.addSurface(
        "surface", 3U, 1U, GraphicsSurfaceChannel::Rgb | GraphicsSurfaceChannel::Scalars);
    range->z.scale = 0.5;
    range->lengthUnit = GraphicsLengthUnit::Micrometer;
    range.capture().attributes.setReal(GraphicsAttributeName::ExposureTime, 1500.0, "us");
    range.descriptor().displayName = "Range";
    InitialView3D nearView;
    nearView.distanceScale = 1.15;
    range.initialView() = nearView;
    cloud.initialView() = InitialView3D{};
    assert(host.requests == 0);

    assert(range);
    for (int index = 0; index < 4; ++index)
    {
        z.data()[index] = static_cast<std::uint16_t>(index);
        x.data()[index] = 10.0F;
        y.data()[index] = 20.0;
        valid.data()[index] = index == 1 ? 0U : 1U;
        intensity.data()[index] = -30;
        intensityValid.data()[index] = 2U;
        confidence.data()[index] = 40U;
        for (int channel = 0; channel < 3; ++channel)
            color.row(index / 2)[index % 2 * 3 + channel] = static_cast<std::uint8_t>(80 + channel);
    }
    for (int index = 0; index < 15; ++index)
    {
        cloud.xyz()[index] = static_cast<float>(index);
        cloud.rgb()[index] = static_cast<std::uint8_t>(index);
    }
    for (int index = 0; index < 9; ++index)
    {
        surface.xyz()[index] = static_cast<float>(index);
        surface.rgb()[index] = 90U;
    }
    for (std::uint32_t index = 0; index < 3U; ++index)
    {
        surface.triangles()[index] = index;
        surface.scalars()[index] = 100.0F;
    }

    const GraphicsFrame frame = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const GraphicsImageResource& image = *frame.firstImage();
    assert(image.descriptor.displayName == "Camera" && image.descriptor.groupId == "primary");
    assert(image.payload.stride == 3 && image.payload.pixels.size() == 6U);
    assert(image.payload.pixels[2] == 3U && image.payload.pixels[3] == 4U);
    const RangeFrame& sealed = frame.firstRange()->payload;
    assert(frame.firstRange()->descriptor.displayName == "Range");
    assert(!frame.firstRange()->descriptor.capture.attributes.empty());
    assert(frame.firstRange()->initialView == nearView);
    assert(sealed.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY);
    const auto heights = frame.read(sealed.z);
    assert(heights.physical(1, 1) == 1.5 && heights.value(1, 0) == 1.0 && !heights.physical(1, 0));
    assert(frame.read(sealed.x).physical(1, 1) == 10.0 && frame.read(sealed.y).physical(1, 1) == 20.0);
    assert(frame.read(sealed.intensity).physical(1, 0) == -30.0 && frame.read(sealed.confidence).physical(1, 1) == 40.0);
    assert(frame.read(sealed.color.red).value(1, 1) == 80.0 && frame.read(sealed.color.blue).value(1, 1) == 82.0);
    // All of them are channels of one component, which tells their type.
    assert(frame.sourceComponents().size() == 1U);
    const auto& added = *frame.firstSourceComponent();
    assert(added.descriptor.id == "range.samples" && added.descriptor.groupId == "primary");
    assert(added.payload.partBytes.size() == 8U && added.payload.layout.channels.size() == 10U);
    assert(!added.payload.layout.format && heights.samples().channel().role == GraphicsChannelRole::CoordinateC);
    assert(frame.read(sealed.y.samples).channel().type == GraphicsSampleType::Float
           && frame.read(sealed.y.samples).channel().bits == 64U);
    assert(frame.firstPointCloud()->payload.xyz[14] == 14.0F && frame.firstPointCloud()->payload.rgb[14] == 14U);
    assert(frame.firstPointCloud()->initialView.has_value());
    const SurfaceMeshData& mesh = frame.firstSurface()->payload;
    assert(mesh.xyz[8] == 8.0F && mesh.triangles[2] == 2U && mesh.scalars[2] == 100.0F && mesh.rgb[8] == 90U);

    // One allocation holds everything, and the host was asked for exactly its size.
    const auto* const allocation = image.payload.pixels.allocation().get();
    std::size_t used = 0U;
    const auto visit = [&](const auto& span, std::size_t, std::size_t) {
        assert(span.allocation().get() == allocation);
        const std::size_t end = span.byteOffset() + span.sizeBytes();
        if (end > used) used = end;
    };
    graphics_frame_detail::forEachSpan(frame, visit);
    assert(used == host.requestedBytes);
}

void pointScalarFieldsUseTheSameHostBlock()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto cloud = builder.addPointCloud("cloud", 3U, GraphicsPointCloudChannel::Rgb);
    const auto other = builder.addPointCloud("other", 2U); // Existing calls need no field declarations.
    const MeasurementFieldDescriptor intensity{"geometry.i", "Intensity", "ADU", MeasurementValueDomain::Native,
                                               MeasurementSampleKind::Point, 16};
    const MeasurementFieldDescriptor confidence{"geometry.c", "Confidence", "%", MeasurementValueDomain::Decoded,
                                                MeasurementSampleKind::Point, 32};
    assert(cloud.addScalarField("Intensity", intensity));
    assert(cloud.addScalarField("Confidence", confidence));
    assert(host.requests == 0);

    auto* const xyz = cloud.xyz();
    auto* const rgb = cloud.rgb();
    auto* const i = cloud.scalarValues("Intensity");
    auto* const c = cloud.scalarValues("Confidence");
    assert(xyz && rgb && i && c);
    assert(cloud.scalarValues("not-declared") == nullptr && other.scalarValues("Intensity") == nullptr);
    for (int n = 0; n < 9; ++n) { xyz[n] = static_cast<float>(n); rgb[n] = static_cast<std::uint8_t>(n + 20); }
    i[0] = 4.0F; i[1] = 5.0F; i[2] = 6.0F;
    c[0] = .25F; c[1] = .5F; c[2] = .75F;
    std::fill_n(other.xyz(), 6U, 3.0F);
    const auto frame = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const auto& point = frame.pointClouds().front().payload;
    assert(point.xyz.data() == xyz && point.rgb.data() == rgb);
    assert(point.scalarFields.size() == 2U && frame.pointClouds()[1].payload.scalarFields.empty());
    auto& first = point.scalarFields[0];
    auto& second = point.scalarFields[1];
    assert(first.name == "Intensity" && second.name == "Confidence");
    assert(first.values.data() == i && second.values.data() == c);
    assert(first.values[2] == 6.0F && second.values[2] == .75F);
    assert(first.descriptor.id == intensity.id && first.descriptor.unitSymbol == intensity.unitSymbol);
    assert(second.descriptor.sampleKind == confidence.sampleKind && second.descriptor.domain == confidence.domain);
    std::size_t used = 0, segments = 0;
    auto visit = [&](const auto& span, std::size_t, std::size_t) {
        if (span.empty()) return; // An optional, undeclared channel has no allocation.
        ++segments;
        assert(span.allocation().get() == point.xyz.allocation().get());
        used = (std::max)(used, span.byteOffset() + span.sizeBytes());
    };
    graphics_frame_detail::forEachSpan(frame, visit);
    assert(segments == 5U && used == host.requestedBytes);
    assert(cloud.scalarValues("Intensity") == nullptr && cloud.scalarValues("Confidence") == nullptr);
}

void pointScalarFieldDeclarationErrorsHaveReasons()
{
    // Ordinary declaration mistakes, not file decoding or sample-data errors.
    GraphicsFrameBuilder unnamed;
    const auto a = unnamed.addPointCloud("cloud", 2U);
    assert(!a.addScalarField(""));
    const auto missing = unnamed.publish();
    assert(!missing && missing.reason() == "point-cloud resource=cloud: a scalar field needs a non-empty name");

    GraphicsFrameBuilder duplicate;
    const auto b = duplicate.addPointCloud("cloud", 2U);
    assert(b.addScalarField("Intensity"));
    assert(!b.addScalarField("Intensity"));
    const auto repeated = duplicate.publish();
    assert(!repeated && repeated.reason() == "point-cloud resource=cloud: a scalar field name is already declared");

    GraphicsFrameBuilder late;
    const auto c = late.addPointCloud("cloud", 2U);
    assert(c.xyz());
    assert(!c.addScalarField("Intensity"));
    const auto delayed = late.publish();
    assert(!delayed && delayed.reason() == "point-cloud resource=cloud: declare scalar fields before obtaining samples");
}

void publishedSamplesAreNull()
{
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 1, 1);
    const auto z = range.addZ<float>();
    assert(!range->x && !range->intensity && !range->color);
    z.data()[0] = 7.0F;
    const GraphicsFrame frame = published(builder);
    assert(z.data() == nullptr && z.row(0) == nullptr);
    assert(samples<float>(frame, frame.firstRange()->payload.z.samples)(0, 0) == 7.0F);
}

/** Two Ranges can use the same samples, and a Range can combine delivered with new ones. */
void fieldsReferToAnyChannelOfTheFrame()
{
    const std::array<std::uint16_t, 4> codes{10U, 20U, 30U, 65535U};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01100007U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{2U, 2U};
    auto& plane = layout.parts.emplace_back();
    plane.kind = GraphicsSampleStorageKind::Raster;
    plane.extent = layout.extent;
    plane.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
    plane.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    GraphicsFrameBuilder builder;
    const auto source = builder.addSourceComponent("device", layout, {{codes.data(), sizeof(codes)}});
    const auto range = builder.addRange("range", 2, 2);
    range->z.samples = source.channel(0U);
    range->z.scale = 0.001;
    range->z.invalidValue = 65535.0;
    const auto intensity = range.addIntensity<float>();
    for (int index = 0; index < 4; ++index) intensity.data()[index] = 0.5F;
    const auto again = builder.addRange("again", 2, 2);
    again->z = range->z;
    again->z.scale = 1.0;
    const auto frame = published(builder);
    const auto& first = frame.ranges()[0].payload;
    assert(frame.read(first.z).physical(1, 0) == 20.0 * 0.001 && !frame.read(first.z).physical(1, 1));
    assert(frame.read(frame.ranges()[1].payload.z).physical(1, 0) == 20.0);
    assert(frame.sourceComponents().size() == 2U && holds(frame, first.z.samples, codes));
}

void sourcesAreConverted()
{
    const std::array<std::uint16_t, 4> wide{0x0102U, 0x00FFU, 0x0100U, 0xFFF0U};
    GraphicsImageSource source{wide.data(), 2, 2, Format::Mono16};
    assert(samples16(copied(source)) == std::vector<std::uint16_t>(wide.begin(), wide.end()));

    source.conversion = GraphicsImageConversion::SwapByteOrder;
    assert((samples16(copied(source)) == std::vector<std::uint16_t>{0x0201U, 0xFF00U, 0x0001U, 0xF0FFU}));

    source.conversion = GraphicsImageConversion::ShiftMono16;
    source.significantBits = 12U;
    const GraphicsImage shifted = copied(source);
    assert(shifted.declaredMonoSourceBits == 12U);
    assert((samples16(shifted) == std::vector<std::uint16_t>{0x0010U, 0x000FU, 0x0010U, 0x0FFFU}));

    source.conversion = GraphicsImageConversion::NarrowMono16To8;
    const GraphicsImage narrowed = copied(source);
    assert(narrowed.pixelFormat == Format::Mono8 && narrowed.stride == 2 && narrowed.pixels.size() == 4U);
    assert(narrowed.pixels[0] == 255U && narrowed.pixels[1] == 255U && narrowed.pixels[3] == 255U);

    const std::array<std::uint32_t, 1> value{0x01020304U};
    std::array<std::uint8_t, 4> swapped{};
    std::memcpy(swapped.data(), value.data(), 4U);
    std::swap(swapped[0], swapped[3]);
    std::swap(swapped[1], swapped[2]);
    const GraphicsImage words =
        copied({swapped.data(), 1, 1, Format::Mono32, 0, 0U, GraphicsImageConversion::SwapByteOrder});
    assert(std::memcmp(words.data(), value.data(), 4U) == 0);
}

void shortSourcesAreZeroFilled()
{
    // Exact heap blocks let AddressSanitizer find a read past the stated bytes.
    const std::vector<std::uint8_t> bytes{1, 2, 3, 0xEE, 4, 5};
    const GraphicsImage padded = copied({bytes.data(), 3, 3, Format::Mono8, 4, bytes.size()});
    const std::array<std::uint8_t, 9> expected{1, 2, 3, 4, 5, 0, 0, 0, 0};
    assert(padded.stride == 3 && std::memcmp(padded.data(), expected.data(), expected.size()) == 0);

    // The last row of a source does not need its padding.
    const std::vector<std::uint8_t> tight{1, 2, 3, 0xEE, 4, 5, 6};
    assert(copied({tight.data(), 3, 2, Format::Mono8, 4}).pixels[5] == 6U);

    // Half a sample is missing, not converted.
    const std::vector<std::uint8_t> half{0x01, 0x02, 0x03};
    for (const auto conversion : {GraphicsImageConversion::SwapByteOrder, GraphicsImageConversion::NarrowMono16To8})
    {
        const GraphicsImage image = copied({half.data(), 2, 1, Format::Mono16, 0, half.size(), conversion});
        for (std::size_t index = image.pixels.size() / 2U; index < image.pixels.size(); ++index)
            assert(image.pixels[index] == 0U);
    }

    const std::vector<std::uint8_t> jpeg{0xFF, 0xD8, 0xFF, 0xD9, 7};
    const GraphicsImage compressed = copied({jpeg.data(), 640, 480, Format::Jpeg, 0, jpeg.size()});
    assert(compressed.pixels.size() == jpeg.size() && compressed.pixels[4] == 7U && compressed.width == 640);

    const std::vector<std::uint8_t> raw{1, 2, 3, 4, 5, 6};
    assert(copied({raw.data(), 7, 2, Format::Raw, 3}).stride == 3);
}

void badDescriptionsAreRefused()
{
    const std::array<std::uint8_t, 64> bytes{};
    using Failure = GraphicsImageFailure;
    using Conversion = GraphicsImageConversion;
    const struct
    {
        GraphicsImageSource source;
        Failure failure;
    } cases[] = {
        {{bytes.data(), 0, 2, Format::Mono8}, Failure::InvalidDimensions},
        {{bytes.data(), 2, -1, Format::Mono8}, Failure::InvalidDimensions},
        {{bytes.data(), 2, 2, Format::Unknown}, Failure::UnsupportedFormat},
        {{bytes.data(), 2, 2, Format::Mono8, -4}, Failure::InvalidStride},
        {{bytes.data(), 2, 2, Format::Raw}, Failure::InvalidStride},
        {{bytes.data(), 4, 2, Format::Mono8, 3}, Failure::StrideBelowMinimum},
        {{bytes.data(), 3, 2, Format::YCbCr422_8}, Failure::OddWidth},
        {{bytes.data(), 4, 4, Format::Jpeg}, Failure::MissingBytes},
        {{bytes.data(), 4, 4, Format::Mono8, 0, 0U, Conversion::SwapByteOrder}, Failure::UnsupportedConversion},
        {{bytes.data(), 4, 4, Format::Mono16, 0, 0U, Conversion::ShiftMono16}, Failure::UnsupportedConversion},
        {{bytes.data(), 4, 4, Format::Mono16, 0, 0U, Conversion::ShiftMono16, 16U}, Failure::UnsupportedConversion},
        {{bytes.data(), 4, 4, Format::Mono8, 0, 0U, Conversion::NarrowMono16To8}, Failure::UnsupportedConversion},
    };
    for (const auto& entry : cases)
    {
        assert(entry.source.failure() == entry.failure);
        HostSource host;
        GraphicsFrameBuilder builder(host);
        const auto image = builder.addImage("image", entry.source);
        image->frameSequence = 1U; // The result stays usable, so a producer needs no check here.
        assert(!image && image.data() == nullptr);
        assert(builder.publish().error() == Error::InvalidInput && host.requests == 0);
    }
}

void theProducerFillsAnImage()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto tight = builder.addImage("tight", 3, 2, Format::Mono16, "Tight", "group");
    const auto padded = builder.addImage("padded", 3, 2, Format::Mono8, {}, {}, 8);
    const auto raw = builder.addImage("raw", 100, 2, Format::Raw, {}, {}, 5);
    assert(tight->stride == 6 && padded->stride == 8 && raw->stride == 5);
    assert(tight && host.requests == 1);
    std::memset(tight.data(), 1, tight->pixels.size());
    std::memset(padded.data(), 2, padded->pixels.size());
    std::memset(raw.data(), 3, raw->pixels.size());
    const GraphicsFrame frame = published(builder);
    assert(frame.images()[0].descriptor.displayName == "Tight" && frame.images()[0].descriptor.groupId == "group");
    assert(frame.images()[0].payload.pixels.size() == 12U && frame.images()[0].payload.pixels[11] == 1U);
    assert(frame.images()[1].payload.pixels.size() == 16U && frame.images()[1].payload.pixels[15] == 2U);
    assert(frame.images()[2].payload.pixels.size() == 10U && frame.images()[2].payload.pixels[9] == 3U);

    const auto reason = [](const int width, const int height, const Format format, const int stride = 0) {
        GraphicsFrameBuilder refused;
        assert(refused.addImage("image", width, height, format, {}, {}, stride).data() == nullptr);
        return refused.publish().reason();
    };
    assert(reason(0, 2, Format::Mono8) == "image resource=image: width and height must be positive");
    assert(reason(4, 2, Format::Mono8, 3) == "image resource=image: the stride is smaller than one row");
    assert(reason(4, 2, Format::Raw) == "image resource=image: the stride is missing, negative or too large");
    assert(reason(4, 2, Format::Jpeg) == "image resource=image: there are no image bytes");
}

void errorsSayWhatIsWrong()
{
    // A camera that delivers no buffer must not become an image with undefined samples.
    GraphicsFrameBuilder missing;
    const auto image = missing.addImage("image", {nullptr, 4, 4, Format::Mono8});
    assert(image.data() == nullptr);
    const auto refused = missing.publish();
    assert(refused.error() == Error::InvalidInput);
    assert(refused.reason() == "image resource=image: there are no image bytes");

    const auto rejected = [](const auto& change) {
        GraphicsFrameBuilder builder;
        auto range = builder.addRange("range", 1, 1);
        range.addZ<float>().data()[0] = 1.0F;
        change(builder, range);
        const auto result = builder.publish();
        assert(result.error() == Error::InvalidInput);
        return result.reason();
    };
    using Range = GraphicsFrameBuilder::Range;
    const std::string scales = "range resource=range: scales and offsets must be finite";
    // Static, because MSVC refuses to use a local constant in a lambda that captures nothing.
    static constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    static constexpr double infinity = std::numeric_limits<double>::infinity();
    // A frame that no file could store is refused here, where the producer sees it.
    assert(rejected([](auto&, Range& range) { range->z.scale = nan; }) == scales);
    assert(rejected([](auto&, Range& range) { range->xOffset = infinity; }) == scales);
    assert(rejected([](auto&, Range& range) {
               range->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
               range->yScale = 0.0;
           }) == "range resource=range: the X and Y scales must not be zero");
    // Distances without their mode would be ignored, so the producer hears about it.
    for (double RangeFrame::* const distance :
         {&RangeFrame::xScale, &RangeFrame::yScale, &RangeFrame::xOffset, &RangeFrame::yOffset})
        assert(rejected([distance](auto&, Range& range) { (*range).*distance = 0.5; })
               == "range resource=range: X and Y scales and offsets need the UniformPhysical coordinate mode");
    for (const auto mode : {RangeFrameXYCoordinateMode::PixelGrid, RangeFrameXYCoordinateMode::UniformPhysical})
        assert(rejected([mode](GraphicsFrameBuilder& builder, Range&) {
                   const float place = 0.0F;
                   const auto range = builder.addRange("explicit", 1, 1);
                   range.addZ(&place);
                   range.addX(&place);
                   range.addY(&place);
                   range->xyCoordinateMode = mode;
                   assert(range); // Copies the samples now.
               }) == "range resource=explicit: X and Y samples need the ExplicitXY coordinate mode");
    const auto range = [](const std::string& problem) { return "range resource=range: " + problem; };
    assert(rejected([](auto&, Range& target) { target->z = {}; }) == range("there are no Z samples"));
    assert(rejected([](auto&, Range& target) { target->x = target->z; }) == range("X and Y need samples each, or none"));
    assert(rejected([](auto&, Range& target) { target->intensity.validity = target->z.samples; })
           == range("a field has validity but no samples"));
    assert(rejected([](auto&, Range& target) { target->color.red = target->z.samples; })
           == range("a color needs red, green and blue"));
    assert(rejected([](auto&, Range& target) { target->z.samples.componentId = "other"; })
           == range("a field refers to a source component that does not exist"));
    assert(rejected([](auto&, Range& target) { target->z.samples.channel = 1U; })
           == range("a field refers to a channel that does not exist"));
    assert(rejected([](auto&, Range& target) { target->width = 2; })
           == range("a field refers to a channel of another size"));
    const auto refusedAdd = [](const auto& change) {
        GraphicsFrameBuilder builder;
        change(builder.addRange("range", 1, 1));
        return builder.publish().reason();
    };
    assert(refusedAdd([](const Range& target) {
               (void)target.template addZ<float>();
               (void)target.template addZ<float>();
           }) == range("a field already has samples"));
    assert(refusedAdd([](const Range& target) { target.addZ(static_cast<const float*>(nullptr)); })
           == range("there are no samples to add"));
    assert(rejected([](auto&, Range& range) { range->lengthUnit = static_cast<GraphicsLengthUnit>(9); })
           == "range resource=range: the length unit is unknown");
    assert(rejected([](auto&, Range& range) {
               range->xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(-1);
           }) == "range resource=range: the X/Y coordinate mode is unknown");
    assert(rejected([](auto&, Range& range) { range->xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY; })
           == "range resource=range: explicit X/Y coordinates are missing");
    assert(rejected([](auto&, Range& range) {
               range->intensityField.domain = static_cast<MeasurementValueDomain>(9);
           }) == "range resource=range: a field descriptor has an unknown domain or sample kind");
    assert(rejected([](auto&, Range& range) { range.initialView() = InitialView3D{{0.0, nan, 1.0}}; })
           == "range resource=range has an initial view that is not finite");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               (void)builder.addRange("range", 1, 1).addZ<float>();
           }) == "duplicate resource id=range");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               builder.addImage("image", 1, 1, Format::Mono8)->packing = static_cast<GraphicsImagePacking>(256);
           }) == "image resource=image: the pixel format cannot have this packing");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               builder.addPointCloud("cloud", 1U)->coordinateUnit = static_cast<GraphicsLengthUnit>(9);
           }) == "point-cloud resource=cloud: the coordinate unit is unknown");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) { (void)builder.addSurface("mesh", 3U, 0U); })
           == "surface resource=mesh: there are no triangles");

    // A range claims no X/Y distances by itself, and a mirrored axis is allowed.
    GraphicsFrameBuilder grid;
    const auto plain = grid.addRange("grid", 1, 1);
    (void)plain.addZ<float>();
    assert(plain->xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid);
    auto mirrored = grid.addRange("mirrored", 1, 1);
    mirrored->z = plain->z;
    mirrored->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    mirrored->xScale = -1.0;
    assert(grid.publish());

    // An error without its own reason has the text of its code, and a value has no reason.
    HostSource host;
    host.refusal = Error::NoReadyCredit;
    GraphicsFrameBuilder full(host);
    (void)full.addRange("range", 1, 1).addZ<float>();
    const auto dropped = full.publish();
    assert(dropped.error() == Error::NoReadyCredit && !dropped.reason().empty());
    GraphicsFrameBuilder good;
    (void)good.addRange("range", 1, 1).addZ<float>();
    assert(good.publish().reason().empty());

    bool thrown = false;
    try
    {
        (void)dropped.value();
    }
    catch (const std::bad_optional_access&)
    {
        thrown = true;
    }
    assert(thrown);
}

void resourcesAfterPublishingAreHarmless()
{
    GraphicsFrameBuilder builder;
    (void)builder.addRange("first", 1, 1).addZ<float>();
    const auto range = builder.addRange("range", 1, 1);
    const auto z = range.addZ<float>();
    z.data()[0] = 1.0F;
    const GraphicsFrame frame = published(builder);
    range->z.scale = 5.0;
    range.descriptor().id = "changed";
    builder.metadata().frameId = "changed";
    assert(z.data() == nullptr && !range && range.addZ<float>().data() == nullptr);
    assert(frame.ranges()[1].payload.z.scale == 1.0 && frame.ranges()[1].descriptor.id == "range");
    assert(frame.metadata().frameId.empty());
}

void theFirstErrorIsKept()
{
    HostSource host;
    host.refusal = Error::NoReadyCredit;
    GraphicsFrameBuilder builder(host);
    const auto range = builder.addRange("range", 2, 2);
    const auto z = range.addZ<float>();
    assert(!range && z.data() == nullptr);
    const auto bad = builder.addRange("bad", 0, 0);
    assert(bad.addZ<float>().data() == nullptr && builder.reserve(8U) == nullptr);
    assert(builder.publish().error() == Error::NoReadyCredit && host.requests == 1);

    GraphicsFrameBuilder empty;
    assert(empty.publish().error() == Error::InvalidInput);
    GraphicsFrameBuilder duplicate;
    duplicate.addRange("same", 1, 1).addZ<float>().data()[0] = 0.0F;
    duplicate.addRange("same", 1, 1).addZ<float>().data()[0] = 0.0F;
    assert(duplicate.publish().error() == Error::InvalidInput);

    GraphicsFrameBuilder once;
    once.addRange("range", 1, 1).addZ<float>().data()[0] = 0.0F;
    assert(once.publish());
    const auto again = once.publish();
    assert(again.error() == Error::InvalidInput && again.reason() == "The builder has already published its frame.");
    assert(once.addRange("late", 1, 1).addZ<float>().data() == nullptr);
}

void addingAfterFilling()
{
    GraphicsFrameBuilder builder;
    const auto first = builder.addRange("first", 2, 1).addZ<float>();
    float* const written = first.data();
    written[0] = written[1] = 1.0F;
    builder.addRange("second", 1, 1).addZ<float>().data()[0] = 2.0F;
    assert(first.data() == written);
    const GraphicsFrame frame = published(builder);
    assert(samples<float>(frame, frame.ranges()[0].payload.z.samples)(1, 0) == 1.0F);
    assert(samples<float>(frame, frame.ranges()[1].payload.z.samples)(0, 0) == 2.0F);

    HostSource host;
    GraphicsFrameBuilder hosted(host);
    hosted.addRange("first", 1, 1).addZ<float>().data()[0] = 1.0F;
    assert(hosted.addRange("second", 1, 1).addZ<float>().data() == nullptr);
    assert(hosted.publish().error() == Error::InvalidInput && host.requests == 1);
}

void reservedMemoryIsDescribedLater()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    std::uint8_t* const memory = builder.reserve(64U);
    assert(memory != nullptr && host.requests == 1 && host.requestedBytes == 64U);
    for (int index = 0; index < 64; ++index) memory[index] = static_cast<std::uint8_t>(index);
    builder.addImage("padded", {memory + 8, 3, 2, Format::Mono8, 8});
    builder.addImage("short", {memory + 32, 4, 2, Format::Mono16, 0, 6U});
    const GraphicsFrame frame = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const GraphicsImage& padded = frame.images()[0].payload;
    assert(padded.data() == memory + 8 && padded.stride == 8 && padded.data()[8] == 16U);
    const GraphicsImage& cut = frame.images()[1].payload;
    assert(cut.data() == memory + 32 && cut.data()[5] == 37U && cut.data()[6] == 0U && cut.data()[15] == 0U);

    // What does not fit in place needs new memory, which a host does not give.
    HostSource second;
    GraphicsFrameBuilder outside(second);
    std::uint8_t* const small = outside.reserve(8U);
    outside.addImage("image", {small, 4, 4, Format::Mono8, 0, 8U});
    assert(outside.publish().error() == Error::InvalidInput);

    GraphicsFrameBuilder local;
    std::uint8_t* const block = local.reserve(8U);
    std::memset(block, 5, 8U);
    local.addImage("image", {block, 4, 4, Format::Mono8, 0, 8U});
    const GraphicsFrame grown = published(local);
    assert(grown.firstImage()->payload.pixels[7] == 5U && grown.firstImage()->payload.pixels[8] == 0U);
    GraphicsFrameBuilder nothing;
    assert(nothing.reserve(0U) == nullptr && nothing.publish().error() == Error::InvalidInput);
}

void manyResourcesFit()
{
    GraphicsFrameBuilder builder;
    for (int index = 0; index < 20; ++index)
    {
        const auto range = builder.addRange(std::to_string(index), 1, 1);
        (void)range.addZ<float>();
        range->z.offset = index;
    }
    builder.addRange("last", 1, 1).addZ<float>().data()[0] = 3.0F;
    const GraphicsFrame frame = published(builder);
    for (const GraphicsRangeResource& range : frame.ranges()) assert(part(frame, range.payload.z.samples).size() == 4U);
    assert(frame.ranges().size() == 21U && frame.ranges()[19].payload.z.offset == 19.0);
    assert(samples<float>(frame, frame.ranges()[20].payload.z.samples)(0, 0) == 3.0F);
}

void aWarmStreamAllocatesNoBookkeeping()
{
    const std::array<std::uint8_t, 6> pixels{};
    HostSource host;
    const auto build = [&] {
        GraphicsFrameBuilder builder(host);
        for (const char* const id : {"left-image-of-the-camera", "right-image-of-the-camera"})
            builder.addImage(id, {pixels.data(), 3, 2, Format::Mono8}, "A display name on the heap", "primary-group");
        const auto range = builder.addRange("range-of-the-same-camera", 8, 8, "A display name on the heap");
        const auto z = range.addZ<float>();
        const auto intensity = range.addIntensity<std::uint16_t>();
        const auto valid = range.addValidity(range->intensity);
        if (range)
        {
            z.data()[0] = 1.0F;
            intensity.data()[0] = valid.data()[0] = 1U;
        }
        return static_cast<bool>(builder.publish());
    };
    for (int index = 0; index < 3; ++index) assert(build());
    countAllocations = true;
    allocations = 0U;
    bool built = true;
    for (int index = 0; index < 10; ++index) built = build() && built;
    countAllocations = false;
    assert(built && host.pool->stats().fallbacks == 0U);
    // The sample block uses the aligned operator new, which this test does not count.
    assert(allocations == 0U);
}

void metadataIsFilledInSteps()
{
    HostSource host;
    for (int frame = 0; frame < 2; ++frame)
    {
        GraphicsFrameBuilder builder(host);
        // The recycled content of the previous frame leaves nothing behind.
        assert(builder.metadata().sourceName.empty() && builder.metadata().frameId.empty());
        assert(!builder.metadata().frameIndex && builder.metadata().attributes.empty());

        builder.metadata().sourceName = "camera";
        const auto z = builder.addRange("range", 1, 1).addZ<float>();
        builder.metadata().frameId = std::to_string(frame);
        z.data()[0] = 1.0F; // obtains the memory of the host
        builder.metadata().frameIndex = 7U;
        builder.metadata().attributes.setInteger("tag", 3);

        const GraphicsFrame result = published(builder);
        assert(result.metadata().sourceName == "camera");
        assert(result.metadata().frameId == std::to_string(frame) && result.metadata().frameIndex == 7U);
        assert(result.metadata().attributes.size() == 1U);
    }
    assert(host.pool->stats().createdSlots == 1U);

    // Metadata alone is not a frame.
    GraphicsFrameBuilder empty;
    empty.metadata().frameId = "1";
    assert(!empty.publish());
}

void aSourceWithoutAPoolStillWorks()
{
    class Plain final : public GraphicsFrameContextSource
    {
        GraphicsResult<GraphicsFrameContext> beginFrame(std::size_t) noexcept override
        {
            return GraphicsFrameContext::local();
        }
    } plain;
    GraphicsFrameBuilder builder(plain);
    builder.addRange("range", 1, 1).addZ<float>().data()[0] = 1.0F;
    assert(published(builder).hasRangeFrame());
    GraphicsLocalFrameContextSource local;
    GraphicsFrameBuilder second(local);
    second.addRange("range", 1, 1).addZ<float>().data()[0] = 1.0F;
    assert(published(second).hasRangeFrame() && local.contentPoolStats().acquisitions == 1U);
}

/** Writes one code of @p bits as @p packing says, bit by bit and apart from the readers of the engine. */
void putCode(std::uint8_t* const row, const int index, const int bits, const GraphicsImagePacking packing, unsigned code)
{
    int start = index * bits;
    if (packing == GraphicsImagePacking::LowBits || packing == GraphicsImagePacking::HighBits)
        start = index * 16 + (packing == GraphicsImagePacking::HighBits ? 16 - bits : 0);
    if (packing == GraphicsImagePacking::PackedPairs)
    {
        const int pair = index / 2 * 24;
        const bool second = index % 2 != 0;
        const unsigned low = code & ((1U << (bits - 8)) - 1U);
        row[(pair + (second ? 16 : 0)) / 8] = static_cast<std::uint8_t>(code >> (bits - 8));
        start = pair + (second ? 12 : 8);
        code = low;
    }
    for (int bit = 0; bit < bits; ++bit)
        if ((code & (1U << bit)) != 0U)
            row[(start + bit) / 8] = static_cast<std::uint8_t>(row[(start + bit) / 8] | (1U << ((start + bit) % 8)));
}

/** A Bayer or Mono image of 10, 12 or 14 bits keeps its bytes on every way into a frame. */
void everyPackingKeepsItsSamples()
{
    using Packing = GraphicsImagePacking;
    constexpr int width = 7, height = 3;
    int checked = 0;
    for (const Format format : {Format::Mono10, Format::Mono12, Format::Mono14, Format::BayerRG10, Format::BayerGR12,
                                Format::BayerBG14, Format::BiColorRGBG10, Format::RGB12})
        for (const Packing packing : {Packing::Packed, Packing::LowBits, Packing::HighBits, Packing::PackedPairs})
            for (const std::size_t padding : {std::size_t{0}, std::size_t{4}})
            {
                const auto& info = graphicsImagePixelFormatInfo(format);
                const std::size_t rowBytes = GraphicsImageValidation::minimumRowBytes(format, packing, width);
                GraphicsImageSource source{nullptr, width, height, format, static_cast<int>(rowBytes + padding)};
                source.packing = packing;
                if (!GraphicsImageValidation::supportsPacking(format, packing))
                {
                    std::uint8_t byte = 0;
                    source.data = &byte;
                    assert(source.failure() == GraphicsImageFailure::UnsupportedPacking);
                    continue;
                }
                const std::size_t stride = rowBytes + padding;
                FixedSource device(stride * height);
                device.fill(0xE7U);
                for (int y = 0; y < height; ++y)
                {
                    auto* const row = device.data() + static_cast<std::size_t>(y) * stride;
                    std::memset(row, 0, rowBytes);
                    for (int sample = 0; sample < width * info.componentCount; ++sample)
                        putCode(row, sample, info.componentBits, packing,
                                (1U << info.componentBits) - 1U - 37U * static_cast<unsigned>(sample + 5 * y));
                }
                const std::vector<std::uint8_t> delivered(device.data(), device.data() + device.size());
                const auto keepsSamples = [&](const GraphicsImage& image, const std::size_t expectedStride) {
                    assert(image.isValid() && image.packing == packing && image.pixelFormat == format);
                    assert(static_cast<std::size_t>(image.stride) == expectedStride);
                    for (std::size_t y = 0U; y < height; ++y)
                        assert(std::memcmp(image.data() + y * expectedStride, delivered.data() + y * stride, rowBytes) == 0);
                };

                // Rows from other memory are stored without their padding.
                source.data = delivered.data();
                keepsSamples(copied(source), rowBytes);

                // The memory of reserve() keeps the stride.
                GraphicsFrameBuilder reserving;
                std::uint8_t* const reserved = reserving.reserve(delivered.size());
                std::memcpy(reserved, delivered.data(), delivered.size());
                source.data = reserved;
                reserving.addImage("image", source);
                const GraphicsFrame reservedFrame = published(reserving);
                assert(reservedFrame.firstImage()->payload.data() == reserved);
                keepsSamples(reservedFrame.firstImage()->payload, stride);

                // The buffer of a device is used in place. Only the padding behind the samples is cleared.
                source.data = device.data();
                GraphicsFrameBuilder fixed(device);
                fixed.addImage("image", source);
                const GraphicsFrame fixedFrame = published(fixed);
                const GraphicsImage& inPlace = fixedFrame.firstImage()->payload;
                assert(inPlace.data() == device.data());
                keepsSamples(inPlace, stride);
                for (std::size_t y = 0U; y < height; ++y)
                    for (std::size_t x = rowBytes; x < stride; ++x) assert(inPlace.data()[y * stride + x] == 0U);

                // A producer that writes the samples itself gets rows of the size that the packing needs.
                GraphicsFrameBuilder filling;
                auto filled = filling.addImage("image", width, height, format, {}, {}, 0, packing);
                assert(static_cast<std::size_t>(filled->stride) == rowBytes);
                for (std::size_t y = 0U; y < height; ++y)
                    std::memcpy(filled.data() + y * rowBytes, delivered.data() + y * stride, rowBytes);
                keepsSamples(published(filling).firstImage()->payload, rowBytes);

                // Rows of another packing are refused when they are too short, never read as this one.
                if (rowBytes > GraphicsImageValidation::minimumRowBytes(format, Packing::Packed, width))
                {
                    source.stride = static_cast<int>(rowBytes) - 1;
                    assert(source.failure() == GraphicsImageFailure::StrideBelowMinimum);
                }
                ++checked;
            }
    assert(checked == 2 * (8 * 3 + 4));

    // Big-endian words of 12 bits are swapped like the ones of 16 bits.
    const std::uint8_t swapped[]{0x0A, 0xBC, 0x01, 0x23};
    GraphicsImageSource words{swapped, 2, 1, Format::BayerRG12};
    words.packing = Packing::LowBits;
    words.conversion = GraphicsImageConversion::SwapByteOrder;
    const GraphicsImage ordered = copied(words);
    assert(ordered.data()[0] == 0xBCU && ordered.data()[1] == 0x0AU && ordered.data()[3] == 0x01U);
    words.packing = Packing::Packed;
    assert(words.failure() == GraphicsImageFailure::UnsupportedConversion);
}

void fixedBufferBuilderWorksWithoutReserveAndRejectsOverlap()
{
    // Works without reserve(): zero-copy placement, row padding cleared, short payload tail cleared.
    FixedSource source(64U);
    source.fill(0xABU);
    // Write 3x2 Mono8 image with stride 8 at offset 0 (row padding bytes [3..7] and [11..15] have 0xAB).
    for (int row = 0; row < 2; ++row)
        for (int col = 0; col < 3; ++col)
            source.data()[row * 8 + col] = static_cast<std::uint8_t>(10 + row * 3 + col);
    {
        GraphicsFrameBuilder builder(source);
        builder.addImage("padded", {source.data(), 3, 2, Format::Mono8, 8});
        const GraphicsFrame frame = published(builder);
        const GraphicsImage& img = frame.firstImage()->payload;
        assert(img.data() == source.data());
        assert(img.stride == 8);
        assert(img.data()[0] == 10U && img.data()[2] == 12U);
        assert(img.data()[3] == 0U && img.data()[7] == 0U);
        assert(img.data()[8] == 13U && img.data()[10] == 15U);
        assert(img.data()[11] == 0U && img.data()[15] == 0U);
    }

    // Short payload: bytes past source.bytes are zeroed even when pre-filled with 0xCD.
    source.fill(0xCDU);
    {
        GraphicsFrameBuilder builder(source);
        builder.addImage("short", {source.data(), 4, 2, Format::Mono8, 0, 5U});
        const GraphicsFrame frame = published(builder);
        const GraphicsImage& img = frame.firstImage()->payload;
        assert(img.data() == source.data());
        assert(img.data()[0] == 0xCDU && img.data()[4] == 0xCDU);
        assert(img.data()[5] == 0U && img.data()[7] == 0U);
    }

    // Past-end overlap is refused with a clear message and never copied onto itself.
    {
        GraphicsFrameBuilder builder(source);
        builder.addImage("past-end", {source.data() + 56, 4, 4, Format::Mono8});
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput);
        assert(result.reason().find("reach outside the fixed frame buffer") != std::string::npos);
    }

    // Partial overlap starting before the buffer is refused with a clear message.
    {
        class SubFixedSource final : public GraphicsFrameContextSource
        {
        public:
            SubFixedSource(std::uint8_t* const ptr, const std::size_t len)
                : m_len(len)
                , m_allocator(std::make_shared<Alloc>(ptr, len))
            {
            }
        private:
            class Ref final : public GraphicsAllocation
            {
            public:
                Ref(std::byte* const p, const std::size_t n) noexcept
                    : GraphicsAllocation(p, n, GraphicsAllocationOrigin::Managed, 0U, GraphicsAllocationState::Writable)
                {
                }
                void destroy() noexcept override { delete this; }
            };
            class Alloc final : public GraphicsFrameAllocator
            {
            public:
                Alloc(std::uint8_t* const p, const std::size_t n) noexcept : m_p(p), m_n(n) {}
                GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t b, std::size_t) noexcept override
                {
                    if (b > m_n) return GraphicsFrameError::Capacity;
                    return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(new Ref(reinterpret_cast<std::byte*>(m_p), m_n)), 0U, b};
                }
                std::uint8_t* m_p;
                std::size_t m_n;
            };
            GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t b) noexcept override
            {
                return b <= m_len ? GraphicsResult<GraphicsFrameContext>(GraphicsFrameContext(m_allocator, m_pool))
                                  : GraphicsResult<GraphicsFrameContext>(GraphicsFrameError::Capacity);
            }
            std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override { return m_pool; }
            std::size_t fixedBufferBytes() const noexcept override { return m_len; }
            std::size_t m_len;
            std::shared_ptr<Alloc> m_allocator;
            std::shared_ptr<GraphicsFrameContentPool> m_pool = GraphicsFrameContentPool::create(4U);
        };

        std::vector<std::uint8_t> arena(96U, 0x11U);
        SubFixedSource sub(arena.data() + 32U, 32U);
        GraphicsFrameBuilder beforeStart(sub);
        beforeStart.addImage("before-start", {arena.data() + 28U, 4, 4, Format::Mono8});
        const auto badBefore = beforeStart.publish();
        assert(!badBefore && badBefore.error() == Error::InvalidInput);
        assert(badBefore.reason().find("reach outside the fixed frame buffer") != std::string::npos);

        // Misaligned in-buffer image falls back to ordinary frame memory cleanly (no "not aligned" error)
        // and leaves the fixed buffer bytes untouched.
        arena[33U] = 0x12U; arena[34U] = 0x34U; arena[35U] = 0x56U; arena[36U] = 0x78U;
        arena[37U] = 0x9AU; arena[38U] = 0xBCU; arena[39U] = 0xDEU; arena[40U] = 0xF0U;
        GraphicsFrameBuilder misaligned(sub);
        misaligned.addImage("unaligned", {arena.data() + 33U, 2, 2, Format::Mono16});
        const GraphicsFrame alignedOut = published(misaligned);
        const GraphicsImage& alignedImg = alignedOut.firstImage()->payload;
        assert(alignedImg.data() != arena.data() + 33U);
        assert(reinterpret_cast<std::uintptr_t>(alignedImg.data()) % alignof(std::uint16_t) == 0U);
        assert(std::memcmp(alignedImg.data(), arena.data() + 33U, 8U) == 0);
        assert(arena[33U] == 0x12U && arena[40U] == 0xF0U);

        // Converted in-buffer image falls back to ordinary frame memory cleanly (one copy, no error)
        // and leaves the fixed buffer bytes untouched.
        arena[32U] = 0x12U; arena[33U] = 0x34U; arena[34U] = 0x56U; arena[35U] = 0x78U;
        arena[36U] = 0x9AU; arena[37U] = 0xBCU; arena[38U] = 0xDEU; arena[39U] = 0xF0U;
        GraphicsFrameBuilder converted(sub);
        GraphicsImageSource swapped{arena.data() + 32U, 2, 2, Format::Mono16};
        swapped.conversion = GraphicsImageConversion::SwapByteOrder;
        converted.addImage("swapped", swapped);
        const GraphicsFrame convOut = published(converted);
        const GraphicsImage& convImg = convOut.firstImage()->payload;
        assert(convImg.data() != arena.data() + 32U);
        assert(convImg.data()[0] == 0x34U && convImg.data()[1] == 0x12U);
        assert(convImg.data()[6] == 0xF0U && convImg.data()[7] == 0xDEU);
        // Device bytes untouched in fixed buffer!
        assert(arena[32U] == 0x12U && arena[33U] == 0x34U);

        // Explicit reserve() on a fixed-buffer builder is refused cleanly.
        GraphicsFrameBuilder doubleReserve(sub);
        assert(doubleReserve.reserve(16U) == nullptr);
        assert(doubleReserve.publish().error() == Error::InvalidInput);
    }

    // Additional resources (point cloud + named scalar field, foreign/converted images) are placed in
    // free bytes of the fixed buffer without overwriting device bytes, regardless of add*() order.
    {
        FixedSource big(256U);
        const auto checkCombined = [&](const bool addCloudFirst) {
            big.fill(0x55U);
            // Device writes a 4x4 Mono8 image at offset 32..48 with pattern 0xA0..0xAF.
            for (std::size_t k = 0U; k < 16U; ++k) big.data()[32U + k] = static_cast<std::uint8_t>(0xA0U + k);
            std::array<std::uint8_t, 16> foreignPixels{};
            for (std::size_t k = 0U; k < 16U; ++k) foreignPixels[k] = static_cast<std::uint8_t>(0x10U + k);

            GraphicsFrameBuilder builder(big);
            std::optional<GraphicsFrameBuilder::PointCloud> cloud;
            if (addCloudFirst)
            {
                cloud.emplace(builder.addPointCloud("cloud", 4U));
                assert(cloud->addScalarField("intensity"));
                builder.addImage("foreign", {foreignPixels.data(), 4, 4, Format::Mono8});
                builder.addImage("direct", {big.data() + 32U, 4, 4, Format::Mono8});
            }
            else
            {
                builder.addImage("direct", {big.data() + 32U, 4, 4, Format::Mono8});
                cloud.emplace(builder.addPointCloud("cloud", 4U));
                assert(cloud->addScalarField("intensity"));
                builder.addImage("foreign", {foreignPixels.data(), 4, 4, Format::Mono8});
            }
            float* const xyz = cloud->xyz();
            float* const intensity = cloud->scalarValues("intensity");
            assert(xyz != nullptr && intensity != nullptr);
            for (std::size_t p = 0U; p < 4U; ++p)
            {
                xyz[p * 3U + 0U] = static_cast<float>(p);
                xyz[p * 3U + 1U] = static_cast<float>(p + 1U);
                xyz[p * 3U + 2U] = static_cast<float>(p + 2U);
                intensity[p] = static_cast<float>(100U + p);
            }
            const GraphicsFrame frame = published(builder);
            assert(frame.images().size() == 2U);
            assert(frame.pointClouds().size() == 1U);
            const GraphicsImage* directImg = nullptr;
            const GraphicsImage* foreignImg = nullptr;
            for (const auto& entry : frame.images())
            {
                if (entry.descriptor.id == "direct") directImg = &entry.payload;
                if (entry.descriptor.id == "foreign") foreignImg = &entry.payload;
            }
            assert(directImg != nullptr && foreignImg != nullptr);
            assert(directImg->data() == big.data() + 32U);
            // Device bytes at offset 32..48 must remain completely untouched in both orders.
            for (std::size_t k = 0U; k < 16U; ++k) assert(directImg->data()[k] == static_cast<std::uint8_t>(0xA0U + k));
            for (std::size_t k = 0U; k < 16U; ++k) assert(foreignImg->data()[k] == static_cast<std::uint8_t>(0x10U + k));
            // Foreign image and cloud live in the same fixed buffer and do not overlap [32, 48).
            const auto base = reinterpret_cast<std::uintptr_t>(big.data());
            const auto checkDisjoint = [&](const void* ptr, const std::size_t len) {
                const auto off = static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(ptr) - base);
                assert(off + len <= 256U);
                assert(off + len <= 32U || off >= 48U);
            };
            checkDisjoint(foreignImg->data(), 16U);
            const PointCloudData& pc = frame.pointClouds().front().payload;
            checkDisjoint(pc.xyz.data(), pc.xyz.sizeBytes());
            assert(pc.scalarFields.size() == 1U && pc.scalarFields.front().name == "intensity");
            checkDisjoint(pc.scalarFields.front().values.data(), pc.scalarFields.front().values.sizeBytes());
            for (std::size_t p = 0U; p < 4U; ++p) assert(pc.scalarFields.front().values[p] == static_cast<float>(100U + p));
        };
        checkCombined(/*addCloudFirst=*/false);
        checkCombined(/*addCloudFirst=*/true);

        // Early write access to extra resources BEFORE addImage("direct", deviceBuf) must NEVER
        // overwrite device bytes at offset 0 (written into scratch, copied into free bytes at publish()).
        {
            big.fill(0xABU);
            for (std::size_t k = 0U; k < 16U; ++k) big.data()[k] = static_cast<std::uint8_t>(0x60U + k);
            for (std::size_t k = 0U; k < 16U; ++k) big.data()[64U + k] = static_cast<std::uint8_t>(0x70U + k);
            GraphicsFrameBuilder builder(big);
            auto pc = builder.addPointCloud("cloud", 2U);
            assert(pc.addScalarField("intensity"));
            auto extra = builder.addImage("padded-extra", 3, 2, Format::Mono8, {}, {}, 8);
            // Write into extra resources BEFORE declaring either in-place device image!
            float* const xyz = pc.xyz();
            float* const intensity = pc.scalarValues("intensity");
            std::uint8_t* const extraData = extra.data();
            assert(xyz != nullptr && intensity != nullptr && extraData != nullptr);
            for (std::size_t i = 0U; i < 6U; ++i) xyz[i] = static_cast<float>(i + 1U);
            intensity[0] = 42.0f;
            intensity[1] = 84.0f;
            std::memset(extraData, 0xEF, 16U); // Scribble into row padding too: publish() must zero it.
            extraData[0] = 1U; extraData[1] = 2U; extraData[2] = 3U;
            extraData[8] = 4U; extraData[9] = 5U; extraData[10] = 6U;
            // Now declare both in-place device images AFTER writing extra resources.
            builder.addImage("cam0", {big.data(), 4, 4, Format::Mono8});
            builder.addImage("cam1", {big.data() + 64U, 4, 4, Format::Mono8});
            const GraphicsFrame frame = published(builder);
            assert(frame.images().size() == 3U);
            // Device images untouched!
            for (std::size_t k = 0U; k < 16U; ++k) assert(big.data()[k] == static_cast<std::uint8_t>(0x60U + k));
            for (std::size_t k = 0U; k < 16U; ++k) assert(big.data()[64U + k] == static_cast<std::uint8_t>(0x70U + k));
            // Extra image row padding cleared to 0 and samples intact!
            const GraphicsImage& extraOut = frame.images()[0].payload;
            assert(extraOut.data()[0] == 1U && extraOut.data()[2] == 3U);
            assert(extraOut.data()[3] == 0U && extraOut.data()[7] == 0U);
            assert(extraOut.data()[8] == 4U && extraOut.data()[10] == 6U);
            assert(extraOut.data()[11] == 0U && extraOut.data()[15] == 0U);
            assert(frame.pointClouds().front().payload.scalarFields.front().values[1] == 84.0f);
        }

        // Additional resources that exceed the fixed buffer fall back cleanly into ordinary frame
        // memory (no Capacity error), leave device bytes untouched, and keep the buffer reusable.
        FixedSource tight(64U);
        tight.fill(0x77U);
        for (std::size_t k = 0U; k < 48U; ++k) tight.data()[k] = static_cast<std::uint8_t>(0x20U + k);
        {
            GraphicsFrameBuilder tooBig(tight);
            auto pc = tooBig.addPointCloud("cloud", 4U); // 48 bytes
            assert(pc.addScalarField("intensity"));      // 16 bytes (64 bytes needed, only 16 free)
            assert(pc.xyz() != nullptr);                 // Written to scratch, never touches device bytes!
            pc.xyz()[0] = 123.0f;
            float* const intensity = pc.scalarValues("intensity");
            assert(intensity != nullptr);
            intensity[3] = 456.0f;
            tooBig.addImage("direct", {tight.data(), 4, 12, Format::Mono8});
            const GraphicsFrame overflowFrame = published(tooBig);
            // Fell back to ordinary frame memory (not fixed buffer), with all samples intact.
            assert(overflowFrame.firstImage()->payload.data() != tight.data());
            for (std::size_t k = 0U; k < 48U; ++k)
            {
                assert(overflowFrame.firstImage()->payload.data()[k] == static_cast<std::uint8_t>(0x20U + k));
                assert(tight.data()[k] == static_cast<std::uint8_t>(0x20U + k));
            }
            assert(overflowFrame.pointClouds().front().payload.xyz[0] == 123.0f);
            assert(overflowFrame.pointClouds().front().payload.scalarFields.front().values[3] == 456.0f);
        }
        // Buffer is immediately usable for the next direct grab after fallback.
        {
            GraphicsFrameBuilder nextGrab(tight);
            nextGrab.addImage("direct", {tight.data(), 4, 12, Format::Mono8});
            auto pc = nextGrab.addPointCloud("tiny", 1U); // 12 bytes fits in the 16 free bytes
            assert(pc.xyz() != nullptr);
            pc.xyz()[0] = 7.0f;
            pc.xyz()[1] = 8.0f;
            pc.xyz()[2] = 9.0f;
            const GraphicsFrame recovered = published(nextGrab);
            assert(recovered.firstImage()->payload.data() == tight.data());
            assert(recovered.firstImage()->payload.data()[0] == 0x20U);
            assert(recovered.pointClouds().front().payload.xyz[0] == 7.0f);
        }
    }
}
/** Existing samples of several types stay in a fixed buffer, and all consumers see the same grid and values. */
void existingRangeSamplesStayInAFixedBuffer()
{
    constexpr std::array<float, 6> z{1.5F, 2.0F, -999.0F, -3.5F, 5.0F, 6.0F};
    constexpr std::array<double, 6> x{1.0, 2.0, 3.0, 1.0, 2.0, 3.0};
    constexpr std::array<std::int16_t, 6> y{4, 4, 4, 5, 5, 5};
    constexpr std::array<std::uint16_t, 6> intensity{5, 10, 15, 20, 25, 30};
    constexpr std::array<float, 6> confidence{90, 91, 92, 93, 94, 95};
    constexpr std::array<std::uint8_t, 6> mask{1, 1, 0, 1, 1, 1};
    FixedSource slot(256U);
    const auto writePlane = [&](const std::size_t offset, const auto& plane) {
        auto* const p = slot.data() + offset;
        std::memcpy(p, plane.data(), sizeof(plane));
        return reinterpret_cast<const typename std::decay_t<decltype(plane)>::value_type*>(p);
    };
    const auto* const zPlane = writePlane(0U, z);
    const auto* const xPlane = writePlane(32U, x);
    const auto* const yPlane = writePlane(80U, y);
    const auto* const intensityPlane = writePlane(96U, intensity);

    GraphicsFrame frame;
    {
        GraphicsFrameBuilder builder(slot);
        const auto range = builder.addRange("height", 3, 2, "Height", "capture");
        range.addZ(zPlane);
        range.addX(xPlane);
        range.addY(yPlane);
        range.addIntensity(intensityPlane);
        range.addConfidence(confidence.data());
        const auto valid = range.addValidity(range->z);
        range->lengthUnit = GraphicsLengthUnit::Micrometer;
        range->z.scale = 2.0;
        range->z.offset = 10.0;
        range->sensorType = "organized-depth";
        builder.metadata().frameIndex = 41U;
        // Writing new samples must not make a copy of the existing ones.
        std::memcpy(valid.data(), mask.data(), sizeof(mask));
        frame = published(builder);
    }

    assert(slot.fallbackRequests == 0U && slot.returns() == 0U);
    const auto& resource = *frame.firstRange();
    const auto& r = resource.payload;
    assert(resource.descriptor.id == "height" && resource.descriptor.displayName == "Height"
        && resource.descriptor.groupId == "capture" && frame.metadata().frameIndex == 41U);
    assert(r.width == 3 && r.height == 2 && r.xyCoordinateMode == RangeFrameXYCoordinateMode::ExplicitXY);
    assert(r.lengthUnit == GraphicsLengthUnit::Micrometer && r.sensorType == "organized-depth");
    assert(samples<float>(frame, r.z.samples).data == zPlane && samples<double>(frame, r.x.samples).data == xPlane);
    assert(samples<std::int16_t>(frame, r.y.samples).data == yPlane);
    assert(samples<std::uint16_t>(frame, r.intensity.samples).data == intensityPlane);
    assert(holds(frame, r.z.samples, z) && holds(frame, r.x.samples, x) && holds(frame, r.y.samples, y));
    assert(holds(frame, r.intensity.samples, intensity) && holds(frame, r.confidence.samples, confidence));
    assert(holds(frame, r.z.validity, mask));
    const auto& backing = part(frame, r.z.samples).allocation();
    forEachChannelRef(r, [&](const GraphicsChannelRef& reference) {
        assert(part(frame, reference).allocation() == backing);
    });
    assert(!frame.read(r.z).physical(2, 0) && frame.read(r.intensity).physical(2, 0) == 15.0);
    assert(frame.read(r.confidence).physical(2, 0) == 92.0);
    assert(frame.read(r.z).physical(0, 0) == 13.0 && frame.read(r.x).physical(1, 0) == 2.0);
    assert(frame.read(r.y).physical(1, 1) == 5.0);

    // The last reader of the samples keeps the buffer.
    auto kept = std::make_unique<GraphicsFieldReader>(frame.read(r.z));
    GraphicsFrame other = frame;
    frame = {};
    assert(slot.returns() == 0U);
    other = {};
    assert(slot.returns() == 0U && kept->value(2, 1) == 6.0);
    kept.reset();
    assert(slot.returns() == 1U);

    // Samples in the memory of an ordinary reserve() stay in place, too.
    GraphicsFrameBuilder reserving;
    auto* const reserved = reserving.reserve(sizeof(z));
    std::memcpy(reserved, z.data(), sizeof(z));
    reserving.addRange("pixel-grid", 3, 2).addZ(reinterpret_cast<const float*>(reserved));
    const auto reservedFrame = published(reserving);
    const auto& grid = reservedFrame.firstRange()->payload;
    assert(part(reservedFrame, grid.z.samples).data() == reserved && grid.usesPixelGridXY());
}

/** Without room for a new mask, or with samples that are not aligned, the frame moves into other memory. */
void existingRangeSamplesAreCopiedWhenTheyCannotStay()
{
    constexpr std::array<float, 6> z{1, 2, 3, 4, 5, 6};
    constexpr std::array<std::uint8_t, 6> mask{1, 0, 1, 1, 1, 1};
    constexpr auto bytes = sizeof(z);
    const auto checkFallback = [&](const std::size_t capacity, const std::size_t offset) {
        FixedSource slot(capacity);
        std::memcpy(slot.data() + offset, z.data(), bytes);
        GraphicsFrame frame;
        {
            GraphicsFrameBuilder builder(slot);
            const auto range = builder.addRange("height", 3, 2);
            range.addZ(reinterpret_cast<const float*>(slot.data() + offset));
            const auto valid = range.addValidity(range->z);
            range->z.scale = 2.0;
            range->z.offset = -1.0;
            std::memcpy(valid.data(), mask.data(), sizeof(mask));
            frame = published(builder);
        }
        assert(slot.fallbackRequests == 1U && slot.returns() == 1U);
        const auto& r = frame.firstRange()->payload;
        assert(part(frame, r.z.samples).data() != slot.data() + offset);
        assert(part(frame, r.z.validity).allocation() == part(frame, r.z.samples).allocation());
        assert(holds(frame, r.z.samples, z) && holds(frame, r.z.validity, mask));
        assert(std::memcmp(slot.data() + offset, z.data(), bytes) == 0);
        assert(!frame.read(r.z).physical(1, 0) && frame.read(r.z).physical(2, 1) == 11.0);
        assert(frame.read(r.z.samples).view<float>());
    };
    checkFallback(bytes, 0U);
    checkFallback(128U, 1U);

    // Memory of a host is planned once for copied and new samples together.
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto range = builder.addRange("height", 3, 2);
    range.addZ(z.data());
    std::memcpy(range.addValidity(range->z).data(), mask.data(), sizeof(mask));
    const auto copied = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const auto& field = copied.firstRange()->payload.z;
    assert(holds(copied, field.samples, z) && holds(copied, field.validity, mask));
    assert(part(copied, field.samples).data() != reinterpret_cast<const std::uint8_t*>(z.data()));
}

/** Fully described (or opaque) original bytes remain unchanged when a complete
 * typed image uses their storage. Other image padding is still canonicalized. */
void sharedOriginalImageKeepsPadding()
{
    const auto check = [](const SharedOriginalImageFixture& fixture, bool originalFirst) {
        assert(!graphicsSourceCanAliasImage(fixture.layout, 0U, fixture.originalBytes()));
        FixedSource slot(fixture.bytes.size() * 2U);
        auto result = fixture.publish(slot, originalFirst);
        assert(result);
        auto frame = std::move(result).value();
        assert(slot.fallbackRequests == 0U && frame.images().size() == 2U);
        const auto& original = frame.firstSourceComponent()->payload.partBytes.front();
        const auto& image = frame.images()[0];
        const auto& independent = frame.images()[1].payload;
        assert(image.descriptor.sampleAliases.empty());
        assert(image.descriptor.derivedFromSources.size() == 1U);
        assert(original.data() == slot.data() && image.payload.data() == original.data());
        assert(independent.data() == slot.data() + fixture.bytes.size());
        assert(original.size() == fixture.originalBytes());
        assert(std::memcmp(original.data(), fixture.bytes.data(), original.size()) == 0);
        for (int y = 0; y < fixture.height; ++y)
            for (int x = 0; x < fixture.stride; ++x)
            {
                const auto offset = y * fixture.stride + x;
                const auto expected = fixture.bytes[offset];
                assert(image.payload.data()[offset] == (x < fixture.rowBytes || y < fixture.originalRows ? expected : 0U));
                assert(independent.data()[offset] == (x < fixture.rowBytes ? expected : 0U));
            }
        GraphicsFrame secondReader = frame;
        frame = {};
        assert(slot.returns() == 0U);
        assert(secondReader.firstImage()->payload.data() == slot.data());
        secondReader = {};
        assert(slot.returns() == 1U);
    };
    for (const bool opaque : {false, true})
        for (const bool originalFirst : {false, true})
            for (const int padding : {0, 4})
                check(SharedOriginalImageFixture(padding, opaque), originalFirst);

    // A source that describes the first two complete rows of the same ordinary
    // image owns their padding, but not the other rows' padding.
    check(SharedOriginalImageFixture(4, false, 2), false);
    check(SharedOriginalImageFixture(4, false, 2), true);

    SharedOriginalImageFixture fixture(4, false);
    FixedSource standalone(fixture.bytes.size());
    std::memcpy(standalone.data(), fixture.bytes.data(), fixture.bytes.size());
    GraphicsFrameBuilder builder(standalone);
    builder.addImage("display", {standalone.data(), fixture.width, fixture.height, Format::YCbCr422_8,
                                 fixture.stride, fixture.bytes.size()});
    const auto frame = published(builder);
    assert(frame.firstImage()->payload.data() == standalone.data() && standalone.fallbackRequests == 0U);
    for (int y = 0; y < fixture.height; ++y)
        for (int x = 0; x < fixture.stride; ++x)
        {
            const auto offset = y * fixture.stride + x;
            assert(frame.firstImage()->payload.data()[offset] == (x < fixture.rowBytes ? fixture.bytes[offset] : 0U));
        }
}

/** Clearing what an image leaves over never writes a byte that another resource of the frame holds. */
void clearingKeepsBytesOfOtherResources()
{
    constexpr int width = 4, height = 4;
    constexpr std::size_t imageBytes = width * height;
    constexpr std::size_t delivered = 6U;
    GraphicsSampleComponentLayout opaque;
    opaque.parts.resize(1U);

    const auto pattern = [](const std::size_t index) { return static_cast<std::uint8_t>(0x40U + index); };
    const auto fillPattern = [&](std::uint8_t* const memory, const std::size_t bytes) {
        for (std::size_t index = 0U; index < bytes; ++index) memory[index] = pattern(index);
    };
    const auto keepsPattern = [&](const GraphicsSpan<std::uint8_t>& part, const std::size_t offset) {
        for (std::size_t index = 0U; index < part.size(); ++index) assert(part[index] == pattern(offset + index));
    };
    const auto isShortImage = [&](const GraphicsImage& image, const std::size_t present) {
        assert(image.isValid() && image.stride == width);
        for (std::size_t index = 0U; index < imageBytes; ++index)
            assert(image.data()[index] == (index < present ? pattern(index) : 0U));
    };
    struct Part { std::size_t offset; std::size_t bytes; };
    const auto add = [&](GraphicsFrameBuilder& builder, std::uint8_t* const memory, const Part part,
                         const bool originalFirst) {
        const auto original = [&] {
            builder.addSourceComponent("original", opaque, {{memory + part.offset, part.bytes}});
        };
        if (originalFirst) original();
        builder.addImage("display", {memory, width, height, Format::Mono8, 0, delivered});
        if (!originalFirst) original();
    };

    // The missing end lies in another original, or in the unused tail of its own one. The original
    // stays in place; only the image moves, into free bytes or with the frame into other memory.
    for (const Part part : {Part{8U, 8U}, Part{0U, imageBytes}, Part{delivered, 1U}, Part{imageBytes - 1U, 4U}})
        for (const bool originalFirst : {false, true})
            for (const std::size_t capacity : {std::size_t{64U}, imageBytes + 3U})
            {
                FixedSource slot(capacity);
                fillPattern(slot.data(), capacity);
                GraphicsFrameBuilder builder(slot);
                add(builder, slot.data(), part, originalFirst);
                const GraphicsFrame frame = published(builder);
                const auto& original = frame.firstSourceComponent()->payload.partBytes.front();
                const bool fits = capacity == 64U;
                assert(slot.fallbackRequests == (fits ? 0U : 1U));
                assert((original.data() == slot.data() + part.offset) == fits);
                assert(frame.firstImage()->payload.data() != slot.data());
                assert(original.size() == part.bytes);
                keepsPattern(original, part.offset);
                isShortImage(frame.firstImage()->payload, delivered);
                for (std::size_t index = 0U; index < part.bytes; ++index)
                    assert(slot.data()[part.offset + index] == pattern(part.offset + index));
            }

    // An original of exactly the delivered bytes, or behind the image, leaves the image in place.
    for (const Part part : {Part{0U, delivered}, Part{imageBytes, 8U}})
        for (const bool originalFirst : {false, true})
        {
            FixedSource slot(24U);
            fillPattern(slot.data(), slot.size());
            GraphicsFrameBuilder builder(slot);
            add(builder, slot.data(), part, originalFirst);
            const GraphicsFrame frame = published(builder);
            assert(slot.fallbackRequests == 0U && frame.firstImage()->payload.data() == slot.data());
            keepsPattern(frame.firstSourceComponent()->payload.partBytes.front(), part.offset);
            isShortImage(frame.firstImage()->payload, delivered);
        }

    // Only the padding of the last row is missing: every sample is there, so nothing moves.
    for (const bool originalFirst : {false, true})
    {
        FixedSource slot(16U);
        fillPattern(slot.data(), slot.size());
        GraphicsFrameBuilder builder(slot);
        const auto original = [&] { builder.addSourceComponent("original", opaque, {{slot.data(), 16U}}); };
        if (originalFirst) original();
        builder.addImage("display", {slot.data(), 6, 2, Format::Mono8, 8, 14U});
        if (!originalFirst) original();
        const GraphicsFrame frame = published(builder);
        assert(slot.fallbackRequests == 0U && frame.firstImage()->payload.data() == slot.data());
        keepsPattern(frame.firstSourceComponent()->payload.partBytes.front(), 0U);
    }

    // Two short images of the same bytes hold no sample behind the end, so both stay.
    {
        FixedSource slot(imageBytes);
        fillPattern(slot.data(), slot.size());
        GraphicsFrameBuilder builder(slot);
        builder.addImage("mono", {slot.data(), width, height, Format::Mono8, 0, delivered});
        builder.addImage("bayer", {slot.data(), width, height, Format::BayerRG8, 0, delivered});
        const GraphicsFrame frame = published(builder);
        assert(slot.fallbackRequests == 0U);
        for (const auto& image : frame.images())
        {
            assert(image.payload.data() == slot.data());
            isShortImage(image.payload, delivered);
        }
    }

    // An image that was given other pixels after it was added is no longer the short one.
    {
        FixedSource slot(imageBytes);
        fillPattern(slot.data(), slot.size());
        GraphicsFrameBuilder builder(slot);
        const auto image = builder.addImage("display", {slot.data(), width, height, Format::Mono8, 0, delivered});
        image->pixels = {};
        assert(!builder.publish());
        for (std::size_t index = 0U; index < imageBytes; ++index) assert(slot.data()[index] == pattern(index));
    }

    // Measured planes and other images are kept like originals.
    {
        FixedSource slot(64U);
        fillPattern(slot.data(), slot.size());
        const std::array<float, 2> z{1.5F, -2.5F};
        std::memcpy(slot.data() + 8, z.data(), sizeof(z));
        GraphicsFrameBuilder builder(slot);
        builder.addRange("height", 2, 1).addZ(reinterpret_cast<const float*>(slot.data() + 8));
        builder.addImage("display", {slot.data(), width, height, Format::Mono8, 0, delivered});
        const GraphicsFrame frame = published(builder);
        const auto& kept = frame.firstRange()->payload.z.samples;
        assert(part(frame, kept).data() == slot.data() + 8 && holds(frame, kept, z));
        isShortImage(frame.firstImage()->payload, delivered);
    }
    {
        // Side by side in one buffer: the padding of the left rows holds the right image.
        FixedSource slot(28U);
        fillPattern(slot.data(), slot.size());
        GraphicsFrameBuilder builder(slot);
        builder.addImage("left", {slot.data(), 3, 3, Format::Mono8, 8});
        builder.addImage("right", {slot.data() + 4, 3, 3, Format::Mono8, 8});
        const GraphicsFrame frame = published(builder);
        assert(slot.fallbackRequests == 0U);
        for (std::size_t side = 0U; side < 2U; ++side)
        {
            const GraphicsImage& image = frame.images()[side].payload;
            assert(image.data() == slot.data() + side * 4U && image.stride == 8);
            for (std::size_t y = 0U; y < 3U; ++y)
                for (std::size_t x = 0U; x < 3U; ++x)
                    assert(image.data()[y * 8U + x] == pattern(side * 4U + y * 8U + x));
        }
        // The bytes between the two images belong to nobody and are cleared.
        assert(slot.data()[3] == 0U && slot.data()[7] == 0U && slot.data()[27] == 0U);
    }

    // The memory of reserve() follows the same rule. A host gives memory once, so there the
    // image cannot move and the frame is refused rather than changed.
    for (const bool originalFirst : {false, true})
    {
        GraphicsFrameBuilder local;
        std::uint8_t* const memory = local.reserve(imageBytes);
        fillPattern(memory, imageBytes);
        add(local, memory, {8U, 8U}, originalFirst);
        const GraphicsFrame frame = published(local);
        const auto& original = frame.firstSourceComponent()->payload.partBytes.front();
        assert(original.data() == memory + 8U);
        keepsPattern(original, 8U);
        isShortImage(frame.firstImage()->payload, delivered);

        HostSource host;
        GraphicsFrameBuilder hosted(host);
        std::uint8_t* const given = hosted.reserve(imageBytes);
        fillPattern(given, imageBytes);
        add(hosted, given, {8U, 8U}, originalFirst);
        const auto refused = hosted.publish();
        assert(!refused && refused.error() == Error::InvalidInput && host.requests == 1);
        assert(refused.reason().find("image resource=display") != std::string::npos);
    }
}

/** Native multipart source samples stay exact, including the declared readable row padding. */
void canonicalSourceComponentKeepsPhysicalParts()
{
    const auto format = [](const std::uint64_t code) {
        return GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, code)->identity();
    };
    GraphicsSampleComponentLayout layout;
    layout.format = format(0x02180021U); // RGB8_Planar
    layout.reportedFormatName = "RGB8_Planar";
    layout.extent = GraphicsSampleExtent{3U, 2U};
    layout.source.containerId = 17U;
    layout.source.groupId = 0U;
    layout.source.sourceId = 0U;
    layout.source.regionId = 5U;
    const auto plane = [&](const std::uint32_t code, const std::uint64_t rowBytes, const std::uint64_t offset) {
        GraphicsSamplePartLayout part;
        part.format = format(code);
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = GraphicsSampleExtent{3U, 2U};
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, rowBytes * 8U};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        part.source.dataOffset = offset;
        part.source.reportedWidth = 3U;
        part.source.reportedHeight = 2U;
        part.source.reportedDeliveredHeight = 2U;
        part.source.reportedXPadding = rowBytes - 3U;
        part.source.reportedXOffset = 0U;
        return part;
    };
    layout.parts = {plane(0x010800C9U, 4U, 0U), plane(0x010800CDU, 5U, 32U), plane(0x010800D1U, 6U, 64U)};
    constexpr std::array<std::uint8_t, 8> red{1, 2, 3, 0x81, 4, 5, 6, 0x82};
    constexpr std::array<std::uint8_t, 10> green{10, 20, 30, 0x91, 0x92, 40, 50, 60, 0x93, 0x94};
    constexpr std::array<std::uint8_t, 12> blue{11, 22, 33, 0xA1, 0xA2, 0xA3, 44, 55, 66, 0xA4, 0xA5, 0xA6};

    const auto check = [&](const GraphicsFrame& frame) {
        assert(frame.hasResources() && frame.hasSourceComponents());
        assert(frame.sourceComponents().size() == 1U + frame.ranges().size());
        const auto& resource = *frame.firstSourceComponent();
        const auto& part = resource.payload;
        assert(part.layout.format == layout.format && part.layout.parts.size() == 3U
            && part.layout.reportedFormatName == "RGB8_Planar");
        assert(part.layout.source.groupId == 0U && part.layout.source.sourceId == 0U
            && part.layout.source.regionId == 5U);
        assert(part.layout.parts[2].source.reportedDeliveredHeight == 2U
            && part.layout.parts[0].source.reportedXPadding == 1U
            && part.layout.parts[0].source.reportedXOffset == 0U);
        assert(part.layout.parts[0].rowStartBit(1U) == 32U
            && part.layout.parts[1].rowStartBit(1U) == 40U && part.layout.parts[2].rowStartBit(1U) == 48U);
        assert(part.partBytes.size() == 3U);
        assert(part.partBytes[0].size() == red.size() && part.partBytes[1].size() == green.size()
            && part.partBytes[2].size() == blue.size());
        assert(std::equal(red.begin(), red.end(), part.partBytes[0].begin()));
        assert(std::equal(green.begin(), green.end(), part.partBytes[1].begin()));
        assert(std::equal(blue.begin(), blue.end(), part.partBytes[2].begin()));
        const auto* backing = part.partBytes[0].allocation().get();
        assert(backing && part.partBytes[1].allocation().get() == backing && part.partBytes[2].allocation().get() == backing);
    };

    FixedSource slot(256U);
    std::memcpy(slot.data(), red.data(), red.size());
    std::memcpy(slot.data() + 32U, green.data(), green.size());
    const std::array<GraphicsSamplePartSource, 3> parts{
        GraphicsSamplePartSource{slot.data(), red.size()}, {slot.data() + 32U, green.size()}, {blue.data(), blue.size()}};
    GraphicsFrame frame;
    {
        GraphicsFrameBuilder builder(slot);
        const auto source = builder.addSourceComponent("original", layout, parts.data(), parts.size(), "Raw planes", "capture");
        source.capture().attributes.setText("Station", "seven");
        builder.metadata().frameIndex = 0U;
        // Ordinary independent measurement data may request writable storage before publication.
        // That must not force any copy of the two in-place source planes.
        const auto measurement = builder.addRange("measurement", 2, 1).addZ<float>();
        measurement.data()[0] = 1.0F;
        measurement.data()[1] = 2.0F;
        frame = published(builder);
    }
    check(frame);
    assert(frame.firstSourceComponent()->descriptor.id == "original" && frame.metadata().frameIndex == 0U);
    assert(frame.firstSourceComponent()->descriptor.capture.attributes.find("Station"));
    const auto& component = frame.firstSourceComponent()->payload;
    assert(component.partBytes[0].data() == slot.data() && component.partBytes[1].data() == slot.data() + 32U);
    assert(component.partBytes[2].data() != blue.data() && slot.fallbackRequests == 0U && slot.returns() == 0U);
    assert(part(frame, frame.firstRange()->payload.z.samples).allocation() == component.partBytes[0].allocation());

    GraphicsSpan<std::uint8_t> reader = component.partBytes[1];
    GraphicsFrame other = frame;
    frame = {};
    assert(slot.returns() == 0U && other.firstSourceComponent()->payload.partBytes[0][3] == 0x81U);
    other = {};
    assert(slot.returns() == 0U && reader[3] == 0x91U);
    reader = {};
    assert(slot.returns() == 1U);

    // A complete ordinary fixed slot containing two planes cannot also fit an extra plane.
    // All output planes must move into the single fallback backing with exact original bytes.
    FixedSource tight(red.size() + green.size());
    std::memcpy(tight.data(), red.data(), red.size());
    std::memcpy(tight.data() + red.size(), green.data(), green.size());
    GraphicsFrame fallback;
    {
        GraphicsFrameBuilder builder(tight);
        const std::vector<GraphicsSamplePartSource> mixed{{tight.data(), red.size()},
            {tight.data() + red.size(), green.size()}, {blue.data(), blue.size()}};
        builder.addSourceComponent("original", layout, mixed);
        fallback = published(builder);
    }
    check(fallback);
    assert(!fallback.hasImage() && !fallback.hasRangeFrame());
    assert(tight.fallbackRequests == 1U && tight.returns() == 1U);
    assert(fallback.firstSourceComponent()->payload.partBytes[0].data() != tight.data());

    // Ordinary host memory plans and copies the parts together in one block.
    HostSource host;
    {
        GraphicsFrameBuilder builder(host);
        const std::vector<GraphicsSamplePartSource> existing{{red.data(), red.size()},
            {green.data(), green.size()}, {blue.data(), blue.size()}};
        builder.addSourceComponent("original", layout, existing);
        const auto copied = published(builder);
        check(copied);
        assert(!copied.hasImage() && !copied.hasRangeFrame() && host.requests == 1 && host.allocator->blocks == 1);
    }
    // A generated source can be written once directly into frame memory before its layout is declared.
    GraphicsFrameBuilder builder;
    auto* memory = builder.reserve(red.size() + green.size() + blue.size());
    std::memcpy(memory, red.data(), red.size());
    std::memcpy(memory + red.size(), green.data(), green.size());
    std::memcpy(memory + red.size() + green.size(), blue.data(), blue.size());
    const std::vector<GraphicsSamplePartSource> generated{{memory, red.size()},
        {memory + red.size(), green.size()}, {memory + red.size() + green.size(), blue.size()}};
    builder.addSourceComponent("original", layout, generated);
    const auto reserved = published(builder);
    check(reserved);
    assert(reserved.firstSourceComponent()->payload.partBytes[0].data() == memory);
}

/** Unknown format meaning does not erase source bytes or turn them into an invented image. */
void opaqueSourceComponentRetainsIdentity()
{
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, UINT64_C(0x8765432100000001), 1001U, "vendor.example"};
    layout.parts.resize(1U);
    layout.parts[0].format = layout.format;
    layout.parts[0].source.partId = 0U;
    constexpr std::array<std::uint8_t, 7> raw{0xA0, 0, 0x83, 4, 0xC0, 5, 0x30};
    GraphicsFrameBuilder builder;
    builder.addSourceComponent("raw", layout, {{raw.data(), raw.size()}});
    const auto frame = published(builder);
    assert(frame.hasSourceComponents() && !frame.hasImage() && !frame.hasRangeFrame());
    const auto& source = frame.firstSourceComponent()->payload;
    assert(source.layout.format == layout.format && !source.layout.parts[0].extent
        && !source.layout.parts[0].raster && source.layout.parts[0].source.partId == 0U);
    assert(source.partBytes[0].size() == raw.size() && std::equal(raw.begin(), raw.end(), source.partBytes[0].begin()));
}
/** The typed resources view the original source parts after final fixed/elastic placement. */
void canonicalSourceAliasesKeepOnePhysicalSampleArray()
{
    const auto layout = [](const GraphicsFormatIdentity& format, const std::uint64_t stride,
                           const GraphicsSampleByteOrder byteOrder) {
        GraphicsSampleComponentLayout result;
        result.format = format;
        result.extent = GraphicsSampleExtent{3U, 2U};
        result.parts.resize(1U);
        auto& part = result.parts[0];
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = result.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride * 8U};
        part.byteOrder = byteOrder;
        return result;
    };
    const auto mono = layout({GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}}, 4U,
                             GraphicsSampleByteOrder::NotApplicable);
    const auto height = layout({GraphicsFormatAuthority::GenTL, 0x012000BFU, 4U, {}}, 12U,
                               GraphicsSampleByteOrder::LittleEndian);
    constexpr std::array<std::uint8_t, 8> pixels{1, 2, 3, 0xA1, 4, 5, 6, 0xB2};
    constexpr std::array<float, 6> z{1.5F, 2.0F, -999.0F, -3.5F, 5.0F, 6.0F};
    constexpr std::array<std::uint8_t, 6> mask{1, 1, 0, 1, 1, 1};

    const auto check = [&](const GraphicsFrame& frame) {
        assert(frame.sourceComponents().size() == 3U && frame.images().size() == 1U && frame.ranges().size() == 1U);
        const auto& rawImage = frame.sourceComponents()[0].payload.partBytes[0];
        const auto& rawZ = frame.sourceComponents()[1].payload.partBytes[0];
        const auto& image = frame.firstImage()->payload;
        const auto& range = frame.firstRange()->payload;
        assert(image.pixels.data() == rawImage.data() && image.pixels.allocation() == rawImage.allocation());
        assert(image.width == 3 && image.height == 2 && image.stride == 4);
        assert(std::equal(pixels.begin(), pixels.end(), image.pixels.begin()));
        assert(part(frame, range.z.samples).data() == rawZ.data() && holds(frame, range.z.samples, z));
        assert(holds(frame, range.z.validity, mask) && part(frame, range.z.validity).allocation() == rawZ.allocation());
        assert(frame.read(range.z).physical(0, 0) == 13.0 && !frame.read(range.z).physical(2, 0));
        assert(frame.firstImage()->descriptor.sampleAliases[0].sourceComponentId == "original-mono");
        std::size_t physicalBytes = 0U, physicalSpans = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { physicalBytes += span.sizeBytes(); ++physicalSpans; }
        };
        forEachSpan(frame, count);
        assert(physicalBytes == sizeof(pixels) + sizeof(z) + sizeof(mask) && physicalSpans == 3U);
    };
    const auto build = [&](GraphicsFrameBuilder& builder, const void* monoBytes, const void* zBytes) {
        builder.addSourceComponent("original-mono", mono, {{monoBytes, sizeof(pixels)}});
        const auto heights = builder.addSourceComponent("original-z", height, {{zBytes, sizeof(z)}});
        const auto image = builder.addSourceImageView("image", "original-mono", 0U);
        const auto range = builder.addRange("range", 3, 2);
        range->z.samples = heights.channel(0U);
        range->z.scale = 2.0;
        range->z.offset = 10.0;
        const auto valid = range.addValidity(range->z);
        assert(!image.data());
        std::memcpy(valid.data(), mask.data(), sizeof(mask));
        return published(builder);
    };

    // Normal slot with room for the generated mask: both original sample arrays stay in place.
    FixedSource slot(128U);
    std::memcpy(slot.data(), pixels.data(), sizeof(pixels));
    std::memcpy(slot.data() + 16U, z.data(), sizeof(z));
    GraphicsFrame frame;
    {
        GraphicsFrameBuilder builder(slot);
        frame = build(builder, slot.data(), slot.data() + 16U);
    }
    check(frame);
    assert(frame.firstImage()->payload.pixels.data() == slot.data());
    assert(part(frame, frame.firstRange()->payload.z.samples).data() == slot.data() + 16U);
    assert(slot.fallbackRequests == 0U && slot.returns() == 0U);
    auto typed = part(frame, frame.firstRange()->payload.z.samples);
    auto raw = frame.firstSourceComponent()->payload.partBytes[0];
    frame = {};
    assert(slot.returns() == 0U && std::memcmp(typed.data(), z.data(), sizeof(z)) == 0);
    typed = {};
    assert(slot.returns() == 0U && raw[3] == 0xA1);
    raw = {};
    assert(slot.returns() == 1U);

    // Normal exact-fit source slot (no mask room) falls back as one allocation. A part that was not aligned is
    // copied as it is, and its samples can still be read.
    for (const std::size_t offset : {sizeof(pixels), sizeof(pixels) + 1U})
    {
        FixedSource tight(offset + sizeof(z));
        std::memcpy(tight.data(), pixels.data(), sizeof(pixels));
        std::memcpy(tight.data() + offset, z.data(), sizeof(z));
        GraphicsFrame copied;
        {
            GraphicsFrameBuilder builder(tight);
            copied = build(builder, tight.data(), tight.data() + offset);
        }
        check(copied);
        assert(tight.fallbackRequests == 1U && tight.returns() == 1U);
        assert(copied.firstImage()->payload.pixels.data() != tight.data());
        assert(copied.firstImage()->payload.pixels.allocation()
               == part(copied, copied.firstRange()->payload.z.samples).allocation());
        assert(std::memcmp(tight.data() + offset, z.data(), sizeof(z)) == 0);
    }
    HostSource host;
    GraphicsFrameBuilder ordinary(host);
    const auto copied = build(ordinary, pixels.data(), z.data());
    check(copied);
    assert(host.requests == 1 && host.allocator->blocks == 1);

    // The exact same unaligned source bytes require no float alignment when
    // the consumer has not declared any typed view. Keep the actual slot.
    FixedSource rawSlot(sizeof(z) + 1U);
    std::memcpy(rawSlot.data() + 1U, z.data(), sizeof(z));
    GraphicsFrame rawOnly;
    {
        GraphicsFrameBuilder rawBuilder(rawSlot);
        rawBuilder.addSourceComponent("original-z", height, {{rawSlot.data() + 1U, sizeof(z)}});
        rawOnly = published(rawBuilder);
    }
    assert(rawOnly.hasSourceComponents() && !rawOnly.hasRangeFrame());
    assert(rawOnly.firstSourceComponent()->payload.partBytes[0].data() == rawSlot.data() + 1U);
    assert(rawSlot.fallbackRequests == 0U && rawSlot.returns() == 0U);
    std::size_t rawVisits = 0U;
    auto countRaw = [&](const auto& span, std::size_t alignment, std::size_t) {
        if (!span.empty()) { assert(alignment == 1U); ++rawVisits; }
    };
    forEachSpan(rawOnly, countRaw);
    assert(rawVisits == 1U && std::memcmp(rawSlot.data() + 1U, z.data(), sizeof(z)) == 0);
    rawOnly = {};
    assert(rawSlot.returns() == 1U);

    // Samples without alignment also stay where they are when a Range uses them.
    GraphicsFrameBuilder local;
    auto* memory = local.reserve(sizeof(z) + 1U);
    std::memcpy(memory + 1U, z.data(), sizeof(z));
    const auto unaligned = local.addSourceComponent("original-z", height, {{memory + 1U, sizeof(z)}});
    local.addRange("range", 3, 2)->z.samples = unaligned.channel(0U);
    const auto inPlace = published(local);
    const auto& field = inPlace.firstRange()->payload.z;
    assert(part(inPlace, field.samples).data() == memory + 1U && inPlace.read(field).physical(0, 1) == -3.5);

    // Word images require natural alignment.
    // A normal byte-oriented capture may begin after a one-byte prefix:
    // raw-only preserves it, while an actual Mono16 view uses the builder's
    // existing final-storage placement contract.
    const auto word = layout({GraphicsFormatAuthority::Pfnc, 0x01100007U, std::nullopt, {}}, 8U,
                             GraphicsSampleByteOrder::LittleEndian);
    constexpr std::array<std::uint8_t, 16> wordBytes{
        1, 2, 3, 4, 5, 6, 0xA1, 0xB2, 7, 8, 9, 10, 11, 12, 0xC3, 0xD4};
    for (const auto& fixture : {std::make_pair(std::size_t(1), false),
                                std::make_pair(std::size_t(2), true),
                                std::make_pair(std::size_t(1), true)})
    {
        FixedSource words(64U);
        auto* input = words.data() + fixture.first;
        std::memcpy(input, wordBytes.data(), wordBytes.size());
        GraphicsFrame result;
        {
            GraphicsFrameBuilder builder(words);
            builder.addSourceComponent("original-word", word, {{input, wordBytes.size()}});
            if (fixture.second) builder.addSourceImageView("word-image", "original-word", 0U);
            result = published(builder);
        }
        const auto& original = result.firstSourceComponent()->payload.partBytes[0];
        assert(original.size() == wordBytes.size() && std::equal(wordBytes.begin(), wordBytes.end(), original.begin()));
        if (fixture.second)
        {
            const auto& pixels = result.firstImage()->payload.pixels;
            assert(pixels.data() == original.data() && pixels.allocation() == original.allocation());
            assert(reinterpret_cast<std::uintptr_t>(pixels.data()) % alignof(std::uint16_t) == 0U);
        }
        const bool copied = fixture.second && fixture.first == 1U;
        assert((original.data() != input) == copied);
        assert(words.fallbackRequests == (copied ? 1U : 0U));
        assert(words.returns() == (copied ? 1U : 0U));
        result = {};
        assert(words.returns() == 1U);
    }
}
/** Warm stable original identity must not allocate metadata each frame.
 * Local backing uses its own aligned allocator; the existing default
 * operator-new counter covers strings and metadata containers.
 */
void canonicalSourceMetadataRecyclesWithoutAllocations()
{
    GraphicsLocalFrameContextSource source(4U);
    const std::uint8_t oldBytes[]{1U, 2U, 3U, 4U};
    const std::uint8_t nextBytes[]{8U, 7U, 6U, 5U};
    GraphicsSampleComponentLayout first;
    first.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 17U, 9U,
        "Vendor.camera.ReportedPixelFormat.LongScopedAuthority"};
    first.standardLayoutFormat = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    first.extent = GraphicsSampleExtent{2U, 2U};
    first.source.componentType = 4U;
    first.parts.resize(1U);
    first.parts[0].kind = GraphicsSampleStorageKind::Raster;
    first.parts[0].extent = first.extent;
    first.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 16U};
    first.parts[0].source.partId = 7U;
    auto next = first;
    next.format->code = 0U;
    next.format->namespaceCode.reset();
    next.source.componentType.reset();
    next.parts[0].source.partId.reset();
    auto absent = next;
    absent.format.reset();

    const auto make = [&](const GraphicsSampleComponentLayout& layout, const std::uint8_t* bytes) {
        GraphicsFrameBuilder builder(source);
        const GraphicsSamplePartSource part{bytes, 4U};
        builder.addSourceComponent("original", layout, &part, 1U);
        builder.addSourceImageView("view", "original", 0U);
        return published(builder);
    };
    const auto check = [](const GraphicsFrame& frame, const GraphicsSampleComponentLayout& layout,
                          const std::uint8_t* bytes) {
        assert(frame.hasSourceComponents() && frame.hasImage());
        const auto& raw = frame.firstSourceComponent()->payload;
        assert(raw.layout.format == layout.format && raw.layout.standardLayoutFormat == layout.standardLayoutFormat);
        assert(raw.layout.source.componentType == layout.source.componentType);
        assert(raw.layout.parts[0].source.partId == layout.parts[0].source.partId);
        assert(raw.partBytes[0].size() == 4U && std::memcmp(raw.partBytes[0].data(), bytes, 4U) == 0);
        assert(frame.firstImage()->payload.data() == raw.partBytes[0].data());
        assert(frame.firstImage()->descriptor.sampleAliases.size() == 1U);
    };
    const auto held = make(first, oldBytes);
    check(held, first, oldBytes);
    // Repeat normal warm stable metadata epochs while a previous frame is
    // independently retained. An absent report is genuinely absent, not a
    // code zero nor an accidentally resurrected inactive vendor identity.
    for (const auto* layout : {&next, &absent, &first})
    {
        for (int warm = 0; warm < 4; ++warm) check(make(*layout, nextBytes), *layout, nextBytes);
        allocations = 0U;
        countAllocations = true;
        for (int index = 0; index < 8; ++index)
        {
            const auto frame = make(*layout, nextBytes);
            check(frame, *layout, nextBytes);
        }
        countAllocations = false;
        if (allocations != 0U)
            std::fprintf(stderr, "Canonical source warm bookkeeping allocations: %zu/8 frames\n", allocations);
        assert(allocations == 0U);
        check(held, first, oldBytes);
    }

    // Generic in-place default insertion cannot expose the internal
    // inactive capacity as a reported identity.
    GraphicsResourceList<GraphicsSampleComponent> list;
    list.push_back(*held.firstSourceComponent());
    list.clear();
    assert(list.empty());
    auto& defaultResource = list.appendRecycled();
    assert(!defaultResource.payload.layout.format && defaultResource.payload.partBytes.empty());
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--shared-original-padding")
    {
        sharedOriginalImageKeepsPadding();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--source-metadata-reuse")
    {
        aWarmStreamAllocatesNoBookkeeping();
        canonicalSourceMetadataRecyclesWithoutAllocations();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--source-aliases")
    {
        canonicalSourceMetadataRecyclesWithoutAllocations();
        canonicalSourceAliasesKeepOnePhysicalSampleArray();
        canonicalSourceComponentKeepsPhysicalParts();
        opaqueSourceComponentRetainsIdentity();
        existingRangeSamplesStayInAFixedBuffer();
        existingRangeSamplesAreCopiedWhenTheyCannotStay();
        return 0;
    }
    canonicalSourceMetadataRecyclesWithoutAllocations();
    canonicalSourceAliasesKeepOnePhysicalSampleArray();
    sharedOriginalImageKeepsPadding();
    clearingKeepsBytesOfOtherResources();
    oneCallCreatesAFrame();
    everyResourceSharesOneBlock();
    pointScalarFieldsUseTheSameHostBlock();
    pointScalarFieldDeclarationErrorsHaveReasons();
    publishedSamplesAreNull();
    fieldsReferToAnyChannelOfTheFrame();
    sourcesAreConverted();
    shortSourcesAreZeroFilled();
    badDescriptionsAreRefused();
    theProducerFillsAnImage();
    errorsSayWhatIsWrong();
    resourcesAfterPublishingAreHarmless();
    theFirstErrorIsKept();
    addingAfterFilling();
    reservedMemoryIsDescribedLater();
    manyResourcesFit();
    aWarmStreamAllocatesNoBookkeeping();
    metadataIsFilledInSteps();
    aSourceWithoutAPoolStillWorks();
    everyPackingKeepsItsSamples();
    fixedBufferBuilderWorksWithoutReserveAndRejectsOverlap();
    existingRangeSamplesStayInAFixedBuffer();
    existingRangeSamplesAreCopiedWhenTheyCannotStay();
    canonicalSourceComponentKeepsPhysicalParts();
    opaqueSourceComponentRetainsIdentity();
    return 0;
}
