// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "engine/GraphicsFrameAdapter.h"
#include "engine/GraphicsFrameStorage.h"
#include "engine/GraphicsSceneTypes.h"

#include <cassert>
#include <atomic>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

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

    GraphicsFrame frame;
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

    auto imageBytes = std::make_shared<std::vector<std::uint8_t>>(4U, std::uint8_t{1});
    GraphicsImage image;
    image.storage = std::shared_ptr<const std::uint8_t>(imageBytes, imageBytes->data());
    image.size = imageBytes->size();
    image.width = 2;
    image.height = 2;
    image.stride = 2;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    RangeFrame validRange;
    validRange.width = 2;
    validRange.height = 2;
    validRange.zValues = {1.0F, 2.0F, 3.0F, 4.0F};

    GraphicsFrame registered;
    registered.addImage("image", image, "Image", "primary")
        .addRange("range", validRange, "Range", "primary");
    registered.images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    registered.images.front().descriptor.registeredResourceId = "range";
    assert(registered.isValid());
    const auto retainedBytes = GraphicsFrameStorage::declaredRetainedBytes(registered);
    if (!retainedBytes || *retainedBytes < image.size + validRange.zValues.size() * sizeof(float)) return 1;

    GraphicsFrame dangling = registered;
    dangling.images.front().descriptor.registeredResourceId = "missing";
    assert(!dangling.isValid());
    GraphicsFrame inconsistent = registered;
    inconsistent.images.front().descriptor.registration = GraphicsImageRegistration::Unregistered;
    assert(!inconsistent.isValid());
    GraphicsFrame duplicate = registered;
    duplicate.ranges.front().descriptor.id = "image";
    assert(!duplicate.isValid());
    GraphicsFrame invalidRangeRelationship = registered;
    invalidRangeRelationship.ranges.front().descriptor.registration =
        GraphicsImageRegistration::Unregistered;
    assert(!invalidRangeRelationship.isValid());
    GraphicsFrame invalidRegistrationValue = registered;
    invalidRegistrationValue.images.front().descriptor.registration =
        static_cast<GraphicsImageRegistration>(255U);
    invalidRegistrationValue.images.front().descriptor.registeredResourceId.clear();
    assert(!invalidRegistrationValue.isValid());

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
    return 0;
}
