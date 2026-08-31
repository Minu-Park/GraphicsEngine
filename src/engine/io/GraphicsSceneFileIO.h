#pragma once

/**
 * @file GraphicsSceneFileIO.h
 * @brief Reads and writes PG3D scenes and VTK XML interchange files.
 */

#include "engine/io/GraphicsSceneFileLoader.h"

#include <QString>

namespace GraphicsSceneFileIO
{
struct SaveResult
{
    bool success = false;
    QString filePath;
    QString error;
};

/** Writes an exact Playground scene snapshot to a PG3D file. */
[[nodiscard]] SaveResult savePG3D(const GraphicsScene3D& scene,
                                   const QImage& colorImage,
                                   const QString& filePath);

/** Writes the available surface or point-cloud payload as an ASCII PLY file. */
[[nodiscard]] SaveResult savePly(const GraphicsScene3D& scene,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/** Writes a point cloud or surface as VTK XML PolyData. */
[[nodiscard]] SaveResult saveVtp(const GraphicsScene3D& scene,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/** Writes a regular RangeFrame as VTK XML ImageData. */
[[nodiscard]] SaveResult saveVti(const GraphicsScene3D& scene,
                                 const QString& filePath);

/** Writes an organized RangeFrame with explicit point coordinates. */
[[nodiscard]] SaveResult saveVts(const GraphicsScene3D& scene,
                                 const QString& filePath);

/** Loads a PG3D file into neutral scene resources. */
[[nodiscard]] GraphicsSceneFileLoadResult loadPG3D(const QString& filePath);

/** Loads a VTK XML ImageData RangeFrame. */
[[nodiscard]] GraphicsSceneFileLoadResult loadVti(const QString& filePath);

/** Loads a VTK XML StructuredGrid RangeFrame. */
[[nodiscard]] GraphicsSceneFileLoadResult loadVts(const QString& filePath);
} // namespace GraphicsSceneFileIO
