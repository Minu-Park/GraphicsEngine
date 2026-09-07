#pragma once

/**
 * @file GraphicsSceneFileIO.h
 * @brief Reads and writes GraphicsFrame files and VTK XML interchange files.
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

/** Writes the GraphicsFrame components to a .gfd file. Display mode is not stored. */
[[nodiscard]] SaveResult saveGraphicsFrame(const GraphicsFrame& frame, const QString& filePath);

/** Writes the available surface or point-cloud payload as an ASCII PLY file. */
[[nodiscard]] SaveResult savePly(const GraphicsFrame& frame,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/** Writes a point cloud or surface as VTK XML PolyData. */
[[nodiscard]] SaveResult saveVtp(const GraphicsFrame& frame,
                                 const QString& filePath,
                                 std::optional<GraphicsDisplayMode> displayMode = std::nullopt);

/** Writes a regular RangeFrame as VTK XML ImageData. */
[[nodiscard]] SaveResult saveVti(const GraphicsFrame& frame,
                                 const QString& filePath);

/** Writes an organized RangeFrame with explicit point coordinates. */
[[nodiscard]] SaveResult saveVts(const GraphicsFrame& frame,
                                 const QString& filePath);

/** Loads a .gfd file into an owned GraphicsFrame. */
[[nodiscard]] GraphicsFrameFileLoadResult loadGraphicsFrame(const QString& filePath);

/** Loads a VTK XML ImageData RangeFrame. */
[[nodiscard]] GraphicsFrameFileLoadResult loadVti(const QString& filePath);

/** Loads a VTK XML StructuredGrid RangeFrame. */
[[nodiscard]] GraphicsFrameFileLoadResult loadVts(const QString& filePath);
} // namespace GraphicsSceneFileIO
