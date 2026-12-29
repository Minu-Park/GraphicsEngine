// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <GraphicsEngine/GraphicsFrame.h>

#include "GraphicsImageFixture.h"
#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameAccounting.h"
#include "engine/GraphicsFrameInternals.h"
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

namespace {

void standardFormatRegistryKeepsOfficialIdentity()
{
    using Kind = GraphicsRegisteredFormatKind;
    using namespace GraphicsFormatRegistry;
    // Inventory witness derived from the official name/ID list (PFNC and GigE Vision).
    // Include the authority and each numeric ID and name in stable canonical key order.
    std::uint64_t inventory = 0xcbf29ce484222325ULL;
    const auto byte = [&](const std::uint8_t b) { inventory = (inventory ^ b) * 0x100000001b3ULL; };
    const auto text = [&](const std::string_view value) {
        for (const char c : value) byte(static_cast<std::uint8_t>(c));
        byte(0U);
    };
    std::size_t pfnc = 0U, gige = 0U;
    std::size_t image = 0U, coordinate = 0U, confidence = 0U, data = 0U, deprecated = 0U;
    for (const GraphicsRegisteredFormat* entry = begin(); entry != end(); ++entry)
    {
        text(entry->authority);
        for (unsigned shift = 0U; shift < 32U; shift += 8U)
            byte(static_cast<std::uint8_t>(entry->code >> shift));
        text(entry->name);
        pfnc += static_cast<std::size_t>(entry->authority == GraphicsFormatAuthority::Pfnc);
        gige += static_cast<std::size_t>(entry->authority == GraphicsFormatAuthority::GigEVision);
        assert(find(entry->identity()) == entry);
        switch (entry->kind)
        {
        case Kind::Image: ++image; break;
        case Kind::Coordinate: ++coordinate; break;
        case Kind::Confidence: ++confidence; break;
        case Kind::Data: ++data; break;
        case Kind::Deprecated: ++deprecated; break;
        }
    }
    assert(count() == 288U && pfnc == 276U && gige == 12U);
    assert(image == 225U && coordinate == 42U && confidence == 5U && data == 10U && deprecated == 6U);
    assert(inventory == UINT64_C(0x2EAC0661045A841E));

    const auto check = [](const char* authority, const std::uint64_t id, const std::string_view name, const Kind kind) {
        const auto* const entry = GraphicsFormatRegistry::find(authority, id);
        assert(entry && entry->name == name && entry->kind == kind);
    };
    constexpr auto p = GraphicsFormatAuthority::Pfnc;
    constexpr auto g = GraphicsFormatAuthority::GigEVision;
    check(p, 0x01010037U, "Mono1p", Kind::Image);
    check(p, 0x01080002U, "Mono8s", Kind::Image);
    check(p, 0x02180021U, "RGB8_Planar", Kind::Image);
    check(p, 0x020C0112U, "YCbCr420_8_YY_CbCr_Semiplanar", Kind::Image);
    check(p, 0x02100035U, "RGB565p", Kind::Image);
    check(p, 0x0220001DU, "RGB10p32", Kind::Image);
    check(p, 0x012000BFU, "Coord3D_C32f", Kind::Coordinate);
    check(p, 0x02C0012AU, "Coord3D_ABC64f_Planar", Kind::Coordinate);
    check(p, 0x012000C8U, "Confidence32f", Kind::Confidence);
    check(p, 0x0140011EU, "Data64s", Kind::Data);
    check(p, 0x010A00CAU, "R10_Deprecated", Kind::Deprecated);
    check(g, 0x010C0006U, "Mono12Packed", Kind::Image);

    // The authoritative name is scoped by its definition, not just the numeric value.
    assert(!find(p, 0x010C0006U));
    assert(!find(g, 0x010C0047U));
    // A normal transport/vendor-reported format retains every part of its identity,
    // even where no standard registry interpretation is available yet.
    GraphicsFormatIdentity transport{GraphicsFormatAuthority::GenTL, 0x01080001U, 4U, {}};
    assert(!find(transport));
    GraphicsFormatIdentity vendor{GraphicsFormatAuthority::Vendor, UINT64_C(0xFEDCBA9876543210), 1000U, "vendor.example"};
    const GraphicsFormatIdentity retained = vendor;
    assert(retained == vendor && retained.code == UINT64_C(0xFEDCBA9876543210)
        && retained.namespaceCode == 1000U);
    assert(!find(retained));
    vendor.vendorAuthority = "other.example";
    assert(retained != vendor);
}

GraphicsSamplePartLayout rasterPart(const std::uint64_t width, const std::uint64_t height,
                                   const std::uint64_t strideBits)
{
    GraphicsSamplePartLayout part;
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = GraphicsSampleExtent{width, height};
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, strideBits};
    return part;
}

void sourceLayoutDescribesOrdinaryMachineVisionStorage()
{
    const auto format = [](const std::uint64_t code) {
        return GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, code)->identity();
    };

    // Same logical 5x3 Mono1p image, two legal PFNC storage boundary choices.
    auto line = rasterPart(5U, 3U, 8U);
    line.format = format(0x01010037U);
    line.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    auto continuous = line;
    continuous.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::ImageContinuous, std::nullopt};
    assert(line.rowStartBit(2U) == 16U);
    assert(!continuous.rowStartBit(2U)); // Registry sample/group addressing is needed, not a byte stride.
    assert(line.format == continuous.format && line.extent->width == continuous.extent->width);
    // A view of continuous packed samples can begin inside the source byte. Preserve the bit offset.
    continuous.firstBitOffset = 3U;
    const auto bitSlice = continuous;
    assert(bitSlice.firstBitOffset == 3U && !bitSlice.rowStartBit(1U));

    // Planar RGB: source component format and per-plane format, extent, stride and offset
    // remain independently declared. No flattening into one legacy RGB image.
    GraphicsSampleComponentLayout planar;
    planar.format = format(0x02180021U);
    planar.reportedFormatName = "RGB8_Planar";
    planar.extent = GraphicsSampleExtent{5U, 3U};
    planar.source.sourceId = 0U;
    planar.source.regionId = 0U;
    planar.source.groupId = 42U;
    planar.parts = {rasterPart(5U, 3U, 64U), rasterPart(5U, 3U, 72U), rasterPart(5U, 3U, 80U)};
    planar.parts[0].format = format(0x010800C9U); // R8
    planar.parts[1].format = format(0x010800CDU); // G8
    planar.parts[2].format = format(0x010800D1U); // B8
    planar.parts[0].source.dataOffset = 0U;
    planar.parts[1].source.dataOffset = 24U;
    planar.parts[2].source.dataOffset = 51U;
    const auto kept = planar;
    assert(kept.source.sourceId == 0U && kept.source.regionId == 0U && kept.source.groupId == 42U);
    assert(!kept.source.containerId && kept.parts.size() == 3U);
    assert(kept.reportedFormatName == "RGB8_Planar");
    assert(kept.parts[0].rowStartBit(2U) == 128U && kept.parts[1].rowStartBit(2U) == 144U
        && kept.parts[2].rowStartBit(2U) == 160U);
    assert(kept.parts[0].format->code == 0x010800C9U && kept.parts[1].format->code == 0x010800CDU
        && kept.parts[2].source.dataOffset == 51U && kept.parts[0].source.dataOffset == 0U);

    // Semi-planar YCbCr420: component identity determines luma and interleaved chroma
    // planes even when the source has not reported a separate PFNC ID for each plane.
    GraphicsSampleComponentLayout semiPlanar;
    semiPlanar.format = format(0x020C0112U);
    semiPlanar.extent = GraphicsSampleExtent{8U, 6U};
    semiPlanar.parts = {rasterPart(8U, 6U, 80U), rasterPart(4U, 3U, 64U)};
    assert(!semiPlanar.parts[0].format && !semiPlanar.parts[1].format);
    assert(semiPlanar.parts[1].extent->width == 4U && semiPlanar.parts[1].extent->height == 3U);
    assert(semiPlanar.parts[0].rowStartBit(4U) == 320U && semiPlanar.parts[1].rowStartBit(2U) == 128U);
    // No format-specific bit-depth or chroma interpretation has been inferred from the ID.

    // Unequal component widths and a padded pixel group need not masquerade as legacy RGB10p.
    auto rgb565 = rasterPart(3U, 2U, 48U);
    rgb565.format = format(0x02100035U);
    rgb565.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    auto rgb10p32 = rasterPart(3U, 2U, 96U);
    rgb10p32.format = format(0x0220001DU);
    rgb10p32.byteOrder = GraphicsSampleByteOrder::LittleEndian;
    assert(rgb565.format != rgb10p32.format && rgb565.rowStartBit(1U) == 48U && rgb10p32.rowStartBit(1U) == 96U);

    // Original scalar primitive meanings are retained by exact IDs, prior to any typed decoding.
    auto signedMono = rasterPart(5U, 3U, 40U);
    signedMono.format = format(0x01080002U);
    GraphicsSamplePartLayout data64;
    data64.kind = GraphicsSampleStorageKind::Array;
    data64.format = format(0x0140011EU); // signed 64-bit Data, not Mono or a double conversion
    data64.extent = GraphicsSampleExtent{3U, std::nullopt};
    data64.byteOrder = GraphicsSampleByteOrder::BigEndian;
    assert(signedMono.format->code == 0x01080002U && data64.format->code == 0x0140011EU);
    const auto retainedData = data64;
    assert(retainedData.byteOrder == GraphicsSampleByteOrder::BigEndian);
    assert(!retainedData.extent->height && !retainedData.raster && !retainedData.rowStartBit(0U));

    // Coordinate scalar planes retain the original width and type; calibrated views are not the raw format.
    auto c32 = rasterPart(4U, 2U, 128U);
    c32.format = format(0x012000BFU);
    GraphicsSampleComponentLayout coords64;
    coords64.format = format(0x02C0012AU);
    coords64.extent = GraphicsSampleExtent{4U, 2U};
    coords64.parts = {rasterPart(4U, 2U, 256U), rasterPart(4U, 2U, 256U), rasterPart(4U, 2U, 256U)};
    coords64.parts[0].format = format(0x01400126U);
    coords64.parts[1].format = format(0x01400127U);
    coords64.parts[2].format = format(0x01400128U);
    assert(c32.rowStartBit(1U) == 128U && coords64.parts[2].rowStartBit(1U) == 256U);
    assert(coords64.parts[2].format != c32.format);

    // Encoded or opaque components are not required to fabricate raster layout.
    GraphicsSamplePartLayout encoded;
    encoded.kind = GraphicsSampleStorageKind::Encoded;
    encoded.encoding = GraphicsFormatIdentity{"GenDC", 0x4201U, std::nullopt, {}};
    encoded.source.partType = 0x4201U;
    encoded.source.flowId = 0U;
    assert(!encoded.raster && !encoded.extent && !encoded.rowStartBit(0U));
    assert(encoded.encoding->code == 0x4201U && encoded.source.flowId == 0U);
    GraphicsSamplePartLayout opaque;
    opaque.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, UINT64_C(0x8765432100000001), 1001U, "vendor.example"};
    assert(!GraphicsFormatRegistry::find(*opaque.format) && !opaque.raster && !opaque.extent);
}

} // namespace

int main()
{
    standardFormatRegistryKeepsOfficialIdentity();
    sourceLayoutDescribesOrdinaryMachineVisionStorage();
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

    GraphicsFrameAssembler builder;
    auto imageBytes = std::make_shared<std::vector<std::uint8_t>>(4U, std::uint8_t{1});
    const GraphicsSpan<std::uint8_t> borrowedImage =
        builder.borrow(imageBytes, imageBytes->data(), imageBytes->size(), GraphicsBorrow::Immutable).value();
    ImageSamples{2, 2, GraphicsPixelFormat::Mono8}.addTo(builder, borrowedImage, "image", "Image", "primary");
    RangeFrame validRange;
    validRange.width = 2;
    validRange.height = 2;
    const auto heights = builder.adopt(std::vector<float>{1.0F, 2.0F, 3.0F, 4.0F}).value();
    GraphicsResourceSamples(builder, "range", "primary", 2, 2)
        .add(heights, GraphicsChannelRole::CoordinateC, validRange.z.samples);
    builder.addRange("range", validRange, "Range", "primary");
    builder.content().images.front().descriptor.registration = GraphicsImageRegistration::RegisteredToRange;
    builder.content().images.front().descriptor.registeredResourceId = "range";
    const GraphicsFrameContent registered = builder.content();
    assert(registered.isValid());
    const GraphicsFrame published = std::move(builder).publish().value();
    const auto accounting = GraphicsFrameAccounting::measure(published);
    if (!accounting.valid || accounting.backingBytes < borrowedImage.size() + heights.sizeBytes()) return 1;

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
    reject(invalid, "image resource=image: width and height must be positive");
    invalid = registered; invalid.images.front().descriptor.registeredResourceId.clear();
    reject(invalid, "image resource=image: registration target missing");
    invalid = registered; invalid.images.front().descriptor.registeredResourceId = "image";
    reject(invalid, "image resource=image: range registration target not found=image");

    // Immutable spans share their allocation and support concurrent const reads.
    GraphicsFrameAssembler spanBuilder;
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


// Persisted format identities are the official PFNC and GigE Vision codes.
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Mono8) == 0x01080001U);
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Data32s) == 0x0120011BU);
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Mono32f) == 0x0120012FU);
static_assert(static_cast<std::uint32_t>(GraphicsPixelFormat::Mono12p) == 0x010C0047U);
