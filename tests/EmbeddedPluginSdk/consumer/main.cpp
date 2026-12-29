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
bool canDescribeStandardSampleLayout();
bool canPublishStandardSourceView();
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

static int verifyCoverageSourceImages()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;
    GraphicsFrame frame;
    // The producer's local arrays and builder are gone. Read only the
    // published public frame and its explicit metadata.
    EXPECT(produceCoverageSourceImages(frame));
    EXPECT(frame.isValid() && frame.sourceComponents().size() == 2U && frame.images().size() == 4U);
    const auto& reported = frame.sourceComponents()[0];
    const auto& alias = frame.images()[0];
    const auto& crop = frame.images()[1];
    const auto& unknown = frame.images()[2];
    const auto& unreported = frame.sourceComponents()[1];
    const auto& unreportedAlias = frame.images()[3];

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
    EXPECT(reported.descriptor.id == "reported" && alias.descriptor.id == "reported-alias");
    EXPECT(unreported.descriptor.id == "unreported" && unreportedAlias.descriptor.id == "unreported-alias");
    EXPECT(alias.payload.width == 5 && alias.payload.height == 2 && alias.payload.stride == 6);
    EXPECT(alias.payload.pixelFormat == GraphicsImagePixelFormat::Mono8);
    EXPECT(alias.payload.data() == reported.payload.partBytes.front().data());
    EXPECT(unreportedAlias.payload.data() == unreported.payload.partBytes.front().data());
    EXPECT(alias.descriptor.sampleAliases.size() == 1U && !alias.descriptor.rasterCoverage);
    EXPECT(alias.descriptor.sampleAliases.front().sourceComponentId == reported.descriptor.id
        && alias.descriptor.sampleAliases.front().partIndex == 0U);
    const auto* attr = reported.descriptor.capture.attributes.find("Synthetic.CoverageSource");
    EXPECT(attr && attr->type == GraphicsAttributeType::Integer && attr->integer == 0);

    const auto declared = frame.imageRasterCoverage(alias.descriptor.id);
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
    EXPECT(crop.descriptor.sampleAliases.empty() && crop.descriptor.derivedFromSources.size() == 1U);
    EXPECT(crop.descriptor.derivedFromSources.front().sourceComponentId == reported.descriptor.id
        && crop.descriptor.derivedFromSources.front().partIndex == 0U);
    EXPECT(crop.payload.data() != reported.payload.partBytes.front().data());
    const std::uint8_t expectedCrop[]{0, 42, 6, 7};
    EXPECT(crop.payload.pixels.size() == sizeof(expectedCrop));
    EXPECT(std::equal(std::begin(expectedCrop), std::end(expectedCrop), crop.payload.pixels.begin()));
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
    EXPECT(!unreported.descriptor.rasterCoverage && !unreportedAlias.descriptor.rasterCoverage);
    EXPECT(!frame.imageRasterCoverage(unreportedAlias.descriptor.id));
    return EXIT_SUCCESS;
}

int main(int argc, char* argv[])
{
    // Allow a focused positive installed-SDK preflight. The existing default
    // consumer still exercises every old case and this new fixture.
    if (argc == 2 && std::strcmp(argv[1], "--coverage-positive") == 0)
        return verifyCoverageSourceImages();
    const auto affine = verifyAffineSourceRange();
    if (affine != EXIT_SUCCESS || (argc == 2 && std::strcmp(argv[1], "--affine-positive") == 0))
        return affine;
    const auto coverage = verifyCoverageSourceImages();
    if (coverage != EXIT_SUCCESS) return coverage;
    EXPECT(canDescribeStandardSampleLayout());
    EXPECT(canPublishStandardSourceView());
    const auto result = produceFrame();
    EXPECT(result);
    const GraphicsFrame& frame = result.value();
    EXPECT(frame.images().size() == 1 && frame.ranges().size() == 1);
    EXPECT(frame.pointClouds().size() == 1 && frame.surfaces().size() == 1);

    const GraphicsImage& image = frame.images()[0].payload;
    EXPECT(image.width == 2 && image.height == 2 && image.stride == 2);
    EXPECT(image.data()[0] == 1 && image.data()[1] == 2 && image.data()[2] == 3 && image.data()[3] == 4);

    const auto& range = frame.ranges()[0];
    EXPECT(range.descriptor.id == "range" && range.payload.isValid());
    const auto heights = frame.read(range.payload.z);
    EXPECT(heights && heights.physical(2, 1) == 2.0 && heights.value(0, 1) == 4.0 && !heights.physical(0, 1));
    EXPECT(!range.descriptor.capture.attributes.empty());

    EXPECT(frame.pointClouds()[0].payload.xyz[5] == 7.0F && frame.pointClouds()[0].payload.rgb[5] == 8);
    EXPECT(frame.surfaces()[0].payload.triangles[2] == 2U);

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
