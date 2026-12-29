#pragma once

#include "engine/GraphicsFrameInternals.h"

#include <string>

class QString;
class vtkPolyData;

/**
 * @brief Adds VTK polydata to a frame: points, colors, scalar fields and complete triangle topology.
 *
 * Samples keep the type that VTK has for them.
 */
namespace VtkPolyDataGeometry
{
/** @brief Recognizes PLY headers explicitly declaring point-cloud geometry. */
[[nodiscard]] bool plyHeaderDeclaresPointCloud(const QString& filePath);

[[nodiscard]] GraphicsFrameError addPointCloud(
    GraphicsFrameAssembler& builder, const std::string& id, const std::string& displayName, const std::string& groupId,
    vtkPolyData* data, GraphicsLengthUnit unit);
[[nodiscard]] GraphicsFrameError addSurface(
    GraphicsFrameAssembler& builder, const std::string& id, const std::string& displayName, const std::string& groupId,
    vtkPolyData* data, GraphicsLengthUnit unit);
}
