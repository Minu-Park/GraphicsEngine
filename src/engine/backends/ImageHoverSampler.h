#pragma once

#include "data/GraphicsImageReader.h"

/**
 * @file ImageHoverSampler.h
 * @brief Pointer readouts for native images and RangeFrame pages.
 *
 * Internal to the 2D backend. Each function reads one source pixel and
 * formats the status text the image view shows under the pointer; none of
 * them keeps state, so the backend decides which source is current.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "data/GraphicsRangeReader.h"
#include "engine/backends/ImageDisplayPlan.h"

#include <QPoint>
#include <QString>

#include <memory>
#include <optional>
#include <string>

namespace ImageHoverSampler
{
/** Immutable snapshot of explicit raster readout metadata, never a frame or
 * sample span. The report remains the one selected by the caller's exact
 * resource lookup. Captured-label requests share this source revision's
 * snapshot rather than copying the report for each viewport change.
 */
struct RasterCoverageSnapshot
{
    std::string authorityResourceId;
    GraphicsRasterCoverageReport report;
};

using RasterCoverageSnapshotPtr = std::shared_ptr<const RasterCoverageSnapshot>;

[[nodiscard]] inline RasterCoverageSnapshotPtr captureRasterCoverage(
    const std::optional<GraphicsRasterCoverageView>& coverage)
{
    if (!coverage || !coverage->report) return {};
    return std::make_shared<const RasterCoverageSnapshot>(
        RasterCoverageSnapshot{std::string(coverage->resourceId), *coverage->report});
}

[[nodiscard]] inline std::optional<GraphicsRasterCoverageView> rasterCoverageView(
    const RasterCoverageSnapshotPtr& snapshot) noexcept
{
    if (!snapshot) return std::nullopt;
    return GraphicsRasterCoverageView{snapshot->authorityResourceId, &snapshot->report};
}

/**
 * @brief Formats compact source values for a zoomed pixel cell without display mapping.
 * @details Bayer values are Raw R/G/B CFA codes in the original stored bit depth.
 * @param coverage Borrowed, explicitly resolved coverage of this exact image
 * grid (if reported). Unavailable/unknown cells have distinct nonnumeric
 * labels; absent or measured coverage retains the existing formatting.
 */
[[nodiscard]] QString nativePixelValueText(const GraphicsImageReader& image, const ImageDisplayPlan::Plan& plan,
                                          const QPoint& pixel,
                                          const std::optional<GraphicsRasterCoverageView>& coverage = std::nullopt);
/** @brief Formats a valid range field in the selected unit, or an em dash for missing data. */
[[nodiscard]] QString rangePixelValueText(const GraphicsRangeReader& range, const RangeFrameChannel& channel,
                                         GraphicsLengthDisplayUnit unit, const QPoint& pixel);
/**
 * @brief Formats the readout of one native image pixel.
 * @details Bayer sources report the raw CFA code and its color, then the
 *          demosaiced RGB (D5); BiColor reports exactly its two measured raw
 *          codes; mono sources report the code, color sources RGB.
 * @param jpegRaster Decoded source for compressed JPEG, which has no addressable rows.
 * @param coverage Borrowed, explicitly resolved coverage for the native raster
 * grid. It does not change numerical validity or the existing encoded readout.
 * @return Empty text for an invalid image or a pixel outside it.
 */
[[nodiscard]] QString nativeHoverText(const GraphicsImageReader& image, const ImageDisplayPlan::Plan& plan,
                                      const QPoint& pixel, const QImage& jpegRaster = {},
                                      const std::optional<GraphicsRasterCoverageView>& coverage = std::nullopt,
                                      GraphicsContentKind content = GraphicsContentKind::Unspecified);

/**
 * @brief Formats the readout of one RangeFrame sample.
 * @param frame Displayed range handle; empty for none.
 * @param channel Displayed channel.
 * @param lengthDisplayUnit Unit preference for physical coordinates and range values.
 * @param pixel Grid sample under the pointer.
 */
[[nodiscard]] QString rangeHoverText(const GraphicsRangeHandle& frame,
                                     const RangeFrameChannel& channel,
                                     GraphicsLengthDisplayUnit lengthDisplayUnit,
                                     const QPoint& pixel);

/**
 * @brief Returns the valid value of @p channel at @p pixel.
 * @return No value outside the frame or for a masked or non-finite sample.
 */
[[nodiscard]] std::optional<double> rangeChannelValueAt(const GraphicsRangeHandle& frame,
                                                        const RangeFrameChannel& channel,
                                                        const QPoint& pixel);

/** @brief Returns the producer's field name for @p channel, or the channel's default name. */
[[nodiscard]] QString rangeChannelName(const GraphicsRangeHandle& frame, const RangeFrameChannel& channel);
}
