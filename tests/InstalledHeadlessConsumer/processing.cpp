#ifdef NDEBUG
#undef NDEBUG
#endif

#include <data/GraphicsCpuProcessing.h>
#ifdef WITH_MANAGED_ENGINE
#include <backend/GraphicsEngine.h>
#include <data/GraphicsRenderSource.h>
#endif
#include <engine/GraphicsImageWriter.h>

#include <cassert>
#include <cstdint>
#include <utility>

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
