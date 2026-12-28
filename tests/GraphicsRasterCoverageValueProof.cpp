// Local design proof, not a registered runtime integration test.
#include "GraphicsEngine/GraphicsFrame.h"
#include "data/detail/GraphicsRasterCoverageReadout.h"
#include "framerecord/GraphicsFrameRecord.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <optional>
#include <vector>

int main()
{
    using State = GraphicsRasterSampleCoverage;
    using Regions = std::vector<GraphicsRasterCoverageRegion>;

    const std::optional<GraphicsRasterCoverage> absent;
    assert(!absent.has_value());

    const GraphicsRasterCoverage complete = GraphicsCompleteRasterCoverage{};
    for (std::uint64_t row = 0; row < 2; ++row)
        for (std::uint64_t column = 0; column < 5; ++column)
            assert(graphicsRasterCoverageAt(complete, column, row) == State::Measured);

    const GraphicsRasterCoverage coverage = Regions{
        {0, 0, 2, 2, State::Measured},
        {2, 0, 1, 2, State::Unavailable},
        {3, 0, 1, 1, State::Unknown}
    };
    constexpr std::array<State, 10> expected{
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown,
        State::Measured, State::Measured, State::Unavailable, State::Unknown, State::Unknown
    };

    // Completely populated ordinary raster bytes. Coverage is independent of
    // sample value: measured zero, unavailable zero and unknown zero differ.
    std::array<std::uint8_t, 10> pixels{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    const auto original = pixels;
    const auto copiedCoverage = coverage;
    for (std::uint64_t row = 0; row < 2; ++row)
        for (std::uint64_t column = 0; column < 5; ++column)
            assert(graphicsRasterCoverageAt(copiedCoverage, column, row) == expected[row * 5 + column]);

    assert(graphicsRasterCoverageAt(coverage, 0, 0) == State::Measured && pixels[0] == 0);
    assert(graphicsRasterCoverageAt(coverage, 2, 0) == State::Unavailable && pixels[2] == 0);
    assert(graphicsRasterCoverageAt(coverage, 3, 0) == State::Unknown && pixels[3] == 0);
    assert(graphicsRasterCoverageAt(coverage, 2, 1) == State::Unavailable && pixels[7] == 255);
    assert(pixels == original);

    const GraphicsRasterCoverage entirelyUnknown = Regions{};
    assert(graphicsRasterCoverageAt(entirelyUnknown, 0, 0) == State::Unknown);
    assert(graphicsRasterCoverageAt(complete, 2, 0) == State::Measured);

    // The actual common resource descriptor owns the report. Aliases keep the
    // original resource/part identity and do not duplicate coverage metadata.
    GraphicsResourceDescriptor source;
    source.id = "original";
    assert(!source.rasterCoverage.has_value());
    source.rasterCoverage = GraphicsRasterCoverageReport{0U, coverage};

    GraphicsResourceDescriptor alias;
    alias.id = "image";
    alias.sampleAliases.push_back({GraphicsAliasedSample::ImagePixels, source.id, 0U});
    assert(!alias.rasterCoverage.has_value());
    assert(alias.sampleAliases.front().sourceComponentId == source.id);
    assert(source.rasterCoverage->sourcePartIndex == 0U);
    assert(alias.sampleAliases.front().partIndex == *source.rasterCoverage->sourcePartIndex);

    GraphicsResourceDescriptor transformed;
    transformed.id = "derived";
    transformed.derivedFromSources.push_back({source.id, 0U});
    assert(!transformed.rasterCoverage.has_value());
    transformed.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, complete};
    assert(!transformed.rasterCoverage->sourcePartIndex.has_value());
    assert(graphicsRasterCoverageAt(transformed.rasterCoverage->coverage, 2, 0) == State::Measured);
    assert(graphicsRasterCoverageAt(source.rasterCoverage->coverage, 2, 0) == State::Unavailable);

    const auto copiedSource = source;
    assert(copiedSource.id == source.id);
    assert(copiedSource.rasterCoverage->sourcePartIndex == 0U);
    assert(graphicsRasterCoverageAt(copiedSource.rasterCoverage->coverage, 2, 1) == State::Unavailable);
    const GraphicsRasterCoverageReport defaultReport{};
    assert(graphicsRasterCoverageAt(defaultReport.coverage, 0, 0) == State::Unknown);

    // Actual normal local frame: exact Mono8 alias and independently derived
    // image have complete ordinary storage. The metadata query uses one
    // authoritative resource and never modifies or interprets sample bytes.
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    layout.extent = GraphicsSampleExtent{5U, 2U};
    layout.parts.resize(1U);
    layout.parts[0].kind = GraphicsSampleStorageKind::Raster;
    layout.parts[0].extent = layout.extent;
    layout.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 40U};
    layout.parts[0].byteOrder = GraphicsSampleByteOrder::NotApplicable;

    GraphicsFrameBuilder builder;
    const auto raw = builder.addSourceComponent("original", layout, {{pixels.data(), pixels.size()}});
    raw.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, coverage};
    builder.addSourceImageView("alias", "original", 0U);
    const GraphicsImageSource imageSource{pixels.data(), 5, 2, GraphicsImagePixelFormat::Mono8};
    const auto shown = builder.addImage("derived", imageSource);
    shown.descriptor().derivedFromSources.push_back({"original", 0U});
    shown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, complete};
    builder.addImage("plain", imageSource);
    const auto whole = builder.addSourceComponent("whole", layout, {{pixels.data(), pixels.size()}});
    whole.descriptor().rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, complete};
    builder.addSourceImageView("whole-alias", "whole", 0U);
    auto result = builder.publish();
    assert(result && result.value().isValid());
    const auto frame = result.value();

    const auto aliasCoverage = frame.imageRasterCoverage("alias");
    assert(aliasCoverage && aliasCoverage->resourceId == "original");
    assert(aliasCoverage->report == &*frame.firstSourceComponent()->descriptor.rasterCoverage);
    assert(aliasCoverage->report->sourcePartIndex == 0U);
    assert(graphicsRasterCoverageAt(aliasCoverage->report->coverage, 0, 0) == State::Measured);
    assert(graphicsRasterCoverageAt(aliasCoverage->report->coverage, 2, 0) == State::Unavailable);
    assert(graphicsRasterCoverageAt(aliasCoverage->report->coverage, 3, 0) == State::Unknown);
    assert(!frame.firstImage()->descriptor.rasterCoverage);
    const auto derivedCoverage = frame.imageRasterCoverage("derived");
    assert(derivedCoverage && derivedCoverage->resourceId == "derived");
    assert(graphicsRasterCoverageAt(derivedCoverage->report->coverage, 2, 0) == State::Measured);
    assert(!frame.imageRasterCoverage("plain"));
    const auto wholeCoverage = frame.imageRasterCoverage("whole-alias");
    assert(wholeCoverage && wholeCoverage->resourceId == "whole");
    assert(!wholeCoverage->report->sourcePartIndex);
    assert(graphicsRasterCoverageAt(wholeCoverage->report->coverage, 2, 0) == State::Measured);

    const auto& part = frame.firstSourceComponent()->payload.partBytes[0];
    assert(part.data() == frame.firstImage()->payload.pixels.data());
    assert(std::equal(original.begin(), original.end(), part.begin()));
    assert(pixels == original);

    // Pure consumer inputs model already decoded valid scalar values. They do
    // not run the decoder or read sample memory. One independent numeric oracle
    // distinguishes measured-only statistics from all supplied numeric values.
    constexpr std::array<double, 10> decoded{0, 42, 0, 0, 5, 6, 7, 255, 9, 10};
    std::size_t measuredCount = 0;
    double measuredSum = 0;
    for (std::uint64_t row = 0; row < 2; ++row)
        for (std::uint64_t column = 0; column < 5; ++column)
        {
            const auto readout = graphicsRasterScalarReadout(aliasCoverage, column, row, decoded[row * 5 + column]);
            assert(readout.decodedValueValid && readout.coverage == expected[row * 5 + column]);
            if (readout.measuredValue)
            {
                ++measuredCount;
                measuredSum += *readout.measuredValue;
            }
        }
    assert(measuredCount == 4U && measuredSum == 55.0);
    const auto measuredZero = graphicsRasterScalarReadout(aliasCoverage, 0, 0, 0.0);
    const auto unavailableZero = graphicsRasterScalarReadout(aliasCoverage, 2, 0, 0.0);
    const auto unknownZero = graphicsRasterScalarReadout(aliasCoverage, 3, 0, 0.0);
    assert(measuredZero.coverage == State::Measured && measuredZero.measuredValue == 0.0);
    assert(unavailableZero.coverage == State::Unavailable && !unavailableZero.measuredValue);
    assert(unknownZero.coverage == State::Unknown && !unknownZero.measuredValue);
    const auto legacyZero = graphicsRasterScalarReadout(frame.imageRasterCoverage("plain"), 2, 0, 0.0);
    assert(!legacyZero.coverage && legacyZero.decodedValueValid && legacyZero.measuredValue == 0.0);
    const auto derivedZero = graphicsRasterScalarReadout(derivedCoverage, 2, 0, 0.0);
    assert(derivedZero.coverage == State::Measured && derivedZero.measuredValue == 0.0);
    // Independent optional-decoder contract: an unavailable valid scalar is
    // distinct from an explicitly measured cell with no valid numerical value.
    const auto nonfiniteMeasurement = graphicsRasterScalarReadout(aliasCoverage, 0, 0, std::nullopt);
    assert(nonfiniteMeasurement.coverage == State::Measured && !nonfiniteMeasurement.decodedValueValid
        && !nonfiniteMeasurement.measuredValue);
    assert(unavailableZero.decodedValueValid && unknownZero.decodedValueValid);
    assert(pixels == original);

    // Standalone metadata roundtrip via GE's actual bounded tagged codec.
    // No frame-record field or GFD schema is activated by this proof.
    const auto roundTrip = [](const std::optional<GraphicsRasterCoverageReport>& report) {
        std::vector<std::uint8_t> encoded;
        const auto written = writeGraphicsRasterCoverageRecord(report, encoded);
        assert(written && written.value() == encoded.size());
        const auto read = readGraphicsRasterCoverageRecord(encoded.data(), encoded.size());
        assert(read);
        std::vector<std::uint8_t> encodedAgain;
        assert(writeGraphicsRasterCoverageRecord(read.value(), encodedAgain));
        assert(encoded == encodedAgain);
        return read.value();
    };
    assert(!roundTrip(std::nullopt));
    const auto decodedRegions = roundTrip(frame.firstSourceComponent()->descriptor.rasterCoverage);
    assert(decodedRegions && decodedRegions->sourcePartIndex == 0U);
    const auto& decodedRectangles = std::get<Regions>(decodedRegions->coverage);
    assert(decodedRectangles.size() == 3U);
    assert(decodedRectangles[0].column == 0U && decodedRectangles[0].row == 0U
        && decodedRectangles[0].width == 2U && decodedRectangles[0].height == 2U
        && decodedRectangles[0].state == State::Measured);
    assert(decodedRectangles[1].column == 2U && decodedRectangles[1].row == 0U
        && decodedRectangles[1].width == 1U && decodedRectangles[1].height == 2U
        && decodedRectangles[1].state == State::Unavailable);
    assert(decodedRectangles[2].column == 3U && decodedRectangles[2].row == 0U
        && decodedRectangles[2].width == 1U && decodedRectangles[2].height == 1U
        && decodedRectangles[2].state == State::Unknown);
    const auto decodedComplete = roundTrip(*derivedCoverage->report);
    assert(decodedComplete && !decodedComplete->sourcePartIndex
        && std::holds_alternative<GraphicsCompleteRasterCoverage>(decodedComplete->coverage));
    const auto decodedUnknown = roundTrip(GraphicsRasterCoverageReport{});
    assert(decodedUnknown && !decodedUnknown->sourcePartIndex
        && std::get<Regions>(decodedUnknown->coverage).empty());
    assert(pixels == original);
}
