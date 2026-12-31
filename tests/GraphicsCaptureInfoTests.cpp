// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsCaptureFixture.h"
#include "GraphicsImageFixture.h"
#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"

#include <cassert>
#include <cstdlib>
#include <limits>
#include <new>
#include <string>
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
using GraphicsCaptureFixture::fill;
using GraphicsCaptureFixture::same;

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr std::uint64_t kMaximum = (std::numeric_limits<std::uint64_t>::max)();

void captureTimeConverts()
{
    const auto nanoseconds = [](const std::uint64_t ticks, const std::uint64_t rate, const GraphicsClock clock) {
        return GraphicsCaptureTime{ticks, rate, clock}.nanoseconds();
    };
    assert(!nanoseconds(5U, 1'000U, GraphicsClock::NoClock));
    assert(!nanoseconds(5U, 0U, GraphicsClock::Device));
    assert(nanoseconds(0U, 1U, GraphicsClock::Utc) == 0U);
    assert(nanoseconds(3U, 10U, GraphicsClock::Device) == 300'000'000U);
    assert(nanoseconds(125'000'001U, 125'000'000U, GraphicsClock::Device) == 1'000'000'008U);
    // A nanosecond clock keeps every digit, and a faster one rounds.
    assert(nanoseconds(1'766'489'612'123'456'789U, 1'000'000'000U, GraphicsClock::Tai) == 1'766'489'612'123'456'789U);
    assert(nanoseconds(1'999'999'999'999U, 1'000'000'000'000U, GraphicsClock::Device) == 2'000'000'000U);
    assert(!nanoseconds(kMaximum, 1U, GraphicsClock::Device));
    assert(nanoseconds(kMaximum, kMaximum, GraphicsClock::Device) == 1'000'000'000U);
}

void attributesReplaceByName()
{
    GraphicsAttributeList list;
    assert(list.empty() && list.isValid() && list.find("Gain") == nullptr);
    list.setReal("Gain", 2.5, "dB");
    list.setInteger("EncoderValue", -4);
    list.setBoolean("ReverseX", true);
    list.setText("Recipe", "a");
    assert(list.size() == 4U && list.isValid());
    assert(list.find("Gain")->real == 2.5 && list.find("Gain")->unit == "dB");
    assert(list.find("EncoderValue")->integer == -4 && list.find("ReverseX")->integer == 1);

    // A new value of another type leaves nothing of the old one and keeps the position.
    list.setText("Gain", "auto");
    assert(list.size() == 4U && list[0].name == "Gain" && list[0].type == GraphicsAttributeType::Text);
    assert(list[0].text == "auto" && list[0].unit.empty() && list[0].real == 0.0);

    // Arguments may refer to the list, also when its storage grows.
    for (int index = 0; index < 40; ++index)
    {
        const std::string before = list[0].text;
        list.setText("copy-" + std::to_string(index), list[0].text);
        assert(list[list.size() - 1U].text == before);
    }

    GraphicsAttributeList copy = list;
    assert(same(copy, list));
    GraphicsAttributeList moved = std::move(copy);
    assert(same(moved, list) && copy.empty() && copy.begin() == copy.end());
    GraphicsAttributeList& self = moved;
    moved = self;
    assert(same(moved, list));
    moved.clear();
    assert(moved.empty() && moved.find("Gain") == nullptr);
    moved.setReal("Gain", 1.0);
    assert(moved.size() == 1U && moved[0].text.empty());

    GraphicsAttributeList unnamed;
    unnamed.setReal("", 1.0);
    assert(!unnamed.isValid());
    GraphicsAttributeList repeated;
    repeated.appendRecycled().name = "Gain";
    repeated.appendRecycled().name = "Gain";
    assert(!repeated.isValid());
    GraphicsAttributeList full;
    for (std::size_t index = 0; index < GraphicsAttributeList::kMaximumCount; ++index)
        full.setInteger("value-" + std::to_string(index), 1);
    assert(full.isValid());
    full.setInteger("one more", 1);
    assert(!full.isValid());
}

/** One image, Range, cloud and surface over shared storage, each with its own capture information. */
struct Scene final
{
    GraphicsSpan<std::uint8_t> block;

    Scene()
    {
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(64U, 16U).value();
        for (std::size_t index = 0; index < 64U; ++index) region[index] = 0U;
        block = builder.seal(std::move(region));
        assert(std::move(builder).publish().error() == GraphicsFrameError::InvalidInput);
    }

    template <typename T>
    [[nodiscard]] GraphicsSpan<T> span(const std::size_t count) const
    {
        return GraphicsFrameAssembler::slice<T>(block, 0U, count).value();
    }

    void addTo(GraphicsFrameAssembler& builder) const
    {
        auto& content = builder.content();
        ImageSamples{2, 2, GraphicsPixelFormat::Mono8}.addTo(builder, span<std::uint8_t>(4U), "image");
        RangeFrame range;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.width = range.height = 2;
        GraphicsResourceSamples(builder, "range", {}, 2, 2)
            .add(span<float>(4U), GraphicsChannelRole::CoordinateC, range.z.samples);
        content.addRange("range", range);
        PointCloudData cloud;
        cloud.pointCount = 1U;
        GraphicsResourceSamples(builder, "cloud", {}, cloud).addXyz(span<float>(3U), cloud);
        content.addPointCloud("cloud", cloud);
        SurfaceMeshData surface;
        surface.pointCount = 3U;
        GraphicsResourceSamples(builder, "mesh", {}, surface).addXyz(span<float>(9U), surface);
        addGraphicsTriangles(builder, "mesh", {}, span<std::uint32_t>(3U), surface);
        content.addSurface("mesh", surface);
        fill(content.images.back().descriptor.capture, 1U);
        fill(content.ranges.back().descriptor.capture, 2U);
        fill(content.pointClouds.back().descriptor.capture, 3U);
        fill(content.surfaces.back().descriptor.capture, 4U);
        content.metadata.attributes.setText("inspection-station-identifier", "station 7");
    }
};

void publishRefusesInvalidCapture()
{
    const Scene scene;
    const auto reason = [&scene](const auto& change) {
        GraphicsFrameAssembler builder;
        scene.addTo(builder);
        change(builder.content());
        const std::string text = builder.content().validationFailureReason();
        assert(static_cast<bool>(std::move(builder).publish()) == text.empty());
        return text;
    };
    const auto refusesImage = [&reason](const auto& change) {
        return reason([&change](GraphicsFrameContent& content) { change(content.images.back().descriptor.capture); })
            == "image resource=image has invalid capture information";
    };
    assert(reason([](GraphicsFrameContent&) {}).empty());
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.pose->rotation = {}; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.pose->rotation[2] = kNan; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.pose->translation[1] = kInfinity; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.camera.calibration->focalLength[1] = 0.0; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.camera.calibration->principalPoint[0] = kNan; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.camera.calibration->distortion[7] = kNan; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.camera.calibration->stereoBaseline = kInfinity; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.camera.calibration->stereoBaseline = -1.0; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) {
        c.camera.calibration->distortion = {0.1};
        c.camera.calibration->distortionModel = GraphicsDistortionModel::NoDistortion;
    }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.time = {1U, 0U, GraphicsClock::NoClock}; }));
    assert(refusesImage([](GraphicsCaptureInfo& c) {
        GraphicsAttribute& flag = c.attributes.appendRecycled();
        flag.name = "flag";
        flag.type = GraphicsAttributeType::Boolean;
        flag.integer = 7;
    }));
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.attributes.setReal("", 1.0); }));
    assert(reason([](GraphicsFrameContent& c) { c.metadata.attributes.setReal("", 1.0); })
           == "frame has invalid attributes");
    assert(reason([](GraphicsFrameContent& c) {
               c.ranges.back().payload.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
           }) == "range resource=range has a pose but no physical X/Y coordinates");

    // A tick rate without a time says nothing wrong, and coefficients without a model are kept as reported.
    assert(reason([](GraphicsFrameContent& c) {
        GraphicsCaptureInfo& capture = c.images.back().descriptor.capture;
        capture.time = {0U, 1000U, GraphicsClock::NoClock};
        capture.camera.calibration->distortion = {0.1};
        capture.camera.calibration->distortionModel = GraphicsDistortionModel::Unspecified;
        capture.camera.calibration->stereoBaseline = 0.0;
        capture.attributes.setBoolean("flag", true);
    }).empty());

    // A device that reports NaN for a condition does not lose its frame, nor does a newer enumerator.
    assert(reason([](GraphicsFrameContent& c) {
        GraphicsCaptureInfo& capture = c.images.back().descriptor.capture;
        capture.attributes.setReal(GraphicsAttributeName::Gain, kNan);
        capture.content = static_cast<GraphicsContentKind>(200);
        capture.time.clock = static_cast<GraphicsClock>(200);
    }).empty());
}

/** A steady stream reuses the storage of earlier frames. */
void steadyStreamAllocatesNothing()
{
    const Scene scene;
    auto pool = GraphicsFrameContentPool::create(2U);
    GraphicsFrameContext context = GraphicsFrameContext::local().withContentPool(pool);
    const auto produce = [&] {
        GraphicsFrameAssembler builder(context);
        scene.addTo(builder);
        const auto frame = std::move(builder).publish();
        assert(frame);
    };
    for (int index = 0; index < 4; ++index) produce();
    countAllocations = true;
    for (int index = 0; index < 32; ++index) produce();
    countAllocations = false;
    assert(allocations == 0U);

    // A frame without capture information after them shows nothing of the earlier ones.
    GraphicsFrameAssembler builder(context);
    ImageSamples{1, 1, GraphicsPixelFormat::Mono8}.addTo(builder, scene.span<std::uint8_t>(1U), "plain");
    const auto plain = std::move(builder).publish();
    assert(plain && same(plain.value().firstImage()->descriptor.capture, GraphicsCaptureInfo{}));
    assert(plain.value().metadata().attributes.empty());
}

} // namespace

int main()
{
    captureTimeConverts();
    attributesReplaceByName();
    publishRefusesInvalidCapture();
    steadyStreamAllocatesNothing();
    return 0;
}
