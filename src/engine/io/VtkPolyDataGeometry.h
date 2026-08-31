#pragma once

#include "graphics/data/GraphicsData.h"

#include <optional>

class vtkPolyData;

/**
 * @brief Copies VTK polydata into owned Playground geometry snapshots.
 *
 * Used by file loading and engine Save to preserve source RGB, Height,
 * scalar fields, and complete triangle topology.
 */
namespace VtkPolyDataGeometry
{
[[nodiscard]] std::optional<PointCloudData> pointCloudFrom(vtkPolyData* data);
[[nodiscard]] std::optional<SurfaceMeshData> surfaceMeshFrom(vtkPolyData* data);
}
