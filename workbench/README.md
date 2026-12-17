# GraphicsEngine Workbench

A standalone development application for real GraphicsEngine inputs and renderer
validation. Qt/VTK render the visible app; they are not dependencies of its native
frame engine, CPU statistics/composition, or retained render input. A second,
CPU-only executable renders the same kinds of data to PPM without Qt or VTK.
Neither executable requires a host application, editor, device, or plugin.

## Native Qt/VTK application

In a compiler environment with CMake and Ninja, configure using your existing Qt,
VTK and TIFF installations. If there is no installed TIFF package, point the
offline configure to the existing libtiff 4.7.1 source directory:

    cmake --preset ge-workbench -DQt6_DIR=<Qt6-config-dir> -DVTK_DIR=<VTK-config-dir> -DFETCHCONTENT_SOURCE_DIR_LIBTIFF=<local-libtiff-source>
    cmake --build --preset ge-workbench --parallel 4
    ctest --preset ge-workbench
    ctest --preset ge-workbench-native

On Windows, use the x64 Visual Studio developer prompt and put the Qt and VTK
runtime directories on `PATH`. From the repository root, launch:

    ./build/workbench/workbench/GeWorkbench

The fixture preset is display-free. The native preset adds hidden launch,
Surface3D, data/lifetime and image-pixel checks; use a working native Qt
environment (Cocoa on macOS). On macOS it also reads the hidden VTK framebuffer
for calibrated Surface3D.

Append `--range` to start on calibrated range data in the surface view. Use
`--smoke` (or `--smoke --range`) for a bounded native startup/data-acceptance
check. Use `--exercise` to verify composition statistics, same-backing replay,
queued cancellation and detach/restore with a retained frame.
Use `--verify-pixels image` for the 2D painted output and
`--verify-pixels surface` on native macOS for a hidden VTK framebuffer check.
A native startup alone is not a pixel check. Qt's offscreen platform is not
a substitute for the native VTK test.

- **Image / Range:** deterministic 2D Mono8 and organized calibrated 3D range.
- **2D / 3D, Tabs / Grid, Detach / Reattach:** existing Viewer operations; the
  Workbench does not own a second view topology.
- **Reprocess:** submit the last accepted immutable frame again.
- **Next frame / Composite:** advance actual synthetic data or place two native
  images side by side. Statistics come from the resulting bytes, not the window.

## Independent CPU-only executable and tests

    cmake --preset ge-portable
    cmake --build --preset ge-portable --parallel 4
    ctest --preset ge-portable
    mkdir preview
    ./build/portable/workbench/portable/GraphicsEngineWorkbenchPortable preview 1

The portable preset disallows Qt/VTK discovery. The output directory must exist;
the command writes the native image preview, calibrated range projection and
composed image. These demonstrate an alternative backend; the projection is not
intended to reproduce VTK's camera, coloring or antialiasing.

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
