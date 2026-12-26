#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>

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
