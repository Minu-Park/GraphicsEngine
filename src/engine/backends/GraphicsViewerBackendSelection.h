#pragma once

/** Captured once per process before GraphicsViewer prepares its first surface. */
enum class GraphicsViewerBackend { Vtk, Rhi };
[[nodiscard]] GraphicsViewerBackend configuredGraphicsViewerBackend();
