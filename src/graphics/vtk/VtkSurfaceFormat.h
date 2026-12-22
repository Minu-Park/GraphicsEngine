#pragma once

namespace ge::vtk_surface_format
{
/** @brief Sets the default QSurfaceFormat from the QVTK default. */
void configureDefaultSurfaceFormat();

/**
 * @brief Routes VTK diagnostics to Qt warnings and applies the default
 *        surface format, once per process.
 */
void installDefaultSurfaceFormat();
} // namespace ge::vtk_surface_format
