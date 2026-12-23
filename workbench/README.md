# GraphicsEngine Workbench

A standalone development application for real GraphicsEngine inputs and renderer
validation. The native Workbench uses the single GraphicsEngine RHI Viewer
(Metal on macOS, D3D11 on Windows, Vulkan on Linux); no VTK 3D renderer is
involved. VTK remains only as the optional file I/O codec dependency of the
Viewer. A second, CPU-only executable renders the same kinds of data to PPM
without Qt or VTK. These tools do not require a host application, editor,
device, or plugin.

## Native Qt/RHI application

In a compiler environment with CMake and Ninja, configure with a Qt 6.12 kit
that provides Widgets, GuiPrivate and ShaderTools plus the VTK/TIFF file I/O
dependencies. If there is no installed TIFF package, point the offline configure
to the existing libtiff source directory:

    cmake --preset ge-workbench -DQt6_DIR=<Qt6-config-dir> -DVTK_DIR=<VTK-config-dir> -DFETCHCONTENT_SOURCE_DIR_LIBTIFF=<local-libtiff-source>
    cmake --build --preset ge-workbench --parallel 4
    ctest --preset ge-workbench
    ctest --preset ge-workbench-native
    ctest --test-dir build/workbench -L native --output-on-failure

On Windows, use the x64 Visual Studio developer prompt and put the Qt and VTK
runtime directories on `PATH`. From the repository root, launch:

    ./build/workbench/workbench/GeWorkbench

The fixture preset is display-free. The native preset adds hidden launch,
Range Surface3D and image exercise checks plus the 2D raster pixel oracle. The
surface pixel oracle needs a real exposed native window because the RHI widget
does not submit to a hidden/offscreen window; use a working native Qt
environment (Cocoa on macOS, Xcb under Xvfb on Linux, `windows` on Windows).

Append `--range` to start on calibrated range data in the surface view. Use
`--smoke` (or `--smoke --range`) for a bounded native startup/data-acceptance
check. Use `--exercise` to verify composition statistics, same-backing replay,
queued cancellation and detach/restore with a retained frame.
Use `--verify-pixels image` for the 2D painted output and
`--verify-pixels surface` on the RHI Viewer for the real framebuffer check. The
surface check rejects blank and stale images, verifies three spread calibrated
sample readouts against the committed RangeFrame (row/column, X/Y/Z within the
readout's rounding, and that Z does not match the other fixture revision) and
checks the fixture's 3529-point/6788-triangle geometry counts through the CPU
range geometry builder. A native startup alone is not a pixel check. Qt's
offscreen platform is not a substitute for an RHI framebuffer check.

- **Image / Range:** deterministic 2D Mono8 and organized calibrated 3D range.
- **2D / 3D, Tabs / Grid, Detach / Reattach:** existing Viewer operations; the
  Workbench does not own a second view topology.
- **Reprocess:** submit the last accepted immutable frame again.
- **Next frame / Composite:** advance actual synthetic data or place two native
  images side by side. Statistics come from the resulting bytes, not the window.

## Native RHI verification modes

The former standalone RHI workbench is merged into `GeWorkbench`. It requires a
real native desktop session (Metal on macOS, D3D11 on Windows, Vulkan on Linux;
Mesa lavapipe is used in the hosted Linux lane). Each mode runs one bounded
event loop and exits with its own nonzero failure code:

```sh
ctest --test-dir build/workbench -L native --output-on-failure
./build/workbench/workbench/GeWorkbench --verify-rhi-native
./build/workbench/workbench/GeWorkbench --verify-point-pick
./build/workbench/workbench/GeWorkbench --verify-point-size-uploads
./build/workbench/workbench/GeWorkbench --verify-surface-pick
./build/workbench/workbench/GeWorkbench --verify-pixelgrid-pick
./build/workbench/workbench/GeWorkbench --verify-scalar-image-pick unsigned
./build/workbench/workbench/GeWorkbench --verify-scalar-image-pick signed
```

`--verify-rhi-native` checks the platform RHI backend, three framebuffer images
(calibrated range surface, derived point cloud, front/back mesh depth witness)
and a camera-only redraw that reuses geometry. The pick checks drive the same
`RhiDrawCore` paths through a `QRhiWidget`: point/surface/PixelGrid inspection
reads the last submitted frame, compares rendered pixels with picked source
values (XYZ, source depth, intensity, RGB and raw sensor code for surfaces),
rejects masked holes and verifies that a queued replacement keeps the previous
submitted values until submission. Point-size upload reuse verifies that
submitted logical sizes change pixels without another geometry upload. The
signed/unsigned Mono32 checks verify exact original codes that would collide if
rounded through Float32.

The production `RhiViewerWidget` owns its window and render target; a future Qt
Quick host can supply its own target to the same `DrawCore`. The Workbench adds
no Viewer selection, public rendering ABI, file I/O changes, or process-wide Qt
Quick setting. Picking tolerance/raster edges, perspective surfaces, unorganized
meshes, large-data latency and physical display scan-out are not verified by
these focused probes. Qt's private QRhi/QShader interfaces are kit-sensitive.
Hosted software rasterizers establish API behavior, not hardware qualification.

## Independent CPU-only executable and tests

    cmake --preset ge-portable
    cmake --build --preset ge-portable --parallel 4
    ctest --preset ge-portable
    mkdir preview
    ./build/portable/workbench/portable/GraphicsEngineWorkbenchPortable preview 1

The portable preset disallows Qt/VTK discovery. The output directory must exist;
the command writes the native image preview, calibrated range projection and
composed image. These demonstrate an alternative backend; the projection is not
intended to reproduce the RHI Viewer's camera, coloring or antialiasing.

## Boundary

See [architecture and validation boundaries](ARCHITECTURE.md) for the retained
frame lifecycle, installed targets, and evidence by revision.

- `GraphicsEngine::Contracts` supplies immutable frame layouts/resources and
  safe frame writers. `GraphicsEngine::Engine` owns producer admission,
  budgeting, and native backing lifetime.
- `GraphicsEngine::Cpu` uses the original scalar formats/row strides for
  analysis and writes composition into one bounded, admitted output backing.
  Unsupported formats and invalid or over-budget placements are refused without
  replacing the input.
- `GraphicsEngine::RenderInput` retains a frame with source/generation/sequence.
  Image origin and stride, range validity/calibration, and point/mesh coordinates,
  units, and topology stay data. It owns no view or paint state.
- The Workbench adapter and portable renderer use that input. The Qt adapter
  keeps UI affinity, display mode and view transfer with the existing Viewer.
