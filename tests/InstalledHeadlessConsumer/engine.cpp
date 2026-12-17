#ifdef NDEBUG
#undef NDEBUG
#endif

#include <backend/GraphicsEngine.h>
#include <engine/GraphicsFrameBuilder.h>

#include <cassert>
#include <optional>

GraphicsFrame roundTrip(GraphicsFrameContext& context);

int main() {
    constexpr std::size_t budget = 1024;
    GraphicsEngine engine({budget});
    std::optional<GraphicsProducer> author = engine.registerProducer({"author"}).value();
    auto reader = engine.registerProducer({"reader"}).value();
    {
        auto frame = roundTrip(author->context());
        const auto used = engine.stats().managedBytes;
        assert(used > 0 && used <= budget);
        GraphicsImportReport report;
        auto imported = reader.importFrame(frame, {}, &report);
        assert(imported && report.sameFrame && !report.reboundBackings && !report.copyBytes);
        assert(engine.stats().managedBytes == used);
        frame = {};
        author.reset();
        const auto& retained = imported.value().images()[0].payload;
        assert(retained.pixels.data()[retained.stride] == 21);
        assert(engine.stats().managedBytes == used);
        assert(reader.context().allocate(budget, 16).error() == GraphicsFrameError::Capacity);
    }
    assert(engine.stats().managedBytes == 0);
    assert(reader.context().allocate(budget, 16));
    engine.beginShutdown();
    assert(reader.context().allocate(16, 16).error() == GraphicsFrameError::Disconnected);
    assert(engine.registerProducer({"late"}).error() == GraphicsFrameError::Disconnected);
}
