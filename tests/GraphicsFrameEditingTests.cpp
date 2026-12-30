// A builder that begins with an existing frame: what it shares, what it copies, and what it refuses.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using Error = GraphicsFrameError;
using Role = GraphicsChannelRole;
using graphics_frame_detail::GraphicsAllocation;
using graphics_frame_detail::GraphicsAllocationOrigin;
using graphics_frame_detail::GraphicsAllocationSlice;
using graphics_frame_detail::GraphicsFrameAllocator;
using graphics_frame_detail::GraphicsFrameContext;

GraphicsFrame published(GraphicsFrameBuilder& builder)
{
    auto frame = builder.publish();
    assert(frame);
    return std::move(frame).value();
}

const GraphicsSampleComponentResource& component(const GraphicsFrame& frame, const GraphicsChannelRef& channel)
{
    for (const auto& source : frame.sourceComponents())
        if (source.descriptor.id == channel.componentId) return source;
    assert(false);
    return *frame.firstSourceComponent();
}

const std::uint8_t* bytes(const GraphicsFrame& frame, const GraphicsChannelRef& channel)
{
    const auto& source = component(frame, channel).payload;
    const auto layout = graphicsChannelLayout(source.layout);
    return source.partBytes[layout.channels[channel.channel].position->part].data();
}

std::vector<double> values(const GraphicsFrame& frame, const GraphicsChannelRef& channel)
{
    const auto reader = frame.read(channel);
    assert(reader);
    std::vector<double> result;
    for (int row = 0; row < reader.height(); ++row)
        for (int column = 0; column < reader.width(); ++column)
            result.push_back(reader.value(column, row).value_or(std::numeric_limits<double>::quiet_NaN()));
    return result;
}

/** Counts its requests, and throws the errors of a builder. */
class ThrowingSource final : public GraphicsFrameContextSource
{
public:
    std::vector<std::size_t> requests;
    std::vector<std::size_t> laterRequests;

private:
    GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t bytes) noexcept override
    {
        requests.push_back(bytes);
        return GraphicsFrameContext::local();
    }
    GraphicsResult<GraphicsFrameContext> beginMoreMemory(const std::size_t bytes) noexcept override
    {
        laterRequests.push_back(bytes);
        return GraphicsFrameContext::local();
    }
    void onFrameError(Error, const std::string& reason) override
    {
        throw std::runtime_error(reason);
    }
};

/** Announces a fixed buffer that it then cannot give. */
class RefusingFixedSource final : public GraphicsFrameContextSource
{
public:
    std::size_t errors = 0U;
    bool throws = true;

private:
    std::size_t fixedBufferBytes() const noexcept override { return 64U; }
    GraphicsResult<GraphicsFrameContext> beginFrame(std::size_t) noexcept override { return Error::Capacity; }
    void onFrameError(const Error error, const std::string& reason) override
    {
        assert(error == Error::Capacity);
        ++errors;
        if (throws) throw std::runtime_error(reason);
    }
};

template <typename Call>
std::string thrown(Call&& call)
{
    try
    {
        call();
    }
    catch (const std::runtime_error& error)
    {
        return error.what();
    }
    return {};
}

GraphicsFrame heights()
{
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 3, 2, "Heights", "sensor");
    range->lengthUnit = GraphicsLengthUnit::Millimeter;
    range->z.scale = 0.5;
    range->z.offset = 10.0;
    range->z.invalidValue = -32768;
    const std::array<std::int16_t, 6> z{1, -2, 3, -32768, 5, 32767};
    const std::array<std::uint8_t, 6> intensity{10, 20, 30, 40, 50, 60};
    range.addZ(z.data());
    range.addIntensity(intensity.data());
    builder.metadata().frameId = "7";
    return published(builder);
}

void wideIntegersStayExact()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    const std::array<std::uint64_t, 3> counts{kLargest, kLargest - 1U, 9007199254740993U};
    const std::array<std::int64_t, 3> offsets{kLeast, kLeast + 1, -9007199254740993};
    GraphicsFrameBuilder builder;
    const auto range = builder.addRange("range", 3, 1);
    range->z.invalidValue = kLeast;
    range.addZ(offsets.data());
    range.addIntensity(counts.data());
    const GraphicsFrame original = published(builder);
    const auto check = [&](const GraphicsFrame& frame, const std::uint64_t last) {
        const RangeFrame& payload = frame.firstRange()->payload;
        const auto z = frame.read(payload.z.samples).view<std::int64_t>();
        const auto intensity = frame.read(payload.intensity.samples).view<std::uint64_t>();
        assert(z && intensity);
        assert((*z)(0, 0) == kLeast && (*z)(1, 0) == kLeast + 1 && (*z)(2, 0) == offsets[2]);
        assert((*intensity)(0, 0) == kLargest && (*intensity)(1, 0) == kLargest - 1U && (*intensity)(2, 0) == last);
        assert(!frame.read(payload.z).physical(0, 0) && frame.read(payload.z).physical(1, 0));
    };
    check(original, counts[2]);
    GraphicsFrameBuilder again(original);
    again.edit<std::uint64_t>(original.firstRange()->payload.intensity).data()[2] = 9007199254740995U;
    check(published(again), 9007199254740995U);
}

void onlyTheEditedChannelIsCopied()
{
    const GraphicsFrame original = heights();
    const RangeFrame& before = original.firstRange()->payload;

    GraphicsFrameBuilder builder(original);
    const auto z = builder.edit<std::int16_t>(before.z);
    assert(z.data()[1] == -2 && z.row(1)[1] == 5);
    z.row(1)[1] = 77;
    const GraphicsFrame edited = published(builder);

    const RangeFrame& after = edited.firstRange()->payload;
    assert((values(edited, after.z.samples) == std::vector<double>{1, -2, 3, -32768, 77, 32767}));
    assert((values(original, before.z.samples) == std::vector<double>{1, -2, 3, -32768, 5, 32767}));
    // The calibration belongs to the field and stays.
    assert(edited.read(after.z).physical(1, 1) == 77 * 0.5 + 10.0 && !edited.read(after.z).physical(0, 1));
    assert(after.intensity.samples.componentId == before.intensity.samples.componentId);
    assert(bytes(edited, after.intensity.samples) == bytes(original, before.intensity.samples));
    assert(bytes(edited, after.z.samples) != bytes(original, before.z.samples));
    // The original samples are still there, and the Range names them.
    assert(bytes(edited, before.z.samples) == bytes(original, before.z.samples));
    const auto& descriptor = edited.firstRange()->descriptor;
    assert(descriptor.derivedFromSources.size() == 1U);
    assert(descriptor.derivedFromSources.front().sourceComponentId == before.z.samples.componentId);
    assert(descriptor.id == "range" && descriptor.displayName == "Heights" && edited.metadata().frameId == "7");
    assert(component(edited, after.z.samples).descriptor.groupId == "sensor");
}

void aFrameWithoutChangesSharesEverything()
{
    const GraphicsFrame original = heights();
    GraphicsFrameBuilder builder(original);
    const GraphicsFrame same = published(builder);
    assert(same.sourceComponents().size() == original.sourceComponents().size());
    assert(bytes(same, same.firstRange()->payload.z.samples) == bytes(original, original.firstRange()->payload.z.samples));

    GraphicsFrameBuilder empty{GraphicsFrame{}};
    const auto refused = empty.publish();
    assert(refused.error() == Error::InvalidInput && refused.reason() == "The frame to begin with is empty.");
}

void packedImagesBecomeNumbers()
{
    // Three Mono12p samples: 0x123, 0x456 and 0x789, and four bits that fill the row.
    const std::array<std::uint8_t, 5> packed{0x23, 0x61, 0x45, 0x89, 0x07};
    const auto original = GraphicsFrame::fromImage({packed.data(), 3, 1, GraphicsPixelFormat::Mono12p});
    assert(original);
    const GraphicsImage& before = original.value().firstImage()->payload;

    GraphicsFrameBuilder builder(original.value());
    const auto pixels = builder.edit<std::uint16_t>(before);
    assert(pixels.data()[0] == 0x123 && pixels.data()[1] == 0x456 && pixels.data()[2] == 0x789);
    pixels.data()[1] = 0xFFF;
    const GraphicsFrame edited = published(builder);
    const GraphicsImage& after = edited.firstImage()->payload;
    assert((values(edited, after.channels[0]) == std::vector<double>{0x123, 0xFFF, 0x789}));
    // Still 12 bits, on which the brightness depends.
    const auto reader = edited.read(after.channels[0]);
    assert(reader.channel().bits == 12U && reader.channel().role == Role::Mono);
}

void colorsStayTogether()
{
    const std::array<std::uint8_t, 12> pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const auto original = GraphicsFrame::fromImage({pixels.data(), 2, 2, GraphicsPixelFormat::BGR8});
    assert(original);
    const GraphicsImage& before = original.value().firstImage()->payload;
    GraphicsFrameBuilder builder(original.value());
    const auto copy = builder.edit<std::uint8_t>(before);
    // The samples have the order of `channels`, whatever their order in memory was.
    for (std::size_t i = 0U; i < 3U; ++i)
        assert(copy.row(1)[3U + i] == original.value().read(before.channels[i]).value(1, 1));
    const std::uint8_t first = copy.row(1)[3];
    copy.row(1)[3] = 200;
    const GraphicsFrame edited = published(builder);
    const GraphicsImage& after = edited.firstImage()->payload;
    for (std::size_t i = 0U; i < 3U; ++i)
    {
        assert(edited.read(after.channels[i]).channel().role == original.value().read(before.channels[i]).channel().role);
        assert(values(edited, after.channels[i])[0] == values(original.value(), before.channels[i])[0]);
    }
    assert(values(edited, after.channels[0])[3] == 200.0 && values(original.value(), before.channels[0])[3] == first);
}

void theColorFilterStays()
{
    const std::array<std::uint8_t, 4> pixels{1, 2, 3, 4};
    const auto original = GraphicsFrame::fromImage({pixels.data(), 2, 2, GraphicsPixelFormat::BayerGB8});
    assert(original);
    GraphicsFrameBuilder builder(original.value());
    (void)builder.edit<std::uint8_t>(original.value().firstImage()->payload);
    const GraphicsFrame edited = published(builder);
    const auto layout =
        graphicsChannelLayout(component(edited, edited.firstImage()->payload.channels[0]).payload.layout);
    assert(layout.mosaic && layout.mosaic->at(0, 0) == Role::Green && layout.mosaic->at(1, 0) == Role::Blue);
    assert(layout.mosaic->at(0, 1) == Role::Red && layout.mosaic->at(1, 1) == Role::Green);
}

template <typename Stored, typename Copy>
std::string editing(const Stored value)
{
    GraphicsFrameBuilder first;
    first.addRange("range", 1, 1).addZ(&value);
    const GraphicsFrame original = published(first);
    GraphicsFrameBuilder builder(original);
    const auto copy = builder.edit<Copy>(original.firstRange()->payload.z);
    const auto frame = builder.publish();
    if (!frame) return frame.reason();
    assert(static_cast<double>(value) == values(frame.value(), frame.value().firstRange()->payload.z.samples).front());
    (void)copy;
    return {};
}

void noValueIsRounded()
{
    constexpr const char* kTooSmall = "source-component resource=range.samples: this type cannot hold every stored value";
    assert((editing<std::int16_t, float>(-300)).empty());
    assert((editing<std::uint16_t, std::uint32_t>(65535)).empty());
    assert((editing<std::uint8_t, std::int16_t>(255)).empty());
    assert((editing<std::int32_t, double>(16777217)).empty());
    assert((editing<float, double>(0.1F)).empty());
    assert((editing<std::int32_t, float>(16777217)) == kTooSmall);
    assert((editing<std::int16_t, std::uint16_t>(-1)) == kTooSmall);
    assert((editing<double, float>(0.1)) == kTooSmall);
    assert((editing<float, std::int32_t>(1.0F)) == kTooSmall);
}

void missingSamplesNeedAFloatingPointNumber()
{
    const std::array<std::uint8_t, 3> pixels{1, 2, 3};
    GraphicsImageSource source{pixels.data(), 2, 2, GraphicsPixelFormat::Mono8};
    source.bytes = pixels.size();
    const auto original = GraphicsFrame::fromImage(source);
    assert(original);
    const GraphicsImage& image = original.value().firstImage()->payload;

    GraphicsFrameBuilder integers(original.value());
    assert(integers.edit<std::uint8_t>(image).data() == nullptr);
    assert(integers.publish().reason()
           == "source-component resource=image.samples: samples are missing, which only float and double can express");

    GraphicsFrameBuilder numbers(original.value());
    const auto copy = numbers.edit<float>(image);
    assert(copy.row(0)[1] == 2.0F && copy.row(1)[0] == 3.0F && std::isnan(copy.row(1)[1]));
    assert(numbers.publish());
}

void everyUserOfAChannelFollows()
{
    const std::array<float, 4> stored{1, 2, 3, 4};
    GraphicsFrameBuilder first;
    const auto range = first.addRange("range", 2, 2);
    range.addZ(stored.data());
    const auto picture = first.addImage("picture", {stored.data(), 2, 2, GraphicsPixelFormat::Mono32f});
    picture->channels[0] = range->z.samples;
    const GraphicsFrame original = published(first);

    GraphicsFrameBuilder builder(original);
    builder.edit<float>(original.firstRange()->payload.z).data()[0] = 9.0F;
    const GraphicsFrame edited = published(builder);
    assert(values(edited, edited.firstRange()->payload.z.samples).front() == 9.0);
    assert(values(edited, edited.firstImage()->payload.channels[0]).front() == 9.0);
    assert(edited.firstImage()->descriptor.derivedFromSources.size() == 1U);
}

void whatCannotBeEditedIsNamed()
{
    const GraphicsFrame original = heights();
    const GraphicsField z = original.firstRange()->payload.z;

    GraphicsFrameBuilder twice(original);
    (void)twice.edit<float>(z);
    (void)twice.edit<float>(z);
    assert(twice.publish().reason() == "source-component resource=range.samples: no resource uses the samples to edit");

    GraphicsFrameBuilder unknown(original);
    (void)unknown.edit<float>(GraphicsChannelRef{"elsewhere", 0U});
    assert(unknown.publish().reason() == "source-component resource=elsewhere: the frame has no such samples");

    GraphicsFrameBuilder none(original);
    (void)none.edit<float>(original.firstRange()->payload.confidence);
    assert(none.publish().reason() == "There are no samples to edit.");

    GraphicsFrameBuilder missing(original);
    missing.image("camera")->width = 4;
    assert(missing.publish().reason() == "image resource=camera: the frame has no such resource");
}

void anExistingResourceGetsMoreSamples()
{
    const GraphicsFrame original = heights();
    GraphicsFrameBuilder builder(original);
    const auto range = builder.range("range");
    assert(builder.range()->width == 3);
    const auto confidence = range.addConfidence<float>();
    for (int i = 0; i < 6; ++i) confidence.data()[i] = static_cast<float>(i);
    const GraphicsFrame edited = published(builder);
    const RangeFrame& after = edited.firstRange()->payload;
    assert(after.confidence.samples.componentId == "range.samples-2");
    assert(values(edited, after.confidence.samples)[5] == 5.0);
    assert(bytes(edited, after.z.samples) == bytes(original, original.firstRange()->payload.z.samples));
}

void aSourceCanThrowErrorsAndGiveMoreMemory()
{
    const GraphicsFrame original = heights();
    ThrowingSource source;
    GraphicsFrameBuilder builder(original, source);
    const auto z = builder.edit<std::int16_t>(original.firstRange()->payload.z);
    const auto mask = builder.addImage("mask", 3, 2, GraphicsPixelFormat::Mono8);
    z.data()[0] = 4;
    mask.data()[0] = 1;
    // One block for everything that was known when the producer began to write.
    assert(source.requests == std::vector<std::size_t>{18U} && source.laterRequests.empty());
    builder.addImage("late", 2, 2, GraphicsPixelFormat::Mono8).data()[0] = 1;
    assert(source.requests.size() == 1U && source.laterRequests == std::vector<std::size_t>{4U});
    const GraphicsFrame edited = published(builder);
    assert(edited.images().size() == 2U && values(edited, edited.firstRange()->payload.z.samples).front() == 4.0);

    GraphicsFrameBuilder wrong(source);
    assert(thrown([&] { (void)wrong.addImage("mask", 0, 2, GraphicsPixelFormat::Mono8); })
           == "image resource=mask: width and height must be positive");
    // The error stays, but it is reported once.
    assert(thrown([&] { assert(wrong.publish().error() == Error::InvalidInput); }).empty());
}

void anErrorOfAFixedBufferReachesTheProducer()
{
    RefusingFixedSource source;
    assert(!thrown([&] { GraphicsFrameBuilder builder(source); }).empty() && source.errors == 1U);

    source.throws = false;
    GraphicsFrameBuilder builder(source);
    assert(source.errors == 2U && builder.publish().error() == Error::Capacity && source.errors == 2U);
}

/** What is known about the measurement of three pixels in a row, and which resource says so. */
std::string coverageOf(const GraphicsFrame& frame, const std::string& image = "image")
{
    const auto coverage = frame.imageRasterCoverage(image);
    if (!coverage) return "none";
    std::string text(coverage->resourceId);
    if (std::holds_alternative<GraphicsCompleteRasterCoverage>(coverage->report->coverage)) return text + " complete";
    text += ' ';
    for (int x = 0; x < 3; ++x)
        switch (graphicsRasterCoverageAt(coverage->report->coverage, x, 0))
        {
        case GraphicsRasterSampleCoverage::Measured: text += 'm'; break;
        case GraphicsRasterSampleCoverage::Unavailable: text += '-'; break;
        default: text += '?'; break;
        }
    return text;
}

/** One RGB pixel row of a producer that reports for the original samples which pixels it measured. */
GraphicsFrame colorsWithCoverage(std::optional<GraphicsRasterCoverageReport> report)
{
    const std::array<std::uint8_t, 9> pixels{1, 2, 3, 4, 5, 6, 7, 8, 9};
    GraphicsSampleComponentLayout layout;
    layout.standardLayoutFormat = GraphicsFormatIdentity{
        GraphicsFormatAuthority::Pfnc, static_cast<std::uint32_t>(GraphicsPixelFormat::RGB8), std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{3U, 1U};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 72U};
    GraphicsFrameBuilder builder;
    const auto original = builder.addSourceComponent("original", layout, {{pixels.data(), pixels.size()}});
    original.descriptor().rasterCoverage = std::move(report);
    builder.addImage("image", original);
    return published(builder);
}

void coverageStaysWithTheEditedImage()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    using Report = GraphicsRasterCoverageReport;
    const Regions partly{{0, 0, 1, 1, State::Measured}, {1, 0, 1, 1, State::Unavailable}};
    const struct
    {
        std::optional<Report> report;
        std::string known;
    } cases[] = {{Report{std::nullopt, partly}, " m-?"}, {Report{0U, partly}, " m-?"}, {Report{std::nullopt, Regions{}}, " ???"},
                 {Report{std::nullopt, GraphicsCompleteRasterCoverage{}}, " complete"}, {std::nullopt, {}}};
    for (const auto& [report, known] : cases)
    {
        const GraphicsFrame original = colorsWithCoverage(report);
        const GraphicsImage& image = original.firstImage()->payload;
        const std::string before = report ? "original" + known : "none";
        const std::string after = report ? "image" + known : "none";
        assert(coverageOf(original) == before);

        GraphicsFrameBuilder all(original);
        all.edit<std::uint8_t>(image).data()[0] = 90;
        const GraphicsFrame edited = published(all);
        assert(coverageOf(edited) == after && values(edited, edited.firstImage()->payload.channels[0])[0] == 90.0);
        assert(coverageOf(original) == before && values(original, image.channels[0])[0] == 1.0);
        // The original is still in the frame, with its own report.
        assert(edited.sourceComponents().front().descriptor.rasterCoverage.has_value() == report.has_value());

        // One color alone, after which the image refers to two components.
        GraphicsFrameBuilder one(original);
        one.edit<std::uint8_t>(image.channels[1]).data()[0] = 90;
        assert(coverageOf(published(one)) == after);

        GraphicsFrameBuilder again(edited);
        again.edit<float>(edited.firstImage()->payload).data()[1] = 0.5F;
        assert(coverageOf(published(again)) == after);
    }

    // An image with a report of its own keeps it, and one without an edited channel gets none.
    const GraphicsFrame original = colorsWithCoverage(Report{std::nullopt, partly});
    GraphicsFrameBuilder more(original);
    const auto own = more.addImage("own", 3, 1, GraphicsPixelFormat::Mono8);
    for (int i = 0; i < 3; ++i) own.data()[i] = 7;
    own->channels[0] = original.firstImage()->payload.channels[0];
    own.descriptor().rasterCoverage = Report{std::nullopt, Regions{{2, 0, 1, 1, State::Measured}}};
    const GraphicsFrame both = published(more);
    GraphicsFrameBuilder green(both);
    green.edit<std::uint8_t>(both.firstImage()->payload.channels[1]).data()[0] = 1;
    const GraphicsFrame greenEdited = published(green);
    assert(coverageOf(greenEdited) == "image m-?" && coverageOf(greenEdited, "own") == "own ??m");
    GraphicsFrameBuilder red(both);
    red.edit<std::uint8_t>(both.firstImage()->payload.channels[0]).data()[0] = 1;
    assert(coverageOf(published(red), "own") == "own ??m");
}
/** An internal edited sample name must not occupy any existing producer resource ID. */
void generatedEditIdsUseTheWholeResourceNamespace()
{
    const std::array<std::uint8_t, 2> pixels{10, 20};
    GraphicsSampleComponentLayout layout;
    layout.standardLayoutFormat = GraphicsFormatIdentity{
        GraphicsFormatAuthority::Pfnc, static_cast<std::uint32_t>(GraphicsPixelFormat::Mono8), std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{2U, 1U};
    auto& part = layout.parts.emplace_back();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 16U};
    const std::array<float, 2> heights{1, 2};
    const std::array<float, 9> xyz{0, 0, 1, 1, 0, 2, 0, 1, 3};
    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    GraphicsFrameBuilder builder;
    const auto source = builder.addSourceComponent("camera", layout, {{pixels.data(), pixels.size()}});
    builder.addImage("camera.edited", source);
    builder.addRange("camera.edited-2", 2, 1).addZ(heights.data());
    builder.addPointCloud("camera.edited-3", 3).addXyz(xyz.data());
    const auto surface = builder.addSurface("camera.edited-4", 3, 1);
    surface.addXyz(xyz.data());
    surface.addTriangles(triangle.data());
    builder.addSourceComponent("camera.edited-5", layout, {{pixels.data(), pixels.size()}});
    auto originalResult = builder.publish();
    if (!originalResult) std::fprintf(stderr, "Original published frame: %s\n", originalResult.reason().c_str());
    assert(originalResult);
    const auto original = std::move(originalResult).value();
    const auto oldChannel = original.firstImage()->payload.channels[0];
    assert(oldChannel.componentId == "camera" && values(original, oldChannel) == std::vector<double>({10, 20}));
    GraphicsFrameBuilder editing(original);
    editing.edit<std::uint8_t>(oldChannel).data()[1] = 42;
    auto editedResult = editing.publish();
    if (!editedResult) std::fprintf(stderr, "Edited frame: %s\n", editedResult.reason().c_str());
    assert(editedResult);
    const auto edited = std::move(editedResult).value();
    const auto& image = *edited.firstImage();
    assert(image.descriptor.id == "camera.edited");
    assert(image.payload.channels[0].componentId == "camera.edited-6");
    assert(values(edited, image.payload.channels[0]) == std::vector<double>({10, 42}));
    assert(values(edited, oldChannel) == std::vector<double>({10, 20}));
    assert(values(original, oldChannel) == std::vector<double>({10, 20}));
    assert(bytes(edited, oldChannel) == bytes(original, oldChannel));
    assert(image.descriptor.derivedFromSources.size() == 1U
        && image.descriptor.derivedFromSources.front().sourceComponentId == "camera");
    assert(edited.firstRange()->descriptor.id == "camera.edited-2"
        && edited.firstRange()->payload.z.samples == original.firstRange()->payload.z.samples
        && values(edited, edited.firstRange()->payload.z.samples) == std::vector<double>({1, 2}));
    assert(edited.firstPointCloud()->descriptor.id == "camera.edited-3"
        && edited.firstPointCloud()->payload.z.samples == original.firstPointCloud()->payload.z.samples
        && values(edited, edited.firstPointCloud()->payload.z.samples) == std::vector<double>({1, 2, 3}));
    assert(edited.firstSurface()->descriptor.id == "camera.edited-4"
        && edited.firstSurface()->payload.triangles == original.firstSurface()->payload.triangles
        && values(edited, edited.firstSurface()->payload.triangles) == std::vector<double>({0, 1, 2}));
    const GraphicsChannelRef reserved{"camera.edited-5", 0};
    assert(values(edited, reserved) == std::vector<double>({10, 20}));
    assert(bytes(edited, reserved) == bytes(original, reserved));
}

/** The same namespace governs generated samples and triangles during a normal multi-resource build. */
void generatedCreateIdsUseTheWholeResourceNamespace()
{
    const std::array<std::uint8_t, 2> pixels{10, 20};
    const std::array<float, 2> heights{5, 6};
    const std::array<float, 9> xyz{0, 0, 1, 1, 0, 2, 0, 1, 3};
    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    GraphicsFrameBuilder builder;
    builder.addRange("view.samples", 2, 1).addZ(heights.data());
    builder.addImage("view", {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
    builder.addPointCloud("height.samples", 3).addXyz(xyz.data());
    builder.addRange("height", 2, 1).addZ(heights.data());
    builder.addImage("mesh.triangles", {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
    const auto mesh = builder.addSurface("mesh", 3, 1);
    mesh.addXyz(xyz.data());
    mesh.addTriangles(triangle.data());
    builder.addImage("ordinary", {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
    auto result = builder.publish();
    if (!result) std::fprintf(stderr, "Created frame: %s\n", result.reason().c_str());
    assert(result);
    const auto frame = std::move(result).value();
    assert(frame.images().size() == 3U && frame.ranges().size() == 2U);
    assert(frame.images()[0].descriptor.id == "view"
        && frame.images()[0].payload.channels[0].componentId == "view.samples-2"
        && values(frame, frame.images()[0].payload.channels[0]) == std::vector<double>({10, 20}));
    assert(frame.ranges()[0].descriptor.id == "view.samples"
        && values(frame, frame.ranges()[0].payload.z.samples) == std::vector<double>({5, 6}));
    assert(frame.ranges()[1].descriptor.id == "height"
        && frame.ranges()[1].payload.z.samples.componentId == "height.samples-2"
        && values(frame, frame.ranges()[1].payload.z.samples) == std::vector<double>({5, 6}));
    assert(frame.pointClouds()[0].descriptor.id == "height.samples"
        && values(frame, frame.pointClouds()[0].payload.z.samples) == std::vector<double>({1, 2, 3}));
    assert(frame.images()[1].descriptor.id == "mesh.triangles"
        && values(frame, frame.images()[1].payload.channels[0]) == std::vector<double>({10, 20}));
    assert(frame.firstSurface()->descriptor.id == "mesh"
        && frame.firstSurface()->payload.triangles.componentId == "mesh.triangles-2"
        && values(frame, frame.firstSurface()->payload.triangles) == std::vector<double>({0, 1, 2}));
    assert(frame.images()[2].descriptor.id == "ordinary"
        && frame.images()[2].payload.channels[0].componentId == "ordinary.samples");
}

/** Actual duplicate producer IDs are still refused; only the internally generated name is adjusted. */
void duplicateProducerIdsRemainRefused()
{
    const std::array<std::uint8_t, 2> pixels{10, 20};
    const std::array<float, 2> heights{5, 6};
    GraphicsFrameBuilder builder;
    builder.addImage("same", {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
    builder.addRange("same", 2, 1).addZ(heights.data());
    const auto frame = builder.publish();
    assert(!frame && frame.error() == Error::InvalidInput);
}

/** IDs exposed by a builder's channel references are already assigned, not provisional. */
void laterDeclarationsCannotReuseAssignedSampleIds()
{
    const std::array<std::uint8_t, 2> pixels{10, 20};
    const std::array<float, 2> heights{5, 6};
    const std::array<float, 9> xyz{0, 0, 1, 1, 0, 2, 0, 1, 3};
    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    {
        GraphicsFrameBuilder builder;
        const auto view = builder.addImage("view", {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
        const GraphicsChannelRef saved = view->channels[0];
        assert(saved.componentId == "view.samples");
        builder.addRange(saved.componentId, 2, 1).addZ(heights.data());
        assert(view->channels[0] == saved);
        const auto frame = builder.publish();
        assert(!frame && frame.error() == Error::InvalidInput);
        assert(frame.reason().find("duplicate resource id=view.samples") != std::string::npos);
    }
    {
        GraphicsFrameBuilder builder;
        const auto mesh = builder.addSurface("mesh", 3, 1);
        mesh.addXyz(xyz.data());
        mesh.addTriangles(triangle.data());
        const GraphicsChannelRef saved = mesh->triangles;
        assert(saved.componentId == "mesh.triangles");
        builder.addImage(saved.componentId, {pixels.data(), 2, 1, GraphicsPixelFormat::Mono8});
        assert(mesh->triangles == saved);
        const auto frame = builder.publish();
        assert(!frame && frame.error() == Error::InvalidInput);
        assert(frame.reason().find("duplicate resource id=mesh.triangles") != std::string::npos);
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--generated-edit-ids")
    {
        generatedEditIdsUseTheWholeResourceNamespace();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--generated-create-ids")
    {
        generatedCreateIdsUseTheWholeResourceNamespace();
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--generated-id-positive")
    {
        generatedEditIdsUseTheWholeResourceNamespace();
        generatedCreateIdsUseTheWholeResourceNamespace();
        duplicateProducerIdsRemainRefused();
        laterDeclarationsCannotReuseAssignedSampleIds();
        onlyTheEditedChannelIsCopied();
        anExistingResourceGetsMoreSamples();
        return 0;
    }
    generatedEditIdsUseTheWholeResourceNamespace();
    generatedCreateIdsUseTheWholeResourceNamespace();
    duplicateProducerIdsRemainRefused();
    laterDeclarationsCannotReuseAssignedSampleIds();
    onlyTheEditedChannelIsCopied();
    wideIntegersStayExact();
    aFrameWithoutChangesSharesEverything();
    packedImagesBecomeNumbers();
    colorsStayTogether();
    theColorFilterStays();
    noValueIsRounded();
    missingSamplesNeedAFloatingPointNumber();
    everyUserOfAChannelFollows();
    whatCannotBeEditedIsNamed();
    anExistingResourceGetsMoreSamples();
    aSourceCanThrowErrorsAndGiveMoreMemory();
    anErrorOfAFixedBufferReachesTheProducer();
    coverageStaysWithTheEditedImage();
    return 0;
}
