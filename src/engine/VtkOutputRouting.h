#pragma once

namespace VtkOutputRouting
{
/**
 * @brief Routes VTK diagnostics to Qt warnings once per process.
 *
 * @details Replaces VTK's default output window, which opens an interactive
 *          window on Windows, so OpenGL initialization and reader diagnostics
 *          reach the consumer's Qt message handler instead.
 */
void installQtLogging();
} // namespace VtkOutputRouting
