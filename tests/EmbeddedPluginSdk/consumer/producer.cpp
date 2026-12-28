#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstring>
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
    source.format = GraphicsImagePixelFormat::Mono8;
    source.stride = 3;
    source.bytes = sizeof(rows);

    GraphicsFrameBuilder builder;
    builder.addImage("image", source);
    auto range = builder.addRange("range", 3, 2, GraphicsRangeChannel::ValidMask);
    range->zScale = 0.5;
    range.capture().attributes.setReal(GraphicsAttributeName::ExposureTime, 1500.0, "us");
    auto cloud = builder.addPointCloud("cloud", 2, GraphicsPointCloudChannel::Rgb);
    auto surface = builder.addSurface("surface", 3, 1);
    if (range && cloud && surface)
    {
        std::fill_n(range.z(), 6, 4.0F);
        std::fill_n(range.validMask(), 6, std::uint8_t{1});
        std::fill_n(cloud.xyz(), 6, 7.0F);
        std::fill_n(cloud.rgb(), 6, std::uint8_t{8});
        const float corners[]{0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
        std::copy_n(corners, 9, surface.xyz());
        for (std::uint32_t i = 0; i != 3; ++i) surface.triangles()[i] = i;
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

// A source view is selected by its actual standard layout, not a private format ID.
bool canPublishStandardSourceView()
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
    if (!graphicsSourceCanAliasImage(layout, 0U, sizeof(bytes))) return false;
    GraphicsFrameBuilder builder;
    builder.addSourceComponent("original", layout, {{bytes, sizeof(bytes)}});
    const auto view = builder.addSourceImageView("view", "original", 0U);
    if (view.data()) return false;
    const auto frame = builder.publish();
    if (!frame) return false;
    const auto& image = frame.value().firstImage()->payload;
    const auto& original = frame.value().firstSourceComponent()->payload;
    if (image.pixelFormat != GraphicsImagePixelFormat::Mono12 || image.packing != GraphicsImagePacking::Packed
        || image.stride != 4 || image.data() != original.partBytes[0].data()
        || original.layout.format != layout.format || !std::equal(bytes, bytes + sizeof(bytes), image.pixels.begin()))
        return false;

    // A documented layout equivalent does not replace a vendor report,
    // and a second readable source can have no reported numeric format.
    const GraphicsFormatIdentity reported{GraphicsFormatAuthority::Vendor, 0U, std::nullopt, "Example SDK"};
    const GraphicsFormatIdentity standard{GraphicsFormatAuthority::Pfnc, 0x010C0047U, std::nullopt, {}};
    layout.format = reported;
    layout.standardLayoutFormat = standard;
    GraphicsSampleComponentLayout unreported;
    unreported.parts.resize(1U);
    GraphicsFrameBuilder next;
    next.addSourceComponent("unreported", unreported, {{bytes, sizeof(bytes)}});
    next.addSourceComponent("vendor", layout, {{bytes, sizeof(bytes)}});
    if (graphicsSourceCanAliasImage(unreported, 0U, sizeof(bytes))
        || !graphicsSourceCanAliasImage(layout, 0U, sizeof(bytes))) return false;
    next.addSourceImageView("view", "vendor", 0U);
    const auto result = next.publish();
    if (!result || result.value().sourceComponents().size() != 2U) return false;
    const auto sources = result.value().sourceComponents();
    return !sources[0].payload.layout.format && !sources[0].payload.layout.standardLayoutFormat
        && sources[1].payload.layout.format == reported && sources[1].payload.layout.standardLayoutFormat == standard
        && result.value().firstImage()->payload.data() == sources[1].payload.partBytes[0].data();
}


// This consumer is built from the relocated public source SDK, not GE's
// internal assembler headers. Return an ordinary physical Range whose Z view
// shares a canonical native Float32 original owned by the published frame.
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
    if (!graphicsSourceCanAliasRangeZ(layout, 0U, sizeof(z))) return false;

    GraphicsFrameBuilder builder;
    const auto original = builder.addSourceComponent("height", layout, {{z, sizeof(z)}});
    original.capture().attributes.setReal("Synthetic.CalibrationOffset", -5.,
        unit == GraphicsLengthUnit::Micrometer ? "um" : "");
    original.capture().attributes.setInteger("Synthetic.ComponentId", 0);
    original.capture().attributes.setBoolean("Synthetic.Calibrated", true);
    original.capture().attributes.setText("Synthetic.Source", "native height");

    const auto range = builder.addSourceRangeView("affine", "height", 0U,
        GraphicsRangeChannel::ValidMask | GraphicsRangeChannel::Intensity
        | GraphicsRangeChannel::IntensityValidMask | GraphicsRangeChannel::Confidence
        | GraphicsRangeChannel::ConfidenceValidMask | GraphicsRangeChannel::RangeRaw);
    range->xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
    range->lengthUnit = unit;
    range->xOffset = 100.000001;
    range->yOffset = -20.25;
    // Two orthogonal, oriented basis vectors with length 5 and 10.
    range->xScale = 3.; range->yColumnStep = 4.;
    range->xRowStep = -8.; range->yScale = 6.;
    range->zScale = 2.5; range->zOffset = -5.;
    range->intensityField = {"reflectance", "Reflectance", "count", MeasurementValueDomain::Native,
                             MeasurementSampleKind::GridSample, 16};
    range->confidenceField.displayName = "Quality";
    if (range.z() != nullptr || !range) return false;
    const std::uint8_t validity[]{1, 0, 1, 1};
    const float intensity[]{12.5F, 0.F, 20.25F, 33.F};
    const std::uint8_t intensityValidity[]{1, 1, 0, 1};
    const float confidence[]{.25F, .5F, .75F, 1.F};
    const std::uint8_t confidenceValidity[]{0, 1, 1, 1};
    const std::uint16_t raw[]{100, 200, 300, 400};
    if (!range.validMask() || !range.intensity() || !range.intensityValidMask()
        || !range.confidence() || !range.confidenceValidMask() || !range.rangeRaw()) return false;
    std::copy_n(validity, 4, range.validMask());
    std::copy_n(intensity, 4, range.intensity());
    std::copy_n(intensityValidity, 4, range.intensityValidMask());
    std::copy_n(confidence, 4, range.confidence());
    std::copy_n(confidenceValidity, 4, range.confidenceValidMask());
    std::copy_n(raw, 4, range.rangeRaw());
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
    builder.addSourceImageView("reported-alias", "reported", 0U);

    // A crop of the two measured columns has its own explicit complete grid.
    // It is not an alias of the original five-column raster.
    const auto derived = builder.addImage("measured-crop",
        GraphicsImageSource{crop, 2, 2, GraphicsImagePixelFormat::Mono8, 2, sizeof(crop)});
    derived.descriptor().derivedFromSources.push_back({"reported", 0U});
    derived.descriptor().rasterCoverage =
        GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};

    const auto unknown = builder.addImage("explicit-unknown",
        GraphicsImageSource{unknownSamples, 2, 2, GraphicsImagePixelFormat::Mono8, 2, sizeof(unknownSamples)});
    unknown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};

    // Same complete source shape and ordinary bytes, but no coverage report.
    builder.addSourceComponent("unreported", layout, {{rows, sizeof(rows)}});
    builder.addSourceImageView("unreported-alias", "unreported", 0U);
    auto result = builder.publish();
    if (!result) return false;
    output = std::move(result).value();
    return true;
}
