#pragma once

/**
 * @file GraphicsRangeHeightView.h
 * @brief Calibrated image coordinates and a read-only raster view of a Range height field.
 */

#include "GraphicsFrameTypes.h"

#include <optional>
#include <string_view>
#include <utility>

namespace graphics_frame_detail
{
[[nodiscard]] inline std::optional<GraphicsPlanarGrid> rangePlanarGrid(const RangeFrame& range) noexcept
{
    const bool affine = range.hasAffinePhysicalXY();
    if (!affine && !range.hasUniformPhysicalXY()) return std::nullopt;
    const GraphicsPlanarGrid grid{{range.xOffset, range.yOffset},
        {range.xScale, affine ? range.yColumnStep : 0.0},
        {affine ? range.xRowStep : 0.0, range.yScale}, range.lengthUnit};
    return grid.isValid() ? std::optional<GraphicsPlanarGrid>(grid) : std::nullopt;
}
} // namespace graphics_frame_detail

enum class GraphicsImageGridProvenance : std::uint8_t
{
    ExplicitImage,
    RegisteredRange
};

/** An image's usable affine mapping. The string views borrow the supplied immutable frame. */
struct GraphicsEffectiveImageGrid
{
    GraphicsPlanarGrid grid;
    GraphicsImageGridProvenance provenance;
    std::string_view resourceId;
    std::string_view referenceId;
};

/** The explicit image grid wins. Registration can supply a same-view mapping, not another reported image calibration. */
[[nodiscard]] inline std::optional<GraphicsEffectiveImageGrid> effectiveImageGrid(
    const GraphicsFrame& frame, const std::string_view imageResourceId) noexcept
{
    for (const auto& image : frame.images())
    {
        if (image.descriptor.id != imageResourceId) continue;
        const auto& payload = image.payload;
        if (payload.physicalGrid)
            return GraphicsEffectiveImageGrid{*payload.physicalGrid, GraphicsImageGridProvenance::ExplicitImage,
                image.descriptor.id, payload.physicalGridReferenceId};
        if (image.descriptor.registration != GraphicsImageRegistration::RegisteredToRange
            && image.descriptor.registration != GraphicsImageRegistration::RangeRegisteredToImage)
            return std::nullopt;
        for (const auto& range : frame.ranges())
        {
            if (range.descriptor.id != image.descriptor.registeredResourceId) continue;
            const auto grid = graphics_frame_detail::rangePlanarGrid(range.payload);
            if (!grid) return std::nullopt;
            const double columns = static_cast<double>(range.payload.width) / payload.width;
            const double rows = static_cast<double>(range.payload.height) / payload.height;
            // Preserve pixel centers and the outer image edges of the same view, not the endpoints.
            const auto effective = grid->reindexed({0.5 * columns - 0.5, 0.5 * rows - 0.5},
                {columns, 0.0}, {0.0, rows});
            if (!effective) return std::nullopt;
            return GraphicsEffectiveImageGrid{*effective, GraphicsImageGridProvenance::RegisteredRange,
                range.descriptor.id, {}};
        }
        return std::nullopt;
    }
    return std::nullopt;
}

/**
 * A scalar, read-only 2D height view of a Range. It keeps the immutable frame; no sample array
 * or synthetic image is made. Borrowed descriptions are valid for the lifetime of this view.
 */
class GraphicsRangeHeightView
{
public:
    [[nodiscard]] int width() const noexcept { return m_range->payload.width; }
    [[nodiscard]] int height() const noexcept { return m_range->payload.height; }
    [[nodiscard]] GraphicsLengthUnit lengthUnit() const noexcept { return m_range->payload.lengthUnit; }
    [[nodiscard]] std::optional<GraphicsPlanarGrid> physicalGrid() const noexcept
    {
        return graphics_frame_detail::rangePlanarGrid(m_range->payload);
    }
    [[nodiscard]] const GraphicsResourceDescriptor& descriptor() const noexcept { return m_range->descriptor; }
    [[nodiscard]] const MeasurementFieldDescriptor& measurement() const noexcept { return m_range->payload.rangeField; }
    [[nodiscard]] const GraphicsField& field() const noexcept { return m_range->payload.z; }

    /** Exact stored samples and calibrated valid values, with the original invalid-value and validity channel. */
    [[nodiscard]] GraphicsFieldReader read() const { return m_frame.read(field()); }

    /** The Range's direct report wins; otherwise borrow only a report about the Z channel's exact raster. */
    [[nodiscard]] std::optional<GraphicsRasterCoverageView> rasterCoverage() const
    {
        if (const auto& report = descriptor().rasterCoverage)
            return GraphicsRasterCoverageView{descriptor().id, &*report};
        for (const auto& source : m_frame.sourceComponents())
        {
            if (source.descriptor.id != field().samples.componentId) continue;
            const auto& report = source.descriptor.rasterCoverage;
            if (!report) return std::nullopt;
            const auto reader = m_frame.read(field().samples);
            const auto& channel = reader.channel();
            if (!channel.position || channel.columnsPerSample != 1U || channel.rowsPerSample != 1U)
                return std::nullopt;
            const auto partIndex = channel.position->part;
            const auto& layout = source.payload.layout;
            if (partIndex >= layout.parts.size() || (report->sourcePartIndex && *report->sourcePartIndex != partIndex))
                return std::nullopt;
            const auto matches = [this](const std::optional<GraphicsSampleExtent>& extent) {
                return extent && extent->height && extent->width == static_cast<std::uint64_t>(width())
                    && *extent->height == static_cast<std::uint64_t>(height());
            };
            const auto& part = layout.parts[partIndex];
            if (part.kind != GraphicsSampleStorageKind::Raster || !matches(part.extent)
                || (!report->sourcePartIndex && !matches(layout.extent)))
                return std::nullopt;
            return GraphicsRasterCoverageView{source.descriptor.id, &*report};
        }
        return std::nullopt;
    }

private:
    friend std::optional<GraphicsRangeHeightView> rangeHeightView(const GraphicsFrame&, std::string_view);
    GraphicsRangeHeightView(const GraphicsFrame& frame, const GraphicsRangeResource& range) noexcept
        : m_frame(frame), m_range(&range) {}
    GraphicsFrame m_frame;
    const GraphicsRangeResource* m_range;
};

/** Resolve a Range once and keep its immutable frame and resource for the view's lifetime. */
[[nodiscard]] inline std::optional<GraphicsRangeHeightView> rangeHeightView(
    const GraphicsFrame& frame, const std::string_view rangeResourceId)
{
    for (const auto& range : frame.ranges())
        if (range.descriptor.id == rangeResourceId) return GraphicsRangeHeightView(frame, range);
    return std::nullopt;
}
