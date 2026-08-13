# GraphicsEngine Structure

## Purpose

GraphicsEngine owns visualization and analysis of neutral data. It does not discover devices, decode vendor SDK buffers, install a global theme, or own a consumer's session lifecycle.

## Public Contracts

- `GraphicsImage`: shared storage plus validated dimensions, stride, bit depth, and pixel format for native 2D input.
- `RangeFrame`: organized range values, optional auxiliary channels, invalid semantics, and physical calibration metadata.
- `PointCloudData` and `SurfaceMeshData`: owned 3D geometry.
- `GraphicsScene3D`: Snapshot or explicit Patch updates over color, range, point-cloud, and mesh resources.
- `GraphicsPresentationFrame`: a neutral payload, optional mode hint, route-generation token, sequence, and GUI-thread completion hook.
- `GraphicsPresentationPolicy`: bounded Ordered, coalescing LatestOnly, or render-completing Strict admission.

The `GraphicsEngine` widget is the façade for presentation, file loading, settings, and analysis.

## Ownership Map

```text
producer-owned SDK buffer
    -> external decoder/adapter
    -> owned neutral payload
    -> GraphicsEngine presentation ingress
    -> scene state
       |-- ImageViewBackend / MultiSourceImageBackend
       |-- VtkViewBackend
       `-- AnalysisPanelManager
```

No SDK buffer may survive its vendor callback unless the decoder creates an explicit lease or owned copy. Backends may retain only owned neutral values or backend-native representations whose lifetime is tied to the current scene generation.

## Presentation Ingress

The ingress is the concurrency authority for live data:

- Ordered keeps one pending frame, preserves FIFO order, and blocks a worker while full.
- LatestOnly keeps one pending frame and replaces it with the newest frame.
- Strict preserves order and waits until the corresponding 2D paint or 3D render returns.
- A route token invalidates stale producer generations before admission or GUI application.
- Shutdown rejects new frames and releases blocked waiters.

Direct `setImage`, `setRangeFrame`, `setPointCloud`, and `setScene3D` methods remain compatibility paths. New worker-driven streams should use presentation admission so ordering, backpressure, stale rejection, and teardown share one contract.

## Scene Routing

`GraphicsScene3DUpdateMode::Snapshot` replaces the complete resource cohort and is the safe default. `Patch` requires explicit Set and Clear masks; resources named by neither mask are retained. Display routing selects Image2D, Range2D, Surface3D, or PointCloud3D only when the scene contains a compatible resource.

An automatic mode hint may select a mode when the payload kind changes, but repeated hints do not override a user's manual choice. File-load fallback is temporary and must restore the previous compatible preference.

## Backends

### 2D

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. `MultiSourceImageBackend` retains independent source state for grid or tab layouts. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

### 3D

`VtkViewBackend` and `VtkViewWidget` own VTK renderers, actors, interaction, reset-view state, and completion. `RangeFramePointCloudBuilder`, `SurfaceRenderPath`, and `PointCloudRenderPath` derive backend-native geometry from neutral inputs.

### Analysis

`AnalysisDataBuilder` derives line, projection, histogram, and statistics values. `AnalysisPanelManager`, `PlotViewWidget`, and `StatisticsTableWidget` own presentation. Analysis must use the same calibration and selected field as hover/render presentation.

### File I/O

`GraphicsInputFileLoader` and `GraphicsSceneFileLoader` load supported images, CSV ranges, scalar depth rasters, point clouds, and meshes. Long-running loads use worker execution and stale-result rejection. File parsing preserves topology and invalid values and must bound allocation before materializing large input.

## Dependency Boundary

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers and their Qt6::Gui requirement. It has no Qt Widgets, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::GraphicsEngine` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.

## Active High-Impact Debt

1. The VTK/OpenGL backend is preinitialized intentionally to move native context creation out of a visible 2D-to-3D switch and prevent flicker. Keep one child and verify reuse; this is not a lazy-creation optimization.
2. Surface conversion materializes full-grid point and cell arrays without a renderer-owned sampling or tiling gate.
3. Conversion and rendering contain unbounded OpenMP regions without a library-wide concurrency budget.
4. Complete range frames can be copied and analyzed synchronously on the GUI thread.
5. Scene authority is divided between neutral scene state and backend-retained representations, increasing mixed-cohort and memory-retention risk.

Resolve these in that order only with representative 2 MP and 12 MP inputs, allocation/peak-memory evidence, queue statistics, and p95 presentation latency. Lazy representations must remain request-driven; a performance change must not discard calibration, invalid values, topology, or deterministic admission.

## Compatibility Debt

- `QImage` input cannot express all native packing and stride semantics.
- Named-source APIs preserve older multi-view behavior outside the scene snapshot contract.
- Direct setters marshal compatibility calls but do not define a producer route lifecycle.
- The contracts target no longer exposes OpenMP; the full renderer keeps its runtime policy private, while adapter conversion targets declare any own OpenMP requirement explicitly.

Do not remove a compatibility API without a replacement, call-site inventory, and deprecation window. Do not extend it for new live producers.
