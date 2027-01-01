// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

// The creation API must be complete behind this one header. Only the host side of these
// tests, which supplies memory and inspects it, uses names of graphics_frame_detail.
#include <GraphicsEngine/GraphicsFrame.h>
#include "GraphicsFixedSourceFixture.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "../src/data/GraphicsResourceHandle.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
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
// The library forms call the two above, but those of AddressSanitizer do not.
void* operator new(const std::size_t size, const std::nothrow_t&) noexcept
{
    try { return allocate(size); } catch (const std::bad_alloc&) { return nullptr; }
}
void* operator new[](const std::size_t size, const std::nothrow_t&) noexcept
{
    return ::operator new(size, std::nothrow);
}
void operator delete(void* const memory) noexcept { std::free(memory); }
void operator delete[](void* const memory) noexcept { std::free(memory); }
void operator delete(void* const memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* const memory, std::size_t) noexcept { std::free(memory); }

namespace {
using namespace graphics_frame_detail;
using Format = GraphicsPixelFormat;
using Error = GraphicsFrameError;
using graphics_test::FixedSource;
using graphics_test::SharedOriginalImageFixture;

static_assert(!std::is_copy_constructible_v<GraphicsFrameBuilder>);
static_assert(!std::is_default_constructible_v<GraphicsFrameBuilder::Range>);
static_assert(std::is_aggregate_v<GraphicsImageSource>);

/** A default never states a fact that the producer did not report. */
void defaultsStateNothing()
{
    const RangeFrame range;
    for (const auto* const field : {&range.rangeField, &range.intensityField, &range.confidenceField})
        assert(field->domain == MeasurementValueDomain::Native && field->unitSymbol.empty() && field->bitsPerSample == 0U);
    assert(GraphicsSamplePosition{}.byteOrder == GraphicsSampleByteOrder::Unspecified);
    assert(GraphicsSamplePartLayout{}.byteOrder == GraphicsSampleByteOrder::Unspecified);
    assert(GraphicsImageSource{}.byteOrder == GraphicsSampleByteOrder::Unspecified);
}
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
        if (refusal != Error::NoError) return refusal;
        allocator->limit = bytes;
        return GraphicsFrameContext(allocator, pool);
    }
    std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override { return pool; }

    std::shared_ptr<Allocator> allocator = std::make_shared<Allocator>();
    std::shared_ptr<GraphicsFrameContentPool> pool = GraphicsFrameContentPool::create(4U);
    Error refusal = Error::NoError;
    int requests = 0;
    std::size_t requestedBytes = 0;
};

GraphicsFrame published(GraphicsFrameBuilder& builder)
{
    auto frame = builder.publish();
    if (!frame) std::fprintf(stderr, "%s\n", frame.reason().c_str());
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

/** The source component with @p id. */
const GraphicsSampleComponentResource& sourceComponent(const GraphicsFrame& frame, const std::string_view id)
{
    for (const auto& source : frame.sourceComponents())
        if (source.descriptor.id == id) return source;
    assert(false);
    return frame.sourceComponents()[0];
}

/** The first part of the source component with @p id. */
const GraphicsSpan<std::uint8_t>& sourceBytes(const GraphicsFrame& frame, const std::string_view id)
{
    return sourceComponent(frame, id).payload.partBytes[0];
}

/** Index of the image with @p id. */
std::size_t imageIndex(const GraphicsFrame& frame, const std::string_view id)
{
    for (std::size_t index = 0U; index < frame.images().size(); ++index)
        if (frame.images()[index].descriptor.id == id) return index;
    assert(false);
    return 0U;
}

/** An image of a frame with the frame that owns it. */
GraphicsImageHandle imageHandle(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return {frame, frame.images()[index]};
}

/** The stored bytes of the first channel of an image of @p frame. */
const GraphicsSpan<std::uint8_t>& imageBytesRef(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    const auto& image = frame.images()[index].payload;
    for (const auto& component : frame.sourceComponents())
        if (component.descriptor.id == image.channels.front().componentId)
            return component.payload.partBytes[0];
    static const GraphicsSpan<std::uint8_t> empty{};
    return empty;
}

GraphicsSpan<std::uint8_t> imageBytes(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    return imageBytesRef(frame, index);
}

/** Bytes from the start of a row to the next row of an image. */
std::size_t imageStride(const GraphicsFrame& frame, const std::size_t index = 0U)
{
    const auto& image = frame.images()[index].payload;
    for (const auto& component : frame.sourceComponents())
        if (component.descriptor.id == image.channels.front().componentId)
        {
            const auto& layout = component.payload.layout;
            if (!layout.parts.empty() && layout.parts.front().raster && layout.parts.front().raster->rowStrideBits)
                return static_cast<std::size_t>(*layout.parts.front().raster->rowStrideBits / 8U);
            if (layout.channels.size() > image.channels.front().channel
                && layout.channels[image.channels.front().channel].position)
                return static_cast<std::size_t>(layout.channels[image.channels.front().channel].position->rowStepBits / 8);
        }
    return 0U;
}

/** The standard format of the first channel of an image, or Unknown. */
GraphicsPixelFormat imageFormat(const GraphicsImageHandle& image)
{
    for (const auto& component : image.frame().sourceComponents())
        if (component.descriptor.id == image->channels.front().componentId)
            if (const auto* const format = graphics_frame_detail::registeredSourceFormat(component.payload.layout))
                return static_cast<GraphicsPixelFormat>(format->code);
    return GraphicsPixelFormat::Unknown;
}

/** The numbers of an image, pixel by pixel and row by row, for each channel in order. */
std::vector<double> imageCodes(const GraphicsImageHandle& image)
{
    std::vector<GraphicsChannelReader> channels;
    for (const auto& reference : image->channels)
        if (reference) channels.push_back(image.frame().read(reference));
    std::vector<double> codes;
    for (int row = 0; row < image->height; ++row)
        for (int column = 0; column < image->width; ++column)
            for (const auto& channel : channels)
                codes.push_back(channel.value(column, row).value_or(std::numeric_limits<double>::quiet_NaN()));
    return codes;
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

GraphicsFrame copiedFrame(const GraphicsImageSource& source)
{
    auto frame = GraphicsFrame::fromImage(source);
    assert(frame && frame.value().isValid());
    return std::move(frame).value();
}

std::vector<double> copiedCodes(const GraphicsImageSource& source)
{
    const GraphicsFrame frame = copiedFrame(source);
    return imageCodes(imageHandle(frame));
}

void oneCallCreatesAFrame()
{
    const std::array<std::uint8_t, 6> pixels{1, 2, 3, 4, 5, 6};
    const auto image = GraphicsFrame::fromImage({pixels.data(), 3, 2, Format::Mono8});
    assert(image && image.value().firstImage()->descriptor.id == "image");
    const GraphicsImageHandle handle = imageHandle(image.value());
    assert(handle && handle->width == 3 && handle->height == 2 && imageStride(image.value()) == 3);
    assert(imageBytes(image.value()).size() == pixels.size()
           && std::memcmp(imageBytes(image.value()).data(), pixels.data(), pixels.size()) == 0);

    const std::array<float, 6> z{1, 2, 3, 4, 5, 6};
    const auto range = GraphicsFrame::fromRange(z.data(), 2, 3);
    assert(range && range.value().firstRange()->descriptor.id == "range");
    assert(holds(range.value(), range.value().firstRange()->payload.z.samples, z));
    assert(range.value().firstRange()->payload.lengthUnit == GraphicsLengthUnit::Unspecified);
    assert(range.value().firstRange()->payload.xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid);

    const std::array<float, 9> xyz{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const auto cloud = GraphicsFrame::fromPointCloud(xyz.data(), 3U);
    assert(cloud && cloud.value().firstPointCloud()->descriptor.id == "point-cloud");
    assert(holds(cloud.value(), cloud.value().firstPointCloud()->payload.x.samples, xyz));

    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    const auto surface = GraphicsFrame::fromSurface(xyz.data(), 3U, triangle.data(), 1U);
    assert(surface && surface.value().firstSurface()->descriptor.id == "surface");
    assert(holds(surface.value(), surface.value().firstSurface()->payload.x.samples, xyz));
    assert(holds(surface.value(), surface.value().firstSurface()->payload.triangles, triangle));

    // Point indices are checked like in any other frame.
    const std::array<std::uint32_t, 3> outside{0, 1, 3};
    assert(GraphicsFrame::fromSurface(xyz.data(), 3U, outside.data(), 1U).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromImage({nullptr, 3, 2, Format::Mono8}).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromRange(nullptr, 2, 3).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromRange(z.data(), 0, 3).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromPointCloud(nullptr, 3U).error() == Error::InvalidInput);
    assert(GraphicsFrame::fromPointCloud(xyz.data(), (std::numeric_limits<std::size_t>::max)()).error()
           == Error::Capacity);
    assert(GraphicsFrame::fromSurface(xyz.data(), 3U, nullptr, 1U).error() == Error::InvalidInput);
}

/** A device that saw nothing reports 0 points. The frame says so and keeps what else was measured. */
void nothingMeasuredIsAResult()
{
    // An empty container can have a null address.
    const auto noPoints = GraphicsFrame::fromPointCloud(nullptr, 0U);
    assert(noPoints && noPoints.value().firstPointCloud()->payload.isValid());
    assert(noPoints.value().firstPointCloud()->payload.pointCount == 0U && noPoints.value().sourceComponents().empty());
    const auto noSurface = GraphicsFrame::fromSurface(nullptr, 0U, nullptr, 0U);
    assert(noSurface && noSurface.value().firstSurface()->payload.isValid());
    const std::array<float, 9> xyz{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const auto noTriangles = GraphicsFrame::fromSurface(xyz.data(), 3U, nullptr, 0U);
    assert(noTriangles && noTriangles.value().firstSurface()->payload.triangleCount == 0U);
    assert(holds(noTriangles.value(), noTriangles.value().firstSurface()->payload.x.samples, xyz));

    // The code of a producer is the same with and without points.
    const std::array<std::uint8_t, 4> pixels{1, 2, 3, 4};
    HostSource host;
    GraphicsFrameBuilder builder(host);
    builder.addImage("image", {pixels.data(), 2, 2, Format::Mono8});
    const auto cloud = builder.addPointCloud("cloud", 0U);
    cloud->lengthUnit = GraphicsLengthUnit::Millimeter;
    const auto points = cloud.addXyz<float>();
    const auto validity = cloud.addValidity(cloud->z);
    const auto color = cloud.addColor<std::uint8_t>();
    const auto intensity = cloud.addScalarField<std::uint16_t>("Intensity");
    cloud.addScalarField("Error", std::vector<float>().data());
    const auto mesh = builder.addSurface("mesh", 0U, 0U);
    const auto corners = mesh.addTriangles();
    assert(cloud && mesh);
    assert(points.data() == nullptr && validity.data() == nullptr && color.data() == nullptr);
    assert(intensity.data() == nullptr && corners.data() == nullptr && corners.row(0) == nullptr);
    const GraphicsFrame frame = published(builder);
    const auto& payload = frame.firstPointCloud()->payload;
    assert(payload.pointCount == 0U && payload.lengthUnit == GraphicsLengthUnit::Millimeter && !payload.x && !payload.color);
    assert(payload.scalarFields.size() == 2U && payload.scalarFields[0].name == "Intensity" && !payload.scalarFields[0].values);
    assert(frame.firstImage() != nullptr && frame.sourceComponents().size() == 1U);

    // Fields cannot refer to samples that belong to nothing, and triangles need their points.
    const auto reason = [&](const auto& change) {
        GraphicsFrameBuilder refused;
        change(refused);
        return refused.publish().reason();
    };
    assert(reason([&](GraphicsFrameBuilder& refused) {
               const auto measured = refused.addPointCloud("measured", 3U);
               measured.addXyz(xyz.data());
               const auto empty = refused.addPointCloud("empty", 0U);
               empty->x = measured->x;
           }) == "point-cloud resource=empty: a field refers to a channel of another size");
    // The builder reads its input when it publishes, so the indices outlive the callback.
    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    assert(reason([&](GraphicsFrameBuilder& refused) {
               refused.addSurface("mesh", 0U, 1U).addTriangles(triangle.data());
           }) == "surface resource=mesh: a triangle refers to a point that does not exist");
    assert(reason([](GraphicsFrameBuilder& refused) { (void)refused.addPointCloud("cloud", 0U).addScalarField<float>(""); })
           == "point-cloud resource=cloud: a scalar field needs a non-empty name");
    assert(reason([](GraphicsFrameBuilder& refused) { (void)refused.addRange("range", 0, 1).addZ<float>(); })
           == "range resource=range: width and height must be positive");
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
    const auto cloud = builder.addPointCloud("cloud", 5U);
    const auto cloudXyz = cloud.addXyz<float>();
    const auto cloudColor = cloud.addColor<std::uint8_t>();
    const auto cloudValid = cloud.addValidity(cloud->z);
    const auto surface = builder.addSurface("surface", 3U, 1U);
    const auto surfaceXyz = surface.addXyz<double>();
    const auto surfaceColor = surface.addColor<std::uint16_t>();
    const auto surfaceScalar = surface.addScalarField<std::uint16_t>("Height");
    surface->scalarFields.back().values.scale = 0.5;
    const auto corners = surface.addTriangles();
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
        cloudXyz.data()[index] = static_cast<float>(index);
        cloudColor.data()[index] = static_cast<std::uint8_t>(index);
    }
    for (int index = 0; index < 5; ++index) cloudValid.data()[index] = index == 3 ? 0U : 1U;
    for (int index = 0; index < 9; ++index)
    {
        surfaceXyz.data()[index] = index + 1e-9;
        surfaceColor.data()[index] = 900U;
    }
    for (std::uint32_t index = 0; index < 3U; ++index)
    {
        corners.data()[index] = index;
        surfaceScalar.data()[index] = 101U;
    }

    const GraphicsFrame frame = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const GraphicsImageResource& image = *frame.firstImage();
    assert(image.descriptor.displayName == "Camera" && image.descriptor.groupId == "primary");
    assert(imageStride(frame) == 3 && imageBytesRef(frame).size() == 6U);
    assert(imageBytesRef(frame)[2] == 3U && imageBytesRef(frame)[3] == 4U);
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
    // The samples of a resource are channels of one component, which tells their type. Triangles have another size.
    assert(frame.sourceComponents().size() == 5U);
    assert(frame.sourceComponents()[0].descriptor.id == "image.samples");
    const auto& added = frame.sourceComponents()[1];
    assert(added.descriptor.id == "range.samples" && added.descriptor.groupId == "primary");
    assert(added.payload.partBytes.size() == 8U && added.payload.layout.channels.size() == 10U);
    assert(!added.payload.layout.format && heights.samples().channel().role == GraphicsChannelRole::CoordinateC);
    assert(frame.read(sealed.y.samples).channel().type == GraphicsSampleType::Float
           && frame.read(sealed.y.samples).channel().bits == 64U);
    const PointCloudData& points = frame.firstPointCloud()->payload;
    assert(frame.sourceComponents()[2].descriptor.id == "cloud.samples" && points.pointCount == 5U);
    assert(frame.read(points.x).physical(4, 0) == 12.0 && frame.read(points.z).physical(4, 0) == 14.0);
    assert(!frame.read(points.z).physical(3, 0) && frame.read(points.z).value(3, 0) == 11.0);
    assert(frame.read(points.color.blue).value(4, 0) == 14.0);
    assert(frame.firstPointCloud()->initialView.has_value());
    const SurfaceMeshData& mesh = frame.firstSurface()->payload;
    assert(mesh.pointCount == 3U && mesh.triangleCount == 1U && mesh.triangles.componentId == "surface.triangles");
    assert(frame.read(mesh.z).physical(2, 0) == 8 + 1e-9 && frame.read(mesh.color.green).value(2, 0) == 900.0);
    assert(frame.read(mesh.scalarFields[0].values).physical(2, 0) == 50.5 && frame.read(mesh.triangles).value(2, 0) == 2.0);

    // One allocation holds everything, and the host was asked for exactly its size.
    const auto* const allocation = imageBytesRef(frame).allocation().get();
    std::size_t used = 0U;
    const auto visit = [&](const auto& span, std::size_t, std::size_t) {
        assert(span.allocation().get() == allocation);
        const std::size_t end = span.byteOffset() + span.sizeBytes();
        if (end > used) used = end;
    };
    graphics_frame_detail::forEachSpan(frame, visit);
    assert(used == host.requestedBytes);
}

/** A Range has any number of measurements next to the height, each with a type, calibration and validity of its own. */
void rangeScalarFieldsUseTheSameHostBlock()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto range = builder.addRange("range", 2, 2);
    const auto z = range.addZ<float>();
    const auto reflectance = range.addScalarField<std::uint16_t>("Reflectance", {"r", "Reflectance", "%"});
    const auto valid = range.addValidity(range->scalarFields.back().values);
    const auto count = range.addScalarField<std::uint64_t>("Count");
    range->scalarFields[0].values.scale = 0.5;
    range->scalarFields[1].values.invalidValue = std::uint64_t{0U};
    constexpr std::uint64_t kLarge = 9'007'199'254'740'993U;
    for (int index = 0; index < 4; ++index)
    {
        z.data()[index] = 1.0F;
        reflectance.data()[index] = static_cast<std::uint16_t>(index + 1);
        valid.data()[index] = index == 2 ? 0U : 1U;
        count.data()[index] = index == 0 ? 0U : kLarge;
    }
    const GraphicsFrame frame = published(builder);
    assert(host.requests == 1 && frame.sourceComponents().size() == 1U);
    const RangeFrame& sealed = frame.firstRange()->payload;
    assert(sealed.scalarFields.size() == 2U && sealed.scalarFields[0].name == "Reflectance"
           && sealed.scalarFields[0].descriptor.unitSymbol == "%" && sealed.scalarFields[1].name == "Count");
    const auto percent = frame.read(sealed.scalarFields[0].values);
    assert(percent.physical(1, 1) == 2.0 && !percent.physical(0, 1));
    const auto counts = frame.read(sealed.scalarFields[1].values);
    assert(!counts.physical(0, 0) && counts.samples().exactValue(1, 1) == GraphicsNumber(kLarge));
}

void pointScalarFieldsUseTheSameHostBlock()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto cloud = builder.addPointCloud("cloud", 3U);
    const auto other = builder.addPointCloud("other", 2U);
    const MeasurementFieldDescriptor intensity{"geometry.i", "Intensity", "ADU", MeasurementValueDomain::Native,
                                               MeasurementSampleKind::Point, 16};
    const MeasurementFieldDescriptor confidence{"geometry.c", "Confidence", "%", MeasurementValueDomain::Decoded,
                                                MeasurementSampleKind::Point, 32};
    const auto xyzSamples = cloud.addXyz<float>();
    const auto colorSamples = cloud.addColor<std::uint8_t>();
    const auto intensitySamples = cloud.addScalarField<std::uint16_t>("Intensity", intensity);
    const auto confidenceSamples = cloud.addScalarField<float>("Confidence", confidence);
    const auto otherSamples = other.addXyz<float>();
    assert(host.requests == 0);

    auto* const xyz = xyzSamples.data();
    auto* const rgb = colorSamples.data();
    auto* const i = intensitySamples.data();
    auto* const c = confidenceSamples.data();
    assert(xyz && rgb && i && c);
    for (int n = 0; n < 9; ++n) { xyz[n] = static_cast<float>(n); rgb[n] = static_cast<std::uint8_t>(n + 20); }
    i[0] = 4U; i[1] = 5U; i[2] = 6U;
    c[0] = .25F; c[1] = .5F; c[2] = .75F;
    std::fill_n(otherSamples.data(), 6U, 3.0F);
    const auto frame = published(builder);
    assert(host.requests == 1 && host.allocator->blocks == 1);
    const auto& point = frame.pointClouds().front().payload;
    const auto address = [&frame](const GraphicsChannelRef& reference) -> const void* { return part(frame, reference).data(); };
    assert(address(point.x.samples) == xyz && address(point.color.red) == rgb);
    assert(point.scalarFields.size() == 2U && frame.pointClouds()[1].payload.scalarFields.empty());
    auto& first = point.scalarFields[0];
    auto& second = point.scalarFields[1];
    assert(first.name == "Intensity" && second.name == "Confidence");
    assert(address(first.values.samples) == i && address(second.values.samples) == c);
    assert(frame.read(first.values).physical(2, 0) == 6.0 && frame.read(second.values).physical(2, 0) == .75);
    assert(frame.read(first.values.samples).channel().type == GraphicsSampleType::Unsigned);
    assert(first.descriptor.id == intensity.id && first.descriptor.unitSymbol == intensity.unitSymbol);
    assert(second.descriptor.sampleKind == confidence.sampleKind && second.descriptor.domain == confidence.domain);
    const auto* const allocation = part(frame, point.x.samples).allocation().get();
    std::size_t used = 0, segments = 0;
    auto visit = [&](const auto& span, std::size_t, std::size_t) {
        ++segments;
        assert(span.allocation().get() == allocation);
        used = (std::max)(used, span.byteOffset() + span.sizeBytes());
    };
    graphics_frame_detail::forEachSpan(frame, visit);
    assert(segments == 5U && used == host.requestedBytes);
    assert(intensitySamples.data() == nullptr && confidenceSamples.data() == nullptr);
}

/** Existing points stay where they are inside a fixed buffer, with their type. */
void existingPointsStayInAFixedBuffer()
{
    FixedSource slot(256U);
    const auto write = [&slot](const std::size_t offset, const auto& values) {
        std::memcpy(slot.data() + offset, values.data(), sizeof(values));
        return reinterpret_cast<const typename std::decay_t<decltype(values)>::value_type*>(slot.data() + offset);
    };
    const auto* const xyz = write(0U, std::array<double, 9>{0, 0, 1e-9, 1, 0, 1, 0, 1, 2});
    const auto* const color = write(72U, std::array<std::uint16_t, 9>{1, 2, 3, 4, 5, 6, 7, 8, 1023});
    const auto* const value = write(96U, std::array<std::int32_t, 3>{-5, 6, 16'777'217});
    const auto* const triangle = write(112U, std::array<std::uint32_t, 3>{2, 1, 0});
    const auto* const valid = write(128U, std::array<std::uint8_t, 3>{1, 0, 1});
    GraphicsFrameBuilder builder(slot);
    const auto surface = builder.addSurface("mesh", 3U, 1U);
    surface.addXyz(xyz);
    surface.addColor(color);
    surface.addScalarField("value", value);
    surface.addTriangles(triangle);
    surface.addValidity(surface->scalarFields.back().values, valid);
    const GraphicsFrame frame = published(builder);
    const SurfaceMeshData& mesh = frame.firstSurface()->payload;
    const auto stays = [&](const GraphicsChannelRef& reference, const void* const samples) {
        return static_cast<const void*>(part(frame, reference).data()) == samples;
    };
    assert(stays(mesh.x.samples, xyz) && stays(mesh.color.red, color) && stays(mesh.triangles, triangle));
    assert(stays(mesh.scalarFields[0].values.samples, value) && stays(mesh.scalarFields[0].values.validity, valid));
    assert(frame.read(mesh.z).physical(0, 0) == 1e-9 && frame.read(mesh.color.blue).value(2, 0) == 1023.0);
    const auto values = frame.read(mesh.scalarFields[0].values);
    assert(values.physical(0, 0) == -5.0 && !values.physical(1, 0) && values.physical(2, 0) == 16'777'217.0);
}

void pointDeclarationErrorsHaveReasons()
{
    const auto reason = [](const auto& declare) {
        HostSource host;
        GraphicsFrameBuilder builder(host);
        const auto cloud = builder.addPointCloud("cloud", 2U);
        const auto xyz = cloud.template addXyz<float>();
        declare(cloud, xyz);
        const auto frame = builder.publish();
        assert(!frame && frame.error() == Error::InvalidInput);
        return frame.reason();
    };
    using Cloud = GraphicsFrameBuilder::PointCloud;
    using Xyz = GraphicsFrameBuilder::Samples<float>;
    assert(reason([](const Cloud& cloud, const Xyz&) { (void)cloud.addScalarField<float>(""); })
           == "point-cloud resource=cloud: a scalar field needs a non-empty name");
    assert(reason([](const Cloud& cloud, const Xyz&) {
               (void)cloud.addScalarField<float>("Intensity");
               (void)cloud.addScalarField<float>("Intensity");
           }) == "point-cloud resource=cloud: a scalar field name is already used");
    assert(reason([](const Cloud& cloud, const Xyz&) { cloud.addColor<float>(nullptr); })
           == "point-cloud resource=cloud: there are no samples to add");
    const auto rangeReason = [](const std::string_view first, const std::string_view second) {
        const std::array<float, 2> samples{1.0F, 2.0F};
        GraphicsFrameBuilder builder;
        const auto range = builder.addRange("range", 2, 1);
        range.addZ(samples.data());
        range.addScalarField(first, samples.data());
        if (!second.empty()) range.addScalarField(second, samples.data());
        const auto frame = builder.publish();
        return frame ? std::string() : std::string(frame.reason());
    };
    assert(rangeReason("Reflectance", "Width").empty());
    assert(rangeReason("", {}) == "range resource=range: a scalar field needs a non-empty name");
    assert(rangeReason("Width", "Width") == "range resource=range: a scalar field name is already used");
    for (const char* const name : {"Height", "Intensity", "Confidence"})
        assert(rangeReason(name, {}).find("the name of a field that every Range can have") != std::string::npos);
    // The host gives its memory once.
    assert(reason([](const Cloud& cloud, const Xyz& xyz) {
               assert(xyz.data() != nullptr);
               (void)cloud.addScalarField<float>("Intensity");
           }) == "A resource was added after the memory of the frame was obtained. Add every resource before filling one.");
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
    // Bytes are kept as they are; byteOrder describes how to read them, without a conversion copy.
    const GraphicsImageSource bigEndian{wide.data(), 2, 2, Format::Mono16, 0, std::nullopt, 0U,
                                        GraphicsSampleByteOrder::BigEndian};
    const GraphicsFrame ordered = copiedFrame(bigEndian);
    assert(imageBytesRef(ordered).size() == sizeof(wide)
           && std::memcmp(imageBytesRef(ordered).data(), wide.data(), sizeof(wide)) == 0);
    assert(imageCodes(imageHandle(ordered))
           == (std::vector<double>{0x0201, 0xFF00, 0x0001, 0xF0FF}));

    // significantBits is metadata on the image; the Mono16 samples are neither shifted nor normalized.
    const GraphicsImageSource twelveBits{wide.data(), 2, 2, Format::Mono16, 0, std::nullopt, 12U};
    const GraphicsFrame described = copiedFrame(twelveBits);
    assert(described.firstImage()->payload.significantBits == 12U);
    assert(imageCodes(imageHandle(described))
           == (std::vector<double>{0x0102, 0x00FF, 0x0100, 0xFFF0}));

    const GraphicsImageSource narrowSource{wide.data(), 2, 2, Format::Mono16};
    const GraphicsFrame narrowed = copiedFrame(narrowSource);
    assert(imageFormat(imageHandle(narrowed)) == Format::Mono16);
    assert(imageBytesRef(narrowed).size() == sizeof(wide)
           && std::memcmp(imageBytesRef(narrowed).data(), wide.data(), sizeof(wide)) == 0);

    const std::array<std::uint32_t, 1> value{0x01020304U};
    std::array<std::uint8_t, 4> bigEndianBytes{};
    std::memcpy(bigEndianBytes.data(), value.data(), 4U);
    std::swap(bigEndianBytes[0], bigEndianBytes[3]);
    std::swap(bigEndianBytes[1], bigEndianBytes[2]);
    const GraphicsFrame words = copiedFrame({bigEndianBytes.data(), 1, 1, Format::Mono32, 0, std::nullopt, 0U,
                                             GraphicsSampleByteOrder::BigEndian});
    assert(std::memcmp(imageBytesRef(words).data(), bigEndianBytes.data(), 4U) == 0);
    assert(imageCodes(imageHandle(words)) == (std::vector<double>{0x01020304U}));
}

void shortSourcesStayShort()
{
    // Exact heap blocks let AddressSanitizer find a read past the stated bytes. The padding of the source is skipped.
    const std::vector<std::uint8_t> bytes{1, 2, 3, 0xEE, 4, 5};
    const GraphicsFrame paddedFrame = copiedFrame({bytes.data(), 3, 3, Format::Mono8, 4, bytes.size()});
    const GraphicsChannelReader padded = paddedFrame.read(imageHandle(paddedFrame)->channels[0]);
    assert(padded.value(0, 0) == 1.0 && padded.value(1, 0) == 2.0 && padded.value(2, 0) == 3.0);
    assert(padded.value(0, 1) == 4.0 && padded.value(1, 1) == 5.0 && !padded.value(2, 1).has_value());
    for (int x = 0; x < 3; ++x) assert(!padded.value(x, 2).has_value());
    assert(imageBytes(paddedFrame).size() == 5U && imageStride(paddedFrame) == 3);

    // The last row of a source does not need its padding.
    const std::vector<std::uint8_t> tight{1, 2, 3, 0xEE, 4, 5, 6};
    const GraphicsFrame tightFrame = copiedFrame({tight.data(), 3, 2, Format::Mono8, 4});
    assert(tightFrame.read(imageHandle(tightFrame)->channels[0]).value(2, 1) == 6.0);

    // Half a sample is missing, not converted.
    const std::vector<std::uint8_t> half{0x01, 0x02, 0x03};
    const GraphicsFrame halfFrame = copiedFrame({half.data(), 2, 1, Format::Mono16, 0, half.size()});
    const GraphicsChannelReader halfChannel = halfFrame.read(imageHandle(halfFrame)->channels[0]);
    assert(halfChannel.value(0, 0) == 0x0201 && !halfChannel.value(1, 0).has_value());

    const std::vector<std::uint8_t> jpeg{0xFF, 0xD8, 0xFF, 0xD9, 7};
    GraphicsFrameBuilder jpegBuilder;
    GraphicsSampleComponentLayout jpegLayout;
    jpegLayout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
    jpegLayout.extent = GraphicsSampleExtent{640U, 480U};
    jpegLayout.parts.resize(1U);
    jpegLayout.parts.front().kind = GraphicsSampleStorageKind::Encoded;
    const auto jpegSource = jpegBuilder.addSourceComponent("original", jpegLayout,
                                                           {{jpeg.data(), jpeg.size()}});
    jpegBuilder.addImage("image", jpegSource);
    const GraphicsFrame compressedFrame = published(jpegBuilder);
    const GraphicsImageHandle compressed = imageHandle(compressedFrame);
    assert(imageBytes(compressedFrame).size() == jpeg.size() && imageBytes(compressedFrame)[4] == 7U
           && compressed->width == 640);
    assert(compressed->channels.front());
}

void badDescriptionsAreRefused()
{
    const std::array<std::uint8_t, 64> bytes{};
    const auto refused = [&bytes](const GraphicsImageSource& source, const char* const problem) {
        HostSource host;
        GraphicsFrameBuilder builder(host);
        const auto image = builder.addImage("image", source);
        assert(!image && image.data() == nullptr);
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput && host.requests == 0);
        assert(result.reason().find(problem) != std::string::npos);
    };
    refused({bytes.data(), 0, 2, Format::Mono8}, "width and height must be positive");
    refused({bytes.data(), 2, -1, Format::Mono8}, "width and height must be positive");
    refused({bytes.data(), 2, 2, Format::Unknown}, "the pixel format is missing");
    refused({bytes.data(), 2, 2, static_cast<Format>(0x01000130U)}, "an unknown pixel format without a pixel size needs a stride");
    refused({bytes.data(), 4, 2, static_cast<Format>(0x01100130U), 7}, "the stride is smaller than one row");
    refused({bytes.data(), 2, 2, Format::Mono8, -4}, "the rows are too long");
    refused({bytes.data(), 4, 2, Format::RGB8_Planar}, "a format with planes needs a source component");
    refused({bytes.data(), 4, 2, Format::Mono8, 3}, "the stride is smaller than one row");
    // A transfer that delivered nothing is not a complete one, whatever the buffer still holds.
    refused({bytes.data(), 2, 2, Format::Mono8, 0, 0U}, "no part of the source has readable bytes");
    refused({bytes.data(), 3, 2, Format::YCbCr422_8}, "the width does not fit the groups of the pixel format");
    {
        GraphicsFrameBuilder builder;
        const auto image = builder.addImage("image", {bytes.data(), 4, 4, Format::Mono8, 0, std::nullopt, 65U});
        assert(image);
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput);
        assert(result.reason().find("the sensor cannot deliver more bits than the samples have") != std::string::npos);
    }

    // Compressed samples need a non-empty encoded part.
    {
        HostSource host;
        GraphicsFrameBuilder builder(host);
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{640U, 480U};
        layout.parts.resize(1U);
        layout.parts.front().kind = GraphicsSampleStorageKind::Encoded;
        (void)builder.addSourceComponent("original", layout, {{bytes.data(), 0U}});
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput && host.requests == 0);
        assert(result.reason().find("no part of the source has readable bytes") != std::string::npos);
    }
}

/** A device can report a format that is newer than this version. Its samples and the image stay for a later one. */
void imagesOfUnknownFormatsAreKept()
{
    const char* const unknown = "the format is not a known standard format";
    const char* const notDescribed = "the arrangement of this format is not described";
    struct Case { std::uint32_t code; std::string_view authority; std::size_t rowBytes; const char* problem; };
    const Case cases[] = {
        {0x01100130U, GraphicsFormatAuthority::Pfnc, 8U, unknown},
        {0x810C0001U, GraphicsFormatAuthority::Pfnc, 6U, unknown},
        // Registered names whose arrangement the standard does not define.
        {0x0220001CU, GraphicsFormatAuthority::GigEVision, 16U, notDescribed},
        {0x02240034U, GraphicsFormatAuthority::GigEVision, 18U, notDescribed},
    };
    std::array<std::uint8_t, 96> bytes{};
    for (std::size_t i = 0U; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i + 1U);
    const auto check = [](const GraphicsFrame& frame, const Case& expected, const std::size_t stride) {
        assert(frame.images().size() == 1U && frame.sourceComponents().size() == 1U);
        const GraphicsImage& image = frame.images()[0].payload;
        assert(image.width == 4 && image.height == 3 && image.channels[0] && !image.channels[1]);
        assert(image.channelsUnknown);
        const auto& source = frame.sourceComponents()[0].payload;
        assert(source.layout.format->authority == expected.authority && source.layout.format->code == expected.code);
        assert(source.layout.parts[0].raster->rowStrideBits == stride * 8U);
        const auto reader = frame.read(image.channels[0]);
        assert(!reader && std::string_view(reader.problem()) == expected.problem);
        return source.partBytes[0];
    };
    for (const Case& expected : cases)
    {
        const auto format = static_cast<Format>(expected.code);
        {
            GraphicsFrameBuilder builder;
            assert(builder.addImage("image", {bytes.data(), 4, 3, format}));
            const auto frame = published(builder);
            const auto stored = check(frame, expected, expected.rowBytes);
            assert(stored.size() == expected.rowBytes * 3U && std::memcmp(stored.data(), bytes.data(), stored.size()) == 0);
        }
        {
            // The padding stays, but nothing behind the last row is read.
            GraphicsFrameBuilder builder;
            assert(builder.addImage("image", {bytes.data(), 4, 3, format, 20, std::nullopt, 0U, GraphicsSampleByteOrder::BigEndian}));
            const auto frame = published(builder);
            const auto stored = check(frame, expected, 20U);
            assert(stored.size() == 40U + expected.rowBytes && std::memcmp(stored.data(), bytes.data(), stored.size()) == 0);
            assert(frame.sourceComponents()[0].payload.layout.parts[0].byteOrder == GraphicsSampleByteOrder::BigEndian);
        }
        {
            GraphicsFrameBuilder builder;
            const auto image = builder.addImage("image", 4, 3, format);
            assert(image.stride() == static_cast<std::ptrdiff_t>(expected.rowBytes));
            std::memcpy(image.data(), bytes.data(), expected.rowBytes * 3U);
            const auto frame = published(builder);
            const auto stored = check(frame, expected, expected.rowBytes);
            assert(stored.size() == expected.rowBytes * 3U && stored[4] == 5U);
        }
        {
            // The original of the device, and the image of it. Other resources of the frame stay too.
            GraphicsFrameBuilder builder;
            GraphicsSampleComponentLayout layout;
            layout.format = GraphicsFormatIdentity{std::string(expected.authority), expected.code, std::nullopt, {}};
            layout.extent = GraphicsSampleExtent{4U, 3U};
            auto& part = layout.parts.emplace_back();
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = layout.extent;
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, expected.rowBytes * 8U};
            const auto original = builder.addSourceComponent("original", layout, {{bytes.data(), expected.rowBytes * 3U}});
            const auto image = builder.addImage("image", original);
            image->significantBits = 12U;
            const auto frame = published(builder);
            (void)check(frame, expected, expected.rowBytes);
        }
    }
    // A producer that names another channel after addImage() means that channel. What it names must be known to count.
    for (const bool known : {true, false})
    {
        GraphicsFrameBuilder builder;
        const auto image = builder.addImage("image", {bytes.data(), 4, 3, static_cast<Format>(0x0118FFFFU)});
        const auto other = builder.addImage("other", {bytes.data(), 4, 3, known ? Format::RGB8 : static_cast<Format>(0x0118FFFEU)});
        assert(image->channelsUnknown && other->channelsUnknown != known);
        image->channels[0] = other->channels[0];
        const auto frame = published(builder);
        const auto& changed = frame.images()[0].payload;
        assert(changed.channels[0].componentId == "other.samples" && !changed.channels[1]);
        assert(changed.channelsUnknown != known);
        if (known) assert(frame.read(changed.channels[0]).value(1, 0) == 4.0);
    }
    // The code needs no pixel size if the producer states the stride.
    {
        GraphicsFrameBuilder builder;
        (void)builder.addImage("image", {bytes.data(), 4, 3, static_cast<Format>(0x01000130U), 5});
        assert(published(builder).sourceComponents()[0].payload.partBytes[0].size() == 15U);
    }
    // A component that reports no format at all says nothing to a later version either.
    {
        GraphicsFrameBuilder builder;
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{4U, 3U};
        layout.parts.resize(1U);
        const auto original = builder.addSourceComponent("original", layout, {{bytes.data(), 12U}});
        (void)builder.addImage("image", original);
        const auto result = builder.publish();
        assert(!result && result.reason().find("the format of the samples is not described") != std::string::npos);
    }
    // In every format with a known arrangement in one plane, the code states the size of a pixel that the table gives.
    std::size_t compared = 0U;
    for (const auto& registered : graphics_format_detail::kStandardFormats)
    {
        const auto* const described = graphics_channel_table::find(registered);
        graphics_frame_detail::StandardImagePlan plan;
        const int width = described != nullptr ? 8 * described->columns : 0;
        if (described == nullptr
            || graphics_frame_detail::planStandardImage(static_cast<Format>(registered.code), width, 1, 0, plan) != nullptr)
            continue;
        assert(plan.rowBytes * 8U == static_cast<std::size_t>(width) * ((registered.code >> 16U) & 0xFFU));
        ++compared;
    }
    assert(compared > 200U);
}

void theProducerFillsAnImage()
{
    HostSource host;
    GraphicsFrameBuilder builder(host);
    const auto tight = builder.addImage("tight", 3, 2, Format::Mono16, "Tight", "group");
    const auto padded = builder.addImage("padded", 3, 2, Format::Mono8, {}, {}, 8);
    const auto offset = builder.addImage("offset", 2, 2, Format::Mono8, {}, {}, 5);
    assert(tight.stride() == 6 && padded.stride() == 8 && offset.stride() == 5);
    assert(tight && host.requests == 1);
    std::memset(tight.data(), 1, 12U);
    std::memset(padded.data(), 2, 16U);
    std::memset(offset.data(), 3, 10U);
    const GraphicsFrame frame = published(builder);
    assert(frame.images()[0].descriptor.displayName == "Tight" && frame.images()[0].descriptor.groupId == "group");
    assert(imageBytesRef(frame, 0).size() == 12U && imageBytesRef(frame, 0)[11] == 1U);
    assert(imageBytesRef(frame, 1).size() == 16U && imageBytesRef(frame, 1)[15] == 2U);
    assert(imageBytesRef(frame, 2).size() == 10U && imageBytesRef(frame, 2)[9] == 3U);

    const auto reason = [](const int width, const int height, const Format format, const int stride = 0) {
        GraphicsFrameBuilder refused;
        assert(refused.addImage("image", width, height, format, {}, {}, stride).data() == nullptr);
        return refused.publish().reason();
    };
    assert(reason(0, 2, Format::Mono8) == "image resource=image: width and height must be positive");
    assert(reason(4, 2, Format::Mono8, 3) == "image resource=image: the stride is smaller than one row");
    assert(reason(4, 2, Format::RGB8_Planar)
           == "image resource=image: a format with planes needs a source component");
    assert(reason(3, 2, Format::YCbCr422_8)
           == "image resource=image: the width does not fit the groups of the pixel format");
}

void errorsSayWhatIsWrong()
{
    // A camera that delivers no buffer must not become an image with undefined samples.
    GraphicsFrameBuilder missing;
    const auto image = missing.addImage("image", {nullptr, 4, 4, Format::Mono8});
    assert(image.data() == nullptr);
    const auto refused = missing.publish();
    assert(refused.error() == Error::InvalidInput);
    assert(refused.reason() == "image resource=image: there are no samples to add");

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
    assert(rejected([](auto&, Range& range) { range->z.scale = 0.0; })
           == "range resource=range: the scale of a field must not be zero");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               const auto cloud = builder.addPointCloud("cloud", 1U);
               (void)cloud.addXyz<float>();
               cloud->x.scale = -0.0;
           }) == "point-cloud resource=cloud: the scale of a field must not be zero");
    assert(rejected([](auto&, Range& range) { range->lengthUnit = static_cast<GraphicsLengthUnit>(9); })
           == "range resource=range: the length unit is unknown");
    assert(rejected([](auto&, Range& range) {
               range->xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(-1);
           }) == "range resource=range: the X/Y coordinate mode is unknown");
    assert(rejected([](auto&, Range& range) { range->xyCoordinateMode = RangeFrameXYCoordinateMode::ExplicitXY; })
           == "range resource=range: explicit X/Y coordinates are missing");
    assert(rejected([](auto&, Range& range) { range.initialView() = InitialView3D{{0.0, nan, 1.0}}; })
           == "range resource=range has an initial view that is not finite");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               (void)builder.addRange("range", 1, 1).addZ<float>();
           }) == "duplicate resource id=range");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               builder.addImage("image", 1, 1, Format::Mono8)->channels[0].componentId = "missing";
           }) == "image resource=image: a field refers to a source component that does not exist");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) {
               const auto cloud = builder.addPointCloud("cloud", 1U);
               (void)cloud.addXyz<float>();
               cloud->lengthUnit = static_cast<GraphicsLengthUnit>(9);
           }) == "point-cloud resource=cloud: the length unit is unknown");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) { (void)builder.addPointCloud("cloud", 1U); })
           == "point-cloud resource=cloud: X, Y and Z need samples");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) { (void)builder.addSurface("mesh", 3U, 0U); })
           == "surface resource=mesh: X, Y and Z need samples");
    assert(rejected([](GraphicsFrameBuilder& builder, Range&) { (void)builder.addSurface("mesh", 3U, 1U).addXyz<float>(); })
           == "surface resource=mesh: the triangles have no samples");

    // A field that is not there has no scale that could be wrong.
    GraphicsFrameBuilder heights;
    const auto height = heights.addRange("range", 1, 1);
    (void)height.addZ<float>();
    height->confidence.scale = 0.0;
    assert(heights.publish());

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
    const auto paddedBytes = imageBytesRef(frame, 0);
    assert(paddedBytes.data() == memory + 8 && imageStride(frame, 0) == 8 && paddedBytes.data()[8] == 16U);
    const auto cutBytes = imageBytesRef(frame, 1);
    assert(cutBytes.data() == memory + 32 && cutBytes.data()[5] == 37U);
    const GraphicsChannelReader cutChannel = frame.read(imageHandle(frame, 1)->channels[0]);
    assert(cutChannel.value(2, 0) == 0x2524 && !cutChannel.value(3, 0).has_value() && !cutChannel.value(0, 1).has_value());

    // An image whose missing end does not fit needs no other memory.
    HostSource second;
    GraphicsFrameBuilder outside(second);
    std::uint8_t* const small = outside.reserve(8U);
    std::memset(small, 7, 8U);
    outside.addImage("image", {small, 4, 4, Format::Mono8, 0, 8U});
    const GraphicsFrame inPlace = published(outside);
    assert(second.requests == 1 && imageBytesRef(inPlace).data() == small && imageBytesRef(inPlace).size() == 8U);

    GraphicsFrameBuilder local;
    std::uint8_t* const block = local.reserve(8U);
    std::memset(block, 5, 8U);
    local.addImage("image", {block, 4, 4, Format::Mono8, 0, 8U});
    const GraphicsFrame shortened = published(local);
    assert(imageBytesRef(shortened).data() == block && imageBytesRef(shortened).size() == 8U
           && imageBytesRef(shortened)[7] == 5U);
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

/** Writing code for the test cases, independent of the library's readers. */
enum class SamplePacking { Packed, LowBits, HighBits, PackedPairs };

/** Writes one code of @p bits as @p packing says, bit by bit and apart from the readers of the engine. */
void putCode(std::uint8_t* const row, const int index, const int bits, const SamplePacking packing, unsigned code)
{
    int start = index * bits;
    if (packing == SamplePacking::LowBits || packing == SamplePacking::HighBits)
        start = index * 16 + (packing == SamplePacking::HighBits ? 16 - bits : 0);
    if (packing == SamplePacking::PackedPairs)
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

/** Standard packed formats and the old packing each official format name stands for. */
void everyPackingKeepsItsSamples()
{
    struct Case
    {
        Format format;
        int bits;
        int components;
        SamplePacking packing;
        int width;
    };
    constexpr int height = 3;
    const Case cases[] = {
        {Format::Mono10p, 10, 1, SamplePacking::Packed, 7},
        {Format::Mono12p, 12, 1, SamplePacking::Packed, 7},
        {Format::Mono14p, 14, 1, SamplePacking::Packed, 7},
        {Format::BayerRG10p, 10, 1, SamplePacking::Packed, 7},
        {Format::BayerGR12p, 12, 1, SamplePacking::Packed, 7},
        {Format::BayerBG14p, 14, 1, SamplePacking::Packed, 7},
        {Format::BiColorRGBG10p, 10, 2, SamplePacking::Packed, 6},
        {Format::RGB12p, 12, 3, SamplePacking::Packed, 7},
        {Format::Mono10, 10, 1, SamplePacking::LowBits, 7},
        {Format::Mono12, 12, 1, SamplePacking::LowBits, 7},
        {Format::Mono14, 14, 1, SamplePacking::LowBits, 7},
        {Format::BayerRG10, 10, 1, SamplePacking::LowBits, 7},
        {Format::BayerGR12, 12, 1, SamplePacking::LowBits, 7},
        {Format::BayerBG14, 14, 1, SamplePacking::LowBits, 7},
        {Format::BiColorRGBG10, 10, 2, SamplePacking::LowBits, 6},
        {Format::RGB12, 12, 3, SamplePacking::LowBits, 7},
        {Format::Mono10Packed, 10, 1, SamplePacking::PackedPairs, 7},
        {Format::Mono12Packed, 12, 1, SamplePacking::PackedPairs, 7},
        {Format::BayerRG10Packed, 10, 1, SamplePacking::PackedPairs, 7},
        {Format::BayerGR12Packed, 12, 1, SamplePacking::PackedPairs, 7},
    };
    const auto rowBytesOf = [](const Case& item) -> std::size_t {
        if (item.packing == SamplePacking::PackedPairs)
            return (static_cast<std::size_t>(item.width) * 12U + 7U) / 8U;
        if (item.packing == SamplePacking::LowBits)
            return static_cast<std::size_t>(item.width) * static_cast<std::size_t>(item.components) * 2U;
        return (static_cast<std::size_t>(item.width) * static_cast<std::size_t>(item.components)
                * static_cast<std::size_t>(item.bits) + 7U) / 8U;
    };
    int checked = 0;
    for (const Case& item : cases)
        for (const std::size_t padding : {std::size_t{0}, std::size_t{4}})
        {
            const std::size_t rowBytes = rowBytesOf(item);
            const std::size_t stride = rowBytes + padding;
            FixedSource device(stride * height);
            device.fill(0xE7U);
            for (int y = 0; y < height; ++y)
            {
                auto* const row = device.data() + static_cast<std::size_t>(y) * stride;
                std::memset(row, 0, rowBytes);
                for (int sample = 0; sample < item.width * item.components; ++sample)
                    putCode(row, sample, item.bits, item.packing,
                            (1U << item.bits) - 1U - 37U * static_cast<unsigned>(sample + 5 * y));
            }
            const std::vector<std::uint8_t> delivered(device.data(), device.data() + device.size());
            const auto keepsSamples = [&](const GraphicsFrame& frame, const std::size_t expectedStride) {
                const GraphicsImageHandle handle = imageHandle(frame);
                assert(handle && imageFormat(handle) == item.format);
                assert(imageStride(frame) == expectedStride);
                const std::uint8_t* const imageData = imageBytesRef(frame).data();
                for (std::size_t y = 0U; y < height; ++y)
                    assert(std::memcmp(imageData + y * expectedStride,
                                       delivered.data() + y * stride, rowBytes) == 0);
            };

            // Rows from other memory are stored without their padding.
            GraphicsImageSource source{delivered.data(), item.width, height, item.format, static_cast<int>(stride)};
            const GraphicsFrame external = copiedFrame(source);
            keepsSamples(external, rowBytes);

            // The memory of reserve() keeps the stride.
            GraphicsFrameBuilder reserving;
            std::uint8_t* const reserved = reserving.reserve(delivered.size());
            std::memcpy(reserved, delivered.data(), delivered.size());
            source = GraphicsImageSource{reserved, item.width, height, item.format, static_cast<int>(stride)};
            reserving.addImage("image", source);
            const GraphicsFrame reservedFrame = published(reserving);
            assert(imageBytesRef(reservedFrame).data() == reserved);
            keepsSamples(reservedFrame, stride);

            // The buffer of a device is used in place.
            source = GraphicsImageSource{device.data(), item.width, height, item.format, static_cast<int>(stride)};
            GraphicsFrameBuilder fixed(device);
            fixed.addImage("image", source);
            const GraphicsFrame fixedFrame = published(fixed);
            assert(imageBytesRef(fixedFrame).data() == device.data());
            keepsSamples(fixedFrame, stride);
            // The device bytes, including the padding behind the samples, stay as they are.
            for (std::size_t y = 0U; y < height; ++y)
                for (std::size_t x = rowBytes; x < stride; ++x)
                    assert(imageBytesRef(fixedFrame).data()[y * stride + x] == 0xE7U);

            // A producer that writes the samples itself gets rows of the size that the format needs.
            GraphicsFrameBuilder filling;
            auto filled = filling.addImage("image", item.width, height, item.format);
            assert(filled.stride() == rowBytes);
            for (std::size_t y = 0U; y < height; ++y)
                std::memcpy(filled.data() + y * rowBytes, delivered.data() + y * stride, rowBytes);
            const GraphicsFrame filledFrame = published(filling);
            keepsSamples(filledFrame, rowBytes);

            // A row that is too short for its format is refused, never read as another layout.
            source = GraphicsImageSource{delivered.data(), item.width, height, item.format,
                                         static_cast<int>(rowBytes) - 1};
            GraphicsFrameBuilder refused;
            const auto refusedImage = refused.addImage("image", source);
            assert(!refusedImage);
            const auto refusedResult = refused.publish();
            assert(!refusedResult && refusedResult.error() == Error::InvalidInput);
            ++checked;
        }
    assert(checked == static_cast<int>(2U * (sizeof(cases) / sizeof(cases[0]))));

    // High-bit words have no standard format name; an explicit sample arrangement keeps their codes.
    struct HighCase
    {
        int bits;
        int components;
        int width;
        /** What the words of a pixel, or of `columns` pixels, hold. */
        std::vector<GraphicsChannelRole> roles;
        std::optional<GraphicsMosaicPattern> mosaic;
        unsigned columns = 1U;
    };
    const auto mosaic = [](const std::vector<GraphicsChannelRole>& colors) {
        GraphicsMosaicPattern pattern;
        pattern.columns = pattern.rows = 2U;
        pattern.colors = colors;
        return pattern;
    };
    const std::vector<HighCase> highCases{
        {10, 1, 7, {GraphicsChannelRole::Mono}, {}},
        {12, 1, 7, {GraphicsChannelRole::Mono}, {}},
        {14, 1, 7, {GraphicsChannelRole::Mono}, {}},
        {10, 1, 7, {GraphicsChannelRole::Mosaic},
         mosaic({GraphicsChannelRole::Red, GraphicsChannelRole::Green,
                 GraphicsChannelRole::Green, GraphicsChannelRole::Blue})},
        {12, 1, 7, {GraphicsChannelRole::Mosaic},
         mosaic({GraphicsChannelRole::Green, GraphicsChannelRole::Red,
                 GraphicsChannelRole::Blue, GraphicsChannelRole::Green})},
        {14, 1, 7, {GraphicsChannelRole::Mosaic},
         mosaic({GraphicsChannelRole::Blue, GraphicsChannelRole::Green,
                 GraphicsChannelRole::Green, GraphicsChannelRole::Red})},
        {12, 3, 7, {GraphicsChannelRole::Red, GraphicsChannelRole::Green, GraphicsChannelRole::Blue}, {}},
        // Two pixels share a red and a blue sample.
        {10, 2, 6, {GraphicsChannelRole::Red, GraphicsChannelRole::Green, GraphicsChannelRole::Blue,
                    GraphicsChannelRole::Green}, {}, 2U},
    };
    const auto slotsOf = [](const std::vector<GraphicsChannelRole>& roles, const GraphicsChannelRole role) {
        std::vector<std::size_t> slots;
        for (std::size_t slot = 0U; slot < roles.size(); ++slot)
            if (roles[slot] == role) slots.push_back(slot);
        return slots;
    };
    const auto distinct = [](const std::vector<GraphicsChannelRole>& roles) {
        std::vector<GraphicsChannelRole> result;
        for (const auto role : roles)
            if (std::find(result.begin(), result.end(), role) == result.end()) result.push_back(role);
        return result;
    };
    int highChecked = 0;
    for (const HighCase& item : highCases)
        for (const int padding : {0, 4})
        {
            const std::size_t rowBytes = static_cast<std::size_t>(item.width)
                * static_cast<std::size_t>(item.components) * 2U;
            const std::size_t stride = rowBytes + static_cast<std::size_t>(padding);
            std::vector<std::uint8_t> bytes(stride * height, 0xE7U);
            std::vector<double> expected;
            for (int y = 0; y < height; ++y)
            {
                auto* const row = bytes.data() + static_cast<std::size_t>(y) * stride;
                std::memset(row, 0, rowBytes);
                const auto code = [&](const int sample) {
                    return (1U << item.bits) - 1U - 37U * static_cast<unsigned>(sample + 5 * y);
                };
                for (int sample = 0; sample < item.width * item.components; ++sample)
                    putCode(row, sample, item.bits, SamplePacking::HighBits, code(sample));
                // Every pixel has each role once. Pixels that share a sample have the same number.
                const auto columns = static_cast<int>(item.columns);
                for (int x = 0; x < item.width; ++x)
                    for (const auto role : distinct(item.roles))
                    {
                        const auto slots = slotsOf(item.roles, role);
                        const auto slot = slots[static_cast<std::size_t>(x % columns) * slots.size() / item.columns];
                        expected.push_back(code(x / columns * static_cast<int>(item.roles.size()) + static_cast<int>(slot)));
                    }
            }
            GraphicsFrameBuilder builder;
            GraphicsSampleComponentLayout layout;
            layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(item.width),
                                                 static_cast<std::uint64_t>(height)};
            layout.mosaic = item.mosaic;
            layout.parts.resize(1U);
            auto& part = layout.parts.front();
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = layout.extent;
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,
                                               static_cast<std::uint64_t>(stride) * 8U};
            part.byteOrder = GraphicsSampleByteOrder::LittleEndian;
            part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
            const unsigned groupBits = 16U * static_cast<unsigned>(item.roles.size());
            for (const auto role : distinct(item.roles))
            {
                const auto slots = slotsOf(item.roles, role);
                const auto count = static_cast<unsigned>(slots.size());
                GraphicsChannel channel;
                channel.role = role;
                channel.columnsPerSample = item.columns / count;
                channel.type = GraphicsSampleType::Unsigned;
                channel.bits = static_cast<std::uint8_t>(item.bits);
                GraphicsSamplePosition position;
                position.part = 0U;
                position.firstBit = slots.front() * 16U + static_cast<unsigned>(16 - item.bits);
                position.groupStepBits = groupBits / count;
                position.rowStepBits = static_cast<std::int64_t>(stride) * 8;
                position.wordBits = 16U;
                position.byteOrder = GraphicsSampleByteOrder::LittleEndian;
                position.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
                channel.position = position;
                layout.channels.push_back(std::move(channel));
            }
            const auto source = builder.addSourceComponent("original", layout, {{bytes.data(), bytes.size()}});
            const auto added = builder.addImage("image", source);
            added->significantBits = static_cast<std::uint8_t>(item.bits);
            const GraphicsFrame frame = published(builder);
            const GraphicsImageHandle handle = imageHandle(frame);
            assert(handle);
            assert(imageFormat(handle) == Format::Unknown);
            assert(imageStride(frame) == stride);
            const auto codes = imageCodes(handle);
            assert(codes.size() == expected.size());
            for (std::size_t index = 0U; index < codes.size(); ++index) assert(codes[index] == expected[index]);
            ++highChecked;
        }
    assert(highChecked == 16);

    // Big-endian words are described by byteOrder and are not swapped in storage.
    const std::uint8_t bigEndianBytes[]{0x0A, 0xBC, 0x01, 0x23};
    const GraphicsImageSource words{bigEndianBytes, 2, 1, Format::BayerRG12, 0, std::nullopt, 0U,
                                    GraphicsSampleByteOrder::BigEndian};
    const GraphicsFrame ordered = copiedFrame(words);
    assert(imageBytesRef(ordered).size() == sizeof(bigEndianBytes)
           && std::memcmp(imageBytesRef(ordered).data(), bigEndianBytes, sizeof(bigEndianBytes)) == 0);
    assert(imageCodes(imageHandle(ordered)) == (std::vector<double>{0x0ABC, 0x0123}));
}

void fixedBufferBuilderWorksWithoutReserveAndRejectsOverlap()
{
    // Works without reserve(): zero-copy placement, row padding and missing samples stay as they are.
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
        const std::uint8_t* const img = imageBytesRef(frame).data();
        assert(img == source.data());
        assert(imageStride(frame) == 8);
        assert(img[0] == 10U && img[2] == 12U);
        assert(img[3] == 0xABU && img[7] == 0xABU);
        assert(img[8] == 13U && img[10] == 15U);
        assert(img[11] == 0xABU && img[15] == 0xABU);
    }

    // Short payload: bytes past source.bytes are not written.
    source.fill(0xCDU);
    {
        GraphicsFrameBuilder builder(source);
        builder.addImage("short", {source.data(), 4, 2, Format::Mono8, 0, 5U});
        const GraphicsFrame frame = published(builder);
        const std::uint8_t* const img = imageBytesRef(frame).data();
        assert(img == source.data());
        assert(img[0] == 0xCDU && img[4] == 0xCDU);
        assert(img[5] == 0xCDU && img[7] == 0xCDU);
    }

    // Past-end overlap is refused with a clear message and never copied onto itself.
    {
        GraphicsFrameBuilder builder(source);
        builder.addImage("past-end", {source.data() + 56, 4, 4, Format::Mono8});
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput);
        assert(result.reason().find("reach outside the reserved frame buffer") != std::string::npos);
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
        assert(badBefore.reason().find("reach outside the reserved frame buffer") != std::string::npos);

        // Misaligned in-buffer image falls back to ordinary frame memory cleanly (no "not aligned" error)
        // and leaves the fixed buffer bytes untouched.
        arena[33U] = 0x12U; arena[34U] = 0x34U; arena[35U] = 0x56U; arena[36U] = 0x78U;
        arena[37U] = 0x9AU; arena[38U] = 0xBCU; arena[39U] = 0xDEU; arena[40U] = 0xF0U;
        GraphicsFrameBuilder misaligned(sub);
        misaligned.addImage("unaligned", {arena.data() + 33U, 2, 2, Format::Mono16});
        const GraphicsFrame alignedOut = published(misaligned);
        const auto alignedImg = imageBytesRef(alignedOut);
        assert(alignedImg.data() != arena.data() + 33U);
        assert(reinterpret_cast<std::uintptr_t>(alignedImg.data()) % alignof(std::uint16_t) == 0U);
        assert(std::memcmp(alignedImg.data(), arena.data() + 33U, 8U) == 0);
        assert(arena[33U] == 0x12U && arena[40U] == 0xF0U);

        // Converted in-buffer image falls back to ordinary frame memory cleanly (one copy, no error)
        // and leaves the fixed buffer bytes untouched.
        arena[32U] = 0x12U; arena[33U] = 0x34U; arena[34U] = 0x56U; arena[35U] = 0x78U;
        arena[36U] = 0x9AU; arena[37U] = 0xBCU; arena[38U] = 0xDEU; arena[39U] = 0xF0U;
        GraphicsFrameBuilder converted(sub);
        GraphicsImageSource ordered{arena.data() + 32U, 2, 2, Format::Mono16, 0, std::nullopt, 0U,
                                    GraphicsSampleByteOrder::BigEndian};
        converted.addImage("ordered", ordered);
        const GraphicsFrame convOut = published(converted);
        assert(imageBytesRef(convOut).data() == arena.data() + 32U);
        assert(imageCodes(imageHandle(convOut))
               == (std::vector<double>{0x1234, 0x5678, 0x9ABC, 0xDEF0}));
        // Device bytes are described without being converted or replaced.
        assert(arena[32U] == 0x12U && arena[33U] == 0x34U && arena[39U] == 0xF0U);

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
            std::optional<GraphicsFrameBuilder::Samples<float>> xyzSamples;
            std::optional<GraphicsFrameBuilder::Samples<float>> intensitySamples;
            if (addCloudFirst)
            {
                cloud.emplace(builder.addPointCloud("cloud", 4U));
                xyzSamples.emplace(cloud->addXyz<float>());
                intensitySamples.emplace(cloud->addScalarField<float>("intensity"));
                builder.addImage("foreign", {foreignPixels.data(), 4, 4, Format::Mono8});
                builder.addImage("direct", {big.data() + 32U, 4, 4, Format::Mono8});
            }
            else
            {
                builder.addImage("direct", {big.data() + 32U, 4, 4, Format::Mono8});
                cloud.emplace(builder.addPointCloud("cloud", 4U));
                xyzSamples.emplace(cloud->addXyz<float>());
                intensitySamples.emplace(cloud->addScalarField<float>("intensity"));
                builder.addImage("foreign", {foreignPixels.data(), 4, 4, Format::Mono8});
            }
            float* const xyz = xyzSamples->data();
            float* const intensity = intensitySamples->data();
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
            const std::size_t directIndex = imageIndex(frame, "direct");
            const std::size_t foreignIndex = imageIndex(frame, "foreign");
            const auto directImg = imageBytesRef(frame, directIndex);
            const auto foreignImg = imageBytesRef(frame, foreignIndex);
            assert(directImg.data() == big.data() + 32U);
            // Device bytes at offset 32..48 must remain completely untouched in both orders.
            for (std::size_t k = 0U; k < 16U; ++k) assert(directImg.data()[k] == static_cast<std::uint8_t>(0xA0U + k));
            for (std::size_t k = 0U; k < 16U; ++k) assert(foreignImg.data()[k] == static_cast<std::uint8_t>(0x10U + k));
            // Foreign image and cloud live in the same fixed buffer and do not overlap [32, 48).
            const auto base = reinterpret_cast<std::uintptr_t>(big.data());
            const auto checkDisjoint = [&](const void* ptr, const std::size_t len) {
                const auto off = static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(ptr) - base);
                assert(off + len <= 256U);
                assert(off + len <= 32U || off >= 48U);
            };
            checkDisjoint(foreignImg.data(), 16U);
            const PointCloudData& pc = frame.pointClouds().front().payload;
            const auto& xyzPart = part(frame, pc.x.samples);
            checkDisjoint(xyzPart.data(), xyzPart.sizeBytes());
            assert(pc.scalarFields.size() == 1U && pc.scalarFields.front().name == "intensity");
            const auto& values = pc.scalarFields.front().values;
            checkDisjoint(part(frame, values.samples).data(), part(frame, values.samples).sizeBytes());
            for (int p = 0; p < 4; ++p) assert(frame.read(values).physical(p, 0) == 100.0 + p);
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
            const auto xyzSamples = pc.addXyz<float>();
            const auto intensitySamples = pc.addScalarField<float>("intensity");
            auto extra = builder.addImage("padded-extra", 3, 2, Format::Mono8, {}, {}, 8);
            // Write into extra resources BEFORE declaring either in-place device image!
            float* const xyz = xyzSamples.data();
            float* const intensity = intensitySamples.data();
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
            // The extra image and its row padding stay intact.
            const std::uint8_t* const extraOut = imageBytesRef(frame, 0).data();
            assert(extraOut[0] == 1U && extraOut[2] == 3U);
            assert(extraOut[3] == 0xEFU && extraOut[7] == 0xEFU);
            assert(extraOut[8] == 4U && extraOut[10] == 6U);
            assert(extraOut[11] == 0xEFU && extraOut[15] == 0xEFU);
            assert(frame.read(frame.pointClouds().front().payload.scalarFields.front().values).physical(1, 0) == 84.0);
        }

        // Additional resources that exceed the fixed buffer fall back cleanly into ordinary frame
        // memory (no Capacity error), leave device bytes untouched, and keep the buffer reusable.
        FixedSource tight(64U);
        tight.fill(0x77U);
        for (std::size_t k = 0U; k < 48U; ++k) tight.data()[k] = static_cast<std::uint8_t>(0x20U + k);
        {
            GraphicsFrameBuilder tooBig(tight);
            auto pc = tooBig.addPointCloud("cloud", 4U);
            const auto xyzSamples = pc.addXyz<float>();                              // 48 bytes
            const auto intensitySamples = pc.addScalarField<float>("intensity"); // 16 bytes, but only 16 of the 64 are free
            assert(xyzSamples.data() != nullptr); // Written to scratch, never touches device bytes!
            xyzSamples.data()[0] = 123.0f;
            float* const intensity = intensitySamples.data();
            assert(intensity != nullptr);
            intensity[3] = 456.0f;
            tooBig.addImage("direct", {tight.data(), 4, 12, Format::Mono8});
            const GraphicsFrame overflowFrame = published(tooBig);
            // Fell back to ordinary frame memory (not fixed buffer), with all samples intact.
            assert(imageBytesRef(overflowFrame).data() != tight.data());
            for (std::size_t k = 0U; k < 48U; ++k)
            {
                assert(imageBytesRef(overflowFrame)[k] == static_cast<std::uint8_t>(0x20U + k));
                assert(tight.data()[k] == static_cast<std::uint8_t>(0x20U + k));
            }
            const PointCloudData& points = overflowFrame.pointClouds().front().payload;
            assert(overflowFrame.read(points.x).physical(0, 0) == 123.0);
            assert(overflowFrame.read(points.scalarFields.front().values).physical(3, 0) == 456.0);
        }
        // Buffer is immediately usable for the next direct grab after fallback.
        {
            GraphicsFrameBuilder nextGrab(tight);
            nextGrab.addImage("direct", {tight.data(), 4, 12, Format::Mono8});
            const auto xyz = nextGrab.addPointCloud("tiny", 1U).addXyz<float>(); // 12 bytes fits in the 16 free bytes
            assert(xyz.data() != nullptr);
            xyz.data()[0] = 7.0f;
            xyz.data()[1] = 8.0f;
            xyz.data()[2] = 9.0f;
            const GraphicsFrame recovered = published(nextGrab);
            assert(imageBytesRef(recovered).data() == tight.data());
            assert(imageBytesRef(recovered)[0] == 0x20U);
            assert(recovered.read(recovered.pointClouds().front().payload.x).physical(0, 0) == 7.0);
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
        FixedSource slot(fixture.bytes.size() * 2U);
        auto result = fixture.publish(slot, originalFirst);
        assert(result);
        auto frame = std::move(result).value();
        assert(slot.fallbackRequests == 0U && frame.images().size() == 2U);
        const auto& original = sourceBytes(frame, "original");
        const auto& imageBytes = imageBytesRef(frame, 0);
        const auto& independentBytes = imageBytesRef(frame, 1);
        const auto& image = frame.images()[0];
        assert(image.descriptor.derivedFromSources.size() == 1U
            && image.descriptor.derivedFromSources[0].sourceComponentId == "original");
        assert(image.payload.channels.front().componentId == "display.samples");
        assert(original.data() == slot.data() && imageBytes.data() == original.data());
        assert(independentBytes.data() == slot.data() + fixture.bytes.size());
        assert(original.size() == fixture.originalBytes());
        assert(std::memcmp(original.data(), fixture.bytes.data(), original.size()) == 0);
        for (int y = 0; y < fixture.height; ++y)
            for (int x = 0; x < fixture.stride; ++x)
            {
                const auto offset = y * fixture.stride + x;
                const auto expected = fixture.bytes[offset];
            static_cast<void>(expected);
                assert(imageBytes.data()[offset] == expected);
                assert(independentBytes.data()[offset] == expected);
            }
        GraphicsFrame secondReader = frame;
        frame = {};
        assert(slot.returns() == 0U);
        assert(imageBytesRef(secondReader, 0).data() == slot.data());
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
    const GraphicsFrame frame = published(builder);
    const auto& bytes = imageBytesRef(frame);
    assert(bytes.data() == standalone.data() && standalone.fallbackRequests == 0U);
    for (int y = 0; y < fixture.height; ++y)
        for (int x = 0; x < fixture.stride; ++x)
        {
            const auto offset = y * fixture.stride + x;
            assert(bytes.data()[offset] == fixture.bytes[offset]);
        }
}

/** The missing end of an image can hold bytes of another resource of the frame. Nothing writes them. */
void shortImagesKeepBytesOfOtherResources()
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
    const auto isShortImage = [&](const GraphicsFrame& frame, const std::size_t imageIndex, const std::size_t present) {
        const GraphicsImageHandle handle = imageHandle(frame, imageIndex);
        assert(handle && imageStride(frame, imageIndex) == width);
        const GraphicsChannelReader channel = frame.read(handle->channels[0]);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(y * width + x);
                const auto value = channel.value(x, y);
                if (index < present) assert(value && *value == pattern(index));
                else assert(!value.has_value());
            }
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

    // The missing end lies in another original, or in the unused tail of its own one. Both stay in place.
    for (const Part part : {Part{8U, 8U}, Part{0U, imageBytes}, Part{delivered, 1U}, Part{imageBytes - 1U, 4U}})
        for (const bool originalFirst : {false, true})
            for (const std::size_t capacity : {std::size_t{64U}, imageBytes + 3U})
            {
                FixedSource slot(capacity);
                fillPattern(slot.data(), capacity);
                GraphicsFrameBuilder builder(slot);
                add(builder, slot.data(), part, originalFirst);
                const GraphicsFrame frame = published(builder);
                const auto& original = sourceBytes(frame, "original");
                assert(slot.fallbackRequests == 0U);
                assert(original.data() == slot.data() + part.offset);
                assert(imageBytesRef(frame).data() == slot.data());
                assert(original.size() == part.bytes);
                keepsPattern(original, part.offset);
                isShortImage(frame, 0U, delivered);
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
            assert(slot.fallbackRequests == 0U && imageBytesRef(frame).data() == slot.data());
            keepsPattern(sourceBytes(frame, "original"), part.offset);
            isShortImage(frame, 0U, delivered);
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
        assert(slot.fallbackRequests == 0U && imageBytesRef(frame).data() == slot.data());
        keepsPattern(sourceBytes(frame, "original"), 0U);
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
        for (std::size_t index = 0U; index < 2U; ++index)
        {
            assert(imageBytesRef(frame, index).data() == slot.data());
            isShortImage(frame, index, delivered);
        }
    }

    // An image that was given other pixels after it was added is no longer the short one.
    {
        FixedSource slot(imageBytes);
        fillPattern(slot.data(), slot.size());
        GraphicsFrameBuilder builder(slot);
        const auto image = builder.addImage("display", {slot.data(), width, height, Format::Mono8, 0, delivered});
        image->channels[0].componentId = "missing";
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
        const GraphicsImageHandle handle = imageHandle(frame, 0U);
        assert(handle && imageStride(frame, 0U) == width);
        const GraphicsChannelReader channel = frame.read(handle->channels[0]);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(y * width + x);
                const auto value = channel.value(x, y);
                if (index < delivered) assert(value && *value == slot.data()[index]);
                else assert(!value.has_value());
            }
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
            const auto bytes = imageBytesRef(frame, side);
            assert(bytes.data() == slot.data() + side * 4U && imageStride(frame, side) == 8);
            for (std::size_t y = 0U; y < 3U; ++y)
                for (std::size_t x = 0U; x < 3U; ++x)
                    assert(bytes.data()[y * 8U + x] == pattern(side * 4U + y * 8U + x));
        }
        // The bytes between the two images belong to nobody and stay as delivered.
        assert(slot.data()[3] == pattern(3U) && slot.data()[7] == pattern(7U)
               && slot.data()[27] == pattern(27U));
    }

    // The memory of reserve() follows the same rule.
    for (const bool originalFirst : {false, true})
    {
        GraphicsFrameBuilder local;
        std::uint8_t* const memory = local.reserve(imageBytes);
        fillPattern(memory, imageBytes);
        add(local, memory, {8U, 8U}, originalFirst);
        const GraphicsFrame frame = published(local);
        const auto& original = sourceBytes(frame, "original");
        assert(original.data() == memory + 8U);
        keepsPattern(original, 8U);
        isShortImage(frame, 0U, delivered);

        HostSource host;
        GraphicsFrameBuilder hosted(host);
        std::uint8_t* const given = hosted.reserve(imageBytes);
        fillPattern(given, imageBytes);
        add(hosted, given, {8U, 8U}, originalFirst);
        const GraphicsFrame hostedFrame = published(hosted);
        assert(host.requests == 1);
        const auto& hostedOriginal = sourceBytes(hostedFrame, "original");
        assert(hostedOriginal.data() == given + 8U);
        keepsPattern(hostedOriginal, 8U);
        assert(imageBytesRef(hostedFrame).data() == given);
        isShortImage(hostedFrame, 0U, delivered);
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
        const auto imageBytes = imageBytesRef(frame, 0);
        assert(imageBytes.data() == rawImage.data() && imageBytes.allocation() == rawImage.allocation());
        assert(image.width == 3 && image.height == 2 && imageStride(frame, 0) == 4);
        assert(std::equal(pixels.begin(), pixels.end(), imageBytes.begin()));
        assert(part(frame, range.z.samples).data() == rawZ.data() && holds(frame, range.z.samples, z));
        assert(holds(frame, range.z.validity, mask) && part(frame, range.z.validity).allocation() == rawZ.allocation());
        assert(frame.read(range.z).physical(0, 0) == 13.0 && !frame.read(range.z).physical(2, 0));
        assert(image.channels[0].componentId == "original-mono");
        std::size_t physicalBytes = 0U, physicalSpans = 0U;
        auto count = [&](const auto& span, std::size_t, std::size_t) {
            if (!span.empty()) { physicalBytes += span.sizeBytes(); ++physicalSpans; }
        };
        forEachSpan(frame, count);
        assert(physicalBytes == sizeof(pixels) + sizeof(z) + sizeof(mask) && physicalSpans == 3U);
    };
    const auto build = [&](GraphicsFrameBuilder& builder, const void* monoBytes, const void* zBytes) {
        const auto monoSource = builder.addSourceComponent("original-mono", mono, {{monoBytes, sizeof(pixels)}});
        const auto heights = builder.addSourceComponent("original-z", height, {{zBytes, sizeof(z)}});
        const auto image = builder.addImage("image", monoSource);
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
    assert(imageBytesRef(frame, 0).data() == slot.data());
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
        assert(imageBytesRef(copied, 0).data() != tight.data());
        assert(imageBytesRef(copied, 0).allocation()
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
            const auto source = builder.addSourceComponent("original-word", word, {{input, wordBytes.size()}});
            if (fixture.second) builder.addImage("word-image", source);
            result = published(builder);
        }
        const auto& original = result.firstSourceComponent()->payload.partBytes[0];
        assert(original.size() == wordBytes.size() && std::equal(wordBytes.begin(), wordBytes.end(), original.begin()));
        if (fixture.second)
        {
            const auto pixels = imageBytesRef(result, 0);
            assert(pixels.data() == original.data() && pixels.allocation() == original.allocation());
            // An image that refers to the original channels needs no separately aligned copy.
            assert(result.read(imageHandle(result)->channels[0]).value(2, 1) == 0x0C0B);
        }
        assert(original.data() == input);
        assert(words.fallbackRequests == 0U);
        assert(words.returns() == 0U);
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
        const auto original = builder.addSourceComponent("original", layout, &part, 1U);
        builder.addImage("view", original);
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
        assert(imageBytesRef(frame, 0).data() == raw.partBytes[0].data());
        assert(frame.images()[0].payload.channels[0].componentId == "original");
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

namespace
{
void receivedSamplesAreReadInPlace()
{
    std::vector<std::uint16_t> codes{1U, 2U, 3U, 4U, 5U, 6U};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, 0x01100007U)->identity(); // Mono16
    layout.extent = GraphicsSampleExtent{3U, 2U};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
    part.byteOrder = GraphicsSampleByteOrder::LittleEndian;

    // The last number did not arrive.
    const auto reader = readGraphicsSamples(layout, {{codes.data(), 11U}}, 0U);
    assert(reader && !reader.isComplete() && reader.value(1, 1) == 5.0 && !reader.value(2, 1));
    codes[4] = 50U;
    assert(reader.value(1, 1) == 50.0);

    assert(!readGraphicsSamples(layout, {{codes.data(), 12U}}, 1U));
    assert(!readGraphicsSamples(layout, {}, 0U));
    assert(!readGraphicsSamples(layout, {{nullptr, 12U}}, 0U));
}

/** A plane that never arrived keeps its place, so the other planes keep their numbers and their meaning. */
void aPartThatWasNotReceivedKeepsItsPlace()
{
    using namespace GraphicsStandardRgbPlanarSourceFixture;
    const auto planes = bytes();
    const auto check = [&](const GraphicsFrame& frame) {
        const auto& source = frame.sourceComponents().front().payload;
        assert(source.isValid() && source.partBytes.size() == 3U && source.partBytes[1U].empty());
        assert(source.layout.parts[1U].format->code == planeCodes[1U]);
        const auto& image = frame.images().front().payload;
        for (std::size_t color = 0U; color < 3U; ++color)
        {
            const auto channel = frame.read(image.channels[color]);
            assert(channel && channel.isComplete() == (color != 1U));
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    if (color == 1U) assert(!channel.value(x, y));
                    else assert(channel.value(x, y) == static_cast<double>(colors[y][x][color]));
        }
    };
    const std::vector<GraphicsSamplePartSource> parts{
        {planes[0].data(), planes[0].size()}, {}, {planes[2].data(), planes[2].size()}};
    {
        HostSource host;
        GraphicsFrameBuilder builder(host);
        builder.addImage("image", builder.addSourceComponent("original", layout(), parts));
        const GraphicsFrame frame = published(builder);
        assert(host.requests == 1);
        check(frame);
        // A frame that begins with this one keeps the gap too.
        GraphicsFrameBuilder next(frame);
        next.metadata().frameId = "next";
        check(published(next));
    }
    {
        // The received planes are used where they are.
        GraphicsFrameBuilder builder;
        std::uint8_t* const memory = builder.reserve(64U);
        std::copy(planes[0].begin(), planes[0].end(), memory);
        std::copy(planes[2].begin(), planes[2].end(), memory + 32U);
        builder.addImage("image", builder.addSourceComponent("original", layout(),
            {{memory, planes[0].size()}, {}, {memory + 32U, planes[2].size()}}));
        const GraphicsFrame frame = published(builder);
        check(frame);
        assert(frame.sourceComponents().front().payload.partBytes[0U].data() == memory);
    }
    const auto received = readGraphicsSamples(layout(), parts, 2U);
    assert(received && received.value(0, 0) == static_cast<double>(colors[0][0][2]));
    const auto missing = readGraphicsSamples(layout(), parts, 1U);
    assert(missing && !missing.isComplete() && !missing.value(0, 0));
    assert(!readGraphicsSamples(layout(), {{}, {}, {}}, 0U));

    const auto refused = [&](const std::vector<GraphicsSamplePartSource>& wrong, const std::string_view reason) {
        GraphicsFrameBuilder builder;
        (void)builder.addSourceComponent("original", layout(), wrong);
        const auto result = builder.publish();
        assert(!result && result.error() == Error::InvalidInput && result.reason().find(reason) != std::string::npos);
    };
    refused({{}, {}, {}}, "no part of the source has readable bytes");
    refused({parts[0], {nullptr, 4U}, parts[2]}, "a source part has a size but no bytes");
}

/** The sensor cannot deliver more bits than the samples of the image have. */
void significantBitsFitTheSamples()
{
    const std::array<std::uint8_t, 24> bytes{};
    const auto accepts = [&](const Format format, const int bits) {
        GraphicsFrameBuilder builder;
        builder.addImage("image", {bytes.data(), 2, 2, format, 0, std::nullopt, static_cast<std::uint8_t>(bits)});
        const auto result = builder.publish();
        assert(result || result.reason().find("the sensor cannot deliver more bits than the samples have") != std::string::npos);
        return result.hasValue();
    };
    assert(accepts(Format::Mono8, 0) && accepts(Format::Mono8, 7) && accepts(Format::Mono8, 8) && !accepts(Format::Mono8, 9));
    assert(accepts(Format::Mono16, 12) && accepts(Format::Mono16, 16) && !accepts(Format::Mono16, 17));
    // Twelve bits in a word of sixteen.
    assert(accepts(Format::Mono12, 12) && !accepts(Format::Mono12, 13));
    assert(accepts(Format::RGB8, 8) && !accepts(Format::RGB8, 10));
    // Green has a bit more than the others.
    assert(accepts(Format::RGB565p, 6) && !accepts(Format::RGB565p, 7));
    assert(accepts(Format::Data32f, 32) && !accepts(Format::Data32f, 33));

    GraphicsFrameBuilder original;
    original.addImage("image", {bytes.data(), 2, 2, Format::Mono16, 0, std::nullopt, 12U});
    const GraphicsFrame frame = published(original);
    const auto bitsAfter = [&](auto sample) {
        GraphicsFrameBuilder builder(frame);
        (void)builder.edit<decltype(sample)>(frame.images().front().payload).data();
        return published(builder).images().front().payload.significantBits;
    };
    assert(bitsAfter(std::uint16_t{}) == 12U && bitsAfter(float{}) == 12U);
}
} // namespace

void runPlanarGridContractTests();

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--planar-grid")
    {
        runPlanarGridContractTests();
        return 0;
    }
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
    shortImagesKeepBytesOfOtherResources();
    oneCallCreatesAFrame();
    everyResourceSharesOneBlock();
    rangeScalarFieldsUseTheSameHostBlock();
    pointScalarFieldsUseTheSameHostBlock();
    existingPointsStayInAFixedBuffer();
    pointDeclarationErrorsHaveReasons();
    publishedSamplesAreNull();
    fieldsReferToAnyChannelOfTheFrame();
    sourcesAreConverted();
    shortSourcesStayShort();
    defaultsStateNothing();
    nothingMeasuredIsAResult();
    badDescriptionsAreRefused();
    imagesOfUnknownFormatsAreKept();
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
    receivedSamplesAreReadInPlace();
    aPartThatWasNotReceivedKeepsItsPlace();
    significantBitsFitTheSamples();
    runPlanarGridContractTests();
    return 0;
}
