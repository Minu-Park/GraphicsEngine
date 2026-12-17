# Workbench architecture

GeWorkbench exercises the GE data path outside a host application. The native
app uses the existing Qt/VTK Viewer. The independent CPU executable reads the same
neutral inputs and writes PPM files without a display server. Neither is a
Playground integration change or a Playground 1.0 release gate. See [#1048](https://github.com/Minu-Park/Playground/issues/1048).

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
  obsolete callbacks. The Viewer owns admission, paint, GUI affinity, mode,
  grid/tabs, and detach/restore; the packet is not a second Scene owner. On close,
  the adapter stops status updates, advances the generation, shuts down Viewer
  presentation and destroys the Viewer before beginning Engine shutdown.
- [Portable backend](portable/README.md): reads the same neutral frame inputs
  and uses the same CPU operations. It emits P6 bytes for supported image
  formats and a small orthographic point projection using GE's calibrated XYZ
  and validity rules. Its cloud/mesh paths consume actual point and triangle
  data, with an edge overlay for the mesh. This is an alternative renderer, not
  Qt/VTK pixel or interaction parity.

Qt and VTK belong to the interactive app and its native graphics context.
Their packaging, platform runtime discovery, window-system permissions, and
driver behavior are separate from GE core configuration or ABI. The Qt
LocalIpc/FramePlane Host/Peer control path is not the neutral packet and does
not become Qt-free with it. `FrameWire` is a separate frame-body codec, not a
control transport. No WebGL, vendor hardware, editor/plugin dependency, or new
shared Scene API is delivered here.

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

The standalone `GraphicsEngineEngine` package exports `GraphicsEngine::Engine`
and `GraphicsEngine::RenderInput`; `GraphicsEngine::Cpu` is an alias of Engine,
not another runtime. `GraphicsEngineContracts` exports
`GraphicsEngine::Contracts`. `GraphicsEngineFrameWire` exports
`GraphicsEngine::FrameWire`. Discover those packages with
`find_package(<package> CONFIG REQUIRED)` from a fresh client with
`CMAKE_PREFIX_PATH` pointing only at the relocated install. WIRE supplies
Contracts and FrameWire, not Engine. Keep native and default Qt builds out of
the same process or install prefix.

## Evidence and open checks

| Baseline | Verified scope and limits |
| --- | --- |
| Windows `300bb7d`, app under `apps/GeWorkbench` | Earlier integrated native launch/data exercise and portable PPM runs; Windows loader evidence and external-consumer probes apply to that candidate or the earlier SDK revisions they name. Native startup is not a screen-pixel comparison. |
| macOS `b34bcee`, app under `workbench/` | Root-directory lift. Repeat the focused native and portable checks on this line; do not count the Windows run as macOS evidence. |
| Package acceptance for the current candidate | Separate positive static and production shared relocated consumers from negative package-dependency/version and archive checks. The [installed consumer harness](../tests/InstalledHeadlessConsumer/run.cmake) tests Engine/FrameWire behavior and broken Wire/Contracts installs. Record the exact revision for the additional RenderInput/Cpu package test and audit transitive Qt/VTK edges; final matrix in progress. |

Native display interaction, cross-platform coverage, and any future
Playground adoption are separate from the source-level boundary. No product
CI, full hardware suite, release packaging, or visibility change is claimed.
