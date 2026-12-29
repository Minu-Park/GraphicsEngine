# Ownership and dependency boundaries

## Runtime and package boundaries

| Owner | Responsibility | Dependencies |
| --- | --- | --- |
| `GraphicsEngine::Contracts` | Neutral frame/layout values and immutable backing contracts | C++ standard library |
| `GraphicsEngine::FrameRecord` | Write, read and check a frame as a tagged record | Contracts; does not schedule frames or own backing |
| `GraphicsEngine::Engine` | Producer admission, managed storage reuse, budgets and backing lifetime | Contracts, threads and native platform backing |
| Native shared region operations | Create/map/duplicate/close using OS rights, with no resource policy | OS primitives; no GUI dependency |
| `GraphicsEngine::NativeIpc` | Bounded messages and local OS descriptor transfer | Native Engine owns descriptor handles; no Qt, VTK or renderer |
| `GraphicsEngine::FramePlane` | Process negotiation, epochs, credits, notification and lease lifecycle | Engine, FrameRecord and NativeIpc; no Qt/VTK dependencies |
| `GraphicsEngine::Viewer` | GUI-affine source bindings, accepted-root transactions, topology, projection and rendering | Presentation adapters, Qt and RHI; VTK only with the optional file codecs |
| Internal `GraphicsEngineImageRaster` | 2D display plans, native raster conversion and source-value hover sampling | Qt GUI/Presentation and the existing OpenMP path; no VTK. Objects are linked into Viewer. |

Only Contracts can be [installed](../operations/build.md#install-the-frame-types);
the other targets come from a source build. `HEADLESS` exposes the same neutral
Engine API without Qt or VTK, and includes the
[native transport](../operations/build.md#native-frame-plane). A wire decode does
not grant storage rights. A native mapping does not own frame budgets or
session lifecycle. The DEFAULT renderer uses the same native transport with
the existing Qt/RHI Viewer and the application's existing Engine/Broker owner.
Viewer scene ownership is unchanged.


## Purpose

GraphicsEngine takes `GraphicsFrame` values, owns their memory, and shows, saves, measures or sends them when the consumer asks. [Definitions](engine-api.md#definitions) names the parts and [Layers](engine-api.md#layers) gives the target libraries; until the listed [changes](engine-api.md#what-changes) land, file and analysis code is still built into the Viewer library.

- `GraphicsEngine` owns frame memory: admission, budget, reuse and release. It has no display role.
- `GraphicsViewer` owns display: one accepted immutable root per registered source (the implicit source included), its presentation queue, settings, ROI editing and result panels. Display modes are views of the active source's root, not separate data. Analysis tools measure the root's components and fields.

Neither discovers devices, decodes vendor SDK buffers, installs a global theme, or owns a consumer's session lifecycle.


```text
producer-owned SDK buffer
    -> external decoder/adapter
    -> GraphicsFrame
    -> GraphicsEngine: admission and frame memory
    -> GraphicsViewer: presentation ingress, one accepted root per source
       |-- ImageViewBackend / MultiSourceImageBackend
       |-- View3DBackend
       `-- AnalysisPanelManager
```

No SDK buffer may survive its vendor callback unless the decoder creates an explicit lease or owned copy. Backends may retain only owned neutral values or backend-native representations whose lifetime is tied to the current scene generation.


## Dependency Boundary

The renderer target generates `GraphicsEngineExport.h` and exposes its binary
include directory through `GraphicsEngine::Viewer`. Public QObject-derived
renderer/controller classes use `GRAPHICSENGINE_EXPORT`, including their static
Qt metadata. Shared Windows consumers require the generated import declarations;
automatic function exports alone do not cover metadata access. Internal renderer
classes stay outside that export surface; shared Windows consumers receive an
internal-only import declaration for their Qt static metadata. Static builds
generate an empty export macro. Contract-only consumers neither generate nor
include this renderer header.

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers with no Qt, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::Viewer` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.

Renderer-neutral owners include no VTK/QVTK header: `src/graphics/rhi/`, `src/graphics/data/` (including `ScreenProjection.h`), and `src/engine/GraphicsViewer.{h,cpp}`. The configure-time `graphicsengine_assert_neutral_includes_no_vtk` guard enforces this. `View3DBackend` (`src/engine/backends/`) hosts the RHI widget directly; VTK is confined to the optional file-codec target (`GraphicsEngineVtkFileCodecs`) and its output router when `GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS` is enabled.
