#include <GraphicsEngine/frame/GraphicsLengthUnit.h>
#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

GraphicsResult<GraphicsFrame> produceFrame();
GraphicsResult<GraphicsFrame> producePlanarGridFrame();
bool canDescribeStandardSampleLayout();
bool canShowSourceComponent();
bool produceAffineSourceRange(GraphicsLengthUnit unit, GraphicsFrame& output);
bool produceCoverageSourceImages(GraphicsFrame& output);

#define EXPECT(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
            return EXIT_FAILURE; \
        } \
    } while (false)

static int verifyAffineSourceRange()
{
    for (const auto unit : {GraphicsLengthUnit::Micrometer, GraphicsLengthUnit::Unspecified})
    {
        GraphicsFrame frame;
        // Producer-owned local arrays are gone after this call. Inspect the
        // exact published original bytes and the Range that refers to them.
        EXPECT(produceAffineSourceRange(unit, frame));
        EXPECT(frame.isValid() && frame.sourceComponents().size() == 2U && frame.ranges().size() == 1U);
        const auto& source = *frame.firstSourceComponent();
        const auto& resource = *frame.firstRange();
        const auto& geometry = resource.payload;
        const auto& original = source.payload;
        const GraphicsFormatIdentity expectedFormat{GraphicsFormatAuthority::GenTL, 0x012000BFU, 4U, {}};
        EXPECT(source.descriptor.id == "height" && resource.descriptor.id == "affine");
        EXPECT(original.layout.format == expectedFormat && !original.layout.standardLayoutFormat);
        EXPECT(original.layout.source.sourceId == 0U && original.layout.source.regionId == 7U);
        EXPECT(original.layout.parts.size() == 1U && original.partBytes.size() == 1U);
        const auto& part = original.layout.parts.front();
        EXPECT(part.source.partId == 0U && part.source.reportedXOffset == 0U && !part.source.reportedYOffset);
        EXPECT(part.raster && part.raster->rowStrideBits == 64U && part.rowStartBit(1U) == 64U);
        EXPECT(geometry.z.samples == (GraphicsChannelRef{"height", 0U}));
        // The samples that the producer added belong to one more component.
        const auto& added = frame.sourceComponents()[1];
        EXPECT(geometry.z.validity.componentId == added.descriptor.id && geometry.confidence.samples.componentId == added.descriptor.id);
        EXPECT(geometry.width == 2 && geometry.height == 2 && geometry.hasAffinePhysicalXY());
        EXPECT(geometry.lengthUnit == unit && !geometry.x && !geometry.y && !geometry.color);
        EXPECT(geometry.xOffset == 100.000001 && geometry.yOffset == -20.25);
        EXPECT(geometry.xScale == 3. && geometry.yColumnStep == 4.
            && geometry.xRowStep == -8. && geometry.yScale == 6.);
        EXPECT(geometry.z.scale == 2.5 && geometry.z.offset == -5. && !geometry.z.invalidValue);
        EXPECT(original.partBytes.front().size() == 4U * sizeof(float));

        const float z[]{10.F, 20.F, 30.F, 40.F};
        const double intensity[]{12.5, 0., 20., 33.};
        const double confidence[]{.25, .5, .75, 1.};
        const bool valid[]{true, false, true, true};
        const bool intensityValid[]{true, true, false, true};
        const bool confidenceValid[]{false, true, true, true};
        const double calibratedZ[]{20., 45., 70., 95.};
        EXPECT(std::memcmp(original.partBytes.front().data(), z, sizeof(z)) == 0);
        // Every field is read the same way, whatever type its samples have.
        const auto heights = frame.read(geometry.z);
        const auto intensities = frame.read(geometry.intensity);
        const auto confidences = frame.read(geometry.confidence);
        EXPECT(heights && intensities && confidences && heights.width() == 2 && heights.height() == 2);
        EXPECT(intensities.samples().view<std::uint16_t>() && confidences.samples().view<double>());
        for (int i = 0; i < 4; ++i)
        {
            const int column = i % 2, row = i / 2;
            const auto is = [&](const GraphicsFieldReader& field, const bool isValid, const double expected) {
                const auto value = field.physical(column, row);
                return isValid ? value && *value == expected : !value;
            };
            EXPECT(heights.value(column, row) == static_cast<double>(z[i]));
            EXPECT(is(heights, valid[i], calibratedZ[i]));
            EXPECT(is(intensities, intensityValid[i], intensity[i]));
            EXPECT(is(confidences, confidenceValid[i], confidence[i]));
        }
        int visits = 0;
        heights.visit([&](const auto& values) {
            ++visits;
            for (int i = 0; i < 4; ++i)
                if (valid[i] ? values(i % 2, i / 2) != calibratedZ[i] : !std::isnan(values(i % 2, i / 2))) visits = -10;
        });
        EXPECT(visits == 1);
        EXPECT(geometry.intensityField.id == "reflectance"
            && geometry.intensityField.displayName == "Reflectance"
            && geometry.intensityField.unitSymbol == "count" && geometry.intensityField.bitsPerSample == 16);
        EXPECT(geometry.confidenceField.displayName == "Quality");
        const auto& attributes = source.descriptor.capture.attributes;
        const auto* offset = attributes.find("Synthetic.CalibrationOffset");
        EXPECT(offset && offset->type == GraphicsAttributeType::Real && offset->real == -5.);
        EXPECT(offset->unit == (unit == GraphicsLengthUnit::Micrometer ? "um" : ""));
        const auto* component = attributes.find("Synthetic.ComponentId");
        EXPECT(component && component->type == GraphicsAttributeType::Integer && component->integer == 0);
        const auto* calibrated = attributes.find("Synthetic.Calibrated");
        EXPECT(calibrated && calibrated->type == GraphicsAttributeType::Boolean && calibrated->integer == 1);
        const auto* name = attributes.find("Synthetic.Source");
        EXPECT(name && name->type == GraphicsAttributeType::Text && name->text == "native height");
    }
    return EXIT_SUCCESS;
}

/** The component with the samples of an image, or null if its first channel names none. */
static const GraphicsSampleComponentResource* samplesOf(const GraphicsFrame& frame, const GraphicsImage& image)
{
    for (const auto& component : frame.sourceComponents())
        if (component.descriptor.id == image.channels[0].componentId) return &component;
    return nullptr;
}

static int verifyCoverageSourceImages()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    GraphicsFrame frame;
    // The producer's local arrays and builder are gone. Read only the
    // published public frame and its explicit metadata.
    EXPECT(produceCoverageSourceImages(frame));
    EXPECT(frame.isValid() && frame.sourceComponents().size() == 4U && frame.images().size() == 4U);
    const auto& reportedImage = frame.images()[0];
    const auto& crop = frame.images()[1];
    const auto& unknown = frame.images()[2];
    const auto& unreportedImage = frame.images()[3];
    EXPECT(samplesOf(frame, reportedImage.payload) && samplesOf(frame, crop.payload)
        && samplesOf(frame, unreportedImage.payload));
    const auto& reported = *samplesOf(frame, reportedImage.payload);
    const auto& cropSamples = *samplesOf(frame, crop.payload);
    const auto& unreported = *samplesOf(frame, unreportedImage.payload);

    const GraphicsFormatIdentity expectedFormat{GraphicsFormatAuthority::GenTL, 0x01080001U, 4U, {}};
    const std::uint8_t expectedRows[]{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
    for (const auto* source : {&reported, &unreported})
    {
        EXPECT(source->payload.layout.format == expectedFormat && !source->payload.layout.standardLayoutFormat);
        EXPECT(source->payload.layout.source.sourceId == 0U);
        EXPECT(source->payload.layout.parts.size() == 1U && source->payload.partBytes.size() == 1U);
        const auto& part = source->payload.layout.parts.front();
        EXPECT(part.source.partId == 0U && part.source.reportedXOffset == 0U && !part.source.reportedYOffset);
        EXPECT(part.source.reportedXPadding == 1U);
        EXPECT(part.raster && part.raster->rowStrideBits == 48U);
        const auto& bytes = source->payload.partBytes.front();
        EXPECT(bytes.size() == sizeof(expectedRows));
        EXPECT(std::equal(std::begin(expectedRows), std::end(expectedRows), bytes.begin()));
    }
    EXPECT(reported.descriptor.id == "reported" && reportedImage.descriptor.id == "reported-image");
    EXPECT(unreported.descriptor.id == "unreported" && unreportedImage.descriptor.id == "unreported-image");
    EXPECT(reportedImage.payload.width == 5 && reportedImage.payload.height == 2 && !reportedImage.payload.channels[1]);
    const auto shown = frame.read(reportedImage.payload.channels[0]);
    EXPECT(shown && shown.isComplete() && shown.channel().bits == 8U);
    for (int row = 0; row < 2; ++row)
        for (int column = 0; column < 5; ++column) EXPECT(shown.value(column, row) == expectedRows[row * 6 + column]);
    EXPECT(!reportedImage.descriptor.rasterCoverage);
    const auto* attr = reported.descriptor.capture.attributes.find("Synthetic.CoverageSource");
    EXPECT(attr && attr->type == GraphicsAttributeType::Integer && attr->integer == 0);

    const auto declared = frame.imageRasterCoverage(reportedImage.descriptor.id);
    EXPECT(reported.descriptor.rasterCoverage && declared && declared->resourceId == reported.descriptor.id);
    EXPECT(declared->report == &*reported.descriptor.rasterCoverage && declared->report->sourcePartIndex == 0U);
    EXPECT(std::holds_alternative<Regions>(declared->report->coverage));
    const auto& regions = std::get<Regions>(declared->report->coverage);
    EXPECT(regions.size() == 3U);
    const std::array<State, 10> expected{
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown,
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown};
    for (std::uint64_t row = 0; row < 2U; ++row)
        for (std::uint64_t col = 0; col < 5U; ++col)
            EXPECT(graphicsRasterCoverageAt(declared->report->coverage, col, row) == expected[row * 5U + col]);

    // A crop is independently owned and has an explicit complete report of
    // its own smaller measured grid, not an implicit inheritance of raw coverage.
    EXPECT(crop.descriptor.id == "measured-crop" && crop.payload.width == 2 && crop.payload.height == 2);
    EXPECT(crop.descriptor.derivedFromSources.size() == 1U);
    EXPECT(crop.descriptor.derivedFromSources.front().sourceComponentId == reported.descriptor.id
        && crop.descriptor.derivedFromSources.front().partIndex == 0U);
    const std::uint8_t expectedCrop[]{0, 42, 6, 7};
    const auto& cropBytes = cropSamples.payload.partBytes.front();
    EXPECT(&cropSamples != &reported && cropBytes.data() != reported.payload.partBytes.front().data());
    EXPECT(cropBytes.size() == sizeof(expectedCrop));
    EXPECT(std::equal(std::begin(expectedCrop), std::end(expectedCrop), cropBytes.begin()));
    const auto complete = frame.imageRasterCoverage(crop.descriptor.id);
    EXPECT(crop.descriptor.rasterCoverage && complete && complete->resourceId == crop.descriptor.id);
    EXPECT(complete->report == &*crop.descriptor.rasterCoverage && !complete->report->sourcePartIndex);
    EXPECT(std::holds_alternative<GraphicsCompleteRasterCoverage>(complete->report->coverage));
    for (std::uint64_t row = 0; row < 2U; ++row)
        for (std::uint64_t col = 0; col < 2U; ++col)
            EXPECT(graphicsRasterCoverageAt(complete->report->coverage, col, row) == State::Measured);

    const auto unknownCoverage = frame.imageRasterCoverage(unknown.descriptor.id);
    EXPECT(unknown.descriptor.id == "explicit-unknown" && unknownCoverage && unknown.descriptor.rasterCoverage);
    EXPECT(unknownCoverage->resourceId == unknown.descriptor.id
        && unknownCoverage->report == &*unknown.descriptor.rasterCoverage);
    EXPECT(std::holds_alternative<Regions>(unknownCoverage->report->coverage));
    EXPECT(std::get<Regions>(unknownCoverage->report->coverage).empty());
    EXPECT(graphicsRasterCoverageAt(unknownCoverage->report->coverage, 0U, 0U) == State::Unknown);
    EXPECT(!unreported.descriptor.rasterCoverage && !unreportedImage.descriptor.rasterCoverage);
    EXPECT(!frame.imageRasterCoverage(unreportedImage.descriptor.id));
    return EXIT_SUCCESS;
}

static int verifyPlanarGridFrame()
{
    std::optional<GraphicsRangeHeightView> retained;
    {
        const auto produced=producePlanarGridFrame();
        EXPECT(produced);
        const auto& frame=produced.value();
        const auto grid=effectiveImageGrid(frame,"calibrated");
        EXPECT(grid && grid->referenceId=="stage-A" && grid->grid.lengthUnit==GraphicsLengthUnit::Millimeter);
        EXPECT(grid->grid.physicalAt({0,0})==GraphicsPlanarGrid::Point({10,-5}));
        EXPECT(std::abs(*grid->grid.distance({0,0},{100,0})-std::hypot(2.0,1.0))<1e-12);
        EXPECT(frame.read(frame.firstImage()->payload.channels[0]).value(0,0)==0.0);
        retained=rangeHeightView(frame,"height");
        EXPECT(retained && retained->measurement().id=="height");
    }
    EXPECT(retained->physicalGrid()->physicalAt({1,1})==GraphicsPlanarGrid::Point({2.5,3}));
    EXPECT(retained->read().samples().exactValue(1,0)==GraphicsNumber(-32768));
    EXPECT(retained->read().physical(0,0)==10.5 && !retained->read().physical(1,0));
    return EXIT_SUCCESS;
}

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--planar-grid-positive")
        return verifyPlanarGridFrame();
    // Allow a focused positive installed-SDK preflight. The existing default
    // consumer still exercises every old case and this new fixture.
    if (argc == 2 && std::strcmp(argv[1], "--coverage-positive") == 0)
        return verifyCoverageSourceImages();
    EXPECT(verifyPlanarGridFrame() == EXIT_SUCCESS);
    const auto affine = verifyAffineSourceRange();
    if (affine != EXIT_SUCCESS || (argc == 2 && std::strcmp(argv[1], "--affine-positive") == 0))
        return affine;
    const auto coverage = verifyCoverageSourceImages();
    if (coverage != EXIT_SUCCESS) return coverage;
    EXPECT(canDescribeStandardSampleLayout());
    EXPECT(canShowSourceComponent());
    const auto result = produceFrame();
    EXPECT(result);
    const GraphicsFrame& frame = result.value();
    EXPECT(frame.images().size() == 1 && frame.ranges().size() == 1);
    EXPECT(frame.pointClouds().size() == 1 && frame.surfaces().size() == 1);

    const GraphicsImage& image = frame.images()[0].payload;
    const auto pixels = frame.read(image.channels[0]);
    EXPECT(image.width == 2 && image.height == 2 && pixels && pixels.width() == 2 && pixels.height() == 2);
    EXPECT(pixels.value(0, 0) == 1.0 && pixels.value(1, 0) == 2.0 && pixels.value(0, 1) == 3.0 && pixels.value(1, 1) == 4.0);
    // The builder left out the padding of the rows when it copied them.
    const auto stored = pixels.view<std::uint8_t>();
    EXPECT(stored && stored->rowStep == 2);

    const auto& range = frame.ranges()[0];
    EXPECT(range.descriptor.id == "range" && range.payload.isValid());
    const auto heights = frame.read(range.payload.z);
    EXPECT(heights && heights.physical(2, 1) == 2.0 && heights.value(0, 1) == 4.0 && !heights.physical(0, 1));
    EXPECT(!range.descriptor.capture.attributes.empty());

    const PointCloudData& cloud = frame.pointClouds()[0].payload;
    EXPECT(frame.read(cloud.z).physical(1, 0) == 7.0 && frame.read(cloud.color.blue).value(1, 0) == 8.0);
    const SurfaceMeshData& surface = frame.surfaces()[0].payload;
    EXPECT(frame.read(surface.x).physical(1, 0) == 1.0 && frame.read(surface.triangles).value(2, 0) == 2.0);

    const float depth[]{1.0F, 2.0F};
    const auto single = GraphicsFrame::fromRange(depth, 2, 1);
    EXPECT(single && single.value().read(single.value().ranges()[0].payload.z).physical(1, 0) == 2.0);
    EXPECT(!GraphicsFrame::fromRange(nullptr, 2, 1));

    GraphicsFrameBuilder builder;
    auto* const reserved = builder.reserve(sizeof(depth));
    EXPECT(reserved);
    std::memcpy(reserved, depth, sizeof(depth));
    builder.addRange("source", 2, 1).addZ(reinterpret_cast<const float*>(reserved));
    const auto retained = builder.publish();
    EXPECT(retained && retained.value().read(retained.value().firstRange()->payload.z).physical(1, 0) == 2.0);
    EXPECT(retained.value().firstSourceComponent()->payload.partBytes[0].data() == reserved);
    return EXIT_SUCCESS;
}
