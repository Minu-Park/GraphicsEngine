# GraphicsEngine Structure

## Purpose

GraphicsEngine owns visualization and analysis of one accepted `GraphicsFrame`. Display modes are views of that frame, not separate data. Analysis tools measure the frame's components and fields. It does not discover devices, decode vendor SDK buffers, install a global theme, or own a consumer's session lifecycle.

## Public Contracts

- `GraphicsFrame`: the Qt-free authoritative payload containing identified collections of `GraphicsImage`, `RangeFrame`, `PointCloudData`, and `SurfaceMeshData`, resource-local views, registration/group relationships, and shared metadata.
- `GraphicsImage`: shared storage plus validated dimensions, stride, bit depth, and pixel format for native 2D input.
- `RangeFrame`: organized range values, optional auxiliary channels, invalid semantics, and physical calibration metadata.
- `PointCloudData` and `SurfaceMeshData`: owned 3D geometry.
- `GraphicsPresentationFrame`: a `GraphicsFrame`, optional mode hint, route-generation token, sequence, and GUI-thread completion hook.
- Source-aware ingress accepts complete mixed resource frames through `setSourceFrame()`. It retains each source's latest replacement revision. Single-source mixed frames preserve frame-local IDs; multiple mixed sources use source-qualified resource/group IDs in the visible frame. Independent single-image sources retain the preview tabs/grid path. Clear and source re-registration discard retained revisions.
- `GraphicsPresentationPolicy`: bounded Ordered, coalescing LatestOnly, or Strict admission. Strict waits for the corresponding 2D paint/3D render only for non-GUI callers; GUI-thread callers apply directly and must use `whenPresentationFinished()` when they need a separate render-completion callback.

The `GraphicsEngine` widget is the façade for presentation, file loading, settings, and analysis.

## Ownership Map

GraphicsEngine owns source-qualified Live analysis bindings and their
accepted-frame updates. `ImageViewWidget` and `MultiSourceImageBackend` expose
native ROI geometry and lifetime changes for the exact source. The engine
retains no per-frame analysis records: each Live view refreshes in place from
the current matching native payload, field, channel, and ROI, while Static
views keep their displayed data. `AnalysisPanelManager` continues to own the
embedded result tabs and immutable result history. PlotViewWidget exposes an
opt-in graph-overlay Static/Live switch, StatisticsTableWidget an opt-in Live
checkbox per output row, and `refreshAnalysisData()` for same-domain updates
that retain interaction state. The live harness owns only its synthetic source,
native ROI/menu seeding, and validation checks.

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

## Presentation Ingress

The ingress is the concurrency authority for live data:

- Ordered keeps one pending frame, preserves FIFO order, and blocks a worker while full.
- LatestOnly keeps one pending frame per source, replaces it with that source's newest frame, and presents sources in the order they became pending, so a fast source cannot starve another.
- A GUI-thread Ordered call first applies frames already queued by workers, preserving FIFO order.
- `GraphicsPresentationStats` records exactly one outcome per admitted input: `presented`, `skipped` (hidden target or rejected payload), `coalesced`, `staleDiscarded`, or `cancelled` (dropped by clear, re-registration, or shutdown).
- Every non-presented ingress outcome logs its reason, source, sequence, frame ID and resource counts. Derived point-cloud losses log their generation separately. `GraphicsFrame::validationFailureReason()` describes invalid resource/ID/registration contracts without coupling the payload to Qt logging; consuming boundaries emit the reason. These diagnostics do not change admission or completion policy.
- Worker-thread `setFrame()` uses Strict ingress and worker-thread `clearData()` schedules `enqueuePresentationClear()`; neither blocks on a queued GUI call. Destruction waits for worker ingress calls already in flight.
- Strict preserves order. A non-GUI caller waits until the corresponding 2D paint or 3D render returns; a GUI-thread caller applies directly and does not block its own event loop.
- A range-derived PointCloud3D cloud is built on one engine-owned worker: one running build, one pending slot (latest wins), and a generation that drops superseded or cancelled results. The previously shown cloud stays until the current result is applied. Presentation completion in PointCloud3D is parked while a build is in flight, so Strict waits for the derived render. Clear, a mode or payload change, and destruction invalidate the build; destruction waits for the running job, which touches only its shared source grid.
- A route token invalidates stale producer generations before admission or GUI application.
- Shutdown rejects new frames and releases blocked waiters.

All accepted visual data enters through `GraphicsFrame`; worker-driven streams use presentation admission so ordering, backpressure, stale rejection, and teardown share one contract.

## Scene Routing

Input FPS remains hidden until a source has accumulated one second of input.
A pause longer than one second restarts this warm-up. The displayed rate measures
accepted view inputs, rather than the camera's hardware frame clock.

Each accepted `GraphicsFrame` replaces the complete resource collection. One active resource defines the presentation cohort: the exact resource is retained, an explicit image/range registration edge is honored, and other kinds resolve only from the same non-empty group. Image and range resources share the multi-source tab/grid backend; selecting either switches to its 2D mode and cohort. An unrelated group is never used as a missing-kind fallback.

When a replacement frame retains the active resource ID, that resource and cohort remain selected. Otherwise the engine selects the first image, range, point cloud, or surface in that order. The statusbar mode menu lists only modes backed by the active cohort; selecting another 2D source activates its cohort. Retained backend images and prior-frame render caches do not make a mode available.

## Backends

### 2D

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. Native tiles convert the exact logical viewport for both live frames and pan; byte and Bayer alignment is the only expansion, and acceptance uses that same viewport rectangle. Pixel hover is bounded to 10 Hz and guarantees one trailing update; ordinary QImage classification uses declared color metadata, while native tiled formats decode only the alignment-sized neighborhood around the pointed pixel. A live source keeps its installed hover provider across frame replacements, so a stationary pointer keeps reporting source coordinates and values instead of being cleared each frame. A frame that keeps the same visible sources, active page, and layout does not hide those pages; a Leave event does not clear hover while the pointer is still inside the viewport. After a real layout change, the page still under the pointer republishes its readout. `ImageViewWidget` retains Qt's default antialiasing dirty-region padding while using minimal viewport updates, so moving cosmetic overlay strokes repaint their former edge pixels. `MultiSourceImageBackend` retains independent source state for grid or tab layouts and reconciles stable resource IDs in place across frame revisions. Multiple 2D resources default to Tabs to bound conversion work; an explicit Grid selection remains active across later one/many-resource revisions. Tabs present only the active source; Grid intentionally presents every visible source. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

`ImageViewBackend` keeps the presentation state and delegates to backend-internal units: `NativeImageConversion` (full-frame decode, native tile crop and conversion, tile layout, declared mono window width), `NativePixelDecoding` (component, CFA phase, and YCbCr readers shared by conversion and hover), `ImageHoverSampler` (stateless native and RangeFrame pointer readouts), and `NativeTileScheduler` (one running tile conversion, one latest-wins pending slot, the generation that retires stale results, and the displayed tile that covered requests reuse). Per-format layout comes from `GraphicsImagePixelFormatInfo` in `GraphicsImage.h`, the one format table shared with validation and analysis; consumer-specific policies, such as which formats honor `declaredMonoSourceBits`, stay with each consumer.

### 3D

Organized picks retain a row and column across grid-size changes; a cropped or invalid sample hides the marker until it returns. `SurfaceRenderPath::rangeGridSize()` exposes the current grid dimensions for this lookup. Range2D FirstFrame ranges pin the first valid observations, matching the 3D policy. Range-derived point-cloud auxiliary scalars use the independent Intensity/Confidence validity predicates, with invalid samples represented as NaN for coloring while their valid geometry is retained.

`VtkViewBackend` and `VtkViewWidget` own VTK renderers, actors, interaction, reset-view state, and completion. `RangeFrameGeometryBuilder`, `SurfaceRenderPath`, and `PointCloudRenderPath` derive backend-native geometry from `RangeFrame` predicates (`hasPhysicalXY`, `hasUniformPhysicalXY`, `canDerivePointCloud`, `canDeriveSurface`). Both render paths take their Rainbow lookup table, finite scalar scan, and Fixed/FirstFrame/per-frame table range from `graphics/vtk/VtkScalarColorMapping.h`. `SurfaceRenderPath` keeps VTK's automatic vertex-buffer shift/scale; `PointCloudRenderPath` applies it only while `PointCloudRenderOptions::recenterCoordinates` is on, and rebinds its owned coordinates on each switch because VTK keeps a buffer's last shift/scale after the method is disabled. A `PixelGrid` `RangeFrame` is a Range2D source and a Surface3D height map via `heightMapXAt`/`heightMapYAt` (column/row + physical Z); `xScale` is not a pixel pitch. Range2D hover and analysis use physical X/Y when `hasPhysicalXY()` is true (UniformPhysical or ExplicitXY). Pixel aspect still uses UniformPhysical pitch only. Derived point-cloud views from UniformPhysical/ExplicitXY stay in the current renderer revision; they are not written back into `GraphicsFrame`. Physical sample coordinates are `physicalXAt` / `physicalYAt` / `physicalZAt`.

### Analysis

Analysis measures the accepted `GraphicsFrame`. `AnalysisSourceResolver` binds Histogram/Measure/Profile to a present `RangeFrame` or `GraphicsImage`; display mode only supplies the default component. Explicit mesh/cloud operations stay undefined.

- Measure table interaction selects a complete output row for both left-click and right-click. The table exposes `interactionMode="row"`, disables wrapping, and uses a fixed single-line row height; Resources paints one continuous row surface instead of independent selected-cell pills. The row contract is `Target | Field | Unit | Valid / Total samples | Min | Max | Mean | StdDev (population) | Time`; units appear only when declared, and `native` remains a value domain rather than a unit. The viewport handles the context-menu event directly so row-scoped Delete and table-scoped Clear Measure Rows remain available when the host applies a custom table style.

`AnalysisDataBuilder` derives line, projection, histogram, and Measure values. Producer adapters carry semantic field descriptors, declared units, domains, and field-specific validity into the immutable analysis snapshot; display conversion never renames or invalidates an independent auxiliary field. Known native image layouts are read directly from the original payload for metrology, so packed and wide samples are not reduced to display pixels; JPEG is explicitly decoded, and untyped Raw payloads remain unavailable until a decoder contract exists. Histogram construction is type-aware: an integer component is one source-code bin in `Automatic`/`Exact` mode when the representable or observed span can be materialized; a wider integer domain remains source-integral and uses observed-domain aggregate bins when a dense one-code layout would be unsafe. The 16-bit boundary is therefore a dense-all-codes allocation ceiling, not an input bit-depth limit; total RGB/RGBA width is never confused with per-component depth. `HistogramBinPlanner` (AnalysisCore) plans the bins of image channels and RangeFrame fields; the rules that intentionally differ between them are named by `HistogramBinRules`. `PlotViewWidget` reads its series reductions from `PlotSeriesSummary` and caches means, interval summaries, and the Y-clipped flag per displayed-data revision and projection role. `AnalysisPanelManager`, `PlotViewWidget`, and `StatisticsTableWidget` own presentation. `StatisticsTableWidget` is one shared Measure tab for new Measure results; each accepted result is appended in output order and displays its local result time, while each independent Histogram, Projection, and Line Profile request creates a new result tab. A Histogram bin mode, width, or count change from the X-axis editor is a linked display recalculation: the new immutable record is retained, but the visible parent Histogram tab is refreshed in place. Legacy Statistics input remains accepted only at the compatibility boundary. Profile tab titles use `<function> (<region>)`, such as `Histogram (R1)`; repeated independent requests keep their own plots and receive `- 2`, `- 3`, and later suffixes. ROI deletion no longer invokes panel or result-store cleanup; explicit view/result actions control cleanup. Profiling controls expose `Inspect`, `Interval Compare`, `Clear`, `Zoom In`, `Zoom Out`, and `Fit`; all plot modes share one right-anchored action-set/readout alignment, and Projection places its X/Y selector immediately to the action set's left. Inspect presents a live point until click, then keeps the clicked point as A while presenting pointer movement as live B; each inspected series displays one combined X/Y annotation at its marker, while the vertical guide remains a locator only. A/B is rendered as a separate leading identity column, and all X/Y rows share one aligned value column. After A is pinned, the upper-right Readout reports comparison-only X and per-series Y `Delta (B - A)` values. Exact Histogram inspection resolves each containing bin and anchors the guide, marker, and combined annotation at its center. Interval Compare attaches one combined X-range/Y-mean annotation to each A/B band, includes every active series in that annotation, uses the same aligned two-column layout, and keeps mean lines as unlabeled locators; its upper-right Readout appears only after two completed ranges and reports comparison-only `Delta (B - A)` values. Plot annotations repeat neither producer field name nor axis title: they use `X`, `Y`, and `Y (Mean)`, append only declared units such as `X (px)`, and add only necessary multi-series qualifiers such as `Y [Red]`. Histogram `Y (Mean)` is the compact rendering of canonical `Mean bin count` against the explicit count axis; retained metrics keep the canonical name, while comparison output reports one labeled metric per line and uses the plotted count-field name plus `Share (pp)`. Interval X annotations use `a ≤ x < b` for authoritative Histogram bin edges and `a ≤ x ≤ b` for inclusive sampled ranges. Native data point tooltips are not used, while control tooltips remain allowed. Line Profile uses cumulative path distance, and Projection uses local ROI axes with source-count weighting. RangeFrame profiles use calibrated physical coordinates when available and pixel axes otherwise.

The visible vertical Y-axis title is the producer-defined field label, with a declared unit appended only when available. Clicking the title opens a compact editor beside the axis with an `Automatic`/`Manual` mode selector; Automatic applies immediately, while valid Manual edits update the plot as values change and an invalid pair keeps the last valid range while exposing validation through the fields. The editor width follows its form content without a separate Apply action. Changing interaction mode, comparison ranges, or Clear does not reset the manual Y-axis range. Fit resets the X view while retaining a manual Y range. Axis endpoint values remain inside the plot span: X minimum/maximum labels align to the left/right plot edges, and Y maximum/minimum labels align to the top/bottom plot edges. The plot draws light translucent rounded panels behind the upper-left series legend and upper-right controls so overlay content remains visually separated from the data without fully obscuring it.

### Presentation settings and chrome

`GraphicsDisplayOptions::limitToMonitorRefresh` defaults to `true` and paces 2D
image/range payload application to the current monitor refresh rate. Disabling
it flushes a pending pacing timer and applies subsequently arriving payloads
immediately on the GUI thread. It does not change source acquisition, ingress
slot bounds, Ordered/LatestOnly/Strict semantics, vsync, or 3D scheduling.
Consumers use `setDisplayOptions()` and GUI-thread `displayOptions()` readback;
the settings panel uses the same authority. Persistence remains consumer-owned.

The settings panel displays copies of `presentationStats()` on opening and on
the existing 500 ms GUI status timer while visible. Counters describe ingress
application outcomes, not GPU renders: Input, Coalesced, Applied, Stale,
Cancelled, Skipped, Pending and Peak pending. Closing the panel adds no polling.

Mode actions start hidden and disabled. A scene with one supported mode uses
`EngineStatusMode`, a plain label; multiple modes use `EngineStatusModeButton`.
Histogram X-axis and Y-axis editor controls share the same painted hover panel;
non-Histogram X-axis labels remain non-interactive.

### File I/O

`GraphicsInputFileLoader` owns neutral image decoding. `GraphicsSceneFileLoader`
returns owned `GraphicsFrame` values for native scene, range, depth, point-cloud,
and mesh files; third-party format compatibility lives under
`engine/thirdparty` and is not referenced by `GraphicsEngine`. Long-running
loads use worker execution and stale-result rejection. File parsing preserves
topology and invalid values and must bound allocation before materializing large
input.

`GraphicsSceneFileIO` owns the `.gfd` round-trip container. Version 4 stores all resource arrays, descriptors, registration/group relationships, metadata, and resource-local 3D initial views as native payloads; `GraphicsImage` is written by row layout and descriptor rather than PNG/`QImage`. Display mode and active resource are viewer state and are not stored. Range-derived point clouds and surfaces are not baked into the file. Leaf export uses only the active resource cohort; VTP is the loss-preserving geometry interchange choice, while VTI and VTS preserve the selected organized RangeFrame for regular and explicit-coordinate grids. ASCII PLY and the existing image writers remain explicit export choices. Engine Save of standalone geometry loaded through VTK copies the same RGB, Height, scalar, and triangle snapshot used by `GraphicsSceneFileLoader`; the backend keeps a shallow source-polydata view so renderer-only arrays are excluded without duplicating point or cell buffers.

`GraphicsImageFileWriter` owns the 2D Save path. It writes the full-resolution source representation rather than the zoomed or color-layer display view. PNG, TIFF, PGM, and PPM are lossless where their source precision is representable; BMP is uncompressed, and JPEG uses a high-quality lossy encode. TIFF uses libtiff when available and otherwise falls back to a Qt TIFF writer. Engine Save orders formats by the current display mode: Image2D and Range2D default to PNG and the other image writers, with `.gfd` later in the list; Surface3D and PointCloud3D default to `.gfd`, then PLY/VTP/VTI/VTS interchange, then an optional screenshot. The toolbar Save action becomes available when a complete `GraphicsFrame` with a saveable image or geometry is accepted, before deferred presentation applies it. Save result messages use the host-installed `GraphicsEngineMessageBox` presenter and fall back to Qt message boxes when no host presenter is installed.

## Dependency Boundary

The renderer target generates `GraphicsEngineExport.h` and exposes its binary
include directory through `GraphicsEngine::GraphicsEngine`. QObject-derived
renderer/controller classes use `GRAPHICSENGINE_EXPORT`, including their static
Qt metadata. Shared Windows consumers require the generated import declarations;
automatic function exports alone do not cover metadata access. Static builds
generate an empty export macro. Contract-only consumers neither generate nor
include this renderer header.

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers with no Qt, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::GraphicsEngine` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.

## Active High-Impact Debt

1. The VTK/OpenGL backend is preinitialized intentionally to move native context creation out of a visible 2D-to-3D switch and prevent flicker. Keep one child and verify reuse; this is not a lazy-creation optimization.
2. Surface conversion materializes the full organized source grid in VTK to preserve exact geometry; representative 2 MP/12 MP RSS and apply-time measurements remain required before choosing a lossless memory strategy.
3. Conversion and rendering contain unbounded OpenMP regions without a library-wide concurrency budget.
4. Complete range frames can be analyzed synchronously on the GUI thread; Surface3D topology is still applied there (the derived point cloud is not).
5. Frame authority is divided between the accepted GraphicsFrame and backend-retained representations, increasing memory-retention risk.

Resolve these in that order only with representative 2 MP and 12 MP inputs, allocation/peak-memory evidence, queue statistics, and p95 presentation latency. Lazy representations must remain request-driven; a performance change must not discard calibration, invalid values, topology, or deterministic admission.

## Compatibility Debt

- `QImage` input cannot express all native packing and stride semantics.
- Named-source APIs preserve multi-view behavior outside the single-frame payload.
- Direct setters are not part of the live producer contract; producers submit complete GraphicsFrame values.
- The contracts target no longer exposes OpenMP; the full renderer keeps its runtime policy private, while adapter conversion targets declare any own OpenMP requirement explicitly.

Do not remove a compatibility API without a replacement, call-site inventory, and deprecation window. Do not extend it for new live producers.

## Native scalar image files

`GraphicsInputFileLoader::loadFrame` is the image-file authority. TIFF is decoded
through libtiff directly into native resources, all IFDs in one atomic frame.
Scene-file TIFF routing delegates to this same authority; no float TIFF is
implicitly calibrated as Range. The singular QImage compatibility loader
refuses wide or multi-image input. Unsupported pages reject the complete file.

`GraphicsImageScalar.h` supplies exact uint32/int32/float32 reads to conversion,
hover, and analysis. Display windows live in copied display options and do not
modify samples. Cropped native tiles use the full source window. The image
writer has an explicit native scalar TIFF path; regular preview conversion
remains separate. No presentation queue or OpenMP budget is changed.

Scalar Image Surface is an additional display representation owned by
`SurfaceRenderPath::setScalarImage`. The source remains a GraphicsImage, with
pixel-index X/Y and raw-value Z. Double points/scalars avoid uint32 precision
loss. Grid pick maps retain source sample identity across invalid holes, and
image tabs remain visible while the VTK surface is active. Eligibility is shared
through `graphicsImageCanFormSurface`, with a 4,194,304-sample bound. This path
adds no RangeFrame, physical units, presentation queue, or OpenMP region.

## Optional runtime diagnostics

A consumer controls `setDiagnosticsEnabled()` on the GUI thread; it defaults to
OFF. `diagnosticSnapshot()` returns no data when disabled. A new enabled epoch
resets bounded apply and VTK CPU Render distributions. Collection visits retained
CPU array metadata without reading samples or copying scene payloads. Address-span
union prevents source/mirror/VTK aliases from being double-counted; vector capacity
is a separate ledger. Non-contiguous external VTK arrays are excluded to avoid
materialization. Snapshots exclude image staging, GPU buffers, VTK spare capacity,
allocator metadata, pending ingress, worker/analysis snapshots and transient peaks.
VTK CPU timing includes failed Render attempts and does not imply render success. The consumer chooses report cadence and
must label sampled checkpoint peaks and instrumentation overhead accurately.
