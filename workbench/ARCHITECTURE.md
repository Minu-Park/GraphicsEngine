# Workbench architecture

GeWorkbench exercises the GE data path outside a host application. The native
app uses the existing Qt/VTK Viewer. The independent CPU executable authors and
reads the same neutral inputs through GE-managed storage, then writes PPM files
without a display server. Both verify standalone GraphicsEngine behavior, not
integration with a host application.

## Dependency direction

```
Contracts (frame layouts, retained backing, allocator interface)
  ↑ Engine     ↑ Cpu (numeric algorithms)    ↑ RenderInput    ↑ FrameWire
  └────────────┴─────────┬───────────────────┘
                  Workbench producers
       Qt/VTK Viewer adapter | portable raster backend
```

The `Cpu` library links only Contracts. `compose` accepts the same allocation
interface for an Engine producer or for a process-local heap. Engine and Cpu
need neither Qt, VTK, the other library, nor any presentation runtime.
RenderInput is a header-only contract. The portable rendering library links
only RenderInput, not test fixtures or the managed Engine. The CLI is the
composition root that selects both a real Engine and the portable renderer.

## Data flow and ownership

1. A producer uses [`GraphicsFrameBuilder`](../src/engine/GraphicsFrameBuilder.h)
   with a local or Engine-managed context. `reserve<T>()` grants writable storage;
   fill it, then `seal()` to obtain a read-only span. The builder can also adopt
   owned samples. `publish()` validates the complete frame and transitions its
   backing to published storage. It refuses unsealed writes, invalid resources,
   and wrong-domain managed backing. Consumers read the immutable frame, not a
   temporary producer buffer.
2. [Engine](../src/backend/GraphicsEngine.h) owns producer admission, pooling and
   budgets. A producer can `importFrame()`; an already admitted backing can be
   reused without another charge or pixel copy. Published pixels remain readable
   while an owning frame or span retains them, even after producer retirement.
   Retention can keep capacity charged; releasing the last reference frees it for
   reuse. Admission failure is a typed result, not a request to bypass the budget.
3. [`GraphicsCpu::analyze` and `compose`](../src/data/GraphicsCpuProcessing.h)
   operate on native image samples, not rendered pixels. Analysis respects row
   stride, separates observed from finite sample counts, and uses the bounded
   histogram planner. Composition validates matching supported unpacked scalar
   formats and source/destination rectangles; it writes one admitted output
   backing, zeroes gaps, and lets the second source replace overlap. It does not
   resize, clip, or convert formats. The caller publishes the output in a frame.
4. [`GraphicsRenderSource`](../src/data/GraphicsRenderSource.h) is the version-1
   C++ render input. It retains a frame with a source ID and a nonzero generation;
   sequence zero is valid. Resource IDs live in the frame descriptors. Image data
   is top-left row-major with explicit pixel format and byte stride. Range data
   retains sample validity, calibration and units; native point clouds and meshes
   retain XYZ, coordinate units and, for meshes, triangle indices. Retain the
   packet or frame while using any borrowed resource views. The packet does not
   schedule work, order generations, allocate a display surface, or define a
   serialized scene format.

## Two renderers, one input boundary

- [Workbench adapter](WorkbenchAdapter.cpp): routes fixture frames or retained
  frames to the existing Viewer with a source binding, expected revision, and
  generation token. The adapter discards stale queued requests and suppresses
  obsolete callbacks. The Engine admits backing; the Viewer owns submission and commit, paint, GUI affinity, mode,
  grid/tabs, and detach/restore; the packet is not a second Scene owner. On close,
  the adapter stops status updates, advances the generation, shuts down Viewer
  presentation and destroys the Viewer before beginning Engine shutdown.
- [Portable backend](portable/README.md): reads the same neutral frame inputs
  and uses the same CPU operations. It emits P6 bytes for supported image
  formats and a small orthographic point projection using GE's calibrated XYZ
  and validity rules. A shared Workbench helper gives both adapters the same
  resource IDs, source revisions, and bounded composition. The portable
  executable owns its producer and releases it after rendering; independent
  processes do not share addresses. Its cloud/mesh paths consume actual point and triangle
  data, with an edge overlay for the mesh. This is an alternative renderer, not
  Qt/VTK pixel or interaction parity.

Qt and VTK belong to the interactive app and its native graphics context.
Their packaging, platform runtime discovery, window-system permissions, and
driver behavior are separate from GE core configuration or ABI. The Qt
LocalIpc/FramePlane Host/Peer control path is not the neutral packet and does
not become Qt-free with it. `FrameWire` is a separate frame-body codec, not a
control transport. No WebGL, vendor hardware, editor/plugin dependency, or new
shared Scene API is delivered here.

**Live Analysis math and presentation are separate responsibilities.**
`GraphicsCpu::measureRectangle` reads native Mono8/Mono16/Mono32 scalar
images or the selected RangeFrame channel and returns plain numeric statistics.
Both paths share the same pixel-center rectangle rules. Range, intensity and
confidence use their own validity policy; only range/depth applies the requested
length calibration. `GraphicsCpu::profileRangeLine` walks rounded sample
centers in endpoint order, keeps invalid values in place, and returns calibrated
cumulative XY distances. If any sampled XY is absent, the entire distance axis
uses pixels. `GraphicsCpu::profileImageLine` reuses the rounded pixel path
for native scalar images and preserves raw values, including nonfinite positions.
`GraphicsCpu::histogramRectangle` reuses the bin planner with the caller's
declared channel rule or the calibrated Range domain. `GraphicsCpu::projectRectangle`
keeps per-axis bin means, valid counts and total observations separate from
calibrated coordinate support; a missing sampled XY switches both axes to pixels.
The Qt adapter still owns field labels, metadata and Qt-specific image/color
decoding; non-rectangle histograms and decoded-color histogram handling retain
their existing adapter path. None are silently routed through the full-frame
`GraphicsCpu::analyze` operation.
The Viewer still owns source/ROI generations, latest/ordered scheduling,
retention, cancellation, and paired display/result publication. A change to
the math does not require changing its scheduler, history, plots or overlays.

## Build and package

Use the [Workbench commands](README.md) for the local Qt/VTK app
(`ge-workbench`, native display needed for `ge-workbench-native`) and the
dependency-free app (`ge-portable`). For an installed native SDK, build the
HEADLESS profile and install to a fresh prefix; use a distinct build and prefix
for static and shared variants:

    cmake --preset ge-portable
    cmake --build --preset ge-portable --parallel 4
    ctest --preset ge-portable
    cmake --install build/portable --prefix <new-install-prefix>

| CMake package | Public target(s) and use |
| --- | --- |
| `GraphicsEngineContracts` | `GraphicsEngine::Contracts`: shared frame/allocator interface; no Engine library. |
| `GraphicsEngineCpu` | `GraphicsEngine::Cpu`: real static/shared numeric library. Use a process-local context when you do not need managed admission. |
| `GraphicsEngineRenderInput` | `GraphicsEngine::RenderInput` for the retained neutral packet; imports only Contracts. Installed with `WireSDK` in HEADLESS or `PluginSDK` in standalone Workbench. |
| `GraphicsEngineEngine` | `GraphicsEngine::Engine` for budgets, admission and retention. The native bundle still discovers RenderInput and Cpu for existing consumers; link each explicitly if used. |
| `GraphicsEngineFrameWire` | `GraphicsEngine::FrameWire`: wire codec over Contracts, independent of Engine and Qt control IPC. |

Discover packages with `find_package(<package> CONFIG REQUIRED)` from a fresh
client with `CMAKE_PREFIX_PATH` pointing only at the relocated install. WIRE
supplies only Contracts and FrameWire. A native Workbench build can install
the native SDK packages with the corresponding Contracts; this is not a
packaged installer for the GUI application. Keep native and default Qt builds
out of the same process or install prefix.

## Verification boundaries

| Gate | What it actually checks |
| --- | --- |
| `ge-portable` | Native admission/retention, histogram and padded scalar CPU processing, calibrated range and retained image, immutable point/triangle geometry, renderer output, and the real CLI PPM file path and sequence bounds. |
| `ge-workbench-native` | Source commits, replay without another import copy, stale-frame replacement, composition statistics and tab transfer. The hidden 2D test checks source-mapped image samples on two revisions. On macOS, the hidden native VTK test checks calibrated geometry and reads the renderer framebuffer; it rejects a blank or stale result. |
| [Relocated package harness](../tests/InstalledHeadlessConsumer/run.cmake) | WIRE codec without Engine, managed Engine and CPU with retained backing/budget/compose, then CPU-only configure, link and runtime with no Engine import or runtime edge. It also rejects the missing archive, missing Contracts, and wrong Contracts version. |

The Mac VTK oracle does not capture the desktop or compare interactive
compositor pixels. It is not a Qt-offscreen OpenGL claim, renderer pixel parity,
or proof for all GPUs. Windows `300bb7d` is earlier evidence for the initial UI
and portable renderer, not verification of the later module/pixel changes.
See the GraphicsEngine [headless](../.github/workflows/ge-v2-headless.yml),
[Linux Qt/VTK](../.github/workflows/ge-v2-qt-vtk.yml), and
[Windows framebuffer](../.github/workflows/ge-v2-qt-vtk-windows.yml) workflows
for the checks run on each supported CI lane. These are not vendor-hardware
or host-integration tests.
