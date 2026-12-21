#include "RangeSurfaceGeometry.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"

std::optional<RangeSurfaceGeometry> RangeSurfaceGeometry::build(
    const RangeFrame& frame, std::shared_ptr<RangeSurfaceTopology> previous,
    const std::atomic<bool>* cancelled)
{
    return build(frame, std::move(previous), cancelled, RangeSurfaceGeometry{});
}

std::optional<RangeSurfaceGeometry> RangeSurfaceGeometry::build(
    const RangeFrame& frame, std::shared_ptr<RangeSurfaceTopology> previous,
    const std::atomic<bool>* cancelled, RangeSurfaceGeometry output)
{
    return GraphicsRangeGeometry::detail::prepareRangeSurface(
        frame, std::move(previous), cancelled, std::move(output));
}
