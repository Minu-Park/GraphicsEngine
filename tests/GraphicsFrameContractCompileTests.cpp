// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameAdapter.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsSceneTypes.h"

#include <algorithm>
#include <cassert>
#include <atomic>
#include <memory>
#include <thread>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Published spans are read-only: no vector bridge and no overloaded address-of.
static_assert(!std::is_convertible_v<const GraphicsSpan<float>&, const std::vector<float>&>);
static_assert(!std::is_convertible_v<const GraphicsSpan<float>&, std::vector<float>>);
static_assert(std::is_same_v<decltype(std::addressof(std::declval<const GraphicsSpan<float>&>())),
                             const GraphicsSpan<float>*>);

int main()
{
    // Limits must accept inclusive boundaries and reject the nearest outside values/non-finite inputs.
    for (double value : {5.0, 6400.0, 102400.0}) assert(graphics2DZoomIsValid(value));
    for (double value : {std::nextafter(5.0, 0.0), std::nextafter(102400.0, INFINITY), double(NAN), double(INFINITY)})
        assert(!graphics2DZoomIsValid(value));
    for (double angle : {-360.0, 0.0, 360.0}) {
        assert(graphicsCameraRotationIsValid(angle, angle));
        assert(graphicsCameraRotationIsValid(angle, -angle));
    }
    for (double angle : {std::nextafter(360.0, INFINITY), -361.0, double(NAN), double(INFINITY)}) {
        assert(!graphicsCameraRotationIsValid(angle, 0));
        assert(!graphicsCameraRotationIsValid(0, angle));
    }
    for (double factor : {0.01, 1.0, 100.0}) assert(graphicsCameraDollyFactorIsValid(factor));
    for (double factor : {std::nextafter(0.01, 0.0), std::nextafter(100.0, INFINITY), double(NAN), double(INFINITY)})
        assert(!graphicsCameraDollyFactorIsValid(factor));

    assert(graphicsDisplayOptionsAreValid({}));
    GraphicsDisplayOptions display;
    display.rainbowManualRanges.height = {1e12, -1e12};
    assert(graphicsDisplayOptionsAreValid(display)); // Reversed Rainbow ramps remain supported.
    display.rainbowManualRanges.height.minimum = std::nextafter(1e12, INFINITY);
    assert(!graphicsDisplayOptionsAreValid(display));
    display = {}; display.imageScalarAutoRange = false; display.imageScalarMinimum = 2; display.imageScalarMaximum = 1;
    assert(!graphicsDisplayOptionsAreValid(display));
    assert(graphicsSurfaceAppearanceIsValid({}));
    SurfaceAppearance surfaceAppearance;
    surfaceAppearance.edgeColor = {0, 1, 0.5}; surfaceAppearance.opacity = 0;
    assert(graphicsSurfaceAppearanceIsValid(surfaceAppearance));
    surfaceAppearance.edgeColor[0] = -0.001;
    assert(!graphicsSurfaceAppearanceIsValid(surfaceAppearance));
    for (double size : {1.0, 100.0}) {
        PointCloudAppearance points; points.pointSize = size;
        assert(graphicsPointCloudAppearanceIsValid(points));
    }
    for (double size : {0.999, 100.001, double(NAN), double(INFINITY)}) {
        PointCloudAppearance points; points.pointSize = size;
        assert(!graphicsPointCloudAppearanceIsValid(points));
    }
    ImageColorView mono; mono.model = ColorLayerModel::Mono;
    auto window = mono; window.monoShift = 8;
    assert(graphicsImageColorViewIsValidFor(window, mono));
    window.monoShift = 9;
    assert(!graphicsImageColorViewIsValidFor(window, mono));

    const auto field = [](const char* value) { return std::string_view(value ? value : ""); };
    display = {}; display.imageScalarMinimum = NAN;
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "imageScalarMinimum");
    display = {}; display.imageScalarAutoRange = false; display.imageScalarMaximum = -1;
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "imageScalarMaximum");
    display = {}; display.lengthDisplayUnit = static_cast<GraphicsLengthDisplayUnit>(99);
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "lengthUnit");
    display = {}; display.colorOptions.colorMode = static_cast<ColorMode>(99);
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "colorMode");
    display = {}; display.colorOptions.scalarSource = static_cast<ScalarFieldSource>(99);
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "scalarSource");
    display = {}; display.rainbowRangeMode = static_cast<GraphicsDisplayOptions::RainbowRangeMode>(99);
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "rainbowMode");
    display = {}; display.presentation.maxPendingFrames = 0;
    assert(field(graphicsDisplayOptionsInvalidField(display)) == "presentation");
    assert(!graphicsDisplayOptionsAreValid(display));
    display = {};
    std::array<double*, 8> endpoints{&display.rainbowManualRanges.height.minimum, &display.rainbowManualRanges.height.maximum,
        &display.rainbowManualRanges.scalar.minimum, &display.rainbowManualRanges.scalar.maximum,
        &display.rainbowManualRanges.intensity.minimum, &display.rainbowManualRanges.intensity.maximum,
        &display.rainbowManualRanges.confidence.minimum, &display.rainbowManualRanges.confidence.maximum};
    constexpr std::array<const char*, 8> names{"rainbowRanges.height.minimum", "rainbowRanges.height.maximum",
        "rainbowRanges.scalar.minimum", "rainbowRanges.scalar.maximum", "rainbowRanges.intensity.minimum",
        "rainbowRanges.intensity.maximum", "rainbowRanges.confidence.minimum", "rainbowRanges.confidence.maximum"};
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        display = {}; *endpoints[i] = NAN;
        assert(field(graphicsDisplayOptionsInvalidField(display)) == names[i]);
        assert(!graphicsDisplayOptionsAreValid(display));
    }
    surfaceAppearance = {}; surfaceAppearance.shadingMode = static_cast<SurfaceShadingMode>(99);
    assert(field(graphicsSurfaceAppearanceInvalidField(surfaceAppearance)) == "shading");
    surfaceAppearance = {}; surfaceAppearance.opacity = NAN;
    assert(field(graphicsSurfaceAppearanceInvalidField(surfaceAppearance)) == "opacity");
    constexpr std::array<const char*, 3> rgbNames{"edgeColor[0]", "edgeColor[1]", "edgeColor[2]"};
    for (std::size_t i = 0; i < rgbNames.size(); ++i) {
        surfaceAppearance = {}; surfaceAppearance.edgeColor[i] = 2;
        assert(field(graphicsSurfaceAppearanceInvalidField(surfaceAppearance)) == rgbNames[i]);
        assert(!graphicsSurfaceAppearanceIsValid(surfaceAppearance));
    }
    PointCloudAppearance points; points.pointSize = NAN;
    assert(field(graphicsPointCloudAppearanceInvalidField(points)) == "pointSize");
    points = {}; points.opacity = NAN;
    assert(field(graphicsPointCloudAppearanceInvalidField(points)) == "opacity");

    GraphicsFrameContent frame;
    RangeFrame range;
    PointCloudData cloud;
    SurfaceMeshData surface;
    frame.addRange("range", std::move(range))
        .addPointCloud("point-cloud", std::move(cloud))
        .addSurface("surface", std::move(surface));
    assert(frame.hasRangeFrame());
    assert(frame.hasPointCloud());
    assert(frame.hasSurfaceMesh());
    assert(!frame.isValid());

    GraphicsFrameBuilder builder;
    auto imageBytes = std::make_shared<std::vector<std::uint8_t>>(4U, std::uint8_t{1});
    GraphicsImage image;
    image.pixels = builder.borrow(imageBytes, imageBytes->data(), imageBytes->size(), GraphicsBorrow::Immutable).value();
    image.width = 2;
    image.height = 2;
    image.stride = 2;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    RangeFrame validRange;
    validRange.width = 2;
    validRange.height = 2;
    validRange.zValues = builder.adopt(std::vector<float>{1.0F, 2.0F, 3.0F, 4.0F}).value();

    builder.addImage("image", image, "Image", "primary")
        .addRange("range", validRange, "Range", "primary");
    builder.content().images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    builder.content().images.front().descriptor.registeredResourceId = "range";
    const GraphicsFrameContent registered = builder.content();
    assert(registered.isValid());
    const GraphicsFrame published = std::move(builder).publish().value();
    const auto accounting = GraphicsFrameAccounting::measure(published);
    if (!accounting.valid || accounting.backingBytes < image.pixels.size() + validRange.zValues.sizeBytes()) return 1;

    GraphicsFrameContent dangling = registered;
    dangling.images.front().descriptor.registeredResourceId = "missing";
    assert(!dangling.isValid());
    GraphicsFrameContent inconsistent = registered;
    inconsistent.images.front().descriptor.registration = GraphicsImageRegistration::Unregistered;
    assert(!inconsistent.isValid());
    GraphicsFrameContent duplicate = registered;
    duplicate.ranges.front().descriptor.id = "image";
    assert(!duplicate.isValid());
    GraphicsFrameContent invalidRangeRelationship = registered;
    invalidRangeRelationship.ranges.front().descriptor.registration =
        GraphicsImageRegistration::Unregistered;
    assert(!invalidRangeRelationship.isValid());
    GraphicsFrameContent invalidRegistrationValue = registered;
    invalidRegistrationValue.images.front().descriptor.registration =
        static_cast<GraphicsImageRegistration>(255U);
    invalidRegistrationValue.images.front().descriptor.registeredResourceId.clear();
    assert(!invalidRegistrationValue.isValid());

    // Independently specified failure cases must agree in both public entry points.
    const auto reject = [](const GraphicsFrameContent& value, const std::string& reason) {
        assert(!value.isValid());
        assert(value.validationFailureReason() == reason);
    };
    assert(registered.validationFailureReason().empty());
    reject({}, "frame has no resources");
    reject(dangling, "image resource=image: range registration target not found=missing");
    reject(inconsistent, "image resource=image: target without registration");
    reject(duplicate, "duplicate resource id=image");
    reject(invalidRangeRelationship, "unsupported registration on resource=range");
    reject(invalidRegistrationValue, "image resource=image: unknown registration");
    auto invalid = registered;
    invalid.images.front().descriptor.id.clear();
    reject(invalid, "image resource has an empty id");
    invalid = registered; invalid.images.front().payload = {};
    reject(invalid, "image resource=image has an invalid payload");
    invalid = registered; invalid.images.front().descriptor.registeredResourceId.clear();
    reject(invalid, "image resource=image: registration target missing");
    invalid = registered; invalid.images.front().descriptor.registeredResourceId = "image";
    reject(invalid, "image resource=image: range registration target not found=image");

    GraphicsFrameCallbackGate gate;
    const auto token = gate.token();
    GraphicsFrameCallbackGate::Lease active(token);
    assert(active);
    gate.beginShutdown();
    GraphicsFrameCallbackGate::Lease late(token);
    assert(!late);

    GraphicsFrameCallbackGate drainGate;
    const auto drainToken = drainGate.token();
    std::atomic<bool> entered = false;
    std::atomic<bool> release = false;
    std::thread callback([drainToken, &entered, &release]() {
        GraphicsFrameCallbackGate::Lease lease(drainToken);
        assert(lease);
        entered.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
    });
    while (!entered.load(std::memory_order_acquire))
    {
        std::this_thread::yield();
    }

    drainGate.beginShutdown();
    std::atomic<bool> drained = false;
    std::thread waiter([&drainGate, &drained]() {
        drainGate.waitForDrain();
        drained.store(true, std::memory_order_release);
    });
    std::this_thread::yield();
    assert(!drained.load(std::memory_order_acquire));
    release.store(true, std::memory_order_release);
    callback.join();
    waiter.join();
    assert(drained.load(std::memory_order_acquire));

    // Immutable spans share their allocation and support concurrent const reads.
    GraphicsFrameBuilder spanBuilder;
    auto storage = std::make_shared<std::vector<float>>(std::vector<float>{4.0F, 5.0F, 6.0F});
    GraphicsSpan<float> borrowed = spanBuilder.borrow(
        storage, storage->data(), storage->size(), GraphicsBorrow::Immutable).value();
    assert(borrowed.data() == storage->data());
    assert(borrowed.allocation()->origin() == GraphicsAllocationOrigin::Borrowed);
    auto shared = borrowed;
    assert(shared.allocation() == borrowed.allocation());
    const GraphicsSpan<float>& constBorrowed = shared;
    assert(constBorrowed.data() == storage->data());
    GraphicsSpan<float> moved = std::move(shared);
    assert(moved.data() == storage->data());
    assert(shared.empty());

    // Concurrent const reads of one borrowed span observe the span in place:
    // data() keeps the source address and no reader allocates or writes shared state.
    auto concurrentStorage = std::make_shared<std::vector<float>>(4096U);
    for (std::size_t index = 0; index < concurrentStorage->size(); ++index)
    {
        (*concurrentStorage)[index] = static_cast<float>(index);
    }
    GraphicsSpan<float> concurrent = spanBuilder.borrow(
        concurrentStorage, concurrentStorage->data(), concurrentStorage->size(),
        GraphicsBorrow::Immutable).value();
    const GraphicsSpan<float>& constConcurrent = concurrent;
    assert(constConcurrent.data() == concurrentStorage->data());
    assert(std::addressof(constConcurrent.front()) == concurrentStorage->data());
    assert(constConcurrent.begin() == concurrentStorage->data());
    assert(constConcurrent.end() == concurrentStorage->data() + concurrentStorage->size());
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<bool> readFailed{false};
    constexpr int readerCount = 8;
    std::vector<std::thread> readers;
    readers.reserve(readerCount);
    for (int reader = 0; reader < readerCount; ++reader)
    {
        readers.emplace_back([&]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int pass = 0; pass < 2000 && !readFailed.load(std::memory_order_relaxed); ++pass)
            {
                if (constConcurrent.data() != concurrentStorage->data()
                    || constConcurrent.size() != concurrentStorage->size()
                    || !std::equal(constConcurrent.begin(), constConcurrent.end(),
                                   concurrentStorage->begin()))
                {
                    readFailed.store(true, std::memory_order_relaxed);
                    return;
                }
                float sum = 0.0F;
                for (const float value : constConcurrent) sum += value;
                if (sum != 8386560.0F)
                {
                    readFailed.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != readerCount) std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (std::thread& reader : readers) reader.join();
    assert(!readFailed.load(std::memory_order_relaxed));
    assert(std::equal(concurrentStorage->begin(), concurrentStorage->end(), constConcurrent.data()));

    // Empty borrowed spans carry no allocation and allocate nothing.
    GraphicsSpan<std::uint8_t> emptyBorrowed =
        spanBuilder.borrow<std::uint8_t>({}, nullptr, 0U, GraphicsBorrow::Immutable).value();
    assert(!emptyBorrowed.allocation() && emptyBorrowed.empty());
    return 0;
}
