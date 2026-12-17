#ifdef NDEBUG
#undef NDEBUG
#endif

#include <data/GraphicsCpuProcessing.h>
#include <data/GraphicsCpuRangeProfile.h>
#ifdef WITH_MANAGED_ENGINE
#include <backend/GraphicsEngine.h>
#include <data/GraphicsRenderSource.h>
#endif
#include <engine/GraphicsImageWriter.h>

#include <cassert>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

int main()
{
    const std::uint8_t source[]{3, 9, 253, 3, 9, 253};
    GraphicsImageWriterSource spec;
    spec.data = source;
    spec.size = sizeof(source);
    spec.width = 2;
    spec.height = 2;
    spec.stride = 3;
    spec.pixelFormat = GraphicsImagePixelFormat::Mono8;
#ifdef WITH_MANAGED_ENGINE
    constexpr std::size_t budget = 1024;
    GraphicsEngine engine({budget});
    auto author = engine.registerProducer({"native-author"}).value();
    auto& context = author.context();
#else
    auto& context = GraphicsFrameContext::local();
#endif
    GraphicsFrameBuilder builder(context);
    auto input = writeGraphicsImage(builder, spec);
    assert(input.isValid() && input.stride == 3 && input.data()[2] == 253);
    builder.addImage("native-mono", input);
    auto frame = std::move(builder).publish();
    assert(frame);
#ifdef WITH_MANAGED_ENGINE
    assert(!GraphicsRenderSource::make("imaging", {0, 7}, frame.value()));
    auto packet = GraphicsRenderSource::make("imaging", {11, 7}, std::move(frame).value());
    assert(packet && packet->sourceId() == "imaging" && packet->revision().generation == 11
           && packet->revision().sequence == 7);
    const auto view = packet->images();
#else
    const auto view = frame.value().images();
#endif
    const auto& a = view.front().payload;
    assert(view.front().descriptor.id == "native-mono" && a.data() == input.data());
    input = {};

    auto result = GraphicsCpu::analyze(a);
    assert(result && result.value().total == 4 && result.value().count == 4 && result.value().mean == 6
           && result.value().stddev == 3);
    const auto& bins = result.value().binCounts;
    assert(bins.size() == 256 && bins[3] == 2 && bins[9] == 2 && bins[253] == 0);
    // This rectangle includes only the left column. The right column and
    // the inter-row padding must not contribute to the installed ROI API.
    const auto measured = GraphicsCpu::measureRectangle(a, {0, 0.5, 1, 2, 0});
    assert(measured && measured.value().total == 2 && measured.value().count == 2
           && measured.value().minimum == 3 && measured.value().maximum == 3
           && measured.value().mean == 3 && measured.value().stddev == 0);

    GraphicsFrameBuilder rangeBuilder(context);
    RangeFrame range;
    range.width = 3;
    range.height = 1;
    range.lengthUnit = GraphicsLengthUnit::Micrometer;
    range.xScale = 250;
    range.xOffset = 1000;
    range.yOffset = 2000;
    range.zScale = 2;
    range.zOffset = -50;
    range.zValues = rangeBuilder.adopt(std::vector<float>{150, 950, 400}).value();
    range.validMask = rangeBuilder.adopt(std::vector<std::uint8_t>{1, 0, 1}).value();
    range.confidence = rangeBuilder.adopt(std::vector<float>{10, 20, 30}).value();
    range.confidenceValidMask = rangeBuilder.adopt(std::vector<std::uint8_t>{0, 1, 0}).value();
    rangeBuilder.addRange("calibrated-range", range);
    const auto rangeFrame = std::move(rangeBuilder).publish();
    assert(rangeFrame && rangeFrame.value().ranges().size() == 1);
    const auto& payload = rangeFrame.value().ranges().front().payload;
    const auto* const originalDepth = payload.zValues.data();
    constexpr auto outputUnit = GraphicsLengthUnit::Millimeter;
    const GraphicsCpu::PixelLine requested{-10, 0, 10, 0};
    const auto profile = GraphicsCpu::profileRangeLine(payload, RangeFrameChannel::Range, outputUnit, requested);
    assert(profile && profile->distanceUnit == outputUnit && profile->endpoints);
    assert(profile->line.x1 == 0 && profile->line.x2 == 2 && profile->line.y1 == 0 && profile->line.y2 == 0);
    assert(profile->endpoints->x1 == 1 && profile->endpoints->x2 == 1.5
           && profile->endpoints->y1 == 2 && profile->endpoints->y2 == 2);
    assert(profile->distance == std::vector<double>({0, 0.25, 0.5}));
    assert(profile->values.size() == 3 && profile->values[0] == 0.25
           && std::isnan(profile->values[1]) && profile->values[2] == 0.75);
    assert(profile->statistics.total == 3 && profile->statistics.count == 2
           && profile->statistics.mean == 0.5 && profile->statistics.stddev == 0.25);

    // An auxiliary field uses its own mask and unscaled values, even where
    // depth is masked. A read does not change the frame or earlier result.
    const auto confidence = GraphicsCpu::profileRangeLine(
        payload, RangeFrameChannel::Confidence, outputUnit, requested);
    assert(confidence && confidence->distance == profile->distance && confidence->values.size() == 3
           && std::isnan(confidence->values[0]) && confidence->values[1] == 20 && std::isnan(confidence->values[2]));
    assert(confidence->statistics.total == 3 && confidence->statistics.count == 1
           && confidence->statistics.mean == 20);
    const auto absent = GraphicsCpu::profileRangeLine(payload, RangeFrameChannel::Intensity, outputUnit, requested);
    assert(absent && absent->distance == profile->distance && absent->values.size() == 3
           && std::isnan(absent->values[0]) && std::isnan(absent->values[1]) && std::isnan(absent->values[2])
           && absent->statistics.total == 3 && absent->statistics.count == 0);
    assert(payload.zValues.data() == originalDepth && payload.zValues[1] == 950
           && profile->values[0] == 0.25 && std::isnan(profile->values[1]));

    const GraphicsCpu::ImagePlacement first{{0, 0, 2, 2}, 0, 0};
    const GraphicsCpu::ImagePlacement second{{0, 0, 2, 2}, 1, 0};
    assert(GraphicsCpu::compose(context, 2, 2, a, first, a, second).error()
           == GraphicsFrameError::InvalidInput);
#ifdef WITH_MANAGED_ENGINE
    // Valid placement, but even before accounting for the input, the output
    // exceeds the producer's entire Engine budget.
    assert(GraphicsCpu::compose(context, 128, 16, a, first, a, second).error()
           == GraphicsFrameError::Capacity);
#endif
    auto b = GraphicsCpu::compose(context, 3, 2, a, first, a, second);
    assert(b && b.value().stride == 3 && b.value().data() != a.data());
#ifdef WITH_MANAGED_ENGINE
    author = GraphicsProducer{};
#endif
    for (int y = 0; y < 2; ++y) {
        const auto* row = b.value().data() + y * b.value().stride;
        assert(row[0] == 3 && row[1] == 3 && row[2] == 9);
        assert(a.data()[y * a.stride] == 3 && a.data()[y * a.stride + 1] == 9);
    }
}
