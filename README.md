# GraphicsEngine

GraphicsEngine is a C++17 Qt 6 visualization library for native 2D images, organized range frames, point clouds, surface meshes, analysis views, and VTK-backed 3D presentation.

## Capabilities

- Validate and display stride-aware `GraphicsImage` payloads.
- Preserve calibrated `RangeFrame` values while deriving Range2D, point-cloud, or surface presentation.
- Accept snapshot or explicit patch updates through `GraphicsScene3D`.
- Admit live frames through bounded Ordered, LatestOnly, or Strict presentation policies.
- Load supported image, point-cloud, mesh, CSV range, and scalar depth files.
- Save full-resolution 2D images as PNG, TIFF, BMP, JPEG, and available portable-map/WebP/GIF formats.
- Provide line profile, projection, histogram, statistics, and one rotatable Rectangle analysis region model, plus color and render controls.

## Requirements

- CMake 3.21 or newer and a C++17 compiler.
- Qt 6.4 or newer with Gui for the contracts target; the full visualization target additionally requires Widgets, Xml, Concurrent, OpenGL, and OpenGLWidgets.
- VTK with the Qt/OpenGL, data-model, rendering, and geometry/image I/O modules requested by `CMakeLists.txt`.
- OpenMP C++ support for the full visualization target. The contracts target does not export OpenMP.
- libtiff development files are required for TIFF loading and lossless TIFF saving.
  Set `GRAPHICSENGINE_TIFF_ROOT` or add the installation prefix to `CMAKE_PREFIX_PATH`.

## Integration

```cmake
add_subdirectory(path/to/GraphicsEngine GraphicsEngine-build)
target_link_libraries(consumer PRIVATE GraphicsEngine::GraphicsEngine)
```

Consumers that only convert SDK payloads into neutral image or scene values can link `GraphicsEngine::Contracts` instead. It exposes the contract headers and their Qt Core/Gui requirements, but not Qt Widgets, VTK, OpenGL, or OpenMP. The full visualization target consumes the contracts target and retains the presentation dependencies.

The contracts-only configuration does not discover renderer dependencies:

```cmake
set(GRAPHICSENGINE_BUILD_RENDERER OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/GraphicsEngine GraphicsEngine-contracts-build)
target_link_libraries(consumer PRIVATE GraphicsEngine::Contracts)
```

The library is shared by default. Set `GRAPHICSENGINE_BUILD_SHARED=OFF` for a static build. Call `GraphicsEngine::installDefaultSurfaceFormat()` before creating visible widgets when 3D presentation may be used.

```cpp
#include "engine/GraphicsEngine.h"
#include <QApplication>

int main(int argc, char* argv[])
{
    GraphicsEngine::installDefaultSurfaceFormat();
    QApplication app(argc, argv);

    GraphicsEngine view;
    view.show();
    return app.exec();
}
```

Live producers should submit `GraphicsImage` or `GraphicsScene3D` through `GraphicsPresentationFrame`. `QImage` and direct setter overloads remain available for static imports and compatibility, but they do not carry the complete native layout or admission contract.

## Current Performance Boundaries

- The VTK/OpenGL child is preinitialized with every engine instance so a later 2D-to-3D switch does not create a native context during the visible transition; reuse that child rather than recreating it.
- Surface conversion materializes the full organized `RangeFrame` grid in VTK so rendered geometry remains exact; peak-memory and apply-time measurement remain open performance work.
- Several conversion/render loops use OpenMP without a module-owned concurrency budget.
- Range analysis can copy and process a complete frame on the GUI thread.

These are active hardening items, not accepted performance claims. See [docs/GRAPHICS_ENGINE_STRUCTURE.md](docs/GRAPHICS_ENGINE_STRUCTURE.md) and [docs/DEVELOPMENT_GUIDE.md](docs/DEVELOPMENT_GUIDE.md).
