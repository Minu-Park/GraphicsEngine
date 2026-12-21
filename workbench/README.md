# GraphicsEngine Workbench

A standalone development application for real GraphicsEngine inputs and renderer
validation. Qt/VTK render the visible app; they are not dependencies of its native
frame engine, CPU statistics/composition, or retained render input. A second,
CPU-only executable renders the same kinds of data to PPM without Qt or VTK.
A separate opt-in RHI target exercises native GPU rendering without VTK. These
tools do not require a host application, editor, device, or plugin.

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

## Opt-in native RHI workbench

Use a separate build directory and one matching Qt 6.12 kit with Widgets,
GuiPrivate and ShaderTools. This development-only target packages shaders at
build time with that kit's `qsb`; there are no checked-in shader binaries.
It builds against VTK-free HEADLESS geometry without changing the DEFAULT
Viewer or enabling Qt in any HEADLESS library.

```sh
cmake -S workbench/rhi -B build/rhi -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<Qt-kit-prefix>
cmake --build build/rhi --parallel 2 --target GeRhiWorkbench
./build/rhi/GeRhiWorkbench
ctest --test-dir build/rhi -L native --output-on-failure
```

On Windows, use the x64 developer prompt and add the same Qt kit's `bin`
directory to that process's `PATH`. Use a native desktop session. The tool asks
for Metal on macOS, D3D11 on Windows or Vulkan on Linux, not an OpenGL or
software fallback. The verification command fails if that API cannot produce
the expected frames. It checks the existing calibrated range fixture through
the GE surface and point-cloud builders, a separate front/back mesh depth
witness, and camera-only redraw using the same uploaded geometry. Both
regular launch and verification use the same draw core and shaders. The
inspection tests drive the widget's mouse-release path on an organized
cloud and on prepared range surfaces. They compare real paint pixels with the
picked source sample's XYZ, source depth, intensity and RGB and, for surfaces,
the original integer sensor code. PixelGrid returns column/row rather than
length units for X/Y. A queued replacement must not change picked values before
top-level frame submission. Color witnesses check the near surface against an
overlapping farther one and check a masked hole. Subsequent submissions exercise
pan, screen rotation and reflection without moving the original measurement.

The draw core accepts GE point/mesh data and a validated centered camera; the
thin `QRhiWidget` owns its window and render target. A future Qt Quick host can
supply its own target to the same core. The workbench adds no Viewer selection,
public rendering ABI, file I/O changes, or process-wide Qt Quick setting.
The private inspection probe uses the last submitted draw. For orthographic
surfaces it chooses the closest original vertex of the front face under the
pointer; it does not blend source values. Picking tolerance/raster edges,
perspective surfaces, unorganized meshes, large-data latency and physical
display scan-out are not verified. Scalar-image surfaces retain their separate
source type: the native draw can recenter a scalar before converting vertices
to Float32, but inspection still reads the original sample as a double. The
native signed and unsigned Mono32 checks use adjacent source codes (for example,
4294967295 and 4294967294) that would round to the same absolute Float32 value. Qt's private QRhi/QShader interfaces are kit-sensitive, and a
native RHI widget and other accelerated surfaces in one top-level window
need compatible APIs. This proof is not a decision to use this widget in the
product.

Before exposing a product opt-in:

- Match existing calibrated colors, units, mask holes and depth ordering;
  retain picking values and source IDs. File import/export is not part of
  the renderer migration; those entry points and their dependencies stay.
- Verify orbit/pan/zoom, detach/attach, mixed-DPI and resize behavior, and
  deliberate handling of Qt Quick software mode without altering unrelated
  windows. Require actual Metal, D3D11 and Vulkan evidence on supported
  desktops separately.
- Compare interaction cadence for the same mesh, window size, DPR, monitor
  refresh and scripted orbit. Record p50/p95 presentation intervals and the
  submitted, swapped and skipped fractions after warm-up. A content-change
  callback is not a presented-frame counter. Compare the same workload
  against the existing renderer before adding any throttling or claiming
  a performance win.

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
