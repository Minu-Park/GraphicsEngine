// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "GraphicsCaptureFixture.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsFrameContentPool.h"
#include "frameplane/GraphicsFrameWire.h"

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
    assert(!nanoseconds(5U, 1'000U, GraphicsClock::None));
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
struct Scene final : GraphicsWireStorageResolver, GraphicsWireSpanImporter
{
    GraphicsSpan<std::uint8_t> block;

    Scene()
    {
        GraphicsFrameBuilder builder;
        auto region = builder.reserve<std::uint8_t>(64U, 16U).value();
        for (std::size_t index = 0; index < 64U; ++index) region[index] = 0U;
        block = builder.seal(std::move(region));
        assert(std::move(builder).publish().error() == GraphicsFrameError::InvalidInput);
    }

    template <typename T>
    [[nodiscard]] GraphicsSpan<T> span(const std::size_t count) const
    {
        return GraphicsFrameBuilder::slice<T>(block, 0U, count).value();
    }

    void addTo(GraphicsFrameContent& content) const
    {
        GraphicsImage image;
        image.pixels = span<std::uint8_t>(4U);
        image.width = image.height = image.stride = 2;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        content.addImage("image", image);
        RangeFrame range;
        range.width = range.height = 2;
        range.zValues = span<float>(4U);
        content.addRange("range", range);
        PointCloudData cloud;
        cloud.xyz = span<float>(3U);
        content.addPointCloud("cloud", cloud);
        SurfaceMeshData surface;
        surface.xyz = span<float>(9U);
        surface.triangles = span<std::uint32_t>(3U);
        content.addSurface("surface", surface);
        fill(content.images.back().descriptor.capture, 1U);
        fill(content.ranges.back().descriptor.capture, 2U);
        fill(content.pointClouds.back().descriptor.capture, 3U);
        fill(content.surfaces.back().descriptor.capture, 4U);
        content.metadata.attributes.setText("inspection-station-identifier", "station 7");
    }

    [[nodiscard]] GraphicsFrame frame() const
    {
        GraphicsFrameBuilder builder;
        addTo(builder.content());
        return std::move(builder).publish().value();
    }

    GraphicsResult<GraphicsWireStorageRef> resolve(const void* data, std::size_t, std::size_t) const noexcept override
    {
        return GraphicsWireStorageRef{0U, static_cast<std::uint64_t>(static_cast<const std::uint8_t*>(data) - block.data())};
    }
    GraphicsResult<GraphicsSpan<std::uint8_t>> import(
        std::uint32_t, const std::uint64_t offset, const std::uint64_t bytes, std::size_t) const noexcept override
    {
        return GraphicsFrameBuilder::slice<std::uint8_t>(
            block, static_cast<std::size_t>(offset), static_cast<std::size_t>(bytes));
    }

    [[nodiscard]] std::vector<std::uint8_t> encode(const GraphicsFrame& source) const
    {
        std::vector<std::uint8_t> bytes;
        GraphicsFrameWire::WireWriter writer(bytes);
        const auto written = encodeGraphicsFrameBody(source, *this, writer);
        assert(written && written.value() == bytes.size());
        return bytes;
    }
    [[nodiscard]] GraphicsResult<GraphicsFrame> decode(
        const std::vector<std::uint8_t>& bytes, GraphicsFrameContext& context = GraphicsFrameContext::local()) const
    {
        GraphicsFrameWire::WireReader reader(bytes.data(), bytes.size());
        return decodeGraphicsFrameBody(reader, *this, context);
    }
};

void assertSame(const GraphicsFrame& a, const GraphicsFrame& b)
{
    assert(same(a.firstImage()->descriptor.capture, b.firstImage()->descriptor.capture));
    assert(same(a.firstRange()->descriptor.capture, b.firstRange()->descriptor.capture));
    assert(same(a.firstPointCloud()->descriptor.capture, b.firstPointCloud()->descriptor.capture));
    assert(same(a.firstSurface()->descriptor.capture, b.firstSurface()->descriptor.capture));
    assert(same(a.metadata().attributes, b.metadata().attributes));
}

void publishRefusesInvalidCapture()
{
    const Scene scene;
    const auto reason = [&scene](const auto& change) {
        GraphicsFrameBuilder builder;
        scene.addTo(builder.content());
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
    assert(refusesImage([](GraphicsCaptureInfo& c) { c.attributes.setReal("", 1.0); }));
    assert(reason([](GraphicsFrameContent& c) { c.metadata.attributes.setReal("", 1.0); })
           == "frame has invalid attributes");
    assert(reason([](GraphicsFrameContent& c) {
               c.ranges.back().payload.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
           }) == "range resource=range has a pose but no physical X/Y coordinates");

    // A device that reports NaN for a condition does not lose its frame, nor does a newer enumerator.
    assert(reason([](GraphicsFrameContent& c) {
        GraphicsCaptureInfo& capture = c.images.back().descriptor.capture;
        capture.attributes.setReal(GraphicsAttributeName::Gain, kNan);
        capture.content = static_cast<GraphicsContentKind>(200);
        capture.time.clock = static_cast<GraphicsClock>(200);
    }).empty());
}

void wireKeepsEveryField()
{
    const Scene scene;
    const GraphicsFrame source = scene.frame();
    const std::vector<std::uint8_t> bytes = scene.encode(source);
    const auto decoded = scene.decode(bytes);
    assert(decoded);
    assertSame(source, decoded.value());

    // An enumerator of a later version survives.
    GraphicsFrameBuilder builder;
    scene.addTo(builder.content());
    builder.content().images.back().descriptor.capture.content = static_cast<GraphicsContentKind>(200);
    const auto later = scene.decode(scene.encode(std::move(builder).publish().value()));
    assert(later && static_cast<int>(later.value().firstImage()->descriptor.capture.content) == 200);

    // Every shorter message is refused.
    for (std::size_t size = 0; size < bytes.size(); ++size)
        assert(!scene.decode(std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size))));
}

void wireRefusesDamagedCapture()
{
    const Scene scene;
    GraphicsFrameBuilder builder;
    GraphicsImage image;
    image.pixels = scene.span<std::uint8_t>(1U);
    image.width = image.height = image.stride = 1;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addImage("i", image);
    const std::vector<std::uint8_t> bytes = scene.encode(std::move(builder).publish().value());
    assert(scene.decode(bytes));

    // Frame header 36, record header 20, five names 21, then the capture information.
    constexpr std::size_t captureAt = 36U + 20U + 21U;
    constexpr std::size_t poseAt = captureAt + 8U + 8U + 1U + 1U + 4U + 4U;
    constexpr std::size_t calibrationAt = poseAt + 1U + 4U * 4U;
    constexpr std::size_t countAt = calibrationAt + 1U;
    const auto refused = [&](const std::size_t at, const std::vector<std::uint8_t>& values, const GraphicsFrameError error) {
        std::vector<std::uint8_t> damaged = bytes;
        std::copy(values.begin(), values.end(), damaged.begin() + static_cast<std::ptrdiff_t>(at));
        return scene.decode(damaged).error() == error;
    };
    assert(refused(poseAt, {2U}, GraphicsFrameError::InvalidInput));
    assert(refused(calibrationAt, {2U}, GraphicsFrameError::InvalidInput));
    assert(refused(countAt, {0xFFU, 0xFFU, 0xFFU, 0xFFU}, GraphicsFrameError::Capacity));
    assert(refused(countAt, {5U}, GraphicsFrameError::InvalidInput));
    // The count of the frame attributes, after three empty names.
    assert(refused(32U, {0xFFU, 0xFFU, 0xFFU, 0xFFU}, GraphicsFrameError::Capacity));
}

/** A steady stream reuses the storage of earlier frames, for a producer and for a receiving process. */
void steadyStreamAllocatesNothing()
{
    const Scene scene;
    const std::vector<std::uint8_t> bytes = scene.encode(scene.frame());
    auto pool = GraphicsFrameContentPool::create(2U);
    GraphicsFrameContext context = GraphicsFrameContext::local().withContentPool(pool);
    const auto produce = [&] {
        GraphicsFrameBuilder builder(context);
        scene.addTo(builder.content());
        const auto frame = std::move(builder).publish();
        assert(frame);
    };
    const auto receive = [&] { assert(scene.decode(bytes, context)); };
    for (int index = 0; index < 4; ++index) { produce(); receive(); }
    countAllocations = true;
    for (int index = 0; index < 32; ++index) { produce(); receive(); }
    countAllocations = false;
    assert(allocations == 0U);

    // A frame without capture information after them shows nothing of the earlier ones.
    GraphicsFrameBuilder builder(context);
    GraphicsImage image;
    image.pixels = scene.span<std::uint8_t>(1U);
    image.width = image.height = image.stride = 1;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    builder.addImage("plain", image);
    const auto plain = std::move(builder).publish();
    assert(plain && same(plain.value().firstImage()->descriptor.capture, GraphicsCaptureInfo{}));
    assert(plain.value().metadata().attributes.empty());
}

/** Code of this version passes later data on and drops it with the frame. */
void extensionIsPassedOn()
{
    const Scene scene;
    const auto owner = std::make_shared<int>(1);
    const std::shared_ptr<const GraphicsFrameExtension> extension(
        owner, reinterpret_cast<const GraphicsFrameExtension*>(owner.get()));
    GraphicsFrameContent content;
    scene.addTo(content);
    content.extension = extension;
    assert(content.isValid());
    GraphicsFrameContent copy = content;
    assert(copy.extension == extension);
    copy.reset();
    assert(!copy.extension && content.extension == extension);
}
} // namespace

int main()
{
    captureTimeConverts();
    attributesReplaceByName();
    publishRefusesInvalidCapture();
    wireKeepsEveryField();
    wireRefusesDamagedCapture();
    steadyStreamAllocatesNothing();
    extensionIsPassedOn();
    return 0;
}
