#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The header keeps its implementation out of the global namespace, so a consumer can use these names.
struct GraphicsAllocation {};
struct GraphicsFrameAssembler {};
struct GraphicsFrameContent {};
struct GraphicsFrameContentPool {};
struct GraphicsFrameContext {};
struct GraphicsWriteRegion {};

GraphicsResult<GraphicsFrame> produceFrame()
{
    const std::uint8_t rows[]{1, 2, 99, 3, 4, 99};
    GraphicsImageSource source;
    source.data = rows;
    source.width = 2;
    source.height = 2;
    source.format = GraphicsPixelFormat::Mono8;
    source.stride = 3;
    source.bytes = sizeof(rows);

    GraphicsFrameBuilder builder;
    builder.addImage("image", source);
    const auto range = builder.addRange("range", 3, 2);
    range->z.scale = 0.5;
    const auto z = range.addZ<std::uint16_t>();
    const auto validity = range.addValidity(range->z);
    range.capture().attributes.setReal(GraphicsAttributeName::ExposureTime, 1500.0, "us");
    auto cloud = builder.addPointCloud("cloud", 2);
    const auto points = cloud.addXyz<float>();
    const auto colors = cloud.addColor<std::uint8_t>();
    auto surface = builder.addSurface("surface", 3, 1);
    const float corners[]{0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    surface.addXyz(corners);
    const auto triangles = surface.addTriangles();
    if (range && cloud && surface)
    {
        std::fill_n(z.data(), 6, std::uint16_t{4});
        std::fill_n(validity.data(), 6, std::uint8_t{1});
        validity.row(1)[0] = 0U;
        std::fill_n(points.data(), 6, 7.0F);
        std::fill_n(colors.data(), 6, std::uint8_t{8});
        for (std::uint32_t i = 0; i != 3; ++i) triangles.data()[i] = i;
    }
    return builder.publish();
}

// A relocated consumer can describe a standard source and ordered sample planes
// with the same identities as GE, without linking a decoder or creating a new frame format.
bool canDescribeStandardSampleLayout()
{
    const auto* const registered = GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, 0x02180021U);
    if (!registered || registered->name != "RGB8_Planar") return false;
    GraphicsSampleComponentLayout component;
    component.format = registered->identity();
    component.extent = GraphicsSampleExtent{4U, 2U};
    std::uint64_t stride = 40U;
    for (const std::uint32_t code : {0x010800C9U, 0x010800CDU, 0x010800D1U})
    {
        const auto* const channel = GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, code);
        if (!channel) return false;
        GraphicsSamplePartLayout part;
        part.kind = GraphicsSampleStorageKind::Raster;
        part.format = channel->identity();
        part.extent = GraphicsSampleExtent{4U, 2U};
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, stride};
        component.parts.push_back(part);
        stride += 8U;
    }
    return component.parts.size() == 3U && component.parts[0].rowStartBit(1U) == 40U
        && component.parts[1].rowStartBit(1U) == 48U && component.parts[2].rowStartBit(1U) == 56U;
}

// An image shows the samples of a source component where they are, whoever named their format.
bool canShowSourceComponent()
{
    const std::uint8_t bytes[]{0x12U, 0x50U, 0x34U, 0xE7U};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, 0x010C0047U, 4U, {}};
    layout.extent = GraphicsSampleExtent{2U, 1U};
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 32U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.bitOrder = GraphicsSampleBitOrder::LeastSignificantFirst;
    const auto isShown = [&bytes](const GraphicsFrame& frame, const std::string_view id) {
        const auto& image = frame.firstImage()->payload;
        const auto samples = frame.read(image.channels[0]);
        return image.width == 2 && image.height == 1 && image.channels[0] == GraphicsChannelRef{std::string(id), 0U}
            && !image.channels[1] && samples.channel().bits == 12U && samples.value(0, 0) == 0x012
            && samples.value(1, 0) == 0x345
            && std::all_of(frame.sourceComponents().begin(), frame.sourceComponents().end(), [&](const auto& source) {
                   const auto& stored = source.payload.partBytes[0];
                   return stored.size() == sizeof(bytes) && std::equal(bytes, bytes + sizeof(bytes), stored.data());
               });
    };
    GraphicsFrameBuilder builder;
    builder.addImage("view", builder.addSourceComponent("original", layout, {{bytes, sizeof(bytes)}}));
    const auto frame = builder.publish();
    if (!frame || frame.value().sourceComponents().size() != 1U || !isShown(frame.value(), "original")
        || frame.value().firstSourceComponent()->payload.layout.format != layout.format)
        return false;

    // The name that a vendor reports stays beside the standard name of the same layout. A second component can have
    // no reported format at all; the frame keeps it, but it cannot be shown.
    const GraphicsFormatIdentity reported{GraphicsFormatAuthority::Vendor, 0U, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity standard{GraphicsFormatAuthority::Pfnc, 0x010C0047U, std::nullopt, {}};
    layout.format = reported;
    layout.standardLayoutFormat = standard;
    GraphicsSampleComponentLayout unreported;
    unreported.parts.resize(1U);
    GraphicsFrameBuilder next;
    next.addSourceComponent("unreported", unreported, {{bytes, sizeof(bytes)}});
    next.addImage("view", next.addSourceComponent("vendor", layout, {{bytes, sizeof(bytes)}}));
    const auto result = next.publish();
    if (!result || result.value().sourceComponents().size() != 2U || !isShown(result.value(), "vendor")) return false;
    const auto sources = result.value().sourceComponents();
    GraphicsFrameBuilder refused;
    refused.addImage("view", refused.addSourceComponent("unreported", unreported, {{bytes, sizeof(bytes)}}));
    return !sources[0].payload.layout.format && !sources[0].payload.layout.standardLayoutFormat
        && sources[1].payload.layout.format == reported && sources[1].payload.layout.standardLayoutFormat == standard
        && !refused.publish();
}

// This consumer is built from the relocated public source SDK, not GE's
// internal assembler headers. Return an ordinary physical Range whose Z refers
// to a standard Float32 component of the published frame.
bool produceAffineSourceRange(GraphicsLengthUnit unit, GraphicsFrame& output)
{
    const float z[]{10.F, 20.F, 30.F, 40.F};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, 0x012000BFU, 4U, {}};
    layout.extent = GraphicsSampleExtent{2U, 2U};
    layout.source.sourceId = 0U;
    layout.source.regionId = 7U;
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 64U};
    part.source.partId = 0U;
    part.source.reportedXOffset = 0U;
    const std::uint16_t one = 1U;
    std::uint8_t firstByte = 0U;
    std::memcpy(&firstByte, &one, sizeof(firstByte));
    part.byteOrder = firstByte == 1U ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;

    GraphicsFrameBuilder builder;
    const auto original = builder.addSourceComponent("height", layout, {{z, sizeof(z)}});
    original.capture().attributes.setReal("Synthetic.CalibrationOffset", -5.,
        unit == GraphicsLengthUnit::Micrometer ? "um" : "");
    original.capture().attributes.setInteger("Synthetic.ComponentId", 0);
    original.capture().attributes.setBoolean("Synthetic.Calibrated", true);
    original.capture().attributes.setText("Synthetic.Source", "native height");

    const auto range = builder.addRange("affine", 2, 2);
    range->z = {original.channel(0U), 2.5, -5., std::nullopt, {}};
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range->lengthUnit = unit;
    range->xOffset = 100.000001;
    range->yOffset = -20.25;
    // Two orthogonal, oriented basis vectors with length 5 and 10.
    range->xScale = 3.; range->yColumnStep = 4.;
    range->xRowStep = -8.; range->yScale = 6.;
    range->intensityField = {"reflectance", "Reflectance", "count", MeasurementValueDomain::Native,
                             MeasurementSampleKind::GridSample, 16};
    range->confidenceField.displayName = "Quality";
    const std::uint8_t validity[]{1, 0, 1, 1};
    const std::uint16_t intensity[]{25, 0, 40, 66};
    const std::uint8_t intensityValidity[]{1, 1, 0, 1};
    const double confidence[]{.25, .5, .75, 1.};
    const std::uint8_t confidenceValidity[]{0, 1, 1, 1};
    // Samples that exist are added as they are; others are written into the memory of the frame.
    range.addValidity(range->z, validity);
    range.addIntensity(intensity);
    range->intensity.scale = 0.5;
    range.addValidity(range->intensity, intensityValidity);
    const auto confidenceSamples = range.addConfidence<double>();
    range.addValidity(range->confidence, confidenceValidity);
    if (!range) return false;
    for (int row = 0; row < 2; ++row) std::copy_n(confidence + row * 2, 2, confidenceSamples.row(row));
    auto result = builder.publish();
    if (!result) return false;
    output = std::move(result).value();
    return true;
}

// A separately compiled source-SDK producer returns complete ordinary raster
// storage; absence and the explicitly reported coverage states are metadata,
// never inferred from the sample bytes.
bool produceCoverageSourceImages(GraphicsFrame& output)
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    const std::uint8_t rows[]{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
    const std::uint8_t crop[]{0, 42, 6, 7};
    const std::uint8_t unknownSamples[]{0, 12, 3, 4};
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTL, 0x01080001U, 4U, {}};
    layout.extent = GraphicsSampleExtent{5U, 2U};
    layout.source.sourceId = 0U;
    layout.parts.resize(1U);
    auto& part = layout.parts.front();
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
    part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
    part.source.partId = 0U;
    part.source.reportedXOffset = 0U;
    part.source.reportedXPadding = 1U;

    GraphicsFrameBuilder builder;
    const auto original = builder.addSourceComponent("reported", layout, {{rows, sizeof(rows)}});
    original.capture().attributes.setInteger("Synthetic.CoverageSource", 0);
    original.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
        {0, 0, 2, 2, State::Measured},
        {2, 0, 1, 2, State::Unavailable},
        {3, 0, 1, 1, State::Unknown}}};
    builder.addImage("reported-image", original);

    // A crop of the two measured columns has its own samples and its own complete grid.
    const auto derived = builder.addImage("measured-crop",
        GraphicsImageSource{crop, 2, 2, GraphicsPixelFormat::Mono8, 2, sizeof(crop)});
    derived.descriptor().derivedFromSources.push_back({"reported", 0U});
    derived.descriptor().rasterCoverage =
        GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};

    const auto unknown = builder.addImage("explicit-unknown",
        GraphicsImageSource{unknownSamples, 2, 2, GraphicsPixelFormat::Mono8, 2, sizeof(unknownSamples)});
    unknown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};

    // Same complete source shape and ordinary bytes, but no coverage report.
    builder.addImage("unreported-image", builder.addSourceComponent("unreported", layout, {{rows, sizeof(rows)}}));
    auto result = builder.publish();
    if (!result) return false;
    output = std::move(result).value();
    return true;
}


// An installed source SDK can author a calibrated image and an independent measured height grid without Qt.
GraphicsResult<GraphicsFrame> producePlanarGridFrame()
{
    const std::uint8_t pixels[]{0,17,30,40};
    const std::int16_t heights[]{1,-32768,2,3};
    GraphicsFrameBuilder builder;
    builder.addImage("calibrated",{pixels,2,2,GraphicsPixelFormat::Mono8})
        .setPhysicalGrid({{10,-5},{.02,.01},{-.01,.03},GraphicsLengthUnit::Millimeter},"stage-A");
    auto range=builder.addRange("height",2,2);
    range.addZ(heights);
    range->z.scale=.5;
    range->z.offset=10;
    range->z.invalidValue=-32768;
    range->lengthUnit=GraphicsLengthUnit::Micrometer;
    range->xyCoordinateMode=RangeFrameXYCoordinateMode::AffinePhysical;
    range->xScale=2; range->yScale=3; range->xRowStep=.5;
    range->rangeField={"height","Height","um",MeasurementValueDomain::Calibrated,MeasurementSampleKind::GridSample,16};
    return builder.publish();
}
