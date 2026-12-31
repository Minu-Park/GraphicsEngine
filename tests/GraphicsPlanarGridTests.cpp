// Ordinary public contract tests; no Qt, proprietary SDK or renderer.
#ifdef NDEBUG
#undef NDEBUG
#endif

// The length-unit header has to stand on its own.
#include <GraphicsEngine/frame/GraphicsLengthUnit.h>
static_assert(static_cast<unsigned>(GraphicsLengthUnit::Millimeter) == 0U);
static_assert(static_cast<unsigned>(GraphicsLengthUnit::Micrometer) == 1U);
static_assert(static_cast<unsigned>(GraphicsLengthUnit::Nanometer) == 2U);
static_assert(static_cast<unsigned>(GraphicsLengthUnit::Unspecified) == 3U);
#include <GraphicsEngine/GraphicsFrame.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <type_traits>

namespace
{
using Grid = GraphicsPlanarGrid;
using Unit = GraphicsLengthUnit;
using Point = Grid::Point;
using Mode = RangeFrameXYCoordinateMode;
using State = GraphicsRasterSampleCoverage;
using Report = GraphicsRasterCoverageReport;
using Regions = std::vector<GraphicsRasterCoverageRegion>;
static_assert(std::is_aggregate_v<Grid> && std::is_aggregate_v<GraphicsImage>);

bool almost(double a, double b, double tolerance = 1e-12)
{
    return std::abs(a-b) <= tolerance * (std::max)(1.0, std::abs(b));
}
void expectPoint(const std::optional<Point>& actual, const Point& expected)
{
    assert(actual && almost((*actual)[0], expected[0]) && almost((*actual)[1], expected[1]));
}

Grid grid()
{
    return {{10.0, -5.0}, {0.02, 0.01}, {-0.01, 0.03}, Unit::Millimeter};
}

void basisAndCoordinates()
{
    const double tolerance = 64.0 * std::numeric_limits<double>::epsilon();
    assert(tolerance == graphics_frame_detail::kPlanarCollinearityTolerance);
    const auto check = [](const Point& c, const Point& r, const bool valid) {
        const Grid g{{0,0}, c, r, Unit::Millimeter};
        RangeFrame range;
        range.xyCoordinateMode = Mode::AffinePhysical;
        range.xScale = c[0]; range.yColumnStep = c[1];
        range.xRowStep = r[0]; range.yScale = r[1];
        assert(g.isValid() == valid && range.hasAffinePhysicalXY() == valid);
    };
    check({.001,.003}, {.003,.009}, false);  // previously admitted by the unnormalized determinant
    for (const double a : {1e-200, 1e-100, .001, 1.0, 1e100, 1e200})
        for (const double b : {1e-90, .003, 1.0, 1e90}) {
            check({a, 3*a}, {b, 3*b}, false);
            check({-a, -3*a}, {b, 3*b}, false);
        }
    check({1,0}, {1,tolerance}, false);
    check({1,0}, {1,std::nextafter(tolerance, 0.0)}, false);
    check({1,0}, {1,std::nextafter(tolerance, 1.0)}, true);
    check({1e300,0}, {0,1e-300}, true);
    check({0,1e-300}, {-1e300,0}, true);
    check({0,1e300}, {1e300,0}, true);
    check({1e-300,0}, {0,1e-300}, true);
    check({0,0}, {0,1}, false);
    check({1,0}, {0,std::numeric_limits<double>::infinity()}, false);
    assert(!Grid{}.isValid());
    Grid noUnit = grid(); noUnit.lengthUnit = Unit::Unspecified;
    assert(!noUnit.isValid() && !noUnit.reindexed({0,0},{1,0},{0,1}));
    Grid unknown = grid(); unknown.lengthUnit = static_cast<Unit>(77);
    assert(!unknown.isValid());
    Grid nonfiniteOrigin = grid();
    nonfiniteOrigin.origin[0] = std::numeric_limits<double>::infinity();
    assert(!nonfiniteOrigin.isValid());
    for (const bool noncollinear : {false,true})
    {
        const float z[]{1,2,3,4};
        GraphicsFrameBuilder builder;
        auto range=builder.addRange("range",2,2);
        range.addZ(z);
        range->lengthUnit=Unit::Millimeter;
        range->xyCoordinateMode=Mode::AffinePhysical;
        range->xScale=noncollinear ? 1e300 : .001;
        range->yColumnStep=noncollinear ? 0.0 : .003;
        range->xRowStep=noncollinear ? 0.0 : .003;
        range->yScale=noncollinear ? 1e-300 : .009;
        const auto frame=builder.publish();
        assert(static_cast<bool>(frame)==noncollinear);
        if (noncollinear) assert(rangeHeightView(frame.value(),"range")->physicalGrid()->isValid());
    }

    const Grid axis{{123,456},{.02,0},{0,.03},Unit::Millimeter};
    assert(almost(*axis.distance({0,0},{100,0}),2.0));
    assert(almost(*axis.area(100),.06));
    const Grid g = grid();
    expectPoint(g.physicalAt({3,4}), {10.02,-4.85});
    expectPoint(g.pixelAt(*g.physicalAt({3,4})), {3,4});
    assert(almost(*g.area(100), .07));
    assert(almost(*g.distance({0,0},{3,4}),std::hypot(.02,.15)));
    const Grid mirror{{0,0},{-2,1},{1,3},Unit::Micrometer};
    expectPoint(mirror.pixelAt(*mirror.physicalAt({-2.25,4.5})), {-2.25,4.5});
    assert(almost(*mirror.area(),7.0));
    const Grid anisotropic{{0,0},{1e300,0},{0,1e-300},Unit::Nanometer};
    assert(almost(*anisotropic.area(),1.0));
    expectPoint(anisotropic.pixelAt(*anisotropic.physicalAt({2,3})), {2,3});
    assert(!anisotropic.physicalAt({1e100,0}));
    const Grid cancellation{{-1e300,0},{1e300,0},{1,1},Unit::Millimeter};
    expectPoint(cancellation.physicalAt({1,1}),{1,1});
    expectPoint(cancellation.pixelAt({1,1}),{1,1});
    const Grid huge{{0,0},{1e300,0},{0,1e300},Unit::Millimeter};
    assert(huge.isValid() && !huge.area());
    const Grid tiny{{0,0},{1e-300,0},{0,1e-300},Unit::Millimeter};
    assert(tiny.isValid() && !tiny.area());
    const Grid distant{{1e16,1e16},{1e-6,0},{0,1e-6},Unit::Millimeter};
    assert(almost(*distant.distance({0,0},{100,0}), 1e-4));
    expectPoint(g.reindexed({4,2},{1,0},{0,1})->physicalAt({2,1}), *g.physicalAt({6,3}));
    expectPoint(g.reindexed({7,0},{-1,0},{0,1})->physicalAt({2,1}), *g.physicalAt({5,1}));
    expectPoint(g.reindexed({0,0},{0,1},{1,0})->physicalAt({2,1}), *g.physicalAt({1,2}));
}

GraphicsFrame makeImage(const std::optional<Grid>& calibration, const std::string& reference = {})
{
    const std::uint8_t pixels[]{0,20,40,60};
    GraphicsFrameBuilder builder;
    auto image = builder.addImage("image", {pixels, 2, 2, GraphicsPixelFormat::Mono8});
    image->physicalGrid = calibration;
    image->physicalGridReferenceId = reference;
    return builder.publish().value();
}

void imagesAndEditing()
{
    const std::string reference(90U,'r');
    auto original = makeImage(grid(), reference);
    auto effective = effectiveImageGrid(original,"image");
    assert(effective && effective->provenance == GraphicsImageGridProvenance::ExplicitImage
        && effective->referenceId == reference && effective->resourceId == "image");
    expectPoint(effective->grid.physicalAt({1,1}),*grid().physicalAt({1,1}));
    assert(!effectiveImageGrid(original,"other"));

    GraphicsFrameBuilder edit(original);
    auto samples = edit.edit<std::uint8_t>(original.firstImage()->payload);
    assert(samples.data());
    samples.data()[1] = 99;
    const auto changed = edit.publish().value();
    assert(changed.firstImage()->payload.physicalGridReferenceId == reference);
    expectPoint(changed.firstImage()->payload.physicalGrid->physicalAt({1,1}), *grid().physicalAt({1,1}));
    assert(changed.read(changed.firstImage()->payload.channels[0]).value(1,0) == 99);
    assert(original.read(original.firstImage()->payload.channels[0]).value(1,0) == 20);

    GraphicsFrameBuilder flipped(changed);
    flipped.image("image").setPhysicalGrid(*grid().reindexed({1,0},{-1,0},{0,1}), reference);
    auto transformed = flipped.publish().value();
    expectPoint(transformed.firstImage()->payload.physicalGrid->physicalAt({0,0}),*grid().physicalAt({1,0}));
    GraphicsFrameBuilder clear(transformed);
    const auto oldCapacity = clear.image("image")->physicalGridReferenceId.capacity();
    clear.image("image").clearPhysicalGrid();
    assert(clear.image("image")->physicalGridReferenceId.capacity() == oldCapacity);
    const auto cleared = clear.publish().value();
    assert(!cleared.firstImage()->payload.physicalGrid && cleared.firstImage()->payload.physicalGridReferenceId.empty());
    assert(!effectiveImageGrid(cleared,"image"));

    const auto orphan = makeImage(std::nullopt,std::string(1,char(0xff)));
    assert(orphan.firstImage()->payload.physicalGridReferenceId.empty());
    for (const auto& invalid : {Grid{}, Grid{{0,0},{1,0},{0,1},Unit::Unspecified}, Grid{{0,0},{1,2},{2,4},Unit::Millimeter}})
    {
        const std::uint8_t p[]{1};
        GraphicsFrameBuilder b;
        b.addImage("image",{p,1,1,GraphicsPixelFormat::Mono8}).setPhysicalGrid(invalid);
        assert(!b.publish());
    }
    {
        const std::uint8_t p[]{1};
        GraphicsFrameBuilder b;
        b.addImage("image",{p,1,1,GraphicsPixelFormat::Mono8}).setPhysicalGrid(grid(), std::string(1,char(0xff)));
        assert(!b.publish());
    }

    using namespace graphics_frame_detail;
    auto ctx = GraphicsFrameContext::local().withContentPool(GraphicsFrameContentPool::create(1U));
    std::size_t capacity = 0;
    for (int iteration = 0; iteration != 3; ++iteration)
    {
        const std::uint8_t values[]{1,2,3,4};
        GraphicsFrameBuilder builder(ctx);
        auto image = builder.addImage("image",{values,2,2,GraphicsPixelFormat::Mono8});
        if (iteration != 0) {
            assert(!image->physicalGrid && image->physicalGridReferenceId.empty());
            assert(image->physicalGridReferenceId.capacity() >= capacity);
        }
        image.setPhysicalGrid(grid(), reference);
        auto frame = builder.publish().value();
        capacity = frame.firstImage()->payload.physicalGridReferenceId.capacity();
        assert(capacity >= reference.size());
    }
    {
        GraphicsFrameBuilder revision(original,ctx);
        assert(revision.image("image")->physicalGridReferenceId == reference);
        assert(revision.image("image")->physicalGridReferenceId.capacity() >= capacity);
        const auto published=revision.publish().value();
        expectPoint(published.firstImage()->payload.physicalGrid->physicalAt({1,1}),*grid().physicalAt({1,1}));
    }
    assert(ctx.contentPool()->stats().createdSlots == 1U);
}

void registration()
{
    const std::uint8_t pixels[]{1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    const float z[]{1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    for (const auto mode : {Mode::UniformPhysical, Mode::AffinePhysical, Mode::PixelGrid, Mode::ExplicitXY})
        for (const auto unit : {Unit::Millimeter,Unit::Unspecified})
            for (const bool explicitImage : {false,true})
            for (const int size : {2,4})
            {
                GraphicsFrameBuilder b;
                auto range = b.addRange("range",4,4,"Range","group");
                range.addZ(z);
                range->lengthUnit=unit;
                if (mode == Mode::ExplicitXY) { range.addX(z); range.addY(z); }
                range->xyCoordinateMode=mode;
                if (mode != Mode::PixelGrid) { range->xOffset=10;range->yOffset=20;range->xScale=2;range->yScale=3; }
                range->xRowStep=mode==Mode::AffinePhysical ? .5 : 0.0;
                range->yColumnStep=mode==Mode::AffinePhysical ? .25 : 0.0;
                auto image = b.addImage("image",{pixels,size,size,GraphicsPixelFormat::Mono8},"Image","group");
                image.descriptor().registration=size==2 ? GraphicsImageRegistration::RegisteredToRange
                    : GraphicsImageRegistration::RangeRegisteredToImage;
                image.descriptor().registeredResourceId="range";
                if (explicitImage) image.setPhysicalGrid(grid(),"other-reference");
                const auto published = b.publish();
                assert(published);
                const auto result = effectiveImageGrid(published.value(),"image");
                if (explicitImage) {
                    assert(result && result->provenance==GraphicsImageGridProvenance::ExplicitImage);
                    assert(result->referenceId=="other-reference");
                    expectPoint(result->grid.physicalAt({0,0}),grid().origin);
                } else if (unit==Unit::Millimeter && (mode==Mode::UniformPhysical || mode==Mode::AffinePhysical)) {
                    assert(result && result->provenance==GraphicsImageGridProvenance::RegisteredRange);
                    assert(result->resourceId=="range" && result->referenceId.empty());
                    const Grid expected{{10,20},{2,mode==Mode::AffinePhysical?.25:0},
                        {mode==Mode::AffinePhysical?.5:0,3},unit};
                    const double scale=4.0/size;
                    const double origin=.5*scale-.5;
                    expectPoint(result->grid.physicalAt({0,0}),*expected.physicalAt({origin,origin}));
                    expectPoint(result->grid.physicalAt({1,1}),*expected.physicalAt({origin+scale,origin+scale}));
                    expectPoint(result->grid.physicalAt({-.5,-.5}),*expected.physicalAt({-.5,-.5}));
                    expectPoint(result->grid.physicalAt({size-.5,size-.5}),*expected.physicalAt({3.5,3.5}));
                    assert(!published.value().firstImage()->payload.physicalGrid);
                } else assert(!result);
            }
}

void heightView()
{
    const std::int16_t z[]{1,-32768,2,3};
    const std::uint8_t validity[]{1,1,0,1};
    std::optional<GraphicsRangeHeightView> retained;
    const void* originalData = nullptr;
    for (const auto mode : {Mode::UniformPhysical,Mode::AffinePhysical,Mode::PixelGrid,Mode::ExplicitXY})
        for (const int coverage : {0,1,2,3,4})
        {
            GraphicsSampleComponentLayout layout;
            layout.extent=GraphicsSampleExtent{2,2U};
            const auto part = [](const std::uint64_t bits) {
                GraphicsSamplePartLayout p;
                p.kind=GraphicsSampleStorageKind::Raster;
                p.extent=GraphicsSampleExtent{2,2U};
                p.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,2*bits};
                return p;
            };
            layout.parts={part(16),part(8)};
            auto& channel=layout.channels.emplace_back();
            channel.role=GraphicsChannelRole::CoordinateC;
            channel.type=GraphicsSampleType::Signed;
            channel.bits=16;
            channel.position.emplace();
            channel.position->groupStepBits=16;
            channel.position->rowStepBits=32;
            channel.position->wordBits=16;
            channel.position->byteOrder=graphics_channel_detail::littleEndianHost()
                ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
            auto& mask=layout.channels.emplace_back();
            mask.role=GraphicsChannelRole::Validity;
            mask.type=GraphicsSampleType::Unsigned;
            mask.bits=8; mask.position.emplace();
            mask.position->part=1; mask.position->groupStepBits=8; mask.position->rowStepBits=16;
            GraphicsFrameBuilder b;
            auto source=b.addSourceComponent("source",layout,{{z,sizeof(z)},{validity,sizeof(validity)}});
            if (coverage != 0)
                source.descriptor().rasterCoverage=Report{coverage==4 ? std::nullopt : std::optional<std::uint32_t>(coverage==3 ? 1U : 0U),
                    GraphicsCompleteRasterCoverage{}};
            auto range=b.addRange("height",2,2);
            range->z.samples=source.channel(0);
            range->z.validity=source.channel(1);
            range->z.scale=.5;range->z.offset=10;range->z.invalidValue=-32768;
            range->lengthUnit=Unit::Millimeter;
            range->rangeField={"height","Height","mm",MeasurementValueDomain::Calibrated,MeasurementSampleKind::GridSample,16};
            if (mode==Mode::ExplicitXY) {
                const double x[]{1,2,3,4}, y[]{2,3,4,5};
                // Inputs must survive publication. The writable samples are populated below instead.
                auto sx=range.addX<double>(), sy=range.addY<double>();
                std::copy(x,x+4,sx.data()); std::copy(y,y+4,sy.data());
            }
            range->xyCoordinateMode=mode;
            if (mode==Mode::AffinePhysical) range->xRowStep=.5;
            if (coverage==2) range.descriptor().rasterCoverage=Report{std::nullopt,Regions{{0,0,1,1,State::Unknown}}};
            const auto frame=b.publish().value();
            assert(!rangeHeightView(frame,"source") && !rangeHeightView(frame,"missing"));
            retained=rangeHeightView(frame,"height");
            assert(retained && retained->width()==2 && retained->height()==2
                && retained->lengthUnit()==Unit::Millimeter && retained->measurement().id=="height");
            assert(retained->physicalGrid().has_value()==(mode==Mode::UniformPhysical||mode==Mode::AffinePhysical));
            const auto reader=retained->read();
            originalData=frame.firstSourceComponent()->payload.partBytes[0].data();
            assert(reader.samples().view<std::int16_t>()->data==originalData);
            assert(reader.samples().exactValue(0,0)==GraphicsNumber(1)
                && reader.samples().exactValue(1,0)==GraphicsNumber(-32768));
            assert(reader.physical(0,0)==10.5 && !reader.physical(1,0) && !reader.physical(0,1)
                && reader.physical(1,1)==11.5);
            const auto report=retained->rasterCoverage();
            if (coverage==1 || coverage==4) assert(report && report->resourceId=="source");
            else if (coverage==2) assert(report && report->resourceId=="height");
            else assert(!report);
        }
    assert(retained->read().samples().view<std::int16_t>()->data==originalData);
    assert(retained->read().physical(0,0)==10.5);
}
void heightCoverageRequiresSameRaster()
{
    // Two shared-column native heights, not four independent measurements. The source-part report
    // describes its own smaller raster, not the full Range grid that references the repeated codes.
    const std::int16_t z[]{1,2};
    const std::uint8_t auxiliary[]{10,20,30,40};
    GraphicsSampleComponentLayout layout;
    layout.extent=GraphicsSampleExtent{2,2U};
    auto& part=layout.parts.emplace_back();
    part.kind=GraphicsSampleStorageKind::Raster;
    part.extent=GraphicsSampleExtent{1,2U};
    part.raster=GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded,16U};
    auto fullGridPart=part;
    fullGridPart.extent=layout.extent;
    layout.parts.push_back(fullGridPart);
    auto& channel=layout.channels.emplace_back();
    channel.role=GraphicsChannelRole::CoordinateC;
    channel.type=GraphicsSampleType::Signed;
    channel.bits=16; channel.columnsPerSample=2;
    channel.position.emplace();
    channel.position->groupStepBits=16; channel.position->rowStepBits=16; channel.position->wordBits=16;
    channel.position->byteOrder=graphics_channel_detail::littleEndianHost()
        ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    GraphicsFrameBuilder builder;
    auto source=builder.addSourceComponent("low-resolution",layout,{{z,sizeof(z)},{auxiliary,sizeof(auxiliary)}});
    source.descriptor().rasterCoverage=Report{0U,GraphicsCompleteRasterCoverage{}};
    auto range=builder.addRange("range",2,2);
    range->z.samples=source.channel(0);
    range->xyCoordinateMode=Mode::UniformPhysical;
    const auto frame=builder.publish().value();
    auto view=rangeHeightView(frame,"range");
    assert(view && !view->physicalGrid() && view->read().physical(0,0)==1.0
        && view->read().physical(1,0)==1.0 && !view->rasterCoverage());
}

} // namespace

void runPlanarGridContractTests()
{
    basisAndCoordinates();
    imagesAndEditing();
    registration();
    heightView();
    heightCoverageRequiresSameRaster();
    std::puts("Planar grid, edit, same-view registration and retained Range height view: passed.");
}
