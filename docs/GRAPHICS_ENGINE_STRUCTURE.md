# GraphicsEngine Structure

## Purpose

GraphicsEngine owns visualization and analysis of neutral data. It does not discover devices, decode vendor SDK buffers, install a global theme, or own a consumer's session lifecycle.

## Public Contracts

- `GraphicsImage`: shared storage plus validated dimensions, stride, bit depth, and pixel format for native 2D input.
- `RangeFrame`: organized range values, optional auxiliary channels, invalid semantics, and physical calibration metadata.
- `PointCloudData` and `SurfaceMeshData`: owned 3D geometry.
- `GraphicsScene3D`: Snapshot or explicit Patch updates over color, range, point-cloud, and mesh resources.
- `GraphicsPresentationFrame`: a neutral payload, optional mode hint, route-generation token, sequence, and GUI-thread completion hook.
- `GraphicsPresentationPolicy`: bounded Ordered, coalescing LatestOnly, or Strict admission. Strict waits for the corresponding 2D paint/3D render only for non-GUI callers; GUI-thread callers apply directly and must use `whenPresentationFinished()` when they need a separate render-completion callback.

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
- Strict preserves order. A non-GUI caller waits until the corresponding 2D paint or 3D render returns; a GUI-thread caller applies directly and does not block its own event loop.
- A route token invalidates stale producer generations before admission or GUI application.
- Shutdown rejects new frames and releases blocked waiters.

Direct `setImage`, `setRangeFrame`, `setPointCloud`, and `setScene3D` methods remain compatibility paths. New worker-driven streams should use presentation admission so ordering, backpressure, stale rejection, and teardown share one contract.

## Scene Routing

`GraphicsScene3DUpdateMode::Snapshot` replaces the complete resource cohort and is the safe default. `Patch` requires explicit Set and Clear masks; resources named by neither mask are retained. Display routing selects Image2D, Range2D, Surface3D, or PointCloud3D only when the scene contains a compatible resource.

An automatic mode hint may select a mode when the payload kind changes, but repeated hints do not override a user's manual choice. File-load fallback is temporary and must restore the previous compatible preference.

## Backends

### 2D

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. `ImageViewWidget` retains Qt's default antialiasing dirty-region padding while using minimal viewport updates, so moving cosmetic overlay strokes repaint their former edge pixels. `MultiSourceImageBackend` retains independent source state for grid or tab layouts. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

### 3D

`VtkViewBackend` and `VtkViewWidget` own VTK renderers, actors, interaction, reset-view state, and completion. `RangeFramePointCloudBuilder`, `SurfaceRenderPath`, and `PointCloudRenderPath` derive backend-native geometry from neutral inputs.

### Analysis

Statistics table interaction selects a complete output row for both left-click and right-click. The viewport handles the context-menu event directly so row-scoped Delete and table-scoped Clear remain available when the host applies a custom table style.

`AnalysisDataBuilder` derives line, projection, histogram, and statistics values. `AnalysisPanelManager`, `PlotViewWidget`, and `StatisticsTableWidget` own presentation. `StatisticsTableWidget` is one shared tab for Statistics-tool results; each accepted Statistics result is appended in output order and displays its local result time, while each Histogram, Projection, and Line Profile request creates a new independent result tab. Profile tab titles use `<function> (<region>)`, such as `Histogram (R1)`; repeated requests keep their own plots and receive `- 2`, `- 3`, and later suffixes. Deleting a region removes all of its retained Statistics entries and all of its profile tabs, right-click Delete removes only the row under the pointer, and right-click Clear removes every retained entry. Profiling plots expose `Default` and `Range` drag modes through compact 20px actions aligned at the upper right in the order Default, Range, Clear, gap, Zoom In, Zoom Out, Fit; the action group uses 14px icon glyphs, a 26px panel height matching the series legend, and uses an 8px button inset with 5px panel padding and a 5px right panel edge inset. `Default` pans the X axis, while `Range` retains only the two most recent X intervals, labels them A/B in the plot with distinct colors, and reports each interval's X-axis distance, Y-axis average, and `Delta (A - B)` using the plotted axis labels. Plotted axis, tooltip, and comparison values retain at least four decimal places of precision when needed, keep the existing higher precision for small magnitudes, and omit unnecessary trailing places; unavailable values remain `n/a`. A fixed in-plot comparison panel is anchored below the upper-right action group after each completed selection, shares its right edge, and separates the A, B, and Delta groups with readable vertical spacing; it does not follow the pointer, while hovering A or B only emphasizes that range and its matching summary rows. Native point tooltips are not used in `Range`. The selected intervals remain visible and are preserved when switching back to `Default`; Clear remains available while comparison state exists and clears the point and range comparisons when activated. After a third selection, the former B becomes A and the new interval becomes B. The overlay model supports Line and one rotatable Rectangle geometry (`center`, `width`, `height`, `angle`); no separate rotated-rectangle shape is exposed. Rectangle rotation uses four invisible outside-corner rotation zones; the existing resize points remain unchanged, and dragging a zone uses the standard open/closed-hand interaction while rotating around the center. `Shift` snaps interactive Line directions and Rectangle rotation to absolute 45-degree axes. Stable overlay labels use `L<id>` and `R<id>` and ignore the viewport transform so their screen size remains constant; Clear removes all shapes and results and resets the source-local label sequence. Region-scoped result tabs use the same suffix, such as `Histogram (R2)`. `[`/`]` and `Shift+[`/`]` provide snapped +/-45 and +/-90 degree keyboard rotation. Creating either shape initially opens a Statistics result for that shape. Moving or resizing a Line changes only its geometry; Line Profile is requested explicitly through the `Profile` context action or double-click. Later context actions target the hovered Line or Rectangle, or the full image; Delete removes the hovered shape and its result tabs, while Clear removes all shapes and results. Line Histogram/Statistics use the sampled line values, while Rectangle sampling uses pixel centers and Projection bins follow the Rectangle's local axes. Range2D profile axes use calibrated physical coordinates when available and pixel axes otherwise; Script Editor image/frame access remains pixel-indexed.

The visible vertical Y-axis title (`Count`, `Value`, or the data label) is the clickable range control. Clicking the title opens a compact editor beside the axis with an `Automatic`/`Manual` mode selector; Automatic applies immediately, while valid Manual edits update the plot as values change and an invalid pair keeps the last valid range while exposing validation through the fields. The editor width follows its form content without a separate Apply action. Changing interaction mode, comparison ranges, or Clear does not reset the manual Y-axis range. Fit resets the X view while retaining a manual Y range. The plot draws light translucent rounded panels behind the upper-left series legend and upper-right controls so overlay content remains visually separated from the data without fully obscuring it.

### File I/O

`GraphicsInputFileLoader` and `GraphicsSceneFileLoader` load supported images, CSV ranges, scalar depth rasters, point clouds, and meshes. Long-running loads use worker execution and stale-result rejection. File parsing preserves topology and invalid values and must bound allocation before materializing large input.

`GraphicsImageFileWriter` owns the 2D Save path. It writes the full-resolution source representation rather than the zoomed or color-layer display view. PNG, TIFF, PGM, and PPM are lossless where their source precision is representable; BMP is uncompressed, and JPEG uses a high-quality lossy encode. TIFF uses libtiff when available and otherwise falls back to a Qt TIFF writer. `MultiSourceImageBackend::hasDisplayableImage()` includes pending active-source input, so the toolbar Save action becomes available as soon as `setImage()` accepts an image, before deferred presentation applies it. Save result messages use the host-installed `GraphicsEngineMessageBox` presenter and fall back to Qt message boxes when no host presenter is installed.

## Dependency Boundary

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers and their Qt6::Gui requirement. It has no Qt Widgets, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::GraphicsEngine` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.

## Active High-Impact Debt

1. The VTK/OpenGL backend is preinitialized intentionally to move native context creation out of a visible 2D-to-3D switch and prevent flicker. Keep one child and verify reuse; this is not a lazy-creation optimization.
2. Surface conversion materializes the full organized source grid in VTK to preserve exact geometry; representative 2 MP/12 MP RSS and apply-time measurements remain required before choosing a lossless memory strategy.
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
