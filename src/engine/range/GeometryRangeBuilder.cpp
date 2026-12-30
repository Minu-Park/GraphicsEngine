#include "GeometryRangeBuilder.h"

#include "data/GraphicsMeshProjection.h"
#include "data/GraphicsRangeGeometry.h"
#include "data/detail/GraphicsPointProjection.h"
#include "engine/GraphicsFrameInternals.h"

#include <QUuid>

#include <utility>

namespace
{
using GeometryRangeBuilder::ProjectionOptions;
using GeometryRangeBuilder::Side;
using GraphicsRangeGeometry::detail::stopRequested;

GraphicsRangeGeometry::ProjectionOptions pointProjectionOptions(const ProjectionOptions& options)
{
    using GeometryRangeBuilder::Plane;
    using GraphicsRangeGeometry::ProjectionPlane;
    using GraphicsRangeGeometry::ProjectionSide;
    static_assert(ProjectionOptions::maximumSamples == GraphicsRangeGeometry::ProjectionOptions::maximumSamples);
    static_assert(static_cast<int>(Plane::XY) == static_cast<int>(ProjectionPlane::XY));
    static_assert(static_cast<int>(Plane::XZ) == static_cast<int>(ProjectionPlane::XZ));
    static_assert(static_cast<int>(Plane::YZ) == static_cast<int>(ProjectionPlane::YZ));
    static_assert(static_cast<int>(Side::Positive) == static_cast<int>(ProjectionSide::Positive));
    static_assert(static_cast<int>(Side::Negative) == static_cast<int>(ProjectionSide::Negative));
    // Preserve out-of-range values for the common validation as well.
    return {static_cast<ProjectionPlane>(options.plane), static_cast<ProjectionSide>(options.side), options.spacing};
}

}

GraphicsResult<GraphicsRestoredGrid> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud)
{
    return GraphicsRangeGeometry::restoreGrid(builder, cloud);
}

GraphicsResult<GraphicsRestoredGrid> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh)
{
    return GraphicsRangeGeometry::restoreGrid(builder, mesh);
}

std::optional<GeometryRangeBuilder::ProjectionGrid> GeometryRangeBuilder::projectionGrid(
    const GraphicsPointReader& points, const ProjectionOptions& options)
{
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(points, pointProjectionOptions(options));
    if (!layout) return std::nullopt;
    return ProjectionGrid{layout->grid.width, layout->grid.height};
}

std::optional<GeometryRangeBuilder::ProjectionBounds> GeometryRangeBuilder::projectionBounds(
    const GraphicsPointReader& points)
{
    const auto bounds = GraphicsRangeGeometry::detail::projectionBounds(points);
    if (!bounds) return std::nullopt;
    return ProjectionBounds{bounds->low, bounds->high};
}

GeometryRangeBuilder::ProjectionEstimate GeometryRangeBuilder::estimateProjection(
    const ProjectionBounds& bounds, const ProjectionOptions& options)
{
    const auto estimate = GraphicsRangeGeometry::detail::estimateProjection(
        {bounds.low, bounds.high}, pointProjectionOptions(options));
    return {estimate.width, estimate.height};
}

GraphicsResult<GraphicsHeightGrid> GeometryRangeBuilder::project(
    GraphicsFrameAssembler& builder, const GraphicsPointCloudHandle& cloud, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    return GraphicsRangeGeometry::project(builder, cloud, pointProjectionOptions(options), cancelled);
}

GraphicsResult<std::string> GeometryRangeBuilder::projectIntoFrame(
    GraphicsFrameContext& context, GraphicsFrame& frame, const std::string& sourceId,
    const ProjectionOptions& options, const std::atomic_bool* cancelled)
{
    GraphicsFrameAssembler builder(context);
    builder.revise(frame);
    const auto append = [&](const auto& source, GraphicsResourceDescriptor& descriptor) -> GraphicsResult<std::string> {
        auto range = project(builder, GraphicsResourceHandle(frame, source), options, cancelled);
        if (!range) return range.error();
        if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        auto group = descriptor.groupId.empty() ? id : descriptor.groupId;
        addGraphicsRange(builder, id, std::move(range).value(), "Projected Range", group);
        // The samples still come from the same capture, but no longer lie on the pixels of the camera.
        GraphicsResourceDescriptor& added = builder.content().ranges.back().descriptor;
        GraphicsPointSet positions; // A projection uses nothing else of the points.
        positions.x = source.payload.x;
        positions.y = source.payload.y;
        positions.z = source.payload.z;
        addGraphicsOrigins(added, positions);
        GraphicsCaptureInfo& capture = added.capture;
        capture = descriptor.capture;
        capture.content = GraphicsContentKind::Range;
        capture.region.reset();
        capture.camera.calibration.reset();
        if (options.plane != GeometryRangeBuilder::Plane::XY)
        {
            // The other planes store the axes in a different order, which the pose does not describe.
            capture.pose.reset();
            capture.poseReferenceId.clear();
        }
        descriptor.groupId = std::move(group);
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        frame = std::move(published).value();
        return id;
    };
    // The new content has the resources of the frame in the same order.
    auto& content = builder.content();
    for (std::size_t i = 0U; i < content.surfaces.size(); ++i)
        if (content.surfaces[i].descriptor.id == sourceId) return append(frame.surfaces()[i], content.surfaces[i].descriptor);
    for (std::size_t i = 0U; i < content.pointClouds.size(); ++i)
        if (content.pointClouds[i].descriptor.id == sourceId)
            return append(frame.pointClouds()[i], content.pointClouds[i].descriptor);
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<GraphicsHeightGrid> GeometryRangeBuilder::project(
    GraphicsFrameAssembler& builder, const GraphicsSurfaceHandle& mesh, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    return GraphicsMeshProjection::project(builder, mesh, pointProjectionOptions(options), cancelled);
}
