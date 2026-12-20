# Ownership and dependency boundaries

## Runtime and package boundaries

| Owner | Responsibility | Dependencies |
| --- | --- | --- |
| `GraphicsEngine::Contracts` | Neutral frame/layout values and immutable backing contracts | C++ standard library |
| `GraphicsEngine::FrameWire` | Encode and validate frame payload metadata | Contracts; does not schedule frames or own backing |
| `GraphicsEngine::Engine` | Producer admission, managed storage reuse, budgets and backing lifetime | Contracts, threads and platform backing; in the default composition the existing Qt LocalIpc adapter supplies backing |
| Native shared region operations | Create/map/duplicate/close using OS rights, with no resource policy | OS primitives; shared by the two compositions |
| `GraphicsEngine::NativeIpc` | Bounded messages and local OS descriptor transfer | Native Engine owns descriptor handles; no Qt, VTK or renderer |
| `GraphicsEngine::FramePlane` | Process negotiation, epochs, credits, notification and lease lifecycle | Engine, FrameWire and one selected IPC ABI; only the DEFAULT Qt compatibility variant exposes Qt Core types |
| `GraphicsEngine::Viewer` | GUI-affine source bindings, accepted-root transactions, topology, projection and rendering | Presentation adapters and Qt/VTK |

`HEADLESS` exposes the same neutral Engine API without Qt or VTK. Its
[default native transport](../operations/build.md#native-frame-plane)
on supported platforms is also installable; FramePlane stays source-only
because it owns registrations against the private Broker. A wire decode does
not grant storage rights. A native mapping does not own frame budgets or
session lifecycle. The Qt compatibility composition uses the same native
platform operations while retaining its existing error and ownership
contracts. A DEFAULT source build may opt into that same native transport
while retaining Qt/VTK for its Viewer. It replaces the Qt transport in
the graph, not the Viewer or the application's existing Engine/Broker owner.
Viewer scene ownership is unchanged.


## Purpose

GraphicsEngine owns visualization and analysis of the scene of accepted `GraphicsFrame` roots, one immutable root per registered source (the implicit source included). Display modes are views of the active source's root, not separate data. Analysis tools measure the root's components and fields. It does not discover devices, decode vendor SDK buffers, install a global theme, or own a consumer's session lifecycle.

The `GraphicsEngine` widget is the façade for presentation, file loading, settings, and analysis.


```text
producer-owned SDK buffer
    -> external decoder/adapter
    -> owned neutral payload
    -> GraphicsEngine presentation ingress
    -> one GraphicsFrame state
       |-- ImageViewBackend / MultiSourceImageBackend
       |-- VtkViewBackend
       `-- AnalysisPanelManager
```

No SDK buffer may survive its vendor callback unless the decoder creates an explicit lease or owned copy. Backends may retain only owned neutral values or backend-native representations whose lifetime is tied to the current scene generation.


## Dependency Boundary

The renderer target generates `GraphicsEngineExport.h` and exposes its binary
include directory through `GraphicsEngine::Viewer`. QObject-derived
renderer/controller classes use `GRAPHICSENGINE_EXPORT`, including their static
Qt metadata. Shared Windows consumers require the generated import declarations;
automatic function exports alone do not cover metadata access. Static builds
generate an empty export macro. Contract-only consumers neither generate nor
include this renderer header.

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers with no Qt, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::Viewer` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.
