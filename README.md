# GraphicsEngine

GraphicsEngine is a C++17 Qt 6 visualization library for native 2D images, organized range frames, point clouds, surface meshes, analysis views, and VTK-backed 3D presentation.

## Capabilities

- Validate and display stride-aware `GraphicsImage` payloads.
- Preserve calibrated `RangeFrame` values while deriving Range2D, point-cloud, or surface presentation.
- Accept complete `GraphicsFrame` payloads containing image, range, point-cloud, and surface resources, one immutable root per registered source.
- Admit frames through the single `GraphicsViewer::setFrame(frame, options)` ingress with bounded Ordered or LatestOnly queues, typed admission results and one terminal event per admitted frame.
- Load supported image, point-cloud, mesh, third-party CSV range, and scalar depth files into `GraphicsFrame` values.
- Save full-resolution 2D images as PNG, TIFF, BMP, JPEG, and available portable-map/WebP/GIF formats, and the whole scene as GFD (schema version 7). Save never captures the rendered viewport.
- Provide line profile, projection, histogram, statistics, and one rotatable Rectangle analysis region model, plus color and render controls.

## Standalone Workbench

See [Workbench build and run instructions](workbench/README.md) for the native Qt/VTK app
and the independent portable consumer. Both use real GraphicsEngine frame data and run without a host application.

## Requirements

- CMake 3.21 or newer and a C++17 compiler.
- Qt 6.4 or newer for the full visualization target, with Widgets, Xml, Concurrent, OpenGL, and OpenGLWidgets.
- VTK with the Qt/OpenGL, data-model, rendering, and geometry/image I/O modules requested by `CMakeLists.txt`.
- OpenMP C++ support for the full visualization target. The contracts target does not export OpenMP.
- libtiff development files are required for TIFF loading and lossless TIFF saving.
  Set `GRAPHICSENGINE_TIFF_ROOT` or add the installation prefix to `CMAKE_PREFIX_PATH`.
  If no `TIFF::TIFF` target is found, CMake fetches and builds libtiff v4.7.1 from
  the official repository under the build tree.

## Integration

```cmake
add_subdirectory(path/to/GraphicsEngine GraphicsEngine-build)
target_link_libraries(consumer PRIVATE GraphicsEngine::Viewer)
```

`GraphicsEngine::Viewer` is the `GraphicsViewer` widget. `GraphicsEngine::Engine` is the headless backend (managed arena, producers and frame contexts) and has no renderer dependency. `GraphicsEngine::FrameWire` is the renderer-free frame-body codec, and `GraphicsEngine::FramePlane` binds peer processes to the shared-backing broker (authenticated handshake, epochs, credits, publish, share and release) without a renderer. New IPC consumers use the native `HEADLESS` composition, or [opt into native frame transport](docs/operations/build.md#select-native-frameplane-in-a-renderer-source-build) in a renderer source build. Fresh `DEFAULT` builds retain the Qt Core `GraphicsEngine::LocalIpc` compatibility API.

Consumers that only convert SDK payloads into neutral frame values can link `GraphicsEngine::Contracts` instead. It has no Qt, VTK, OpenGL, or OpenMP dependency. The full visualization target consumes the contracts target and retains the presentation dependencies.

The default renderer-disabled composition does not discover renderer dependencies, but still requires Qt Core for its local IPC adapter:

```cmake
set(GRAPHICSENGINE_BUILD_RENDERER OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/GraphicsEngine GraphicsEngine-contracts-build)
target_link_libraries(consumer PRIVATE GraphicsEngine::Contracts)
```

To build and install without Qt or VTK, configure in its own build directory:

    cmake -S . -B build-headless -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_RENDERER=OFF -DGRAPHICSENGINE_BUILD_TESTS=ON
    cmake --build build-headless --config Release
    ctest --test-dir build-headless -C Release --output-on-failure
    cmake --install build-headless --config Release --prefix <fresh-prefix>

For single-config generators, also set `-DCMAKE_BUILD_TYPE=Release`.
Use `find_package(GraphicsEngineEngine CONFIG REQUIRED)` and link
`GraphicsEngine::Engine` to manage frame storage and producer lifetimes.
`WIRE` is the smaller standalone profile if only the frame wire codec and
contracts are needed; use `find_package(GraphicsEngineFrameWire CONFIG REQUIRED)`
and link `GraphicsEngine::FrameWire`. `HEADLESS` includes these packages as well.
For native range-to-point-cloud and range-to-surface conversion, use
`find_package(GraphicsEngineRangeGeometry CONFIG REQUIRED)` and link
`GraphicsEngine::RangeGeometry`. This static HEADLESS package depends only on
Contracts, not Engine, Qt, VTK, or OpenMP. A component-only installation needs
both `WireSDK` (which contains the matching Contracts) and `RangeGeometrySDK`
in the same prefix.
On Windows, Linux and desktop macOS, a fresh `HEADLESS` build enables the
native IPC and source-build FramePlane targets unless
`GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE=OFF` is requested. For installed
C++ transport clients, use:

```cmake
find_package(GraphicsEngineNativeIpc CONFIG REQUIRED)
target_link_libraries(consumer PRIVATE GraphicsEngine::NativeIpc)
```

Include `<ipc/NativeIpcChannel.h>` and use `Ipc::native::IpcChannel`.
This is the local-process transport, not an installed FramePlane SDK.
See [the build guide](docs/operations/build.md#native-frame-plane)
for installation, validation and migration boundaries.

Neither standalone profile provides the Qt process/session adapter or the Viewer.
Use different build directories and install prefixes for each composition.

### Optional mesh projection without Qt

- `DEFAULT` normally supplies the Qt process/session adapters and, when enabled, the
  Qt/VTK Viewer. The Viewer already delegates indexed mesh-to-range projection
  to the VTK static cell locator; no additional flag is needed.
- `WIRE` supplies only Contracts and FrameWire. It does not support the mesh
  option.
- `HEADLESS` is Qt- and VTK-free by default. Set
  `GRAPHICSENGINE_BUILD_MESH_PROJECTION=ON` to add an optional static compute
  SDK. It uses `VTK::CommonCore` and `VTK::CommonDataModel`, not Qt, the
  Viewer, or VTK rendering/OpenGL modules.

Use an installed VTK C++ SDK and point `VTK_DIR` at the directory containing
its `vtk-config.cmake` or `VTKConfig.cmake`:

    cmake -G Ninja -S . -B build/mesh-headless -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_RENDERER=OFF -DGRAPHICSENGINE_BUILD_MESH_PROJECTION=ON -DVTK_DIR=/path/to/vtk/cmake
    cmake --build build/mesh-headless --target GraphicsEngineMeshProjection GraphicsEngineFrameWire
    cmake --install build/mesh-headless --config Release --component WireSDK --prefix /path/to/mesh-sdk
    cmake --install build/mesh-headless --config Release --component RangeGeometrySDK --prefix /path/to/mesh-sdk
    cmake --install build/mesh-headless --config Release --component MeshProjectionSDK --prefix /path/to/mesh-sdk

In a separate project, set `CMAKE_PREFIX_PATH` to the GE install prefix and
provide the same VTK version and compatible build as the producer. The GE
package finds the matching sibling RangeGeometry/Contracts packages and
requests the producer's exact VTK version.

```cmake
find_package(GraphicsEngineMeshProjection CONFIG REQUIRED)
target_link_libraries(consumer PRIVATE GraphicsEngine::MeshProjection)
```

Use `<data/GraphicsMeshProjection.h>` and
`GraphicsMeshProjection::project(builder, mesh, options)`. It keeps VTK's
hit selection and tolerance, the calibrated mesh units, and the existing
depth/validity output. Missed cells have NaN depth and a zero validity byte.
It is not vertex splatting or an approximation of the Viewer path.

To test a relocated install with the same VTK SDK, use a fresh absolute work
path that does not yet exist:

    cmake -Dproducer=build/mesh-headless -Dwork=/path/to/unused-proof -DVTK_DIR=/path/to/vtk/cmake -P tests/InstalledMeshProjectionConsumer/run.cmake

The library is shared by default. Set `GRAPHICSENGINE_BUILD_SHARED=OFF` for a static build. Call `GraphicsViewer::installDefaultSurfaceFormat()` before creating visible widgets when 3D presentation may be used. It also routes VTK diagnostics, including OpenGL context failures, to Qt warnings instead of VTK's interactive output window.

```cpp
#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsViewer.h"
#include <QApplication>

int main(int argc, char* argv[])
{
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication app(argc, argv);

    // The viewer builds derived frames in the context it is given; there is no default context.
    GraphicsViewer view(GraphicsFrameContext::local());
    view.show();
    return app.exec();
}
```

Live producers submit a `GraphicsFrame` through `GraphicsViewer::setFrame()` with a `GraphicsSourceBinding`.
`QImage` remains a file/Qt adapter type; native producers use the Qt-free
`GraphicsImage` contract.

## Current Performance Boundaries

- The VTK/OpenGL child is preinitialized with every engine instance so a later 2D-to-3D switch does not create a native context during the visible transition; reuse that child rather than recreating it.
- Surface conversion materializes the full organized `RangeFrame` grid in VTK so rendered geometry remains exact; peak-memory and apply-time measurement remain open performance work.
- Several conversion/render loops use OpenMP without a module-owned concurrency budget.
- Range analysis can copy and process a complete frame on the GUI thread.

These are active hardening items, not accepted performance claims. See [architecture constraints](docs/architecture/boundary-debt.md) and the [documentation index](docs/INDEX.md).
