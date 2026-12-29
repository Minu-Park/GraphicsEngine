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

GraphicsResult<GraphicsHeightGrid> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameAssembler& builder, const PointCloudData& cloud)
{
    return GraphicsRangeGeometry::restoreGrid(builder, cloud);
}

GraphicsResult<GraphicsHeightGrid> GeometryRangeBuilder::restoreGrid(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh)
{
    return GraphicsRangeGeometry::restoreGrid(builder, mesh);
}

std::optional<GeometryRangeBuilder::ProjectionGrid> GeometryRangeBuilder::projectionGrid(
    const GraphicsSpan<float>& xyz, const ProjectionOptions& options)
{
    const auto layout = GraphicsRangeGeometry::detail::describeProjection(xyz, pointProjectionOptions(options));
    if (!layout) return std::nullopt;
    return ProjectionGrid{layout->grid.width, layout->grid.height};
}

std::optional<GeometryRangeBuilder::ProjectionBounds> GeometryRangeBuilder::projectionBounds(
    const GraphicsSpan<float>& xyz)
{
    const auto bounds = GraphicsRangeGeometry::detail::projectionBounds(xyz);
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
    GraphicsFrameAssembler& builder, const PointCloudData& cloud, const ProjectionOptions& options,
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
    const auto append = [&](auto& resource) -> GraphicsResult<std::string> {
        auto range = project(builder, resource.payload, options, cancelled);
        if (!range) return range.error();
        if (stopRequested(cancelled)) return GraphicsFrameError::InvalidInput;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        auto group = resource.descriptor.groupId.empty() ? id : resource.descriptor.groupId;
        addGraphicsRange(builder, id, std::move(range).value(), "Projected Range", group);
        // The samples still come from the same capture, but no longer lie on the pixels of the camera.
        GraphicsCaptureInfo& capture = builder.content().ranges.back().descriptor.capture;
        capture = resource.descriptor.capture;
        capture.content = GraphicsContentKind::Range;
        capture.region = {};
        capture.camera.calibration.reset();
        if (options.plane != GeometryRangeBuilder::Plane::XY)
        {
            // The other planes store the axes in a different order, which the pose does not describe.
            capture.pose.reset();
            capture.poseReferenceId.clear();
        }
        resource.descriptor.groupId = std::move(group);
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        frame = std::move(published).value();
        return id;
    };
    for (auto& resource : builder.content().surfaces)
        if (resource.descriptor.id == sourceId) return append(resource);
    for (auto& resource : builder.content().pointClouds)
        if (resource.descriptor.id == sourceId) return append(resource);
    return GraphicsFrameError::InvalidInput;
}

GraphicsResult<GraphicsHeightGrid> GeometryRangeBuilder::project(
    GraphicsFrameAssembler& builder, const SurfaceMeshData& mesh, const ProjectionOptions& options,
    const std::atomic_bool* cancelled)
{
    return GraphicsMeshProjection::project(builder, mesh, pointProjectionOptions(options), cancelled);
}
