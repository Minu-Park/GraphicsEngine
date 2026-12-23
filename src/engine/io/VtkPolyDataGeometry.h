#pragma once

#include "engine/GraphicsFrameInternals.h"

class QString;
class vtkPolyData;

/**
 * @brief Copies VTK polydata into owned neutral geometry snapshots.
 *
 * Used by file loading and engine Save to preserve source RGB, Height,
 * scalar fields, and complete triangle topology.
 */
namespace VtkPolyDataGeometry
{
/** @brief Recognizes PLY headers explicitly declaring point-cloud geometry. */
[[nodiscard]] bool plyHeaderDeclaresPointCloud(const QString& filePath);

[[nodiscard]] GraphicsResult<PointCloudData> pointCloudFrom(
    GraphicsFrameAssembler& builder,
    vtkPolyData* data);
[[nodiscard]] GraphicsResult<SurfaceMeshData> surfaceMeshFrom(
    GraphicsFrameAssembler& builder,
    vtkPolyData* data);
}
