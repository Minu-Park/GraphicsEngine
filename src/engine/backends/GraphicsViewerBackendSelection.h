#pragma once

/** Captured once per process before GraphicsViewer prepares its first surface. */
enum class GraphicsViewerBackend { Vtk, Rhi };
[[nodiscard]] GraphicsViewerBackend configuredGraphicsViewerBackend();

/** Applies the selected renderer's default surface format; only the VTK renderer needs one. */
void configureGraphicsViewerSurfaceFormat();
/** Same, once per process and with the renderer's diagnostics routed to Qt logging first. */
void installGraphicsViewerSurfaceFormat();
