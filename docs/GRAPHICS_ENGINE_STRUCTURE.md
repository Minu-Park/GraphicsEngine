# GraphicsEngine Structure

Live analysis observations are owned by `GraphicsEngine::liveAnalysisBindings()`.
Each existing plot or Measure row has a source-qualified binding UUID that
survives sample refresh and row-index shifts, but expires when removed. It is
separate from immutable analysis-result identity. Measure rows also retain an
owner token across Live refreshes. Result/region/row removal and table clear/close
publish one complete surviving owner-to-row map; the engine removes expired
bindings and remaps survivors without resetting their mode or epochs. Row updates
require the owner token, source-qualified region and field to match, so a stale
index cannot overwrite another result. `setLiveAnalysisBinding()` is
the shared GUI/consumer command; missing or unavailable source/ROI/field targets
are refused without creating a view or result record. Detailed diagnostic state
remains opt-in, with empty snapshots while disabled. The existing optional Hz
cap remains a GUI-thread command over adaptive pacing, not a new ingress policy.

## Runtime and package boundaries

| Owner | Responsibility | Dependencies |
| --- | --- | --- |
| `GraphicsEngine::Contracts` | Neutral frame/layout values and immutable backing contracts | C++ standard library |
| `GraphicsEngine::FrameWire` | Encode and validate frame payload metadata | Contracts; does not schedule frames or own backing |
| `GraphicsEngine::Engine` | Producer admission, managed storage reuse, budgets and backing lifetime | Contracts, threads and platform backing; in the default composition the existing Qt LocalIpc adapter supplies backing |
| Native shared region operations | Create/map/duplicate/close using OS rights, with no resource policy | OS primitives; shared by the two compositions |
| `GraphicsEngine::FramePlane` and LocalIpc | Process negotiation, epochs, credits, notification and lease lifecycle | Engine, FrameWire and Qt Core local transport |
| `GraphicsEngine::Viewer` | GUI-affine source bindings, accepted-root transactions, topology, projection and rendering | Presentation adapters and Qt/VTK |

`HEADLESS` exposes the same neutral Engine API without Qt or VTK. It does not
export peer/process APIs or migrate Viewer scene ownership. A wire decode does
not grant storage rights. A native mapping does not own frame budgets or session
lifecycle. The default Qt composition uses the same platform mapping operations
while retaining its existing error and ownership contracts.

## Purpose

GraphicsEngine owns visualization and analysis of the scene of accepted `GraphicsFrame` roots, one immutable root per registered source (the implicit source included). Display modes are views of the active source's root, not separate data. Analysis tools measure the root's components and fields. It does not discover devices, decode vendor SDK buffers, install a global theme, or own a consumer's session lifecycle.

Display transitions commit through `commitDisplayMode`; accepted frame changes and
image-source selection reconcile mode fallback and backend payload through
`reconcileDisplayState`. Surface availability and rendering share
`resolveSurfaceDisplaySource`, derived from current resource aliases rather than
an independently mutable source-kind cache. Named image pages retain their
consumer source key separately from source-local frame resource ids. Incoming
frames do not replace the user's mode preference, and inactive image sources do
not replace the active 3D payload. Existing source snapshots and presentation
admission remain unchanged.

Nested GUI-thread updates merge payload, mode-resolution and chrome requests;
the outermost synchronous boundary applies them before emitting mode changes.
This does not add an ingress queue or defer admission. Render completion
continues through the selected backend's existing completion path. Hidden 2D
sources retain native/range payloads without running display conversion; return
to 2D applies the latest snapshot, and explicit image export materializes it on
demand.

Visibility never decides admission or commit. A hidden viewer (never shown, or
hidden through a parent such as an inactive tab) commits every accepted frame
through the same claim and commit path as a visible one: one source revision, one
`Applied` receipt, current source snapshots, selection, page filters and mode
resolution. Only render-dependent work waits. 2D pages keep their latest payload
and dirty state without converting (`MultiSourceImageBackend` presentation is
suspended); the 3D build and upload are skipped and one pending refresh is
recorded, and a derived range build that is running or queued at the hide or a
hidden commit is dropped instead of being converted or uploaded; automatic Live analysis keeps `refreshPending`; a document view reset
waits. `showEvent()` renders the latest committed state once, presents only the
2D pages that changed, resets a deferred document view and recalculates pending
Live bindings once; it never resubmits, advances a revision or delivers another
receipt, and a reveal without hidden commits does nothing. Repeated hidden
commits therefore keep no render backlog: only the current root is pending, and
the backend keeps the previously rendered content until the reveal. Explicit
requests (view state, color view, 2D zoom/fit/center, 3D camera commands, view
reset, ROI commands and saves) materialize on demand what the reveal would render:
the active 2D page, the deferred 3D payload in a 3D mode and a pending document
reset. Internal resets (document commit, projection) still wait for the reveal. `hideEvent()` suspends 2D presentation
and settles a committed Live ticket's pending barrier targets for this host, so
the render-paced scheduler resumes exactly once instead of waiting for a paint
that cannot happen while hidden. A Live ticket that is still being calculated commits when
it completes, even if the viewer was hidden meanwhile; a result made obsolete by
an ROI, unit or Live edit is discarded instead of being recalculated while hidden.
`Applied`, `presented`, `primaryFrameCommitted` and `fileFrameDisplayed` report
data commits, not paint; exact paint and render outcomes stay with
`presentationTarget()` and `observePresentation()`, which report `SkippedHidden`
for a hidden target.

Settings controls and consumer setters share one settings snapshot
application; unchanged color policies do not reset FirstFrame ranges or rescan
3D scalars. Input cadence uses the same source-key resolver in 2D and 3D.

## Qt presentation consumers

Presentation widgets expose neutral `layoutRole` and `controlRole` Qt properties
for optional consumer themes. Layout names remain diagnostic identifiers. The
module neither installs DesignSystem nor depends on it; plain-Qt layout defaults
remain available when no consumer theme is installed.

`cmake/GraphicsEnginePresentation.cmake` defines `GraphicsEngine::Presentation` from the actual settings, chrome, frame, image, plot and Measure sources. The runtime includes those objects in its existing library. An isolated Qt consumer can include the helper and call `graphicsengine_add_presentation()` without configuring VTK, OpenMP or file-decoding dependencies. Synthetic fixtures supply data through the production view APIs; no alternate layout or rendering policy is introduced. `composeGraphicsEngineFrame()` is the engine's own view composition (toolbar, backend stack with optional analysis pane, optional settings pane, optional source controls, status bar); a consumer adds its backend to the returned stack instead of assembling the chrome in a separate layout, and `setGraphicsEngineChromeVisible()` applies the viewport-only chrome rule. `composeAnalysisPanel()` builds the analysis panel's named root layout and movable, non-expanding result tabs; the runtime panel and a renderer-free consumer share it rather than assembling a second layout. `cmake/GraphicsEngineAnalysisPresentation.cmake` adds `GraphicsEngine::AnalysisPresentation`, a renderer-free archive of the production `AnalysisPanelManager`, `AnalysisCalculator` and result factory. It uses `GraphicsEngine::Cpu` from the build or the installed `GraphicsEngineCpu` package (add its prefix to `CMAKE_PREFIX_PATH`); it does not require Engine or VTK. A consumer drives analysis through the manager's public commands and supplies only source data and state; the factory, tab titles, close buttons and the shared `graphicsEngineImageSizeSummary()` status chip format stay in production code. Compositions (frame root, image source root, grid and page) declare `layoutRole="flush"` rather than fixed metrics; single-content wrappers (backend stack, `ImageViewWidget`) keep zero margins in C++ because viewport geometry drives zoom, labels and hit tests. Presentation remains usable with plain Qt; consumers install their own theme.

## Public Contracts

- `GraphicsSceneFileIO::writeGraphicsFrame/readGraphicsFrame` encode native resources,
  registration, units, views and provenance through caller-owned binary devices.
  File save/load uses the same codec. Readers require a non-sequential device so
  remaining bytes can be checked before payload allocation; consumers own complete
  message limits, transport, device lifetime and publication. Without an explicit
  backing owner, decoded storage has no dependency on the source buffers. With a
  backing owner and QBuffer, aligned image pixels retain a view into that span;
  unaligned typed samples and all vector payloads use owned storage. Consumers
  must keep the span valid and never recycle or modify published retained views.
  An optional neutral `StorageResolver` can supply independently owned,
  aligned image or sample-array spans when reading a QBuffer; a resolved sample
  array must satisfy alignof(T) or the read fails. The consumer validates its
  external references and publication lifetime; the module owns neither IPC nor
  slot reuse.
  File encoding and default decoding retain their existing storage contract.

Viewer value constraints stay with the owning value contracts. Consumers use their
limits and pure validators for input schemas and commands; JSON encoding, caller
permissions, observed revisions and session lifetime remain consumer concerns.
Tests keep independent expected public bounds and verify GUI/command parity,
rather than deriving every expected value from the implementation constants.

| Contract | Authority |
| --- | --- |
| Manual zoom, mapping-coordinate envelope, rotation, dolly and camera representability | `graphics/data/GraphicsViewportState.h` |
| Source layout, display enums/scalar windows, source-qualified channel/Mono changes, Live cap | `engine/GraphicsSceneTypes.h` |
| Opacity, normalized RGB, shading and point size | `graphics/data/GraphicsRenderOptions.h` |
| Manual Rainbow display bounds, including reversed ramps | `graphics/data/GraphicsRainbowRange.h` |

Engine settings and VTK appearance commands reject invalid contract values before
mutation. Validators also identify the first invalid public field; boolean predicates,
consumer errors and engine rejection logs share that diagnostic authority. Applied-settings
notifications are emitted only after acceptance. Widget input bounds and consumer schema
bounds reuse these declarations.
The scalar editor's finite ±1e38 envelope is a presentation limit; the canonical
scalar window accepts finite increasing double endpoints independently of it.

- `GraphicsViewportState.h` owns manual zoom and camera-adjustment limits plus finite/range validation. Camera rotation stays within ±360 degrees and dolly within 0.01–100. Engine, widget and consumer commands share these checks; camera geometry/representability guards remain authoritative before mutation.
- Manual Image2D/Range2D zoom supports 5–102,400%, with shared `Graphics2DViewportState` limits for widgets and consumer commands. Higher magnification gives long numeric labels and units room within physically anisotropic Range cells.
- `ImageViewWidget` paints pixel grids within the exposed image/tile bounds below measurement overlays. Thresholds are 8 logical viewport pixels for the grid and 40 for labels, with a font-fit check; Qt device pixel ratio scales the resulting content on HiDPI screens. Native tile conversion never enlarges aligned source cells: output dimensions are bounded by the aligned source tile, and Qt performs nearest enlargement for zoom/DPR. Direct native formats keep their source-storage view. Pixel labels read native source codes or unit-converted Range fields, independently of display mapping. Unsupported native formats omit labels. Pending tiles keep the displayed revision's captured labels until raster and labels are replaced together. This automatic overlay is presentation-only and adds no measurement, retention, or admission policy.
- Rectangle ROI creation commits all requested geometry before its single region-change notification. Scene reset clears active resource identity. Public VTK geometry setters warn and preserve current geometry/camera on invalid inputs.

- `GraphicsEngine::activeRoi(pageId)` copies the optional analysis-highlighted ROI on the explicitly active populated 2D page. It reads the overlay's owning geometry repository, so removed/cleared identities cannot become a new selection. Pointer hover is separate. Multi-source analysis highlights are exclusive across pages; clearing the analysis selection clears all source highlights. This context does not run analysis or change selection.

- `RoiRepository` owns editable Line and Rectangle geometry shared with the existing overlay controller. Copied records have lifetime-qualified ids and query-observed geometry/name revisions; a removed mutable editing lease cannot restore a record. Public engine ROI commands target an explicitly active populated 2D page, validate geometry and optional revisions before editing, and use the same overlay path without launching analysis. Copied command results include the explicit active-page id, matching the list records. Existing Tabs deactivation clears editable geometry through the empty-image path; expired ids cannot refer to subsequently created records. Page-independent ROI persistence is not introduced. Geometry ownership and immutable analysis-result identities remain separate.

`GraphicsFrame::isValid()` and `validationFailureReason()` share an allocation-free
rule evaluator returning an error enum and borrowed resource context. Only the
rejection formatter constructs strings; valid admission copies no IDs. Duplicate
IDs retain quadratic comparisons over normally small resource collections.

- `GraphicsFrame`: the Qt-free authoritative payload containing identified collections of `GraphicsImage`, `RangeFrame`, `PointCloudData`, and `SurfaceMeshData`, resource-local views, registration/group relationships, and shared metadata.
- Frame content ownership: `GraphicsFrameContentPool` (`src/engine/GraphicsFrameContentPool.h`, header-only Core with no FrameWire or IPC dependency) is a bounded, thread-safe slot pool of `GraphicsFrameContent`. Each content it hands out is owned by a `std::allocate_shared` control block placed inside its slot; the control block's allocator holds the pool, so the pool outlives every outstanding frame, and the slot returns to the free list only when the control block is deallocated. The last frame reference, on any thread, calls `GraphicsFrameContent::reset()`, which drops every span, view, relationship and metadata value while keeping constructed elements and string capacity. A `GraphicsFrameContext` carries an optional pool owned by its source: the Local context and each `GraphicsLocalFrameContextSource` own pools of `kLocalContentPoolCapacity` (8) slots, a frame-plane producer session owns one pool of its granted credit count plus two slots shared by `context()` and `frameSource()`, and the host and reader sessions decode into bounded session pools. `GraphicsFrameBuilder` takes its content from the context's pool on first use and `publish()` hands it to the frame without allocating. A context without a pool, or with an exhausted pool, takes a heap content instead; that fallback is never a failure and is counted in `Stats::fallbacks`, `GraphicsFrameContentPool::unpooledAllocations()` (per binary module on Windows), `GraphicsLocalFrameContextSource::contentPoolStats()`, and `GraphicsFramePlaneStats::contentPoolFallbacks`. The builder keeps up to four reserved allocations inline and records any further ones in `GraphicsFrameContent::reservedRecords`, a reusable list that rides in the pooled slot (cleared at publish, abort and reset, never copied by `revise()`), so a steady frame with any number of reserves, such as a Camera Stereo frame, allocates nothing once the slot is warm. Each `GraphicsProducer::context()` owns a pool of `kLocalContentPoolCapacity` (8) slots, the Local rule, because a Managed producer is bounded by bytes rather than slots or credits; the pool moves with the producer and outlives it while frames are outstanding.
- Resource recycling: `GraphicsFrameContent` holds each resource kind in a `GraphicsResourceList`, which recycles by count. Only the first `size()` elements belong to the frame; elements past it stay constructed in their default state, `clear()` resets used elements without destroying them, and storage grows only past the high-water mark. `GraphicsFrame::images()`, `ranges()`, `pointClouds()` and `surfaces()` return a `GraphicsResourceView` over the used prefix. The builder and content `add*()` calls take `std::string_view` names and a const or rvalue payload and copy-assign both into the next recycled element; an rvalue payload hands over its span references and is left in its default state, a const payload is copied and the caller keeps its references. `setMetadata()` copy-assigns. A producer that keeps its names, metadata and payload descriptors for the run therefore allocates nothing per frame once its pool slot is warm; descriptors can also be assigned on `content().ranges.back()` after adding a fresh payload such as `GraphicsRangeFrameWriter::takeFrame()`.
- Single-kind file imports carry their original component in runtime frame metadata. Display reconciliation prefers an available explicit viewer preference, then the original file component while it is present. Generic scenes use the current compatible mode and normal fallback order. Successful fallbacks log at debug level. A scene with no displayable payload still warns. File-import provenance stays outside the GFD encoding.
- `GraphicsViewer::activeSourceSnapshot()`, `sourceSnapshot(binding)` and `sceneSnapshot()`: GUI-thread sharing of the immutable source roots without copying payloads. A snapshot names the source binding, its committed revision, its descriptor and the original root; the scene snapshot lists every populated source in descriptor order plus the active qualified key. No combined frame is ever built, and a consumer-held root survives replacement, clear and engine destruction.
- `GraphicsEngine::viewState()` copies selection and availability from the actual scene aliases on the GUI thread. Range channel availability belongs to the selected RangeFrame, rather than all resources in the root. The active 2D source is separate from the selected 3D resource; 2D zoom is absent outside a populated 2D mode. This query does not retain payloads or represent 3D camera state.
- View state copies the complete shared `GraphicsDisplayOptions` value, independently of payload lifetime. The existing settings path owns synchronization into Range2D, Surface3D and PointCloud3D color/range mirrors; height Rainbow bounds use canonical millimetres, while scalar/intensity/confidence bounds retain producer numeric units.
- View state also copies `SurfaceRenderOptions` and `PointCloudRenderOptions`. Existing setters apply their render modifiers while keeping inherited color/range fields synchronized with the shared display policy. Explicit point-cloud recentering affects render coordinates and preserves the original frame storage.
- A populated Image2D page reports its backend's actual `ImageColorView` and control availability. Other modes and empty views report no image color state. The image format determines the color model; channel masks and Mono windows remain page-local through the existing color-view command.
- `GraphicsViewportState.h` defines Qt-free copied 2D fit/zoom/visible source-pixel rectangles and render-camera values. View state reports only the active populated backend. Camera coordinates describe rendered scenes, which may include explicit recentering or display transforms; they are not raw source coordinates. Existing manual zoom, fit restoration, camera rotation/dolly and Reset behavior remain authoritative; observation does not share VTK objects or retain source storage.
- Viewport observations include logical source dimensions and the applied scene center. Manual centering uses the existing pan path within source bounds; Fit remains an explicit separate choice. Complete camera assignment validates finite vectors, nondegenerate view/up, clipping, projection values and a conservative numeric envelope. Component magnitudes and view distance are at most 1e100; positive scale, near clipping and view distance are at least 1e-100. Direction/position and clipping separation retain 64 machine-epsilon margins; normalized view/up cross magnitude exceeds 1e-8, and view angle is 0.01–179.99 degrees. Rotation/dolly preflight checks the prospective distance before modifying the camera. Assignment does not replace source data or the initial Reset camera.
- 2D viewport state copies the actual QGraphicsView viewport transform and inverse as row-major homogeneous 3x3 matrices, mapping logical source-pixel positions to viewport-local logical Qt pixels. The matrices incorporate Fit/manual zoom, scrolling and physical pixel aspect ratio. Viewport width/height and device pixel ratio are separate values; consumers multiply viewport logical coordinates by DPR only when they need physical pixels. `transformValid` requires a finite invertible transform; unusable inverse data must not be interpreted as an identity mapping. Nonfinite aspect ratios leave the view unchanged.
- View state includes populated 2D pages in the owning backend's current mode filter and order, plus the existing multiple-source layout availability. Page ids are the opaque `page.<slot>.<serial>` identities of the page identity rule below, taken from the view state and never derived from a resource or source name. `setActive2DSource()` and `setSourceLayout()` use existing activation/layout paths, reject unavailable targets/modes and stay on the GUI thread. They do not enable additional reception or retain new frame histories.
- `GraphicsFrameStorage::declaredRetainedBytes()`: Qt-free overflow-safe accounting of declared readable image storage and buffer/string capacities for explicit consumer admission. Shared storage counts per call; allocator/control-block overhead and allocations beyond readable image size are unknown. It is not a resident-memory bound and is not called by streaming ingress.
- `GraphicsImage`: shared storage plus validated dimensions, stride, bit depth, and pixel format for native 2D input.
- `GraphicsRangeFrameWriter`: fills one organized range in caller-provided or ordinary storage. Its failed-rule code distinguishes invalid dimensions and unsupported block size from refused destination storage. When a destination request was possible, `blockBytes()` gives the required allocation size even if the request failed.
- `GraphicsImageWriter.h`/`writeGraphicsImage()`: the one-copy path from a device buffer into a `GraphicsImage`. Plain copy, row-wise 16/32-bit byte-order swap, 16-bit mono shift, and 16-to-8-bit clamp write caller-provided storage or ordinary memory once. `writeGraphicsImageWithFailure()` validates the output layout before requesting destination storage and reports either the failed rule or an empty storage callback result. Consumers with borrowed storage can call `GraphicsImageValidation::layoutFailure()` for the layout part of `isValid()` and check their storage pointer separately. The validation reports fixed codes without formatting or copying diagnostic data.
- `RangeFrame`: organized range values, optional auxiliary channels, invalid semantics, and physical calibration metadata.
- `PointCloudData` and `SurfaceMeshData`: owned 3D geometry.
- `GraphicsSubmitOptions` (`GraphicsViewerTypes.h`): an optional `GraphicsSourceBinding` (null selects the implicit source), an optional expected `GraphicsSourceRevision`, an optional route token and an optional `onOutcome` observer. `setFrame()` returns a `GraphicsSubmitResult` with a typed status and, for an admitted request, a `GraphicsFrameTicket`; every admitted ticket receives exactly one `GraphicsFrameEvent` (`Applied`, `Superseded`, `Cancelled`, `StaleBinding`, `StaleRoute` or `RevisionConflict`), and only `Applied` carries the committed revision and root. `Applied` means the data commit, also for a hidden viewer.
- Source-aware ingress is `setFrame(frame, {binding})`. Each registered source owns one GUI slot (binding, descriptor, committed revision, immutable root, stable counter slot and installed pages); a commit replaces only the changed source, retains the qualified selection when its resource is still present and otherwise selects the first compatible resource of that source. Resource IDs are never rewritten: resources are qualified by their source, and the opaque page IDs of the image backend are separate from resource identity.
- `sourceBinding(id)` resolves a registered source ID on the GUI thread; `sources()` copies the registered topology. `setSources()` replaces the topology and gives every slot a fresh incarnation, so every older binding becomes stale even for an identical ID. Replacement is validate-then-commit: the old topology's callback-running teardown (Detached GV retirement, page withdrawal) runs first, and the new registry and slots are committed afterwards in one section that runs no callback. If a teardown callback re-enters with a newer clear, replacement or frame commit, `setSources()` returns `false` without registering anything and the newer state stands; `clearData()` likewise stops its trailing steps when overtaken (#844). Synchronous destruction of the viewer is supported only on the GUI thread, only while the viewer is not already being destroyed, and only from a GUI-thread frame terminal callback (`GraphicsSubmitOptions::onOutcome`), `primaryFrameCommitted`, `detachedViewEmptied` and the `DetachedViewPlacement` callback (a terminal delivered on a worker thread — a `Superseded` ticket displaced by a worker submission or a worker-requested shutdown cancellation — must not touch widgets and requests disposal on the GUI thread): after each, the viewer rechecks its own liveness before touching members, re-resolves slots by binding, and still delivers every claimed or locally held frame terminal exactly once. Other signals (progress, display-mode, option and request notifications such as `longTaskStarted` or `displayModeChanged`) can be emitted from inside rendering or Qt widget event delivery, so a host disposes the viewer from them with `deleteLater()` (#844 owner decision).
- Admission lanes: the configured policy (`GraphicsDisplayOptions::presentation`) selects LatestOnly or Ordered for live input. A conditional request (`expectedRevision`), a file or projection document transaction and a request on an active stepped route (`setSteppedRoute()`) take the non-coalescing Ordered lane. There is no producer policy argument and no wait-for-paint call; a producer observes `onOutcome` and, for an exact paint or render, `presentationTarget()` plus `observePresentation()`.

The `GraphicsEngine` widget is the façade for presentation, file loading, settings, and analysis.

## Ownership Map

GraphicsEngine owns source-qualified Live analysis bindings and their
accepted-frame updates. `ImageViewWidget` and `MultiSourceImageBackend` expose
native ROI geometry and lifetime changes for the exact source. The engine
retains no per-frame analysis records: each Live view refreshes in place from
the current matching native payload, field, channel, and ROI, while Static
views keep their displayed data. `AnalysisPanelManager` continues to own the
embedded result tabs and immutable result history. PlotViewWidget exposes an
opt-in Live switch in a control band above the plot with a wrapping series legend,
StatisticsTableWidget an opt-in Live switch per output row with a centered header, and `refreshAnalysisDataset()` for same-domain updates
that retain interaction state. The live harness owns only its synthetic source,
native ROI/menu seeding, and validation checks.

Streaming Live presentation is one bounded pipeline: select an admitted frame,
calculate all affected Live outputs on one engine-owned worker, commit its image
and results together on the GUI thread, wait for 2D paint/3D render, then resume
ingress after a measured UI slack interval. The previous frame and its results
stay visible during calculation. The paired commit consumes the frame's
side-output callback before applying the
payload and invokes it exactly once after the paired results; the payload setter
must not invoke a retained moved-from callback before that commit.
The worker owns an immutable incoming root and copied ROI/field/unit requests;
it never reads widgets or engine state. Range snapshots alias immutable source
storage for the calculation lifetime rather than copying the sample arrays.
The standalone mutable-range capture still takes an owned copy. Results use stable binding IDs, current
source/ROI/registry epochs, and request revisions. Live calculation eligibility
and committed-display pacing are separate sets: every enabled, valid binding on
a visible host calculates (including inactive Tabs and non-Grid 3D tabs), while
the post-commit barrier observes only actual render-eligible presentations of
the committed source. Each job captures its tab's immutable inputs before
dispatch — its own length unit, ROI request, resource, channel and the freshness
tokens `(tabId, tabGeneration, hostBindingGeneration, regionEpoch,
requestGeneration, measurementGeneration, sourceBinding, sourceRevision)` — and
validates them again at calculation completion and at commit publication
(`liveJobCurrent`). A stale job is discarded cleanly: it never publishes, never
clears a newer request's `refreshPending`, never disables its binding and never
cancels the still-valid source commit or a sibling job; the source still commits
once, all still-valid datasets are applied before the single `Applied` event,
and a stale binding's retained pending refresh is recalculated by the existing
flush on the committed root (or on reveal while hidden). A genuine missing
dataset for a still-current enabled binding clears only its matching
`refreshPending`, sets `live = false` while retaining its previous dataset, and
publishes the remaining valid jobs under the same single `Applied`; a rejected
`commitItem` publishes no paired datasets, applies the same baseline transitions
only to still-current bindings, delivers exactly one `Cancelled`, settles the
ticket once and starts no paint barrier. Clear, re-registration, route
invalidation and explicit GUI replacement still discard obsolete work through
the authoritative fences. Closing a result removes
its binding, and failed calculations disable that Live output while preserving
its last data. No per-frame history is appended.

A commit replaces one source's root and installs only that source's pages; the other
sources keep their roots, generations and pending analysis state. Asynchronous commit
clears pending state only for its jobs.

Page identity rule: every image or range page of every source, including the implicit
source, has an opaque page ID made of the source's numeric slot and a viewer-global
serial (`page.<slot>.<serial>`). It is created once, when the page first appears, and
never encodes the resource ID, the source ID or the shape of the source, so one source
changing shape (for example from one image to an image plus a range) never changes the
identity of another source's pages or of its own surviving pages. Titles are labels
only: a registered source that holds exactly one image shows the source title, otherwise
the resource display name, prefixed by the source title when several sources are registered.
Page entries are slot-indexed state reused by every warmed revision; strings are built
only when a page appears, disappears, is renamed or the topology changes.

Logical data-tab unit: each `PageEntry` is one independent tab anchored by
`(GraphicsSourceBinding, anchor kind, resourceId)` with a never-reused page ID as
its tab ID. Materialization is total and sticky in three steps: live 3D tabs and
retained closed-independent roles are kept first, valid non-anchor cohort
representatives are retained or explicitly revoked when their group loses its
last Image/Range member or the resource changes kind or group, and every remaining
surviving PointCloud/Surface is classified as a sole-of-kind non-anchor cohort
representative or materialized as a new independent tab. Mode switches never
create or remove tabs. The unified attached-tab strip counts only tabs attached
to this host: zero or one attached tab hides the strip with zero reserved height,
and two or more show it in Tabs mode even while the active tab is in a 3D mode.
Strip order is host-owned logical state (`m_userTabOrder` in `GraphicsViewer`):
tabs pinned by a user drag keep that relative order across revisions, mode
switches and inactive-buffer release, globally across source slots, and Grid
claims are computed in that effective order; tabs without a user position
(new and recreated-after-Close tabs) follow materialization order after the
ordered ones. Reordering changes no identity or state and admits no ingress.
Dragging a tab out of the strip and releasing it outside requests Detach
through the same `detachDataTabForUserAction` boundary as the Detach button;
inside releases only reorder, and Escape or app deactivation cancels.
Drag-attach back (#890, Option B) is the reverse seam: a detached view's
public `updateAttachDrag(globalPos)` / `finishAttachDrag(globalPos)` /
`cancelAttachDrag()` preview and commit a drop onto its originating strip.
Eligibility is rechecked at every step — detached view, a different visible
owner with a non-minimized window, not viewport-only, effective Tabs mode,
and the owner's reservation still naming this host for the exact hosted tab
(first active slot's first page, every tab kind including 3D-only). The hit
band is the bottom strip area only (visible strip widened 12px upward; a
hidden 0/1-tab strip opens from 36px above the status bar and closes again
with zero height when the ghost clears), never the upper viewport canvas.
The backend shows the ghost as a disabled empty-data tab (`GraphicsAttachGhost`)
at the logical drop index counted from real tab centers, freezes strip
reorder while it is shown, and keeps every real Detach/Close container bound
to the bar index carrying its tab ID. `GraphicsViewerAttachDrag.cpp` implements
eligibility, preview, cancellation and the drop entry as members of the same
Viewer. `finishAttachDrag` clears the ghost before handing off to
`GraphicsViewer.cpp`, which owns the transfer via `attachDataTabAt(insertIndex)`,
the original-index rollback and the final `detachedViewEmptied` notification.
The drag code does not own the source or transfer token.
Grid participation is a deterministic two-pass claim over attached tabs
(`recomputeGridClaims`): Image/Range-anchored tabs claim their own anchor first,
then 3D-anchored tabs in stable strip order claim at most one unclaimed cohort
2D target (Image2D before Range2D); genuinely 3D-only tabs never participate, and
`sourceLayoutAvailable` requires at least two claimed cells. Tab-local mode,
preference, channel, color view, visual options, appearances and saved 3D camera
live on the tab entry and are mirrored into the host only for the active tab
(`syncActiveTabState`, `loadTabState`, `switchActiveTab`), so editing one tab
never overwrites a sibling. Per-tab fencing replaces the former viewer-wide view
generation for tabbed targets: a mode, channel, color, unit or reset edit
increments only the edited tab's `tabGeneration` and refreshes its target fence
token, and `presentationTarget`/`observePresentation` carry that token in the
public target's `m_viewGeneration` next to the owning tab's page ID, so a
sibling's targets and observers stay valid. Tab-less targets keep the
viewer-wide generation; `GraphicsPresentationTarget` keeps its exact pre-F2
four-field layout, with no per-tab field added to the public value. Derived 3D builds carry the same
owning-tab fence plus `(sourceBinding, sourceRevision)` and are discarded without
mutating the current tab when their tab switches mode or away. Tab retirement
reuses the two-phase page retirement (`retireClosedIndependentTab`,
`withdrawSourcePage`). Analysis records originated by a tab carry
`source.sourceId` equal to that tab ID, while explicit `MeasurementSnapshot`
captures and legacy default-source records keep their existing identity; the
single `AnalysisResultStore` stays queryable through `analysisResults`,
`analysisResult`, `removeAnalysisResult`, `closeAnalysisResultViews` and
`clearAnalysisResults` across attached, retired and untagged records, and a
recreated tab under a fresh tab ID never inherits a retired tab's Live bindings.
Each tab's `lengthDisplayUnit` (`tabLengthDisplayUnit`) drives its synchronous
and Live calculations independently of sibling tabs.

Multi-host transfer seam (#854 F3): `takeDataTab`/`attachDataTab` move one logical
tab intact between Presentation Hosts with no public ABI change. The seam state is
private to `GraphicsViewer` (tests reach it through the existing friend): a
`DetachedDataTab` carries the tab entry verbatim (identity, mode and
`tabModePreference`, channel, `visualOptions`, `rangeDisplayOptions`, appearances,
saved 3D camera/`InitialView3D`/`ScreenProjection`, resolved cohort and the bumped
`hostBindingGeneration`), the zero-copy shared root and revision, the reparented
2D page from `MultiSourceImageBackend::takeSourcePage`, the open result IDs from
`AnalysisPanelManager::closeResultsForSource`, and captured Live-binding metadata.
Eligibility is rechecked at the transfer boundary: the Originating GV refuses
unless it holds at least two attached tabs, while Attach Back from a Detached GV
is always allowed. Pre-transfer, the departing host snapshots the active tab
(`syncActiveTabState`, `saveActiveTabCameraState`), increments
`hostBindingGeneration`, settles only that tab's renderer observations and Live
barrier targets without cancelling a still-valid authoritative ticket, and cancels
its derived 3D build. A Detached GV binds to its Authoritative Source Owner
through `m_authoritativeOwner` and consumes the owner's exact shared roots,
`AnalysisResultStore` and single Live transaction (no second ingress, queue,
allocator, result store or worker pool); the owner tracks `m_detachedHosts`,
`m_detachedTabHosts` and `m_detachedTabBindings` so reconciliation never recreates
a detached tab on the originating host, withdrawal or kind change retires it on
its host through the two-phase retirement, and Attach Back re-inserts it against
the owner's current slot root, appended at the end of the owner's strip user
order (owner decision 2026-12-11; no remembered relative position is restored). A
refused Detach placement or a failed Attach Back is a rollback, not an Attach Back
(#890): the tab is restored through the private `attachDataTabAt` at its logical
index in the effective strip order from before the take, so `[A,B,C]` with a failed
detach of A stays `[A,B,C]`. On attach, the 2D page is reparented through
`attachSourcePage` (ROIs, viewport, color/range state and the FirstFrame pin move
with the page widget), while 3D state binds directly to the destination host's
single preinitialized `VtkViewBackend` (GE-07) via `loadTabState`; analysis
results are reprojected with `presentResults` as shared immutable handles and
captured Live bindings rebind onto the destination panel. Commits forward the
exact shared root to every Detached GV hosting a tab of the committed source
(`applyAuthoritativeRevisionToDetachedHost`) regardless of the originating host's
visibility, and `forwardSourcePagePayloads` resolves pages by anchor identity so
detached resources are skipped locally without index assumptions. While a tab is
between hosts, its `DetachedTabRecord` reservation (binding, anchor kind and
resource ID) stays on the Authoritative Source Owner, so a same-anchor commit
classifies it as live instead of recreating a duplicate tab; on attach, a
revision committed during transit is forwarded as the latest payload onto the
attached page (`forwardPayloadToSinglePage`) while the reservation is verified
and a duplicate anchor owner is refused. Transfer is reentrancy-safe by a
two-phase discipline (#864): `MultiSourceImageBackend::takeSourcePage` phase A
detaches the page state with zero external callbacks (deferred completions moved
aside, source indexes erased before any callback), and
`MultiSourceImageBackend::settleTakenSourcePage` phase B repairs the active
selection, rebuilds the layout, cancels the taken page's observations and drains
its deferred completions exactly once even if the host dies mid-settlement.
`GraphicsViewer::takeDataTab` likewise erases the logical tab, installs the
exclusive in-transit reservation and extracts the 2D page (deferred settlement)
in phase A before any callback, then settles derived builds, Live barrier
targets and analysis views in phase B and finally revalidates the reservation
(binding, anchor kind and resource ID on the owner, no host) before returning
the detached tab; a callback that cleared, replaced, withdrew or destroyed
state during settlement makes the take return no tab instead of reviving it.
`GraphicsViewer::attachDataTab` disarms its handle as soon as the entry is
committed and re-resolves the slot and tab entry after every callback-producing
step, stopping cleanly when the tab did not survive attach.
`SourceEntry` widget/backend liveness guards (`liveBackend()` / `liveTitleLabel()`,
backed by the `QPointer` guards) apply across retirement/cleanup
(`retireSourcePage`, `retireDefaultSourcePage`, `clearData`, `removeSource`) as
well as layout/hover: a backend destroyed mid-event is never dereferenced or
wrapped in a new `QPointer`, yet the entry is still erased/reset, its pending
contribution recorded as cancelled, and its moved deferred completions drained
by phase B, so re-registering the same page ID afterwards succeeds.
`MultiSourceImageBackend::attachSourcePage` guards host, view host, page and
backend survival across every reparenting/property/event-filter step, cleans up
any partially reparented page on abort, and tags each published source entry
with a monotonic `entryGeneration` so post-publication `rebuildLayout()` /
`schedulePresentation()` failures selectively roll back only that entry while
preserving any replacement page registered under the same ID; if
`attachSourcePage` fails, `GraphicsViewer::attachDataTab` propagates `false`
and selectively rolls back only the inserted `(tabId, targetFenceToken)` entry
and matching reservation while preserving any replacement tab installed by a
reentrant callback. Presentation applies follow the same discipline: every
`SourceEntry` carries a unique `entryGeneration` (stamped by both `createPage()`
and `attachSourcePage()`) and a `payloadGeneration` bumped on every payload
change, and `applyLatestPayload()`, `presentPendingImages()`,
`setEffectiveLayout()` and `completePendingPresentations()` snapshot
`(id, entryGeneration, payloadGeneration)`, re-resolve the entry and re-check
host/backend survival after every presentation or completion callback, settle
moved waiters exactly once even when the host or backend dies mid-pass, and
clear `presentationDirty` only for the exact entry, payload and backend that
survived — so a reentrant clear or replacement never loses its dirty flag or
invalidates a sibling source. `presentPendingImages()` detaches only the
current pass's waiters at pass entry, so a waiter registered during
`applyLatestPayload()` or an `activeImagePresented` listener (for example
after registering a new source that has not presented yet) belongs to the
next pass and is never settled against the current pass's backend snapshot;
if the host dies mid-pass the detached waiters settle directly, exactly
once. The no-waiter fast path avoids per-pass C++ queue/snapshot heap allocations:
the pass snapshots into stack-backed `QVarLengthArray<..., 8>` targets/backends
and moves waiters into a `std::vector` only when `m_presentationCompletions` is
non-empty; `applyLatestPayload()` likewise constructs its `std::deque` snapshot of
an entry's `deferredCompletions` only when that deque is non-empty (MSVC's
`std::deque` allocates a container proxy on every construction or move, even in
Release). After callbacks it checks whether any snapshotted visible backend is
still live (`QPointer != nullptr`; a backend destroyed mid-pass leaves a null
entry, so array emptiness is not the criterion). With a live visible backend it
settles only detached waiters against the visible backends and skips
`completePendingPresentations()` entirely when none were detached; with no live
visible backend it routes detached and entry-deferred completions through the
empty-backend cancellation path. In a Grid layout that is not host-managed,
every registered page, including the host default page, counts as visible
(`presentsPage()`).
`GraphicsViewer::applyVisibleBackendPayload()` re-checks viewer/backend
survival (`QPointer` guards) immediately after every backend call that can
synchronously drain a callback — including the Grid `setActiveSource()`
early return and the ScalarImage Surface3D branch, which also re-verifies
the root and valid native image before dereferencing it — and
`flushDisplayUpdate()` (its direct caller) stops before any further member
access if the viewer died inside the payload application.
Public callers that cross a synchronous completion drain —
`setSources()` across `clearData()`, `endSourceUpdate()` across
`schedulePresentation()`, and the `setImage`/`setRangeFrame`/
`setGridCells`/`setDisplayOptions` continuations — re-check host survival
(and re-resolve the entry by id) before touching `this` again, so a
completion callback that destroys the host stops the caller safely.
`GraphicsViewer::retireMirroredTabForWithdrawal` follows the same two-phase
discipline: phase A snapshots the owner, binding and active state, erases the
mirrored tab and its page key, drops the owner's host and reservation entries
and captures the pending presentations with zero callbacks, and phase B settles
Live barriers, withdraws the page, closes and reprojects historical results and
repairs selection, Grid claims and the strip from fresh lookups only. A Detached
GV's own `clearData()` likewise releases every reservation the owner holds for
that host's tabs (host entries and bindings, including tabs still present in
its mirrored slots), so clearing a detached host from an attach callback never
leaks an orphaned binding on the Authoritative Source Owner. User-action detach
eligibility is a private seam (`canUserDetachDataTab` /
`takeDataTabForUserAction`): on the Originating GV it requires at least two
attached tabs, Tabs mode, a visible source strip (backend
`isSourceStripVisible`) and no viewport-only mode, rechecked at the action
boundary, while the private internal `takeDataTab` remains available for
non-user paths and Detached Attach Back is unrestricted. The owner-approved
public seam (#844) layers on top: `setDetachedViewPlacement` opts an
originating viewer into per-tab Detach/Close buttons on its source tab strip
(backend `MultiSourceImageBackend`, created only on the cold strip-sync path;
the buttons are borderless 14x16 `tabDetach`/`tabClose` targets with 12px
`detach-48`/`close-48` glyphs whose ink the host theme owns by tab state —
color-only hover with no background fill, and no tint opt-out; the host theme
also paints the shared 3px half-pill indicator (r=2px, 1px flush base, inset=0, clipped
to the visible tab area excluding the `< >` scrollers));
GE creates the Detached GV itself (same frame context, host-level non-tab
options mirrored), transfers the exact tab through the seam above, and hands
the view to the placement callback — refusal or failure restores the exact
tab and deletes the new view. `isDetachedView()`, `attachBack()`, `closeDetachedView()` and the #890
drag-attach trio (`updateAttachDrag()`, `finishAttachDrag()`, `cancelAttachDrag()`)
are the detached-view surface, and
`detachedViewEmptied()` fires exactly once per transition to zero hosted tabs
(attach back, detached close, withdrawal/kind change, owner clear/topology
replacement/teardown) so the host can dispose its shell with `deleteLater()`.
A Detached GV also refuses producer
ingress at the shared admission boundary: `m_detachedHostRole` makes
`submitRequest` return an unregistered-source refusal (GUI and worker threads,
no ticket or outcome callback), `claimItem` and `setSteppedRoute` refuse
racing work, and `setSources` stays refused, so the owner's single ingress
remains the only commit path. Live
calculation eligibility is per-host visibility: `liveCalculationsForFrame`
collects enabled bindings across the owner and its Detached GVs only from visible
hosts, each job capturing its tab's unit/ROI/freshness tokens against its owning
host, while `liveBarrierTargets` registers the committed source's actual targets
across every visible host behind the existing registration-complete gate; hiding
or transferring one host settles only its targets and the scheduler resumes
exactly once when the last pending target settles. Query and clear scopes follow
the projection: `analysisResults`/`analysisResult` read the full store on the
Originating GV and only attached-tab records on a Detached GV,
`removeAnalysisResult`/`closeAnalysisResultViews` close the exact record wherever
it is displayed, and `clearAnalysisResults` on the originating host clears only
its projected records (attached, retired and untagged) without touching a live
Detached GV. Detached Close (`retireClosedIndependentTab` on a Detached GV)
retires the tab's Live bindings, records its independent materialization role on
the authoritative slot (`closedIndependentRoles`), and immediately projects its
historical records onto the originating panel. The role records the scheduler's
latest admission sequence at close time: only a commit admitted after the close
(newer sequence) consumes it and recreates the tab with a fresh page ID, so a
pre-close frame that commits late, idle repaint/visibility/resource selection
or same-shape re-forwarding never resurrects a closed view (#844 ordering
fence, verified for attached and detached close across multiple sources and
multiple resources of one source). `clearData`, `setSources`
re-registration and originating-host destruction retire mirrored tabs cleanly on
every registered Detached GV. A single-tab Detached GV shows full chrome with a
hidden strip at zero height, and the originating host's strip and two-pass Grid
claims are recomputed on detach and attach (`recomputeGridClaims`), including a
3D tab temporarily claiming a detached 2D anchor and yielding it on Attach Back
without mutating its saved tab state.

Inside `GraphicsViewer`, `AuthoritativeSourceState` owns the committed source topology,
roots, revisions, page identities (`PageEntry::committedRevision` records the exact
revision forwarded to each page) and live/measurement epochs, while
`ActiveViewProjection` is a zero-copy mirror of the active slot's root and selected
cohort. `commitAuthoritativeSlotRoot` is the shared authoritative commit step used by
both `commitAuthoritativeSourceFrame` (live source commits) and `commitDocument`
(document commits): it stores the immutable shared root, advances the source revision,
notifies the scheduler, reconciles source pages, stamps `PageEntry::committedRevision`
before forwarding, forwards payloads via `forwardSourcePagePayloads`, and advances
measurement generations. `forwardSourcePagePayloads` is independent of the Presentation
Host display mode and aliases every image and range resource of the committing source to
that source's pages, active and inactive alike. Neither `commitAuthoritativeSlotRoot` nor
`forwardSourcePagePayloads` directly reads or writes `ActiveViewProjection`; preserving
baseline first-page activation ordering, `MultiSourceImageBackend` may synchronously emit
`activeSourceChanged` when the first displayable page arrives with no active source
selected, reentering `syncActiveViewProjection` on the GUI thread. `applyVisibleBackendPayload`
owns the visible range-source filter (`setRangeSourcesVisible(m_displayMode == GraphicsDisplayMode::Range2D)`)
and source-controls eligibility across all display modes (`Image2D`, `Range2D`, `Surface3D`,
`PointCloud3D`), applied on mode switches and primary commits. While 2D presentation and
source controls are both hidden (`PointCloud3D` and non-scalar `Surface3D`),
`MultiSourceImageBackend::retainsActiveSelection` keeps a still-populated active page
across filter updates, inactive-source forwarding (`setImage`/`setRangeFrame`), and
`repairActiveSelection`, so hiding range pages never relocates `activeSource()` to a
different source's image page. `syncActiveViewProjection` and
`clearActiveViewProjection` own root, slot and cohort selection projection updates, while
primary commit/reset paths and derived-geometry completion (`applyDerivedRange`,
`handleDerivedBuildFinished`) update derived point/triangle counts and transient
live-mesh/pixel-text mirrors in `ActiveViewProjection`.

There is one running batch. While it computes, paints or waits for UI slack,
LatestOnly retains its existing latest slot per source and preserves source arrival
order. Worker Ordered requests share the bounded non-coalescing FIFO (four frames by default);
when both that FIFO and LatestOnly have pending input, their resumes alternate
so neither admission class continuously takes the next Live cycle.
Live pacing waits for the exact committed display targets' paint or render
(`presentationTarget()` and `observePresentation()`) and for UI slack. The
expected target set is built in full before any observer registers
(`liveBarrierTargets`): in Tabs mode only the active tab of the committed
source, in Grid mode every participating Grid cell of that source, and never
unrelated sources, hidden hosts, inactive Tabs targets, non-Grid 3D tabs or
retired targets. A registration-complete gate (`registrationComplete`,
`settled`) makes synchronous terminal callbacks during the registration loop
idempotent per target without resuming ingress early; once registration
completes, an empty pending set — including a genuinely empty committed
display set — resumes exactly once. Host hide, tab switch or retirement during
the wait settles only the affected targets, and the single adaptive resume
timer (`m_livePresentationResumeTimer`, with `m_liveAnalysisMaxHz`) resumes
the scheduler exactly once when the last pending target settles.
The actual presentation rate follows the complete measured processing wall time.
UI slack is 25% of that time (rounded up), with a minimum of 2 ms. This is scheduling
headroom, not an input-latency guarantee. Turning off all Live outputs resumes the
ordinary presentation path. `setLiveAnalysisMaxHz()` optionally caps this complete
cycle: 0 (the default) uses adaptive pacing only; 1..1000 Hz adds a minimum cycle
period. It does not impose a default 30 Hz analysis limit or change monitor pacing.

Explicit GUI setters and GUI `setFrame()` calls retain synchronous,
immediate behavior and supersede any obsolete worker batch. Explicit Refresh,
Live activation, Histogram bin edits and ROI edits use the current accepted frame.
These one-shot actions can still block the GUI for large analyses. Stream producers
use presentation admission. Numeric algorithms, Static results and immutable
history are unchanged. GUI conversion, view updates and painting remain on the GUI
thread and still need representative hardware/renderer responsiveness measurement.

A GUI Ordered call reserves the existing pending FIFO slot and returns after
admission; it does not block the GUI or grow another queue. While presentation is
paused, a full slot refuses the call with `RejectedCapacity` without counting an admitted
input, leaving the payload available for retry. Ordered backlog draining applies
synchronously when presentation is not paused. The configured GUI `setFrame()` uses that
same synchronous snapshot drain; its worker path returns after admission without waiting
for paint. Clear and source re-registration cancel queued work and report a `Cancelled`
terminal event for every admitted ticket; late callbacks cannot apply a deferred successor.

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

The ingress is the concurrency authority for live data. Queue state, wake
flags, the pause state and `GraphicsPresentationStats` live in the internal,
Qt-free `engine/presentation/PresentationScheduler`; `GraphicsViewer` is the Qt
adapter that posts wake events, applies accepted frames on the GUI thread and
enforces thread affinity. The scheduler returns cancelled or coalesced items to
its caller so frame destruction never runs while its mutex is held.

`GraphicsPresentationConfig.h` exposes the capacity and policy types. The defaults are four pending FIFO frames and a 4 GiB soft pending-byte cap. These limits govern waiting frames, not total process memory; no per-frame ceiling applies. The ledger counts distinct shared storage, sources cannot evict one another, FIFO waiters hold ordered tickets, and config epochs gate application until older policy work drains. A LatestOnly replacement has a fresh sequence and retains its slot's round-robin position. Explicit LatestOnly also obeys the pending byte cap and exclusive above-cap admission; FIFO modes use the pending frame limit.

Image pages and the VTK surface track their own conversion serials and source-counter slots. In a 3D display mode the exact target of the active image or range is the VTK render of its derived geometry or scalar image surface, never the 2D page that is hidden then, so a producer that paces on it waits for the derived build and its render. Exact-target observers receive the matching paint or render outcome, or a superseded, cancelled, hidden or stale result. The application-owned dispatcher delivers completed observers at the next event-loop pass, never inside a paint or render callback, so callbacks may destroy the viewer without re-entering the paint stack. Native render completion still requires a real Qt/VTK viewport for validation.

Target receipts (`PresentationTargetDispatcher`) are delivered on the GUI thread at the next event-loop pass in every pumping mode: `exec()`, nested loops, `processEvents()` and `QTest::qWait`/`QTRY_*`. Enqueueing a completed observer arms one coalesced wake, a posted event, when none is pending; the wake is never delivered inside a paint or render callback, so a receipt waits at most for the events already queued ahead of it and a loop that never blocks cannot delay it. A receipt enqueued while a batch is delivered arms the next wake. Arming allocates nothing: the wake event lives in static storage (two slots, rebuilt with placement new, with a no-op `operator delete`), observer nodes are intrusive (`SourceContributionTracker::ObserverBatch`, whose moves and empty construction allocate nothing, unlike `std::list` on MSVC) and recycled, and Qt's post-event list gets its capacity once at construction. Cancelled receipts of a destroyed viewer are still delivered afterwards, so a callback that refers to its viewer must guard it (`QPointer`), as Live pacing does.

`setFrame(frame, options)` is the only external frame-data ingress. It always uses
`GraphicsDisplayOptions::presentation`; file Open and range projection use the same scheduler
through a private GUI document or conditional request and never a second public path.

Open is one document transaction. `loadFile()` decodes on a worker (at most one decode runs and one replaceable Open waits; a newer Open or a clear obsoletes an older decode) and submits the decoded scene as one Ordered document request. The committed scene is replaced only by the successful commit of that request: a failed, unsupported, corrupt, previous-schema, refused or obsolete Open keeps the previous topology, roots, revisions, selection and camera unchanged, and a standalone viewer adopts the stored source topology inside the document commit, after admission. `fileFrameDisplayed(GraphicsSceneSnapshot)` follows the committed scene only.

| Ingress | Caller | Policy | Return means |
| --- | --- | --- | --- |
| `setFrame` | general producers, any thread | configured (`GraphicsDisplayOptions::presentation`); conditional, document and stepped-route requests are Ordered | admission only; a GUI call that is not paused has applied before return |

- Ordered keeps up to `maxPendingFrames` pending frames, preserves FIFO order, and blocks a worker while full. LatestOnly keeps one pending frame per source and replaces it with that source's newest frame, presenting sources in the order they became pending.
- Configured GUI admission never blocks. When the view is not paused, it admits, drains the pending snapshot in admission order (including this frame), and applies before return. The snapshot is bounded to frames pending at admission; frames that arrive during the drain wait for the next wake. The snapshot leaves the pending set, so the call takes no FIFO credit from a worker that is still waiting for one; that worker is admitted after the GUI frame and is applied after it, in admission order, even when it was produced earlier. A LatestOnly frame supersedes its own source's pending slot (the displaced ticket reports `Superseded`) and is reported `Accepted` because it has applied. A paused view is a fence: the call applies nothing synchronously. While paused LatestOnly admits to its slot and follows normal wake order, and Ordered defers with a free FIFO credit or returns `RejectedCapacity` when the FIFO or byte cap is full. The explicit GUI Ordered path (conditional, document and stepped-route requests when unpaused) returns `RejectedCapacity` (`earlier-worker-ticket`) while a worker is waiting for a FIFO credit, so a GUI frame never takes a credit ahead of that worker.
- Range-derived Surface3D and PointCloud3D share one engine-owned CPU worker: one running build, one pending slot (latest wins), and a generation that drops superseded or cancelled results. Each build also carries its owning tab's `(tabId, tabGeneration, hostBindingGeneration)` fence plus `(sourceBinding, sourceRevision)`, so a build whose tab switches mode or away is discarded as stale without mutating the current tab. The previous geometry stays until the current result is applied. This is a derived display cache, not a second frame ingress: the authoritative frame and analysis still apply through the existing scheduler. Presentation completion in either 3D mode is parked while a build is in flight, so Live pacing waits for the exact derived render. Clear, a mode or payload change, and destruction invalidate the build and request cooperative cancellation. A mode switch cannot run Surface and PointCloud OpenMP teams simultaneously in this pool. Destruction joins the running job. Ordinary frame replacement retains running-plus-latest-pending behavior; it does not cancel running work.
- A route token invalidates stale producer generations before admission or GUI application.
- Shutdown rejects new frames and releases blocked waiters.

All accepted visual data enters through `GraphicsFrame`; worker-driven streams use presentation admission so ordering, backpressure, stale rejection, and teardown share one contract.

## Scene Routing

Input FPS remains hidden until a source has accumulated one second of input.
A pause longer than one second restarts this warm-up. The displayed rate measures
accepted view inputs, rather than the camera's hardware frame clock.

Each commit replaces the committing source's root, which is that source's complete resource collection; the other sources keep theirs. One active resource defines the presentation cohort: the exact resource is retained, an explicit image/range registration edge is honored, and other kinds resolve only from the same non-empty group. Image and range resources share the multi-source tab/grid backend; selecting either switches to its 2D mode and cohort. An unrelated group is never used as a missing-kind fallback.

When a replacement frame retains the active resource ID, that resource and cohort remain selected. Otherwise the engine selects the first image, range, point cloud, or surface in that order. The statusbar mode menu lists only modes backed by the active cohort; selecting another 2D source activates its cohort. Retained backend images and prior-frame render caches do not make a mode available.

The status bar carries the mode control, the view control, the image summary and FPS. Width pressure drops FPS, then mode, then view; the summary keeps its natural styled width through its minimum size hint. The 2D zoom percentage is a read-only toolbar label between the zoom-out and zoom-in actions, present only while a 2D image is displayable; 3D toolbars carry no zoom slot. Pointer readouts and short-lived engine messages (save progress, info, errors) are shown by the viewport overlay bubble instead of the status bar. The overlay is pinned to the viewport's bottom-right corner with one fixed inset on both axes, elides long text in the middle and keeps the full text in its tooltip; a message takes precedence over the pointer readout until it is cleared. Engine long tasks (file loading and RangeFrame/PointCloud/SurfaceMesh VTK conversion and display updates) show their text with an inline spinner in the same bubble and repaint it synchronously before the GUI-thread upload starts; save progress still takes precedence. `setLongTaskOverlaySuppressed(true)` hides that busy badge and skips the forced repaint while `longTaskStarted`/`longTaskFinished` keep their pairing; a consumer streaming live frames uses it so per-frame derived 3D updates do not flash the badge. Lifting suppression while a task is still running reveals the badge, and a view detached from a suppressed viewer inherits the setting.

Pointer sampling keeps its backend cadence and active-source routing. The viewer forwards hover text from the active backend to the viewport overlay, which elides overflow and exposes the full sample as its tooltip and accessible name; empty samples hide the bubble. `GraphicsViewer::showViewportMessage()` lets consumers publish their own info, warning or error text through the same surface, and `clearViewportMessage()` restores the pointer readout. The periodic status refresh updates only fields whose text changed.

## Backends

### 2D

The pixel grid is an inspection overlay painted over the current tile at a minimum cell dimension of eight logical pixels. Its translucent, one-device-pixel lines align with source cell boundaries and leave the underlying Rainbow raster intact. Labels start at a minimum cell dimension of 40 logical pixels when the text fits and report source values in the selected display units.

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. Native tiles cover the outward-rounded source-pixel extent of the full viewport for both live frames and pan; byte and Bayer alignment is the only further expansion, and acceptance uses that same viewport rectangle. Pixel hover is bounded to 10 Hz and guarantees one trailing update; ordinary QImage classification uses declared color metadata, while native tiled formats decode only the alignment-sized neighborhood around the pointed pixel. Backend presentation waiters drain after the triggering source mutation has fully reset its state, so a payload a waiter reinstalls survives a clear or replacement and the newest call wins; a mutation that exits by exception keeps its waiters queued ahead of later registrations for the next settled drain, and a throwing waiter likewise returns its remaining batch there. A live source keeps its installed hover provider across frame replacements, so a stationary pointer keeps reporting source coordinates and values instead of being cleared each frame. A frame that keeps the same visible sources, active page, and layout does not hide those pages; a Leave event does not clear hover while the pointer is still inside the viewport. After a real layout change, the page still under the pointer republishes its readout. `ImageViewWidget` retains Qt's default antialiasing dirty-region padding while using minimal viewport updates, so moving cosmetic overlay strokes repaint their former edge pixels. `MultiSourceImageBackend` retains independent source state for grid or tab layouts and reconciles stable resource IDs in place across frame revisions. Multiple 2D resources default to Tabs to bound conversion work; an explicit Grid selection remains active across later one/many-resource revisions. Tabs present only the active source; Grid intentionally presents every visible source. Page responsibilities stay separate inside the existing owners: `GraphicsViewer` reconciles a source root's resources with opaque page IDs (warm same-shape reuse or cold adopt/withdraw) before forwarding payloads; `MultiSourceImageBackend` owns page creation and disposal, layout eligibility (`isDisplayable`) with the default-page fallback and active-selection repair, attached presentation (`presentsPage`: Grid or the active page) for conversion, completion and paint accounting, and exact page-target resolution, which is distinct from the active-selection effects of interaction requests. Page retirement follows one two-phase sequence for explicit removal, source-update withdrawal or default reset, and full clear. Phase A cancels target observations, records a pending contribution as `Cancelled` before dropping its payload, moves deferred completions out, detaches a non-default page from the source vector and layout (the default page keeps its identity, position and slot), then repairs selection and rebuilds layout. Phase B clears the retained default backend before any other callback can run, hides each detached page so its view waiters settle, clears the other retired backends, drains the moved completions, and only then deletes detached pages; a payload reinstalled on the retained default after that first clear, including one installed by that backend's own waiter after its reset, survives untouched and is presented by the normal scheduled path; every step is guarded against a completion that re-enters or destroys the page. Queued conversion-idle and activation work also requires the emitting backend or page to still own the current entry for its text id. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

`ImageDisplayPlan` owns the 2D display decisions for native, QImage, and Range2D sources. It resolves the decoder, raster formats, color transform, native crop alignment, adaptive rendering profile, Mono row reader, and hover readout from the source and current view. JPEG resolves its raster transform after Qt determines the decoded format. `ImageViewBackend` retains the plan and copies it with native and range tile requests. `NativeImageConversion` decodes the full frame or crop, `ImageDisplayTransform` applies the selected raster stage, and `ImageHoverSampler` reads the original source using the selected readout. `NativeTileScheduler` maintains one running conversion, one latest-wins pending slot, generation and source revision guards, and the displayed tile that covered requests reuse. `NativePixelDecoding` supplies component, CFA, and YCbCr readers. `GraphicsImagePixelFormatInfo` remains the shared source of storage layout facts for display, validation, I/O, and analysis.

The Mono window is owned by one row kernel in `NativeImageConversion`. It reads
packed or word-aligned native rows in place and writes Grayscale8 directly for
full-frame, fit-sampled and tile presentations. The selected source rectangle
and presentation size drive the sample coordinates. `ImageDisplayTransform`
uses the same kernel for host-endian Grayscale16 QImages and regenerates a native
window from the retained source when the view changes. Every 16-bit Mono raster
uses the window stage. A source declaring at most 8 bits uses its complete declared
width with no shift, so its codes fill the Grayscale8 brightness range.

For continuously received source payloads, `MultiSourceImageBackend` finishes the
selected tile conversion before applying the existing latest-payload slot to the
backend. New inputs replace only that slot; they do not advance the converting
backend's source serial. Once a source is waiting, pending old-source viewport
work is dropped and further viewport conversions are held until the next source
is selected. The widget keeps the latest pan/zoom state; source selection reads
that state for its first tile. Thus continuous viewport requests cannot delay
source selection beyond the running conversion. Clear or direct source selection
releases the viewport hold. Worker idle queues a presentation resume using the
existing monitor-pacing setting. There is no extra frame queue or GUI-thread
wait. Direct backend replacement, clear and display-policy invalidation retain
their stale-result guards. Deferred replacement completion waits for its own
conversion/paint, including all visible Grid pages. Clear and hidden 2D views do
not wait for a deferred source. This display-selection policy ensures progress
when arrivals outpace conversion without accepting a superseded selected revision.

At GUI completion, both generation and the backend's current source serial must
match before publishing either a tile or its resolved Range mapping. Same-size
native/range replacements advance that serial even before a new viewport request.
A superseded worker may observe the FirstFrame range in its serialized converter;
that sequence-level pin remains intentional, but only a current source result may
publish resolved mapping. Pan-only changes keep the same source serial. Previously
accepted raster/labels remain visible while the replacement runs; pending bounds,
idle callbacks and paint completion retain their existing authority.

Native tile results include a compact text snapshot only at the pixel-label zoom
threshold. Raster and labels commit together; accepting newer source frames does
not hide the labels of the still-displayed revision. The snapshot retains no
source storage. Geometry changes stage the next tile against its new bounds and
commit scene geometry with the first covering result, preserving the previous
presentation until then. Fit exit also keeps the preview until its tile is ready.
Prior tiles paint only outside the current tile, so alpha cannot be composited
twice in their overlap. Native RGBA/BGRA conversion preserves the declared alpha
component; RGBX remains opaque. Full-resolution RGBA32 can wrap 32-bit-aligned
rows as a read-only, straight-alpha QImage backed by the original allocation.
Manual all-channel display uses that view. Channel subsets and unaligned rows
use the native tile converter in manual mode, and Fit can decode a smaller
raster. Leaving sampled Fit restores full source resolution before using the
direct view. The status follows the installed raster and accepted tile state.

For 8-bit Bayer without a channel transform and packed Mono12 with an 8-bit
display window, the manual path chooses between a full-frame conversion and
native tiles on every platform. `ImageRenderingPolicy` holds one fixed profile
per format. It estimates GUI submit p95 from source size and the presented p95
advantage of a full frame from source size and the aligned, bounded tile
raster. The coefficients come from paired native presentations of synthetic
frames (see the profile comments for the measured machines). Full conversion
requires an estimated GUI submit p95 of at most 1 ms, a 24 MiB budget for two
frames of conversion storage, and a format-specific positive timing margin.
The smaller retention margin avoids switching back and forth near the
boundary. The memory estimate includes aligned display rows and the unpacked
16-bit Mono source. GUI submit coefficients take the larger fit of the
measured machines, so 8-bit Bayer uses full frames up to about 3.9 MP when the
visible tile is large enough and packed Mono12 up to about 2.3 MP. Deep zoom and channel
subsets use tiles. Other converted formats have no measured profile and use
native tiles. The adaptive profiles and 24 MiB budget use the existing measured
coefficients and storage formula. The 8-bit Bayer RGB888 pool keeps up to 384 MiB.

The backend evaluates new source dimensions before installation and revisits
the route on zoom, settled viewport resize, and color changes. A full-frame
view pans using its installed raster. Native hover reads the logical pixel
from the source in every presentation, including downsampled Fit. Compressed
JPEG reads from its full-size decoded source raster.

Range2D uses that same one-running/one-latest-pending tile scheduler in Fit and
manual zoom. The worker scans the complete immutable Range source for FrameAuto
or an unobserved FirstFrame range, then converts only the visible source extent
at no more than one raster sample per source sample. Height and raw auxiliary
values are read directly; no full-grid float plane is synthesized. Per-worker
min/max scratch is O(runtime OpenMP thread count); RGB storage is
O(output tile pixels), with two alternating converter buffers. FrameAuto ranges are cached by immutable
source revision and options so panning does not rescan the grid. Existing OpenMP
scan/output regions cover the same samples and keep their runtime thread budget
on the single active conversion; no new OpenMP region or frame queue is added. Invalidation
and destruction request cooperative cancellation of Range scans, including
very wide rows. Raster and raw-label snapshots commit together. Completion waits
for conversion and the current view's paint, so an exact-target observation cannot
complete on an unconverted tile. Explicit full-resolution image export still materializes the
whole Range2D image on request, using an observed FirstFrame range when one
exists. Source measurements, ROI/hover values and analysis never use that raster.

### 3D

Organized picks retain a row and column across grid-size changes; a cropped or invalid sample hides the marker until it returns. `SurfaceRenderPath::rangeGridSize()` exposes the current grid dimensions for this lookup. Range2D FirstFrame ranges pin the first valid observations, matching the 3D policy. Range-derived point-cloud auxiliary scalars use the independent Intensity/Confidence validity predicates, with invalid samples represented as NaN for coloring while their valid geometry is retained.

`VtkViewBackend` and `VtkViewWidget` own VTK renderers, actors, interaction, reset-view state, and completion. `RangeFrameGeometryBuilder`, `RangeSurfaceGeometry`, `SurfaceRenderPath`, and `PointCloudRenderPath` derive backend-native geometry from `RangeFrame` predicates (`hasPhysicalXY`, `hasUniformPhysicalXY`, `canDerivePointCloud`, `canDeriveSurface`). Both render paths share Rainbow lookup and Fixed/FirstFrame/per-frame range policy in `graphics/vtk/VtkScalarColorMapping.h`. CPU Surface preparation observes finite scalar ranges in cancellable chunks through the common `GraphicsFiniteRange.h` scan; GUI binding consumes those observations without another full-grid scan. `SurfaceRenderPath` keeps VTK's automatic vertex-buffer shift/scale; `PointCloudRenderPath` applies it only while `PointCloudRenderOptions::recenterCoordinates` is on, and rebinds its owned coordinates on each switch because VTK keeps a buffer's last shift/scale after the method is disabled. A `PixelGrid` `RangeFrame` is a Range2D source and a Surface3D height map via `heightMapXAt`/`heightMapYAt` (column/row + physical Z); `xScale` is not a pixel pitch. Range2D hover and analysis use physical X/Y when `hasPhysicalXY()` is true (UniformPhysical or ExplicitXY). Pixel aspect still uses UniformPhysical pitch only. Derived point-cloud views from UniformPhysical/ExplicitXY stay in the current renderer revision; they are not written back into `GraphicsFrame`. Physical sample coordinates are `physicalXAt` / `physicalYAt` / `physicalZAt`.

Surface and PointCloud cell storage uses signed 32-bit offsets/connectivity when both the point count and connectivity length fit, and 64-bit storage otherwise. `VtkCellStorage.h` centralizes index-width selection; direct mesh/cloud builders fill their final VTK arrays directly, while range surfaces bind prepared CPU arrays; direct meshes retain no legacy cell staging vector and clouds retain no duplicate identity-index vector. This changes representation only: all coordinates, scalars, point IDs, triangle order, invalid gaps and picking identities remain exact. `RangeSurfaceGeometry` prepares range occupancy, row-major point/triangle topology, coordinates, field-valid colors and scalar ranges using ordinary CPU vectors on the shared worker. Unchanged topology is shared read-only with the next build; changed topology never modifies the displayed maps. GUI `SurfaceRenderPath::setPreparedRange()` binds those vectors to external VTK arrays without a copy. Direct `setRangeFrame()` consumers run the same builder synchronously and can reuse their exclusive coordinate capacities. VTK mutation, bounds/render and camera changes remain on the GUI thread. Direct mesh and scalar Image Surface construction are still synchronous; this is not spatial chunking or LOD.

### Analysis

Analysis measures the accepted `GraphicsFrame`. `AnalysisSourceResolver` binds Histogram/Measure/Profile to a present `RangeFrame` or `GraphicsImage`; display mode only supplies the default component. Explicit mesh/cloud operations stay undefined.

- Measure table interaction selects a complete output row for both left-click and right-click. The table exposes `interactionMode="row"`, disables wrapping, and uses a fixed single-line row height; DesignSystem paints one continuous row surface instead of independent selected-cell pills. The row contract is `Target | Field | Unit | Valid / Total samples | Min | Max | Mean | StdDev (population) | Time`; units appear only when declared, and `native` remains a value domain rather than a unit. The viewport handles the context-menu event directly so row-scoped Delete and table-scoped Clear Measure Rows remain available when the host applies a custom table style.

`AnalysisCalculator` derives line, projection, histogram, and Measure values. Producer adapters carry semantic field descriptors, declared units, domains, and field-specific validity into the immutable analysis snapshot; display conversion never renames or invalidates an independent auxiliary field. Known native image layouts are read directly from the original payload for metrology, so packed and wide samples are not reduced to display pixels; JPEG is explicitly decoded, and untyped Raw payloads remain unavailable until a decoder contract exists. Histogram construction is type-aware: an integer component is one source-code bin in `Automatic`/`Exact` mode when the representable or observed span can be materialized; a wider integer domain remains source-integral and uses observed-domain aggregate bins when a dense one-code layout would be unsafe. The 16-bit boundary is therefore a dense-all-codes allocation ceiling, not an input bit-depth limit; total RGB/RGBA width is never confused with per-component depth. `HistogramBinPlanner` (AnalysisCore) plans the bins of image channels and RangeFrame fields; the rules that intentionally differ between them are named by `HistogramBinRules`. `PlotViewWidget` reads its series reductions from `PlotSeriesSummary` and caches means, interval summaries, and the Y-clipped flag per displayed-data revision and projection role. Its data axis range is cached by the same key and refreshed where data, length unit, projection axis or manual Y range change, so reading the visible range changes no state; a refresh that leaves no data drops the zoom, except for an empty Histogram that keeps the user's range for the same fields. Changing the length display unit converts the zoom and manual Y range and clears inspect points and A/B intervals. `PlotSeriesSummary::hasExactBinEdges()` is the one rule for exact Histogram bins (lookup, interval labels, bin editing, bars), and `PlotViewWidget::comparedRanges()` names the A/B intervals for hover, drawing, annotations and deltas. `AnalysisPanelManager`, `PlotViewWidget`, and `StatisticsTableWidget` own presentation. `StatisticsTableWidget` is one shared Measure tab for new Measure results; each accepted result is appended in output order and displays its local result time, while each independent Histogram, Projection, and Line Profile request creates a new result tab. A Histogram bin mode, width, or count change from the X-axis editor is a linked display recalculation: the new immutable record is retained, but the visible parent Histogram tab is refreshed in place. Profile tab titles use `<function> (<region>)`, such as `Histogram (R1)`; repeated independent requests keep their own plots and receive `- 2`, `- 3`, and later suffixes. ROI deletion no longer invokes panel or result-store cleanup; explicit view/result actions control cleanup. Profiling controls expose `Inspect`, `Interval Compare`, `Clear`, `Zoom In`, `Zoom Out`, and `Fit`; all plot modes share one right-anchored action-set/readout alignment, and Projection places its X/Y selector immediately to the action set's left. Inspect presents a live point until click, then keeps the clicked point as A while presenting pointer movement as live B; each inspected series displays one combined X/Y annotation at its marker, while the vertical guide remains a locator only. A/B is rendered as a separate leading identity column, and all X/Y rows share one aligned value column. After A is pinned, the upper-right Readout reports comparison-only X and per-series Y `Delta (B - A)` values. Exact Histogram inspection resolves each containing bin and anchors the guide, marker, and combined annotation at its center. Interval Compare attaches one combined X-range/Y-mean annotation to each A/B band, includes every active series in that annotation, uses the same aligned two-column layout, and keeps mean lines as unlabeled locators; its upper-right Readout appears only after two completed ranges and reports comparison-only `Delta (B - A)` values. Plot annotations repeat neither producer field name nor axis title: they use `X`, `Y`, and `Y (Mean)`, append only declared units such as `X (px)`, and add only necessary multi-series qualifiers such as `Y [Red]`. Histogram `Y (Mean)` is the compact rendering of canonical `Mean bin count` against the explicit count axis; retained metrics keep the canonical name, while comparison output reports one labeled metric per line and uses the plotted count-field name plus `Share (pp)`. Interval X annotations use `a ≤ x < b` for authoritative Histogram bin edges and `a ≤ x ≤ b` for inclusive sampled ranges. Native data point tooltips are not used, while control tooltips remain allowed. Line Profile uses cumulative path distance, and Projection uses local ROI axes with source-count weighting. RangeFrame profiles use calibrated physical coordinates when available and pixel axes otherwise.

`compareAnalysisStatistics()` (AnalysisCore, `AnalysisComparison.h`) is the measurement-comparison judgment for two immutable `AnalysisResult` values. It refuses numeric output with typed `AnalysisComparisonMismatch` reasons, in declaration order, when mode, source kind, Range channel, source format, algorithm version, or shape-specific source-pixel geometry differ, or when two Histogram results differ in the bin inputs `HistogramBinPlanner` reads (bin mode and count, plus width and unit only for a finite positive Width request; other modes ignore bin settings); when either result is not Ready; or when the statistics unit or the unique `(name, semantic field)` row identities differ. Semantic field identity compares id, display name, unit, value domain and sample kind. For calibrated or unit-bearing fields, `bitsPerSample` is representation metadata and does not make rows incomparable; for native/decoded code fields, it is the code scale and remains part of the identity. It reads the complete canonical `AnalysisDataset::statistics`, so no paged or truncated case exists. Compatible results yield per-row `after - before` minimum/maximum/mean/stddev with both counts and totals, in the before row order; a non-finite input or difference has no delta. Deltas are association only and carry no processing or hardware causality. Consumers map the typed verdict to their own transport.

The visible vertical Y-axis title is the producer-defined field label, with a declared unit appended only when available. Clicking the title opens a compact editor beside the axis with an `Automatic`/`Manual` mode selector; Automatic applies immediately, while valid Manual edits update the plot as values change and an invalid pair keeps the last valid range while exposing validation through the fields. The editor width follows its form content without a separate Apply action. Changing interaction mode, comparison ranges, or Clear does not reset the manual Y-axis range. Fit resets the X view while retaining a manual Y range. Y-axis tick space and its top scale row are fixed from font metrics, independent of current data and means. The Y title retains an outer inset of at least 18px, growing with its font thickness to balance the numeric gutter. The title and tick columns are separated by 6px, with another 6px before the plot; the shared scale row ends 2px above the plot. Axis-only numbers use four significant digits, with space reserved for a compact scientific fallback. Six Y labels cover the five grid divisions with one scientific multiplier; narrowly bounded values can share an additive baseline offset. Tick and mean labels use that same display scale while inspection/readout values retain source precision. Mean labels yield to overlapping scale ticks. Inspect guides extend both vertically and horizontally through finite selected sample values, including A/B references and multiple series. Axis endpoint values remain inside the plot span: X minimum/maximum labels align to the left/right plot edges, and Y maximum/minimum labels align to the top/bottom plot edges. The plot draws light translucent rounded panels behind the upper-left series legend and upper-right controls so overlay content remains visually separated from the data without fully obscuring it.

### Presentation settings and chrome

`GraphicsDisplayOptions::limitToMonitorRefresh` defaults to `true` and paces 2D
image/range payload application to the current monitor refresh rate. Disabling
it flushes a pending pacing timer and applies subsequently arriving payloads
immediately on the GUI thread. It does not change source acquisition, ingress
slot bounds, Ordered/LatestOnly semantics, vsync, or 3D scheduling.
Consumers use `setDisplayOptions()` and GUI-thread `displayOptions()` readback;
the settings panel uses the same authority. Persistence remains consumer-owned.

The Frame resources section is available after a consumer installs an acquisition binding with
`GraphicsViewer::setFrameResourceBinding()`. Its dedicated Apply action emits
`frameResourceRequestApplied(GraphicsFrameResourceRequest)` only for a changed positive decimal uint32.
The default is 16. The request is a replenishment target for the binding's acquisition classes, not a reserve, guarantee or cap: usable buffers follow budget admission and outstanding leases. The request carries its binding generation, optional peer epoch and request revision.
`setFrameResourceSnapshot()` accepts observations for that binding and current request on the GUI thread.
It accepts only increasing observation revisions within a request. Readback shows scoped effective capacity,
allocated and available buffers, and separately labelled global budget and allocated memory. Missing values
display as unavailable. Readback leaves the editable request intact, and persistence is consumer-owned.

Invalid manual image-scalar bounds remain an editor draft. The shared
`graphicsDisplayOptionsInvalidField` validator admits a new scalar window only
when valid; unrelated controls immediately emit a valid snapshot using the last
accepted scalar window. Both scalar editors expose an `invalid` property and a
local tooltip. Synchronous accepted-settings echoes preserve an invalid draft
when the accepted scalar window is unchanged; an external scalar-window change
replaces it. Corrected bounds apply once. Reversed Rainbow ranges remain valid.

Every settings panel opening starts on the General tab. Its Display frame queue section edits policy, pending frame count (1–10, enabled for Ordered) and pending bytes (64 MiB–16 GiB). Spin boxes apply on commit; unedited values are preserved exactly. These limits govern waiting frames. The effective line previews the last frame's admission band:

| Last frame | Admission | Depth shown | Warning / status |
| --- | --- | --- | --- |
| `<= cap` | Normal, within frame and byte caps | `min(Ordered ? maxPendingFrames : 1, cap / last)` | none / `Effective` |
| `last > cap` | Admitted alone; LatestOnly can replace its own sole pending slot | `1 (exclusive)` | policy-specific notice / `Effective` |

Typing a byte cap previews the band before commit. Worst-case retained is
`graphicsWorstCaseRetainedBytes()`: the pending bound plus in-flight and
current frames (`2 x lastFrameBytes`), where the pending bound is the cap, or
`lastFrameBytes` itself in the exclusive band (`3 x lastFrameBytes`). Status shows
`Pending[: reason]` while a config waits for a drain, otherwise `Effective`.
`GraphicsPresentationConfigState::effectiveDepthForLastFrame` uses the same
bands but stays policy-independent (`maxPendingFrames` for both policies).

The settings panel displays copies of `presentationStats()` and
`presentationConfigState()` on opening, after an applied setting, and on the
existing 500 ms GUI status timer while visible. Counters describe ingress
application outcomes, not GPU renders: Input, Coalesced, Applied, Stale,
Cancelled, Skipped, Pending, Peak pending, Rejected (capacity/oversize), pending,
peak, peak transient and retained MiB, oldest pending age and admission waits.
A Per source table (Source, Input, Coalesced, Rejected, Presented; an empty id
is `Default`) appears only when `perSource` is non-empty. Both diagnostics tables
set the semantic `tableRole="diagnostics"` property, which a consumer theme may
use for shared table presentation; plain Qt styling remains complete. Closing
the panel adds no polling.

Mode actions start hidden and disabled. A scene with one supported mode uses
`EngineStatusMode`, a plain label; multiple modes use `EngineStatusModeButton`.
Histogram X-axis and Y-axis editor titles use text-only hover/active colors without a panel or border; popup visibility keeps active feedback and manual Y retains its active color. The rotated Y title is centered in its hit rectangle;
non-Histogram X-axis labels remain non-interactive.

### File I/O

Image and scene writers return `GraphicsFileSaveResult`, including the actual
destination when a default extension was added. `GraphicsFileIOUtilities` owns
default-extension handling and atomic publication of completed staging files
through `QSaveFile`; the caller owns staging-file cleanup. TIFF and VTK writers
share that publication path. Decoded and native TIFF writers use the same
platform-aware opener, preserving Unicode paths on Windows. Point-cloud and
surface PLY exports validate their own inputs before one shared serializer.

`GraphicsSaveFormatPlan` owns scene-format definitions, offer gates, dialog order, default suffixes and writer dispatch. The `.gfd` writer receives the whole scene from the click-time snapshot (every source root in descriptor order) and the geometry writers receive the active resource cohort. A missing path suffix uses the selected filter, then the mode default; an explicit suffix wins. Image aliases, filter patterns and concrete writer selection share the image writer's catalog. Image-aware filters resolve PNM availability from the source color model.

`GraphicsLoadFormatPlan` owns extension-to-decoder policy and dialog patterns for
two explicit contexts. General file input reads PNG as images and PGM/PNM as
depth; explicit scene import also reads PNG as depth. TIFF uses the native image
decoder in both contexts. General-file dialog image and scene/range groups are
derived from that context's routes, so choosing a filter does not imply a change
in raster meaning. Format recognition is suffix-based and does not guarantee
successful decoding or runtime plugin availability. Payload parsing and import
calibration remain in their owning loaders.

PGM/PNM parsing and PNG decoding reserve `zValues`, `validMask` and optional
`rangeRaw` directly in the caller's `GraphicsFrameContext` before decoding
sample payloads. Each decoder retains its row order, format checks and
calibration error boundary; ASCII PGM parses tokens directly into the reserved
buffers without an extra 16-bit array, binary PGM reads one scanline at a time,
and PNG reserves before `vtkPNGReader::Update()`.

Image, scene and native-container/interchange readers construct failed results
through `GraphicsFrameFileLoadResult::failure` and `frameFailure`. Admission
failures (`Capacity`, `Allocation`, `Disconnected`) propagate through both
`GraphicsSceneFileError` and `GraphicsFrameFileLoadResult::frameError` without
falling back to unmanaged or `Local` storage; optional channels distinguish
absent data from admission refusal.

File provenance comes from `GraphicsFileIO::metadataForPath`: UTF-8 absolute
source path, path cohort and filename stem. TIFF retains its explicit page-group
cohort; structured range interchange retains the stored range frame ID, and
native containers preserve serialized metadata. TIFF writers share field setup,
protected row storage, checked directory/flush completion and atomic publication;
decoded pixels keep LZW compression and native wide scalars remain uncompressed.

`GraphicsInputFileLoader::loadFrame`, `GraphicsSceneFileLoader::load`,
`GraphicsSceneFileIO::{readGraphicsFrame,loadGraphicsFrame,loadVti,loadVts}`,
`VtkPolyDataGeometry::{pointCloudFrom,surfaceMeshFrom}`,
`graphicsImageFromQImage`, `GraphicsThirdPartyRangeCsvAdapter::load`,
`RangeFrameGeometryBuilder::{buildPointCloud,buildSurfaceMesh}`, and
`GeometryRangeBuilder::{restoreGrid,project,projectIntoFrame}` take an
explicit `GraphicsFrameContext&` or `GraphicsFrameBuilder&` with no default
`Local` argument, and `GraphicsViewer(GraphicsFrameContext&, QWidget*)`
requires an explicit construction context for its own file opens, range
projections, and derived point-cloud frames. Standalone utilities (`loadImage`,
preview helpers, disk-export scratch) and tests pass
`GraphicsFrameContext::local()` explicitly. Compatible Qt image decodes (`QImageReader::read(&target)`),
TIFF RGBA fallback (`builder.reserve<std::uint32_t>`), `.gfd` image reads,
VTI/VTS/VTK polydata channels, depth PNG/PGM, range CSV, and derived
point-cloud/surface/range builders reserve and write directly into destination
context storage before decoding or writing samples.

`GraphicsInputFileLoader` owns neutral image decoding. `GraphicsSceneFileLoader`
returns owned `GraphicsFrame` values for native scene, range, depth, point-cloud,
and mesh files; third-party format compatibility lives under
`engine/thirdparty` and is not referenced by `GraphicsEngine`. Long-running
loads use worker execution and stale-result rejection. File parsing preserves
topology and invalid values and must bound allocation before materializing large
input.

Decoders apply no fixed byte, sample or page cap. A header is untrusted, so each
decoder proves, before allocating sample buffers, that the stored bytes can produce
the declared sample stream: binary PGM payloads and uncompressed TIFF strips/tiles
must be present; ASCII PGM needs at least two bytes per sample; a compressed stream
may declare at most its codec's maximum expansion of the stored bytes (Deflate/PNG
1032, LZW 3641, PackBits 64). Only codecs with such a proven bound are accepted:
TIFF supports no compression, LZW, Deflate and PackBits, and rejects others (CCITT,
JPEG, ZSTD, LZMA and so on) as unsupported. Depth PNG accepts 8- and 16-bit
grayscale only; 12-bit data is read from its 16-bit container with stored values
unchanged, and 1/2/4-bit gray is rejected. Depth import reports `rangeBits` as the
significant sample precision: PNG uses a valid grayscale `sBIT` when present and
otherwise the container width, while PGM uses the bits required by `maxval`
(for example 12 for 4095). Stored sample codes and any source left alignment are
preserved rather than unshifted. TIFF strips/tiles must lie inside the
file and the stored bytes of all pages cannot exceed it, which bounds page count by
file size. PNG depth reads its header with `UpdateInformation()` and is checked
before VTK decodes.

The proof bounds the stream, so the decoder's allocation is at most the stored bytes
times the codec expansion times the output bytes per stream byte. Highly
compressible genuine files reach these factors, so a small file can still produce a
large frame within them. Worst cases per stored byte: PGM 8 (8-bit P5); PNG
1032 x 8 (8-bit gray plus the `RangeFrame`); native TIFF pages the codec expansion;
TIFF pages decoded through the RGBA path (palette, packed and other <=8-bit color,
including 1-bit bilevel) the codec expansion x 32, decoded in place at 4 bytes per
pixel, so at most 3641 x 32 for LZW. Genuine inputs larger than available memory
report `DecodeFailed` when allocation throws; platforms that overcommit memory may
terminate instead. Presentation ingress applies its pending queue limits after loading.

`GraphicsSceneFileIO` owns the `.gfd` round-trip container. Header parsing is separate from the aligned frame-record codec, which operates at the current absolute device offset. Version 7 is the whole-scene container, all little-endian: the magic `GFRM` followed by a zero byte (5 bytes), the `uint16` schema version `7`, a `uint32` source count (1 to 1024), then per source a source ID blob and a display-name blob (each a `uint64` length plus bytes, empty for the implicit source), a `uint32` descriptor index, a `uint64` record length and the aligned frame record. The frame-level `writeGraphicsFrame` is the one-source scene with an empty ID, so its stream begins with the bytes `47 46 52 4d 00 07 00 01 00 00 00` followed by 16 zero bytes of empty blobs, a zero index and the record length; the container header is 39 bytes where version 6 had 7, a 32-byte growth that keeps every payload padding unchanged because 32 is a multiple of every alignment used. Version 6 and earlier files are refused and not read. Each record stores all resource arrays, descriptors, registration/group and source-grid relationships, metadata, and resource-local 3D initial views as native payloads. Every sample array is written in little-endian host order at `alignof(T)` alignment with explicit writer padding, and every image payload starts at `GraphicsSceneFileIO::kPayloadAlignment` (8 bytes, a fixed format constant identical on every platform) from the stream start so an in-place slot stream anchored on its stored pixels stays aligned. Owned file/device reads reserve destination spans in the caller's `GraphicsFrameContext` and read image and sample payloads directly into them without staging buffers. On `Local` contexts, a read with an `owner` or `StorageResolver` borrows aligned arrays as `GraphicsSpan`s from the encoded `QBuffer` instead of allocating (a misaligned sample array fails the read, and Managed contexts reject span-only `owner` borrows per the admission contract). `GraphicsImage` is written by row layout and descriptor rather than PNG/`QImage`. Display mode and active resource are viewer state and are not stored. Range-derived point clouds and surfaces are not baked into the file. Leaf export uses only the active resource cohort; VTP is the loss-preserving geometry interchange choice, while VTI and VTS preserve the selected organized RangeFrame for regular and explicit-coordinate grids. ASCII PLY and the existing image writers remain explicit export choices. Range-only PLY exports use points in 2D/default modes, while VTP prefers a mesh when one can be formed. Both PLY and VTP attempt triangulation in Surface3D and fall back to valid points for sparse ranges without triangles. PointCloud3D selects points even when a surface is available. Exports without valid geometry fail rather than producing empty files.

Geometry file import uses `GeometryRangeBuilder::restoreGrid` after decoding, checking grid geometry first and reserving `zValues` directly in the caller's `GraphicsFrameBuilder` before writing samples so capacity, allocation, and disconnect errors propagate without building or admitting a temporary `Local` vector. A complete uniform XY grid with one finite height per node restores a `RangeFrame` directly from the original Z samples. A triangle mesh must also tile every grid cell with a pair of triangles. The Range and original Surface or Point Cloud share a group, so both views remain available. XYZ input accepts three space-delimited coordinates per nonempty line and skips lines beginning with `#`. A VTP coordinate unit is retained when declared. Original geometry is the only resource for arbitrary geometry imports. The separate `GeometryRangeBuilder::project` command accepts a `GraphicsFrameBuilder&`, projection plane, viewing side and positive spacing in source units, reserving `zValues` and `validMask` directly in the destination builder; `GeometryRangeBuilder::projectIntoFrame` takes the destination `GraphicsFrameContext&`. It uses the closest intersection for a mesh and the nearest depth among points assigned to a grid cell for a point cloud. Empty cells have an explicit invalid mask. Requested grids above two million samples are refused.

For file inputs, both 3D views of one organized grid follow the row and column directions of their Range2D or scalar Image2D source, and a `clearData()` drops the projection with the disconnected source so a later unrelated payload cannot inherit it. Derived Surface3D and derived PointCloud3D share one screen projection, so switching between them keeps the orientation and the camera; direct meshes and point clouds follow only their explicitly linked original XY grid; separately projected ranges do not alter them. A producer-specified camera hint changes the camera the projection must be composed through, so a hinted file input composes the grid axes through that hint's own camera basis rather than applying a fixed transform. `applyInitialViewHint` installs the hint's `viewUp` as the camera up vector, which means the correct correction depends on the hint: the Camera adapters use `viewUp = {0,-1,0}`, which already sends world +Y down the screen and needs no extra flip, while the struct default `{0,1,0}` inverts both axes and needs a 180-degree correction. The first presented resource supplies the initial hint. While content remains, projection uses the established initial camera basis even when another mode has a different hint, preserving the user camera and its Reset orientation. An unhinted initial file input uses the current VTK camera basis, including after clear; scalar-image surfaces follow the same rule. File mode switches retain the established projection type, while live inputs retain their hint-driven behavior. `GraphicsScreenProjection::sourceGridTransform` derives the projection from the active grid alone rather than from a display mode: columns increase to the right and rows increase downward on screen, a pixel or scalar-image grid is reflected because its rows already run downward, and uniform pitches use their sign. Explicit XY grids use their finite non-collinear edge directions, so a rotated grid still presents its columns and rows on screen and its own geometric distortion is preserved rather than re-derived. A single-row or single-column grid keeps its orientation from the one edge it has. The projection is the normalized-device conjugation of the pixel-space rotation and reflection, `M = D⁻¹·(S·R)·D` with `D = diag(width/2, height/2)`, because a camera user transform multiplies anisotropic normalized device coordinates: a rotation written directly in NDC adds a shear on a non-square viewport. The projection therefore adds no distortion of its own: the picture rotates as a rigid motion and square grid cells stay square at any window aspect, and the matrix is rebuilt at render start and on a settled resize because it depends on the viewport. `VtkViewWidget::setScreenProjection` installs the result as a camera projection transform, which rotates and mirrors only the finished image: world coordinates, scalar values, picking and geometry exports keep the original coordinate system, and camera position, view-up and zoom are never replaced, so the user's view survives a mode switch and Reset returns to the same orientation and initial distance scale while fitting current bounds. `ScreenProjectedInteractorStyle` maps pointer deltas back through the inverse projection before orbit and spin, and toolbar rotations use the same displayed directions, so content follows the pointer in every orientation; pan and dolly convert real window positions through the composite projection and stay unchanged. Only the Surface actor swaps front-face winding while reflected, so backface culling keeps the source mesh's front faces; the PointCloud actor has no faces to reorient. `GraphicsCameraState` deliberately carries no projection member: the projection is a property of the source grid, not of the camera, so `cameraState()` and `setCameraState()` read and write the camera alone and the applied projection is untouched by either. Capturing a camera from one view of a grid and applying it to another view of the same grid therefore reproduces the displayed orientation exactly, which the same-source round-trip regression covers with and without reflection. File loaders mark this policy with runtime provenance, including after opening a GFD file. Reading GFD from an arbitrary device does not add file provenance.

`GraphicsEngine::projectRange` runs an explicit projection on the worker and applies a complete replacement containing the original resources and the new range. Each viewer accepts one projection at a time, including while the result is applied; a concurrent request returns an already-finished `Busy` result. The busy state is released before the result is published on the returned future, so a continuation attached to that future can start a new projection while a reentrant call from a signal emitted during application still sees `Busy`. Completion is delivered on the GUI thread. Clearing or replacing the captured frame invalidates the request, and a change in selected geometry prevents stale publication. The user-facing file chooser emits `rangeProjectionRequested` only after loading explicit geometry without a range. The consuming application owns the dialog and calls the same command used by programmatic callers. Programmatic loads deliver the decoded resources without a dialog.

`RangeFrame::lengthUnit` distinguishes a declared source unit from `Unspecified`. An imported VTI/VTS without length metadata and geometry-derived Range without coordinate units retain that state; GFD, VTI and VTS preserve it on export. Range2D hover and pixel labels display calibrated Z (`zOffset + zScale × sample`) and physical X/Y in the selected unit. An unspecified source stays unitless on every path: hover, pixel labels, analysis series and statistics show bare numbers with no unit suffix and no conversion, including when Automatic is selected. A declared source still converts into the selected display unit.

`GraphicsImageFileWriter` owns the 2D Save path. It writes the full-resolution source representation rather than the zoomed or color-layer display view. PNG, TIFF, PGM, and PPM are lossless where their source precision is representable; BMP is uncompressed, and JPEG uses a high-quality lossy encode. TIFF uses libtiff when available and otherwise falls back to a Qt TIFF writer. Engine Save orders formats by the current display mode: Image2D and Range2D default to PNG and the other image writers, with `.gfd` later in the list; Surface3D and PointCloud3D default to `.gfd`, then applicable PLY/VTP/VTI/VTS interchange formats. The toolbar Save action becomes available when a complete `GraphicsFrame` with a saveable image or geometry is accepted, before deferred presentation applies it.

`GraphicsSaveCoordinator` admits one engine save at a time. The toolbar action `GraphicsEngine::saveCurrentData()` and the numeric image action `GraphicsEngine::saveCurrentImage()` share one request path: after the dialog the immutable request moves to the coordinator and the call returns to the GUI event loop; a dedicated single worker executes rendered conversion, format encoding and staged publication. The 2D backends only supply the save source and no longer own a save entry point. The engine checks the occupied slot before capturing a snapshot or opening the dialog and returns silently; the coordinator still rejects a reentrant submission as `Busy`, and neither path starts a second writer or presents a refusal. The coordinator retains the request on the submitting thread until completion, so shared source owners are released there rather than on the worker. Save conversion uses a bounded OpenMP team.

An accepted save emits `saveStarted(jobId, path)` after `GraphicsEngineChrome` shows a status-bar bubble immediately after the summary label. The bubble contains a GE-local palette-painted wait spinner and the elided file name, exposes the full destination through its tooltip and accessible description, and disables Save until completion. On the GUI thread the engine hides the bubble and restores normal Save availability before emitting exactly one `saveFinished(jobId, path, success, error)`. Success then has no result UI and keeps the existing `qInfo` record. Failure keeps the existing `qWarning`, and after `saveFinished` a live engine shows `GraphicsEngineMessageBox::saveFailed()`: the critical box names the chosen destination, states that any existing file there was not changed, and carries the writer error as detail. The Open and Save dialogs run nested event loops; if the viewer is closed inside one, the request is dropped and the engine is not used afterwards. A save is not a long task: it emits neither `longTaskStarted` nor `longTaskFinished`, so a consumer's long-task presentation does not cover the viewer while a file is written and an overlapping load or derived build keeps its own begin/end pairing. The request holds the data captured when Save was invoked; `clearData()`, frame replacement and source switching during the write do not change the file. Destroying the engine rejects new submissions and waits for the active save before the rest of teardown, so the published file is complete, staging siblings are removed, and no completion is presented for a destroyed viewer. That wait lasts as long as the remaining encode; saves cannot be cancelled.

Analysis results publish one `shared_ptr<const AnalysisDataset>` containing series,
measurement rows, field/axis descriptors, units and accepted result time. Plot,
Measure table, result retention and consumer queries use this same contract;
there is no secondary plot/compatibility representation. `AnalysisCalculator`
reads decoded/native/range sources, with shared mode dispatch and rectangle
sampling. `AnalysisResultFactory` stamps provenance and readiness and copies
source counts (or authoritative metric-row counts), without inferring source
observations from rendered series. `AnalysisMode::Measure` is the only scalar-row
operation; the former Statistics alias and migration adapters are removed.

The engine derives `GraphicsFrameView` from the accepted root and active resource
IDs when needed; it retains no scene-state mirror. Global display options own
color policy. Surface/point appearances are retained independently, while renderer
option snapshots derive color settings on demand. Direct renderer color edits
update that global authority, so their values are not silently discarded. Named
image-preview and mixed-resource ingress retain their existing routing contracts.

## Dependency Boundary

The renderer target generates `GraphicsEngineExport.h` and exposes its binary
include directory through `GraphicsEngine::Viewer`. QObject-derived
renderer/controller classes use `GRAPHICSENGINE_EXPORT`, including their static
Qt metadata. Shared Windows consumers require the generated import declarations;
automatic function exports alone do not cover metadata access. Static builds
generate an empty export macro. Contract-only consumers neither generate nor
include this renderer header.

`GraphicsEngine::Contracts` is an `INTERFACE` target over the neutral headers with no Qt, VTK, OpenGL, or OpenMP link edge. Full `GraphicsEngine::Viewer` consumes the contracts target and retains the presentation dependencies; its renderer OpenMP runtime is private. Optional device adapters link the contracts target, and adapters that contain their own OpenMP conversion loops declare that requirement privately.

## Local IPC

`GraphicsEngine::LocalIpc` (`GraphicsEngineLocalIpc` under `src/ipc/`) owns the platform-local message channel (`IpcChannel`), incremental length-prefixed framing (`MessageFramer`), move-only region handle ownership (`RegionDescriptor`), and anonymous shared memory mapping (`SharedRegion`). It links `Qt6::Core` plus platform system libraries (`advapi32` on Windows, `rt` on Linux) only, rejecting `Qt::Gui`, `Qt::Widgets`, `Qt::OpenGL`, and VTK at configure time, and exports as its own `GraphicsEngineLocalIpc` CMake package usable with `GRAPHICSENGINE_BUILD_RENDERER=OFF`. Process launch, `QProcess` integration, supervision, and consumer command routing remain outside the module.

`IpcChannel` supports both synchronous one-shot operations and an allocation-free nonblocking duplex pump (`beginDuplex()`, `wakeDuplex()`, `pumpDuplex()`). In synchronous mode, sends are serialized internally so one message's frame never interleaves with another, and a failed or timed-out send closes the channel. `close()` is safe from any thread: it signals a close event (a close pipe on POSIX) and cancels pending I/O, so a blocked `receive()` returns `Closed` promptly and OS handles are released by the last thread to leave the channel. The channel must outlive every call in progress; owners join their threads before destroying it.

`IpcChannel::beginDuplex()` moves any leftover partial-frame bytes from `MessageFramer::takeBuffered()` into the bounded receive storage, prepares the Windows `64 KiB` overlapped write staging buffer, and causes subsequent synchronous `send*()` and `receive()` calls on that channel to fail. `IpcChannel::wakeDuplex() noexcept` wakes `pumpDuplex()` from any thread without allocating via a manual-reset `workEvent` on Windows or a nonblocking `FD_CLOEXEC` work self-pipe on POSIX (`EAGAIN`/`EWOULDBLOCK` means a wake is already pending). `IpcChannel::pumpDuplex(TxCursor*, RxFrameView*, DuplexDeadline, IpcFailure*) noexcept` binds to the first calling thread after `beginDuplex()` and drives both directions on that single owning pump thread without steady-state heap allocations (any subsequent `pumpDuplex()` call from another thread returns `DuplexEvent::Error` with `IpcFailure::Kind::InvalidArgument` without altering channel state, while `wakeDuplex()` and `close()` remain callable from any thread): it invalidates the prior `RxFrameView` and closes any un-taken `RegionDescriptor` (each received descriptor has a single owner in `RxFrameView::descriptor` until taken or cleared on the next pump), alternates read-first and write-first priority when both directions are ready, advances multi-slice `TxCursor` writes without concatenating buffers, dispatches at most one complete read before re-checking write readiness, and keeps pending operations armed across returns. On Windows, persistent read and write `OVERLAPPED` state and dedicated events live on `Impl`, `WaitForMultipleObjects` waits on `closeEvent`, `workEvent`, `readEvent`, and `writeEvent` (only while a write is pending), descriptors are duplicated once per message, and `close()` cancels and reaps both operations (`CancelIoEx` + `GetOverlappedResult(TRUE)`) before freeing handles or buffers while preserving any read that completes during cancellation. On POSIX, `poll()` watches the close pipe, work pipe, and data fd (`POLLOUT` only while output is pending), duplex attachment sets the data socket nonblocking and I/O also uses `MSG_DONTWAIT`, suppresses `SIGPIPE` (`MSG_NOSIGNAL` on Linux, `SO_NOSIGPIPE` on macOS), and retries `EINTR`; Linux `SOCK_SEQPACKET` sends whole `32 KiB` chunks and rejects short sends and `MSG_TRUNC`, macOS `SOCK_STREAM` preserves byte offsets across short writes and `EAGAIN` (and treats `EMSGSIZE` on a descriptor-bearing send, which macOS reports when the receiver has no room for the attachment, as a retry after 1 ms because poll readiness cannot signal that room), and `SCM_RIGHTS` attaches only until the first successful byte with `MSG_CTRUNC` checked and unsent descriptors closed on abort. An active outbound message enforces the 30-second limit as a no-progress deadline reset on outbound byte progress while reads continue; expiring it closes the channel with `DuplexEvent::Error` (`IpcFailure::Kind::Timeout`), and peer EOF during an in-flight write closes the channel with `DuplexEvent::Closed` (`IpcFailure::Kind::PeerClosed`) so a truncated frame is never followed.

`SharedRegion::create()` creates a writable backing and a separate rights-restricted reader descriptor (`O_RDONLY` opened before `shm_unlink` and checked with `fstat` and `fcntl(F_GETFL)` on POSIX; `DuplicateHandle` with `FILE_MAP_READ` only and never `DUPLICATE_SAME_ACCESS` on Windows). `IpcChannel::sendReadOnlyDescriptor()` transfers only the restricted reader capability, while `SharedRegion::openReadOnly()` and `SharedRegion::mapReadOnly()` map read-only views (`PROT_READ` / `FILE_MAP_READ`) so reader processes cannot store through the mapping or remap it writable through the received capability. A read-only view returns `nullptr` from `data()` and exposes its bytes through `constData()`. POSIX checks the access mode of every descriptor it maps or exports; Windows cannot query a received handle's access, so on Windows the enforcement point is the sender's `sendReadOnlyDescriptor()`, which always duplicates with `FILE_MAP_READ`. A writable region opened from a received descriptor retains none of it: after the mapping succeeds (the mapping pins the object on every platform) an owned descriptor is closed at once and borrowed descriptors are unwrapped without closing under their owner, so `descriptor()` and writable export on an opened region report none. A read-only opened region instead keeps exactly its received descriptor as its read-only descriptor (moved, never duplicated) so `readOnlyDescriptor()` and read-only re-export keep working at one descriptor per backing. Creator regions keep both descriptors because exports can be requested at any later grant.

## Active High-Impact Debt

1. The VTK/OpenGL backend is preinitialized intentionally to move native context creation out of a visible 2D-to-3D switch and prevent flicker. Keep one child and verify reuse; this is not a lazy-creation optimization.
2. Surface conversion still materializes the full organized source grid to preserve exact geometry. CPU preparation now runs off the GUI thread, but old-visible/new-prepared overlap increases peak storage; representative 2 MP/12 MP RSS and render-time gates remain required before spatial chunking/LOD.
3. Conversion and rendering contain unbounded OpenMP regions without a library-wide concurrency budget. The save worker bounds only its own native conversion team.
4. Complete range frames can be analyzed synchronously on the GUI thread. Range-derived Surface/PointCloud CPU preparation shares one worker, while VTK array binding, bounds/render and direct mesh/scalar-image Surface construction remain on the GUI thread.
5. Frame authority is divided between the accepted GraphicsFrame and backend-retained representations, increasing memory-retention risk.

Resolve these in that order only with representative 2 MP and 12 MP inputs, allocation/peak-memory evidence, queue statistics, and p95 presentation latency. Lazy representations must remain request-driven; a performance change must not discard calibration, invalid values, topology, or deterministic admission.

## Compatibility Debt

- `QImage` input cannot express all native packing and stride semantics.
- Named-source APIs preserve multi-view behavior outside the single-frame payload.
- Direct setters are not part of the live producer contract; producers submit complete GraphicsFrame values.
- The contracts target no longer exposes OpenMP; the full renderer keeps its runtime policy private, while adapter conversion targets declare any own OpenMP requirement explicitly.

Do not remove a compatibility API without a replacement, call-site inventory, and deprecation window. Do not extend it for new live producers.

## Neutral analysis request/result access

`GraphicsEngine::requestAnalysis` calculates through the same accepted-source resolver, normalization, sampler and result/error adapter as GUI analysis requests. It publishes an immutable record into the existing AnalysisResultStore and optionally queues the existing panel presentation; the default opens no panel. `analysisResults/analysisResult` read retained records regardless of panel visibility. `clearAnalysisResults` uses the existing explicit Results action to close views and release records. Queued presenters recheck retention before opening a cleared record. Retention and calculation policy are unchanged: results persist until explicit clearing/engine teardown, and calculation remains synchronous on the GUI thread; immutable accepted ranges are retained by shared ownership for the calculation. This API adds no worker, frame queue, automatic recalculation, eviction or continuous-analysis policy.

Named image previews advance their source-qualified measurement generation on accepted replacement, not page selection. Image results carry a producer frame id only when the owning accepted root can be identified unambiguously; unknown provenance stays empty. Combined multi-producer scenes must not inherit another producer's identity. Module generations identify accepted payload replacement and do not prove hardware setting application. Result arrays and units remain canonical measurement values, separate from display conversion.

The captured-source overload accepts a value-owned `MeasurementSnapshot` and uses the same calculation/error/result publication path. `MeasurementSnapshot::fromGraphicsFrame` binds exactly one named native image or organized-range resource and an explicit Range field; it never substitutes the first component or a rendered image. Captured Range calculations use their native length unit rather than mutable view preferences. Opaque retained-input and resource identities survive in result provenance; captured resource generation is zero when no ingress generation is supplied. A capture timestamp is not a sensor exposure timestamp. Captures from immutable roots alias their Range storage without copying its arrays; a standalone mutable Range capture takes an owned copy. No retained source payload is added to published results.

`PlotInteractionState` describes one existing plot view in displayed X-axis units, separately from the immutable dataset. Public plot commands reuse existing pointer picking, Projection axis selection, interaction-mode and clear functions. Invalid types/roles/interval ordering fail before writes; readback reports snapped points/Histogram interval edges. `AnalysisPanelManager::plotForResult` resolves exact live plot identities, and GraphicsEngine exposes copied state/commands without leaking widget pointers to consumers. Closed, absent or superseded plot views have no interaction state even while numeric results remain retained. Clearing comparisons does not delete measurements.

The interaction data-revision fence reuses the plot's existing dataset/unit cache revision; it does not add a frame observation or notification policy. A stale nonzero setter revision fails before axis/mode/selection effects. Pointer changes do not replace the immutable dataset.

Typed interaction readouts share formatted Inspect sample lookup and cached interval summaries with the GUI; they do not parse labels. Readouts report their displayed fields/units, invalid values separately, source weights and exact Histogram counts. Frame-wide metadata from a combined scene is not individual image provenance. `currentFrameMetadataAppliesToResources` conservatively reports established attribution, and consumers retain this verdict at capture time; original registered-source captures establish their own frame-wide scope. RangeFrame-owned producer identities are independent of the aggregate header.


Result presentation and lifetime are separate commands: `presentAnalysisResult` queues an existing immutable record; `closeAnalysisResultViews` cancels pending presentation and removes only its plot/status/Measure rows; `removeAnalysisResult` also releases its store record. Measure presentation retains each row's result identity independently of shared region identity. Repeated presentation focuses an existing view, and callback tickets prevent cancelled or superseded presentation from reopening a view. Aggregate frame headers have no shared producer metadata; original source roots retain their own metadata.


`recalculateAnalysis` publishes a linked immutable child after copied request edits. Original mode, source kind, Range channel and image color model/channel mask remain fixed. Source generation and explicit retained input/resource identities must match before calculation. Current-source recalculation uses the established resolver; explicitly captured recalculation uses captured native Range units. Histogram controls share this authority; changing copied geometry does not update the live ROI repository. An unavailable/changed source publishes an explicit linked error, while a released external retained handle is rejected by its owner before module invocation.

`GraphicsImagePreview` converts supported unpacked image formats into bounded display previews of explicit source-pixel rectangles. It reuses native conversion and preserves source samples; consumers own file scheduling and retention. `PlotViewSettings` exposes the effective automatic/manual Y policy through the same owning command used by GUI controls. Fit preserves manual Y, and displayed-data revisions are independent of acquisition generations.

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

| Entry/action | Export or analysis contract |
| --- | --- |
| `GraphicsEngine::saveCurrentData()` image formats in 2D | Active source at full source resolution, current scalar window and color view; excludes viewport zoom, overlays and ROI decoration. Range uses its resolved display mapping. |
| `GraphicsEngine::saveCurrentImage()` wide native scalar TIFF | Exact original uint32/int32/float32 samples and type; display window is ignored. Other formats are not offered for this numeric action. |
| `GraphicsEngine::saveCurrentImage()` other images | Full-resolution rendered source with current color view. |
| `saveCurrentData()` `.gfd`, PLY/VTP/VTI/VTS | Native frame/selected geometry according to each format; no scalar display-window mutation. |
| Numerical analysis and hover | Native image/Range payload and field validity; original precision, independent of scalar display window. |

`renderedSourceImage()` is the explicit rendered export API on the 2D backends.
`analysisSourceNativeImage()` supplies native numeric analysis. The private `fullResolutionSourceImage()`
supplies the QImage or Range2D raster used by the rendered export path. A TIFF chosen through the
ordinary `saveCurrentData()` image-format list is a rendered raster; the explicitly
native TIFF action above is numeric. 3D image export is unavailable; Save does not capture the viewport.

Save captures an immutable `GraphicsSaveSnapshot` before the dialog: the whole scene (`scene`, every populated source root in descriptor order, shared and never deep-copied), the active range, point-cloud and surface aliases and views, and, only in a 2D display mode, the 2D backend's source image (a native image, a `QImage` or a shared RangeFrame) with the current display mappings. In Surface3D and PointCloud3D, and for a scene with only 3D data, no image is captured and no image format is offered; Save never captures the rendered viewport. `materializeFrame` returns the shared frame directly when no override is present, and both `materializeFrame` and `materializeSelection` retain existing sample allocations by reference without copying sample bytes even across viewer and backend teardown. `prepare` computes the format offer, default extension and filters from the scene, the source format and the writer capabilities without rendering. `execute` resolves the destination and only then materializes active overrides for the chosen format and renders 2D image pixels. A `.gfd` save writes the captured scene directly, so it does not pay the rendered conversion; selected geometry and a changed active payload are copied only when that format is actually chosen. The selection and roots are pinned at the click: a selection or content change while the dialog is open does not change the saved data.

`graphicsSaveScratchTotals()` counts the justified Local scratch in `GraphicsSaveSnapshot` materialize, the range-derived point cloud and surface in `GraphicsSceneFileIO`, and the geometry preview grid. It counts new allocations only, so a frame that already owns its samples contributes zero copies. On the 2×2 uniform-range fixture the complete `.gfd` path records 0 calls (file 483 bytes); a view override calls `materializeFrame` once and still copies 0 bytes (file 539 bytes). PLY derives one 48-byte point cloud (file 275 bytes). VTP derives a surface of 3 allocations and 88 bytes (file 3009 bytes). VTI and VTS materialize the selection with 0 sample copies (files 3740 and 3970 bytes). A 2×2 PNG uses none of this scratch (file 100 bytes). A unit-spacing preview of four points copies 2 allocations and 20 bytes. A retained managed root still saves after the engine is destroyed. Export draws on no producer budget: materializing a view override or deriving export geometry uses Local scratch. Loading a saved file through a producer whose budget is too small returns `Capacity` and publishes no frame, and a save that fails leaves an existing destination unchanged.

`GraphicsSaveCoordinator` gives the save request one worker and one completion
point. The GUI half records snapshot, prepare and dialog stages; the worker half
owns `execute`, rendered conversion, writer encode/write/commit and the final
staged publication. The profiler is thread-local, so the request and worker
reports are separate. Destruction waits for the active job after rejecting new
submissions; a non-blocking drain/detach policy remains open.

Scalar Image Surface is an additional display representation owned by
`SurfaceRenderPath::setScalarImage`. The source remains a GraphicsImage, with
pixel-index X/Y and raw-value Z. Double points/scalars avoid uint32 precision
loss. Grid pick maps retain source sample identity across invalid holes, and
image tabs remain visible while the VTK surface is active. Eligibility is shared
through `graphicsImageCanFormSurface`, based on readable storage, supported scalar
format and dimensions of at least 2x2. There is no fixed sample-count ceiling.
Exact geometry and picking maps scale with the full grid; construction remains
synchronous on the GUI thread, without LOD or spatial partitioning. A reported
allocation failure or geometry-container length failure discards the derived
geometry without allocating replacement VTK arrays, resets pick maps/color pins
and logs `outcome=not-rendered` with `allocation-failed` or
`geometry-size-overflow`. Source storage is retained and later normal input can
render again. VTK allocation-return failures are checked before filling arrays.
The scalar backend derives its status from triangle cells: zero polygons report
`No 3D frame`, including sparse finite samples with retained points/picking maps.
At least one triangle restores the pixel/value summary. Other render paths keep
their existing data-presence rules. This does not make large synchronous
construction nonblocking. This path
adds no RangeFrame, physical units, presentation queue, or OpenMP region.

## Optional runtime diagnostics

A consumer controls `setDiagnosticsEnabled()` on the GUI thread; it defaults to
OFF. `diagnosticSnapshot()` returns no data when disabled. A new enabled epoch
resets bounded apply, Live calculation, Live GUI result update, complete Live
presentation and VTK CPU Render distributions. `liveAnalysisCpuWall` measures
snapshot capture and numerical calculation; `liveAnalysisGuiWall` measures existing
view/row updates. `livePresentationWall` includes worker scheduling, calculations,
frame application and paint/render completion, excluding the following UI slack.
`livePresentation` reports in-flight state, last processing wall time and UI slack.
`liveAnalysis` reports the optional cycle cap, applied-frame binding requests,
presentation frames coalesced since the enabled epoch, skipped results and transient
pending binding count. `inFlight` includes computation, paint and UI slack; it is
separate from the pending ingress slots in presentationStats. Work started before
a new diagnostics epoch does not contribute its old worker timing. Automatic
calculation is outside `applyCpuWall`; explicit GUI calculations are also recorded
separately. Collection visits retained
CPU array metadata without reading samples or copying scene payloads. Address-span
union prevents source/mirror/VTK aliases from being double-counted; vector capacity
is a separate ledger. Non-contiguous external VTK arrays are excluded to avoid
materialization. Snapshots exclude image staging, GPU buffers, VTK spare capacity,
allocator metadata, pending ingress, worker/analysis snapshots and transient peaks.
VTK CPU timing includes failed Render attempts and does not imply render success. The consumer chooses report cadence and
must label sampled checkpoint peaks and instrumentation overhead accurately.

`GraphicsFrameAllocator::allocate` returns a writable backing allocation and a checked byte slice. Local and managed contexts return offset zero; builders reject invalid allocator slices with `GraphicsFrameError::Allocation` before granting a write region, and shared backings are counted once. Frame span traversal supplies element alignment and backing-relative byte offset.

`makeGraphicsExternalBacking()` creates an opaque, copyable `GraphicsExternalBacking` token backed by a single already-`Published` allocation with validated owner, non-null aligned base, nonzero capacity, and power-of-two alignment. `GraphicsFrameBuilder::borrow(const GraphicsExternalBacking&, byteOffset, elementCount)` validates offset, extent, and `alignof(T)` with overflow-checked arithmetic, records the backing once per builder, and routes admission through `GraphicsFrameAllocator::admitExternal(const GraphicsAllocationRef&)`; Managed contexts attach one release binding on the allocation control block so the block's full capacity is charged once across spans, frames, and contexts in the same engine domain and released on the last reference drop, while cross-engine claims fail with `InvalidInput`. Managed contexts reject span-only `GraphicsBorrow::Immutable` ownership claims with `InvalidInput` while keeping them on Local contexts and keeping `GraphicsBorrow::Mutable` as copy-while-stable. On Managed contexts, `GraphicsFrameBuilder::publish()` validates every non-empty span during its `forEachSpan` traversal without locking or allocating and rejects backings that are neither admitted in the builder's engine domain nor reserved by that builder with `InvalidInput`.

`GraphicsProducer::importFrame(frame, options, report)` is the single frame-level import boundary, and its algorithm is `importGraphicsFrame(GraphicsFrameContext&, frame, options, report)` in `src/engine/GraphicsFrameImport.h`; it lives on the context and its allocator, not on the backend, so a caller that holds only a context (a loader, or a transfer path that must not copy a Local input twice) shares the same decisions, and the producer method adds the engine connection check and the import counters. The context's allocator classifies every unique backing of the frame (`GraphicsFrameAllocator::classifyImport`) as `Admitted` (already in the domain: when every backing is admitted the same frame handle returns after one read of the spans, with no copy, no charge and no allocation), `Rebind` (bound into the domain in place through `rebindExternal`, bytes untouched, capacity charged once per block), `Materialize` (copied into context storage, one copy per unique source backing covering the union of the referenced byte ranges, with the relative offsets, the alignment and therefore the aliasing between resources preserved) or `Invalid` (still Writable, a span outside its backing, or an origin that cannot be bound: `InvalidInput`). Rebind decisions per origin: a `LocalHeap` block (`GraphicsFrameContext::local()` output) is re-bound because once Published no write region can be granted again (only pooled Managed blocks are ever regranted) and its lifetime is its own reference count, and it is charged as `adoptedBytes`; an `Adopted` vector allocation is re-bound and charged as `adoptedBytes` for its capacity; a canonical `GraphicsExternalBacking` (`Borrowed`, one identity per block, `attributesWholeBlock()`) is re-bound and charged as `borrowedBytes`, and `GraphicsImportOptions::detachBorrowed` makes a caller that must not retain borrowed storage copy it instead; a span-only owner borrow (`GraphicsFrameBuilder::borrow(owner, data, count, Immutable)` on a Local context) is never re-bound, by the same rule that makes a Managed builder refuse it with `InvalidInput`, because its capacity is only the borrowed span: two spans of one owner would be charged twice and the rest of the owner's buffer never, so import copies it (`UnattributedBorrow`). Rebinding charges the whole block capacity, as the external backing token does; materializing charges only the copied extent. Materialization reasons (`GraphicsMaterializeReason`, one counter each in `GraphicsImportReport`, `GraphicsProducerStats::imports` and `GraphicsEngineStats::imports`) are `ForeignDomain` (the backing is bound to another engine, by a fixed domain or an installed admission), `NotShareable` (a Shared context needs mapping-backed storage and takes neither heap blocks, Local, Adopted nor Borrowed backings), `DetachRequested` and `UnattributedBorrow`; layout and typed-conversion reasons do not exist yet because no call site needs them. The import is all-or-nothing: copies are made first and outside every arena lock into builder-reserved storage, the frame content is rewritten next, and only then `ManagedArena::rebindExternal` commits the whole re-bind set under one lock hold by checking capacity once, creating every admission record, claiming every allocation with a pending marker (`GraphicsAllocation::tryClaimAdmission`) and only then installing the records and adding the charges, so a failure releases the copies and leaves no backing admitted and nothing charged. Bookkeeping is a stack table of `kGraphicsImportMaxBackings` (256) distinct backings and a frame with more is refused with `Capacity` before anything is acquired; a re-bind-only import allocates exactly one admission record per newly bound block and returns the same handle, and a materializing import allocates only the destination storage (none when the Managed idle pool and the producer content pool are warm). Failures are typed and never fall back to unmanaged storage: `Disconnected` (no context, an unregistered or inactive producer, or a shut-down engine, checked even on the already-admitted path), `InvalidInput`, `Capacity` and `Allocation`; a concurrent import of one unclaimed backing into two engines makes the loser fail with `InvalidInput`. Re-binding is for backings that outlive one frame (loaded files, static sources); a per-frame producer, such as a Script output, writes into Managed builder storage directly and must not re-bind a fresh Local block per frame, because every new block costs one admission record.

Managed producers may set a positive independent byte cap. An omitted cap relies on arena admission. Explicit reservations are admitted against the sum of each producer's larger live charge or reservation, including retained charges of retired producers. Safely reclaimable idle blocks may be trimmed to fit a valid reservation. Reservation trimming removes broker-owned blocks from the arena's broker index under the arena lock and delivers their `Freed` events outside that lock before destroying the backings.

An engine constructed with `GraphicsEngine::Config::adaptive(floorBytes)` takes a positive Adaptive floor `F`: the same byte budget Fixed mode would use. There is no configured adaptive ceiling. The engine samples native constraints at startup and every second; samples expire after three monotonic seconds. The effective budget is `B = max(F, sampled ceiling)` for a valid sample and `F` when the sample is unavailable, stale or Critical, and `stats().globalBudgetBytes` and resource evidence always report `B` (never zero in Adaptive mode; the evidence sample fields still report validity). A new commitment whose resulting payload charge stays at or below `F` is always admitted exactly as in Fixed mode, with no sample, freshness, room or pressure requirement; that includes idle regrants (which do not change the charge), idle retention at/below the floor, and producer reservations whose irreducible sum fits `F`. Above `F` the existing adaptive rules apply to the part above the floor: a fresh valid sample covering the existing page-rounded footprint, sampled room debited per commitment, and producer reservations honored under `B`; Warning pressure freezes sampled ceiling and room growth. Physical memory, system commit and a finite controller or process limit constrain admission independently above the floor. Each constraint withholds its own headroom and the existing footprint that cannot be attributed to that counter. Complete Windows paging-file sections provide system commit evidence only. In-flight creation and detached backing retain their commitment charges through resource destruction. The sampler reads outside the arena mutex and applies the result at the captured commitment revision; successive grants debit the resulting allowance under the mutex. Fixed positive budgets support deterministic tests without a native sampler.

Above the floor, a writer regrant needs a valid sample covering the backing's possible residency; at or below the floor the unchanged charge regrants with no sample. Local and broker regrants above the floor also check that the entire backing can become writable while honoring producer reservations under the effective budget. They keep the backing idle and return transient `Capacity` on refusal, with no fresh allocation or second footprint debit. Adopting a distinct external backing also needs commitment allowance. Same-domain immutable reuse returns the original backing with no extra charge. Linux adaptive mappings use fallible `fallocate` on the shared-memory object before initializing the generation header. The broker reports `ENOSPC` and `EDQUOT` from provisioning as transient `BackingStoreCapacity` and leaves budget reclaim for memory and arena capacity failures. The frame-plane protocol is unchanged. On macOS the adaptive shared allocation path fails closed pending a verified provisioning primitive. Existing live grants survive a sample change.

`GraphicsEngine::adaptiveSupport()` is the one platform seam for choosing the budget mode. It is a static, allocation-free query that constructs no engine and exposes no consumer, device or OS type. `Supported` (Windows) means native sampling and shared-backing provisioning are implemented and the owner validated them with the opt-in `GRAPHICSENGINE_TEST_NATIVE_BUDGET` and `GRAPHICSENGINE_TEST_LARGE_MEMORY` smokes at the activating candidate. `Unsupported` (macOS) means adaptive shared-backing provisioning is not implemented and fails closed. `Unvalidated` (Linux and any other platform) means no Adaptive activation claim. The engine does not consult the query: `Config::adaptive(floorBytes)` still constructs everywhere, a consumer selects Adaptive only for `Supported`, and an Adaptive engine never falls back to Fixed on a runtime allocation error.

A `BrokerBudgetEvent` carries a monotonically increasing budget revision, previous and current effective budget and above-floor admission state, and current pressure. Commit and local idle retirement use the arena lock. The broker observes events outside the arena and broker locks through a weak registration independent of backing creation. Capacity recovery wakes the existing capacity callback. Reclaim is raised only above the floor, and only when the new state cannot admit the current obligations: when the payload charge exceeds the effective budget `B`, or the charge is above `F` and the sample no longer covers the existing footprint or above-floor admission is closed (Critical closes it). Warning alone raises no reclaim: it freezes sampled ceiling and room growth but stays admissible, so a lower sampled ceiling that still covers and admits the charge reclaims nothing, however often it drops. The arena defines one reclaim target `T` for the whole reclaim chain: `B` when above-floor admission is open and the sample covers the footprint (Warning included), otherwise `F` (never below `F`). Arena idle trimming stops at `T`, the event carries `T` and the excess above it, broker pressure retire and host pressure Reclaim free or return only that excess by bytes, and pressure clears once the charge reaches `T` so refill to the target proceeds under a persisting Warning/Critical sample (arena admission still refuses growth above it); sampled noise therefore cannot churn idle backings or grants at/below the floor, and a Warning whose frozen ceiling falls below the charge reclaims only down to `B`. The trim and the retire free whole blocks and backings while the charge or excess remains above `T`, so the charge can end up to one backing below `T`, and below `F` when `T` is `F`. Broker pressure retire reads the live excess before taking the broker lock, and each peer session retires its own backings on its own I/O thread, so peer sessions retiring at the same time can each free up to the same excess. The underfill is transient: refill restores the target. Blocked above-floor admission has a separate callback so a transport consumer can schedule reclaim even without a starved requester. A refusal while charge+request stays at/below `F` is never attributed to `SystemHeadroomPressure`; it is a platform/OS allocation failure or another existing cause, and headroom attribution applies only above the floor.

Ordinary `Managed` allocations via `GraphicsProducer::context()` use heap `ManagedAllocation` blocks (`mappedBytes == 0`), avoiding per-frame `shm_open`/`mmap` syscalls and descriptor consumption for in-process frames. `GraphicsSharedAllocation` (`src/backend/GraphicsSharedAllocation.{h,cpp}`) adds a second, backend-private mapping-backed realization in the same `ManagedArena` over `Ipc::SharedRegion` mappings (`GraphicsEngine::LocalIpc` linked `PRIVATE` on `GraphicsEngineBackend` and kept out of installed public Engine headers), sharing the same arena mutex, global/producer budget limits, and shutdown quiescence while segregating Heap and Shared idle reuse pools and exposing shared creation only through the non-installed `graphics_backend_detail::SharedArenaAccess` seam. Each `SharedRegion` stores an atomic 32-bit `SharedHeader::generation` word at offset 0 before the 64-byte-or-higher aligned payload (`payloadOffset()`), leaving `GraphicsAllocation::capacity()` equal to the requested payload size. Cold creation initializes the header generation to `0`, `regrant()` clears it to `0` (`memory_order_release`) before calling `resetForRegrant(generation() + 1)`, and `onPublish()` seals it to `generation()` (`memory_order_release`) before `ManagedArena::markPublished()` without per-frame `mprotect`/`VirtualProtect` calls or publication syscalls. Readers obtain OS-enforced `PROT_READ`/`FILE_MAP_READ` mappings via `createReadOnlyView()` (which retains `m_retainedSource` and unmaps `m_region` before dropping `m_retainedSource` so the arena cannot recycle the backing while a reader view is alive) or `openReadOnly()` (which verifies the expected generation via `memory_order_acquire` and returns `StaleGeneration` on mismatch), and import verified published byte slices through `GraphicsSharedAllocation::importReadOnlyBytes()` using narrow trusted `GraphicsFrameBuilder::importPublishedBytes()` access. A shared backing has no fixed per-region size cap: its size is bounded by the producer and global arena budget, by the platform mapping type (`qsizetype`, so about 2 GiB on 32-bit builds) and by what the OS mapping call provides (Windows file mapping, POSIX `shm_open`/`mmap`, with the size also required to fit `off_t`); a mapping the OS refuses is an `Allocation` error for that class. `GraphicsProducerStats` and `GraphicsEngineStats` expose `mappedBytes`, `mappedIdleBytes`, and `mappedRegions` (counting the shared realization only) alongside logical capacity accounting.

Shared backing creation writes only the generation header page; no payload page is touched or prefaulted at creation, regrant or publish. Payload provisioning differs by platform and budget mode (`Ipc::SharedRegion::create`/`createCommitted`):

| Platform / mode | At creation | Payload pages |
| --- | --- | --- |
| Windows, Fixed and Adaptive | `CreateFileMappingW` paging-file section (committed): the whole size is charged against system commit, so commit exhaustion fails the creation (`Capacity` in Adaptive). | Demand-zero: physical pages are allocated on first touch, normally the producer's first write. |
| Linux, Adaptive | `shm_open` + `ftruncate` + `fallocate`: backing-store blocks and their memory charge are reserved up front; `ENOSPC`/`EDQUOT` is `BackingStoreCapacity`, `ENOMEM` is `Capacity`. | Mapped on first touch from the provisioned object. |
| Linux and macOS, Fixed | `shm_open` + `ftruncate`: a sparse object with no backing-store provisioning. | Allocated on first touch; exhaustion at that point is not reported as a typed creation failure. |
| macOS, Adaptive | Fails closed (`Unsupported`; no verified provisioning primitive). | — |

Heap `ManagedAllocation` blocks likewise leave payload pages untouched at creation. A logically reused (regranted) backing makes no residency claim: pages the OS reclaimed or never touched fault again on access.

## Shared Backing Broker and Leases

`GraphicsSharedBroker` and `GraphicsSharedCreditWallet` (`src/backend/GraphicsSharedBroker.{h,cpp}`, compiled into `GraphicsEngineBackend` and kept out of the installed `EngineSDK` public headers) provide the transport-agnostic shared-backing grant authority and lease lifecycle over `GraphicsEngine`'s `ManagedArena` without introducing a second memory budget. `GraphicsSharedBroker` exposes one entry point per lifecycle step (`grantWriter`, `writableView`, `publish`, `share` / `createLocalReaderView` / `exportReadOnlyDescriptor`, `releaseLease`), binds peer sessions to non-reusable 64-bit `GraphicsConnectionEpoch` values alongside 64-bit `GraphicsPeerId`, broker-unique `GraphicsAllocationId`, 32-bit generation, and `GraphicsLeaseId` records bound to `(allocation, generation, peer, epoch, role ∈ {Writer, Reader})`. Pre-granted writer credits are issued from configured `(bytes, alignment, slotCount)` classes and deposited into `GraphicsSharedCreditWallet`, whose `GraphicsFrameContext` serves `reserve()` and local `publish()`/`submit()` with zero synchronous broker round-trips and returns `GraphicsFrameError::Capacity` without copying or adding engine-side waits when credits are exhausted. Each deposited credit is wrapped in a wallet-owned writable alias allocated from a pre-warmed `GraphicsSharedAllocationPool` and stored in a fixed `CreditSlot` pool indexed by a fixed-capacity open-addressed `reservedTable` sized by total slot count; `depositCredit()`, `reserve()`, `takeSubmittedLeases()` (into caller-owned lease scratch), `reclaimAbandonedLocked()`, `reclaimCredits()`, and `shutdown()` execute with zero heap allocations after setup (`shutdown()` detaches buckets and reserved slots under the wallet mutex and drops references outside it), returning abandoned, never-published credits to the wallet (`GraphicsAllocation::hasSoleReference()`, a protected contract member, under the wallet mutex) instead of stranding the lease. `reservedTable` removes an entry by backward-shift deletion (`graphics_backend_detail::eraseOpenAddressedSlot`, `src/backend/GraphicsOpenAddressedTable.h`), which scans the whole probe cluster past entries that cannot move so no later entry is left behind an empty slot; a lookup that misses a reserved credit would make `takeSubmittedLeases()` skip its lease and fail the publish with `EncodeFailed`.

- **Ownership:** While a backing is active or pinned (`Granted`, `Published`, pinned `Shared`, or pinned `Retiring`), `BackingRecord` holds a real `GraphicsAllocationRef` (`blockRef`) to its `GraphicsSharedAllocation`, so `ManagedArena` cannot destroy a block reachable from the broker. The broker releases `blockRef` only when `computeDesiredPinnedLocked()` turns false (`Shared` or `Retiring` with no reader leases or local view pins), letting the last local `GraphicsFrame`/`GraphicsWritableView` drop trigger `retireOrFree` (or triggering it immediately when `blockRef` was the last reference). `ManagedArena` indexes broker blocks by `(brokerId, allocationId)` rather than dereferencing raw broker pointers across threads; re-pinning an unpinned `Shared` backing uses `GraphicsAllocation::tryRetain()` under `ManagedArena`'s mutex so a concurrently dropping refcount cannot resurrect a `0` block.
- **Outbox and lock order:** Each session owns a FIFO intrusive outbox. Install precedes dependent Grant or Frame, a Retire follows any visible Install, and peer Release links precede Goodbye, including releases of unused wallet credits. Link batches are validated and committed atomically; an invalid link yields `OutboundStateViolation` without admitting a prefix. A started link remains owned until the pump completes or cancels it. Recipient transaction, installed and reader-index locks precede the short outbox lock; broker and arena calls and hook-bearing reference destruction occur outside these locks. Host routing loads an immutable session roster, published on topology changes and exchanged to empty at shutdown. Freed callbacks run outside broker and arena locks.
- **Pin invariant and mandatory identity:** Every backing follows `Granted -> Published -> Shared -> Idle | Retiring -> Freed`. After every backing mutation, `preparePinSyncLocked()` reconciles the arena pin with `computeDesiredPinnedLocked()` into either a single stack `PendingPinSync` (`syncSinglePinOutsideLock()`) for single-backing operations, a pre-reserved `PinSyncBatch` (`syncPinsOutsideLock()`) for multi-backing epoch transitions, or the detached intrusive backing list in `shutdown()` without extra container allocations outside `Impl::mutex`, making `Idle` and regrant (`Idle -> Granted`) impossible while any writer lease, reader lease, local view pin, or local `GraphicsAllocationRef` remains live, and while the backing is quarantined; a monotonic per-backing `pinEpoch` prevents stale out-of-order arena pin updates. `writableView()`, `publish()`, and `releaseLease()` require exact `(leaseId, generation, peerId, epoch)` proof with no default arguments and reject any zero component with `InvalidInput` without mutating state.
- **Quarantine and proof responsibility:** Uncertain disconnects (`markEpochDisconnectedUncertain()`) quarantine affected backings into `Retiring` with their capacity retained in `quarantinedBytes` (and `mappedBytes`/`mappedRegions` kept charged). Quarantine is enforced by `ManagedArena`, not by a broker reference: a quarantined block whose last reference drops, or an `Idle` block that is quarantined, stays mapped and charged with no references (`m_brokerQuarantineHeld`) and is never regranted. It is freed only when the broker clears the quarantine, after `declareEpochDead()` supplies a valid `GraphicsDeadEpochProof` or at broker shutdown, or at `ManagedArena` shutdown; a quarantined block that still has live holders returns to `publishedBytes` when the quarantine clears and frees when its last reference drops, and `quarantinedBackingCount()` counts only `Retiring` backings whose `quarantineEpochs` is non-empty. `GraphicsDeadEpochProof` is caller-asserted: the frame-plane host (`GraphicsEngine::FramePlane`) is the supervisor that constructs it, only from a pinned process that has exited (`GraphicsPeerProcess::buildDeadEpochProof()`), and the broker verifies only its shape (`isValid()`). `GraphicsProducerStats` and `GraphicsEngineStats` extend accounting with `quarantinedBytes` and `grantedCredits`, while `weak_ptr`-fenced broker/arena teardown lets retained frames and read-only views remain readable after broker and `GraphicsEngine` destruction and frees unreferenced broker backings cleanly.

- **Exact host grants and local view identity:** `grantWriterExact(peer, epoch, bytes, alignment)` grants one writer backing outside every class for a host-owned producer registered with `registerPeer()`: no class slot and no granted credit are counted, the producer and global budgets alone bound it (`Capacity` when either cannot hold it), an `Idle` backing of the same producer and exact size is regranted, and once every holder released it the arena may evict it like any idle backing. `identifyLocalView(allocation)` recognizes a host-local read-only view this broker created, by the broker id and backing id recorded at bind time (`GraphicsSharedProvenance`), as a backing that is still Published or Shared at the view's generation; `InvalidInput` means it is not this broker's view and any other error means it is but no longer current.
- **Writer retention:** `publish()` does not end the writer's lease. The lease becomes `Retained`, a holder that counts in the pin invariant for `Published`, `Shared` and `Retiring` exactly like a reader lease, so a backing is never regranted while its writer can still read the frame that aliases it. It ends only through `releaseLease(writerLeaseId, generation, peer, epoch)`, the single release path, which also moves an unshared `Published` backing to `Shared` so it can go idle. A retained lease cannot write or publish again (`AlreadyReleased`), is quarantined with its epoch by `markEpochDisconnectedUncertain()` and ended by `declareEpochDead()`, and counts in `activeLeaseCount()`. In-process writers that use `writableView()` follow the same rule.
- **Remote writer support:** `exportWritableDescriptor(lease, generation, peer, epoch)` duplicates the writable descriptor only for an `Active` writer lease of exactly that peer, epoch and generation. A peer maps it once with `GraphicsSharedAllocation::mapBacking()` and binds a Writable allocation object per grant from its `GraphicsSharedAllocationPool`; readers bind per frame from their `GraphicsSharedAllocationPool` after the sealed-generation check. `bindReadOnly` and `bindWritable` take an optional allocation-free `FinalReleaseAction` descriptor (`{weak_ptr<void> owner, leaseId, generation, noexcept invoke}`) that runs once when the last reference drops, which is how a peer detects its last local holder without polling or wrapping closures in `std::function`. `createLocalReaderView()` keeps one read-only mapping per backing and binds a pooled allocation object (`localViewPool`) with the owning arena's admission domain ID and a post-region `FinalReleaseAction` pin-release hook (no per-view `LocalViewPinGuard` allocation), so a local view costs no map, unmap, or steady heap allocation while remaining admitted to same-engine viewers and `importFrame()`.
- **Clean close and freed backings:** `closeEpoch(peer, epoch)` ends a healthy epoch whose peer released everything and fails with `OutstandingHolders`, without changing state, while any writer or reader lease of the epoch is held; the epoch's installed-peer records are dropped so a later peer installs again. Released and dead lease records are erased rather than kept as tombstones (with extracted map nodes recycled via `freeLeaseNodes` after warmup so steady regrants and releases allocate nothing); monotonic `GraphicsLeaseId` lookup reports a missing id below the next issued id as `AlreadyReleased` and an unissued id as `UnknownLease`. `setBackingFreedCallback()`, `setCapacityAvailableCallback()`, and `setReclaimNeededCallback()` register immutable `{context, noexcept notify}` callbacks via owner-only `CallbackRegistration` handles (including `BackingFreedRegistration`, `CapacityAvailableRegistration`, and `ReclaimNeededRegistration`), refusing empty callbacks with `InvalidInput` and a second active registration with `CallbackAlreadySet`. Freed notifications emit one fixed `GraphicsFreedBacking{allocationId, peerId, epoch}` per recorded endpoint outside every broker and arena lock using operation-local freed batches (no global `pendingFreed` queue), `CapacityAvailable` fires once outside locks for any `BecameIdle` event in a batch, and `ReclaimNeeded` fires outside locks when `grantWriter()` returns `Capacity` due to arena budget exhaustion; `GraphicsFramePlaneHost::create()` surfaces registration failures rather than constructing an unattached host. `GraphicsSharedCreditWallet::reclaimCredits()` atomically removes up to `maxCount` unreserved credits of an exact class and drops their references outside the wallet lock without allocating, leaving any reserved credits untouched.

## Frame Plane Sessions

`GraphicsEngine::FramePlane` (`GraphicsEngineFramePlane` under `src/frameplane/`) binds peer processes to `GraphicsSharedBroker` over LocalIpc. It links `GraphicsEngine::Engine`, `GraphicsEngine::LocalIpc` and `GraphicsEngine::FrameWire`, depends on Qt Core only through LocalIpc, asserts no Gui, Widgets, OpenGL or VTK at configure time, and is not installed yet (its public headers are decided with the Playground integration). Process launch, `QProcess` and supervision stay with the consumer, which passes the invitation text to the child however it likes. A peer is either a producer (a remote writer) or a reader.

- **Pinned process:** `GraphicsPeerProcess::pin(pid)` pins a process with `OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION)` on Windows, `pidfd_open` on Linux and a `kqueue` `EVFILT_PROC` / `NOTE_EXIT` registration made at pin time on macOS, and observes the exit by waiting on that handle, pidfd or kqueue fd (`waitForExit`, cancellable with `cancelWait`) with no polling loop. The exit code is recorded where the platform reports it (always on Windows; Linux and macOS only while the process is still unreaped) and is otherwise unknown. Precondition: the owner pins the process before it can be reaped and before its pid can be reused, that is immediately after spawn, on the thread that owns the process object and before returning to its event loop. `buildDeadEpochProof()` returns a proof only for a pinned process that has exited.
- **Invitation and handshake:** `GraphicsFramePlaneHost::createProducerInvitation()` / `createReaderInvitation()` / `createOfferedReaderInvitation()` / `createReadWriteInvitation()` return a `GraphicsPeerInvitation` holding the host `IpcChannel`, a host-chosen nonzero `GraphicsPeerId`, the role, the producer's backing classes and a 128-bit nonce from the OS CSPRNG (`BCryptGenRandom`, `getrandom`, `arc4random_buf`). `childToken()` is the one opaque text for the child (endpoint plus nonce). The child connects with `GraphicsFramePlanePeer::connect(token, role)` and sends `Hello`. `accept()` waits for the peer (`waitForPeer(expectedPid)`; Windows verifies the client pid), pins the process, and then checks the exact protocol version (no legacy peers), the nonce (constant-time compare), the role and that the Hello pid equals the pinned pid. The role is an immutable capability bit set fixed by the invitation: `Producer` (Write), `Reader` (Read) or `ReadWrite` (both on one peer id, epoch and pinned process); a Hello that widens or narrows it is `RoleMismatch`. A capability only says which message kinds a session may receive and send; the access right of each `Install` decides how one backing is mapped. The nonce is consumed before an epoch is allocated, so a replayed or second `Hello` is rejected. A new `GraphicsConnectionEpoch` is allocated by `GraphicsSharedBroker::allocateEpoch()` (broker-owned, monotonic, never zero or reused, and skipping any epoch already in `usedEpochs`), the peer is registered with `registerPeer()` (any Write-capable role) or `registerReaderPeer()`, and `Welcome{peerId, epoch, domainId, classes}` follows. Every rejection sends `Reject{reason}`, closes the channel and registers nothing: `InvalidMessage`, `BadMagic`, `VersionMismatch`, `BadNonce`, `RoleMismatch`, `ProcessIdMismatch`, `InvitationConsumed`, `BrokerRejected`, `Timeout` and `ChannelError`. A reconnect needs a new invitation and gets a new epoch; the same `PeerId` with a new epoch is allowed.
- **Messages:** every message is a little-endian record written and read with the FrameWire `WireWriter` and `WireReader`: `u16 type`, `u16 flags` (zero), then the fields below. Every count, offset and length is validated before use, and an unknown type or trailing bytes is a protocol error. Only the host attaches region descriptors, which matches the Windows `IpcChannel` rule.

| Direction | Message (type) | Fields |
| --- | --- | --- |
| peer to host | `Hello` (1) | `u32 magic` ("GEFP"), `u32 protocolVersion` (`4`), `u8 role`, 3 reserved bytes, `u8[16] nonce`, `u64 osProcessId` |
| host to peer | `Welcome` (2) | `u64 peerId`, `u64 epoch`, `u64 domainId`, `u32 classCount`, per class `u64 bytes`, `u64 alignment`, `u64 slotCount` (empty for a reader; may start empty for live-demanded producers) |
| host to peer | `Reject` (3) | `u16 reason`, `u16 reserved`, UTF-8 `string detail` |
| host to peer | `Install` (4) + descriptor | `u64 allocationId`, `u64 mappedBytes`, `u64 payloadOffset`, `u64 payloadCapacity`, `u64 alignment`, `u32 access` (`1` read-only, `2` writable); the descriptor and the peer's mapping carry exactly that access right |
| host to producer | `Grant` (5) | `u64 allocationId`, `u64 leaseId`, `u32 generation`, `u32 reserved`, `u64 classBytes`, `u64 alignment`, `u64 mappedBytes`, `u64 payloadOffset` |
| host to peer | `Retire` (6) | `u64 allocationId`, `u32 access` (the mapping to drop) |
| producer to host | `CreditRequest` (7) | `u64 requestedBytes`, `u64 alignment` |
| producer to host | `Publish` (8) | `u32 storageCount`, `u32 routeBytes`, `u32 frameCount`, per storage entry `u64 allocationId`, `u64 leaseId`, `u32 generation`, `u32 role` (`1` Writer, `2` Reader, `3` Published), `routeBytes` raw metadata (`<= 4096`), then `frameCount` (`1..256`) length-prefixed (`u32 bodyBytes` + body) FrameWire bodies; a body names storage only by its position in the entry table |
| peer to host | `Release` (9) | `u64 leaseId`, `u32 generation`, `u32 reserved` |
| peer to host | `Goodbye` (10) | `u64 grantsReceived` |
| host to reader | `Frame` (11) | `u32 leaseCount`, `u32 routeBytes`, `u32 frameCount`, per reader lease `u64 allocationId`, `u64 leaseId`, `u32 generation`, `u32 reserved`, `u64 mappedBytes`, `u64 payloadOffset`, `u64 payloadCapacity`, `u64 alignment`, `routeBytes` raw metadata (`<= 4096`), then `frameCount` (`1..256`) length-prefixed FrameWire bodies |
| host to producer | `Reclaim` (12) | `u64 classBytes`, `u64 alignment`, `u64 count` |
| host to producer | `ClassUpdate` (13) | `u32 classCount`, per class `u64 bytes`, `u64 alignment`, `u64 slotCount` |
| producer to host | `ClassDemand` (14) | `u64 bytes`, `u64 alignment` |
| host to producer | `ClassRefused` (15) | `u64 bytes`, `u64 alignment`, UTF-8 `string reason` |

- **Descriptors and mappings:** `Install` is sent once per backing, peer and access right, when the broker reports `needsInstall`; a writer grant installs read-write through `exportWritableDescriptor()` and an offered or broadcast frame installs read-only through `sendReadOnlyDescriptor()`. The peer maps each installed backing once per access right, at `Install` (writable mappings in `installs`, read-only mappings in `readInstalls`), and a later `Grant` or `Frame` binds a new allocation object over that mapping, so no map, unmap or protection call happens per grant or per frame. A `Grant` only names a writable install and a `Frame` only a read-only one, so a Reader view, including a replay of the peer's own output, is never the writable mapping; a backing the peer also writes is mapped a second time, read-only, in the same process. The writable mapping stays writable under the cooperative-writer model and the read-only alias does not revoke it; what the alias guarantees is that every store through a Reader view faults at the OS. A `Retire` drops one mapping, so a backing mapped both ways is retired once per access right. If `Install` fails mapping on the peer, that one backing becomes a typed per-class provisioning failure and the session keeps running: the backing is recorded failed for its access right, a later `Grant` for it deposits and counts nothing (so the host releases the never-received grant at `Goodbye`) and a later `Frame` naming a failed read-only backing drops its batch, the class reports `ClassDemandOutcome::PlatformAllocation` with `Peer`/`PlatformAllocation` evidence in `classDemandObservation()` (scoped to the admission generation and wallet reservation serial like a host no-growth outcome, so warm demands are suppressed and cold retries follow the existing eligibility rules), a `GraphicsResourceTransition::InstallFailed` observation goes to the peer's optional `onResourceObservation`, and `GraphicsFramePlaneStats::installFailures` counts it. The host lease stays outstanding and charged on both sides, so the class target stays bounded and the same backing is never retried; a `Retire` clears the failed record. `classDemandObservation()` reports the claim and the count separately: `provisioningEvidence` (and the `PlatformAllocation` outcome replacement) follow the current claim, which a fence clears and which ends when all of the claim's own failed backings retire, while `provisioningFailedBackings` always counts every failed writable backing currently held for the class, including failures a fence removed from the claim, and drops only as those backings retire. Each failed writable backing therefore carries the admission generation it was recorded under, so retiring a fenced-out backing never ends a later claim and retiring a claim's last own backing ends that claim even while older fenced-out failures remain counted. An opened writable region retains no descriptor after mapping (the mapping pins the object, so `SharedRegion::open()` closes an owned descriptor immediately; a read-only opened region keeps exactly its received descriptor as its read-only descriptor, moved rather than duplicated, and creator regions keep theirs for later exports), which removes the per-backing descriptor limit on producer peer installs. `Retire{allocationId}` tells a peer to drop its mapping when the arena frees the backing, so mappings do not accumulate; a frame the peer still holds keeps its mapping until it drops.
- **Writer class control:** `GraphicsFramePlaneHostSession::submitClassControl()` queues operations by session-local revision. The I/O thread applies each exact (bytes, alignment) operation to Host and Broker state, then reports `onClassControl` in revision and batch order. `SetTarget` sets the positive baseline R, and `Raise` increases it if needed. The completion records previous R, requested slots and applied R. `Partial` identifies the metadata limit, including the case where a new shape receives no slots. Unapplied operations keep the previous baseline and effective target. `Unsupported` requires structural infeasibility. Allocation failures applying control metadata report `TransientFailure`, while backing allocation remains a separate grant outcome. A transport failure that prevents coherent application closes the epoch and completes unprocessed operations as `Closed`. The positive-target bool wrappers report queue admission.
- **Effective target and retirement:** A lower positive baseline preserves recent demand-grown excess within the existing idle window (30 s, 1 s under pressure). `Deactivate` clears R, effective target T, and pending supply work for the exact class. The Broker target becomes zero and existing declarations and epoch metadata high-water are preserved. Stopping a never-declared shape keeps a bounded Host-only inactive record and consumes no wire declaration or writer-slot metadata. The Host uses the existing `Reclaim` path to return unused grants and retires idle backings above T. Writing, published, retained and quarantined leases stay valid under the usual lease rules. A capacity wake lets the I/O thread retire an excess backing after its last release. Reactivation requires a positive `SetTarget` at a newer revision. `ClassUpdate` is positive metadata on v5, so deactivation sends no zero-slot update.
- **Same-epoch admission fence:** Capture a Peer `GraphicsClassDemandToken` before checking a caller's run cancellation flag and use that token for the cold wait or demand. The run owner calls `fenceClassDemand()` before acknowledging a stop. The fence invalidates old tokens and clears queued cold and warm work under the sequence assignment lock. The returned inclusive cutoff covers sequences already assigned, even if their messages are still queued. Convey the cutoff through the consumer control channel and include it in the Host deactivation and reactivation operations before reopening admission. The Host also records the last sequence it received at deactivation as a minimum cutoff. The Peer fence covers everything already assigned when it runs. If unrelated classes advanced the session sequence after the original fence, a fresh Peer fence taken after deactivation completion covers the Host's floor. An inactive class or a sequence at or below its cutoff receives one terminal v5 `Capacity` result without discovery, growth or retry eligibility. The Peer preserves an already issued sequence until its matching result or close.
- **Warm and cold demand:** Prepare the token on the control or cold path. Warm callers can reserve through `tryBeginFrame()` with the automatic credit request disabled, then call `signalWarmMiss()` on a prepared class when no credit is ready. The callback coalesces misses with a bounded atomic transition and a nonblocking I/O wake. Peer I/O owns sequence assignment and sending. It allows at most one in-flight demand per exact class and spaces warm-originated sequences by at least 250 ms, matching the initial allocation retry cadence. This bounds demand even when replies are immediate. Cold waits and explicit cold demands use the same admission generation and have no warm rate limit. Readiness comes from credit deposit into the wallet. `classState()` reports `NotPrepared`, `Demanded`, `Cold`, `Ready`, `Pinned` or `Refused`.
- **Demand growth:** The Host checks the Broker's in-flight slots for the exact writer class. Writer grants and published backings that still have live holders occupy slots until the Broker can reuse the backing. A demand can raise T by one usable backing when all slots are occupied: because retained published backings can occupy more slots than a target the idle shrink just lowered to the baseline, the raise clears the current occupancy instead of adding one to the shrunk baseline, which would grant nothing and roll back as a no-growth result. If a slot is already free, the grant uses the existing target and reuses an idle backing when available. Growth commits only with a grant and remains subject to metadata limits and Arena admission.
- **Readback:** `classSnapshot()` copies the requested aggregate, applied R, effective T, active state and most recent control revision for the exact writer class from the state recorded at the last control update, and samples the distinct backing count live from the Broker (with the global Arena budget/managed charge) when the snapshot is taken, so `allocatedBackings` can be newer than the copied control fields and one snapshot is not a single atomic instant. The observation revision increases for each session observation. Remote availability is absent. Global budget and managed charge are sampled from Arena stats and are global across producers.
- **Resource decisions:** The optional `onResourceObservation` delivers copied values outside owner locks on session I/O. Demand results have an exact v5 sequence and control decisions carry a control revision. Arena refusals attach the snapshot of native sample validity, time and revision used at admission when available. Classification uses owner evidence for system headroom, configured limits, retained backing, mapping/provisioning failure, metadata or internal failures. Unproven causes are `Unknown`, including an empty wallet by itself. Pressure transitions retain the latest pending budget event. Uncorrelated refill and materialization failures coalesce by cause, with at most one per 250 ms for the applicable class or receiving session. Ordinary reuse emits no observation. `classDemandObservation()` copies a peer's pending and latest resolved sequence and v5 outcome for its exact class. Correlate decisions by peer, epoch, class and sequence; the wire carries the outcome without the owner evidence. `waitForCredit(..., waitedDemand)` additionally reports the exact demand that one wait based its outcome on (`GraphicsCreditWaitDemand`: peer, epoch, exact class, sequence, and outcome when already resolved), captured at the wait's own decision points under the class-state lock and identified by a per-class queue ticket assigned when a demand is queued and carried through assignment and resolution (a warm-only demand takes its ticket at assignment). Until the wait queues a demand of its own, it relies on the class's current stand-in for its demand -- the current pending or queued demand, or the current no-growth result -- re-evaluated each time it wakes: a later demand another thread queued before this wait queued its own is the relied-on demand, because it is the demand whose pending state kept this wait from queueing and whose outcome explains a failed wait. Once the wait queues its own demand, only that ticket counts, and that ticket is what makes the join provable from then on: a demand another thread queues, assigns or resolves for the same class afterwards carries a different ticket and cannot substitute a later sequence — even a later demand of the same generation — and a token fence cannot either; a wait whose own ticketed demand was assigned and superseded before it could be observed reports sequence zero rather than adopting the later demand, and a superseded ticket is never adopted. Reading `classDemandObservation()` after a wait returns proves no such thing, because the latest state may belong to a demand the wait never relied on, and a demand the wait queued may not have been assigned a sequence yet; a wait that based its outcome on no demand (ready at entry, cancelled first, refused) likewise reports sequence zero. The seam adds no wire fields and no lock or allocation to the warm-miss path: `signalWarmMiss()` is unchanged, and the capture runs only on the cold wait path that already takes these locks.

- **Whole-frame context source:** `GraphicsSharedWalletAllocator::allocate()` and `reserveFrameCredit()` return typed `ClassNotPrepared`, `NoReadyCredit`, `ClassRefused`, or `Disconnected` errors rather than blanket `Capacity`; `GraphicsFramePlanePeerSession::frameSource()` returns a `GraphicsFrameContextSource` whose `beginFrame(sampleBytes)` reserves one credit from the smallest fitting prepared class without waiting and hands out a pooled zero-allocation `GraphicsFrameContext` that suballocates checked aligned slices up to `sampleBytes` (returning `Capacity` on overflow) and carries the session's bounded frame content pool. `publish()` and `publishBatch()` accept optional shared `routeBytes` (`<= 4096`) and `1..kMaxFrames` frames encoded into reused session `Publish` buffers with zero steady-state allocations (`RouteTooLarge` / `InvalidBatch` reject invalid inputs).
- **Goodbye with in-flight grants:** On `goodbye()`, the peer records `goodbyeStarted`, closes publish/request admission, drops unused wallet credits so their `Release`s precede `Goodbye`, and sends `Goodbye{grantsReceived}` carrying the exact count of deposited `Grant`s (`grantsReceivedIoThread`); any late `Grant` arriving after `goodbye()` begins is discarded silently. On receiving `Goodbye`, the host releases in the broker every unpublished grant with `grantSequence > grantsReceived` before calling `closeEpoch()`, while grants the peer did see and still holds follow `LeftoverLeases`.
- **Publish validation and immutability:** the host decodes v4 `Publish` messages into reused session lease and slice scratch via `decodePublishView()` (rejecting invalid route length with `GraphicsProtocolError::RouteTooLarge` and empty/oversized/malformed batches with `GraphicsProtocolError::InvalidBatch` or `MalformedMessage`), and accepts the batch atomically only when every lease is one it granted to this session, unpublished, with matching allocation and generation, and free of duplicates. Pure-writer batches take this single-decode fast path, whereas transactions carrying `Reader` or `Published` references follow the prevalidated rule below; once validated, the host calls `broker.publish()` per new writer lease, decodes all frames in the batch using pooled local views and a Local decode context over the session's bounded `GraphicsFrameContentPool`, delivers `GraphicsFrameBatchView` (frames plus shared `routeBytes`) to `GraphicsFramePlaneHostCallbacks::onFrame`, and fans out `routeBytes` plus the serialized frame bodies tail through reused per-reader buffers to plain readers (`GraphicsPeerOptions::onFrame(GraphicsFrameBatchView)`).
- **Publication transactions:** `GraphicsFramePlanePeerSession::publishTransaction()` publishes one atomic batch whose storage is any mix of new writer backings this call seals, authorized immutable reader references (storage the host offered, validated against the live Reader lease and its offered extents, never by domain equality) and writer backings this session already published and still holds, so every frame is valid with or without a new writer and a reference-only batch consumes no credit and materializes nothing. The message uses the common FrameWire codec; its storage table carries a role per entry (`StorageRole` Writer, Reader, Published) and a frame body names storage only by table position, so aliasing across the frames of one batch is the table. The peer classifies and checks every span first (`GraphicsPublishResult::NotShareable` for heap, Local, external or a view without Reader-lease provenance, `ReferenceNotAuthorized` for a stale or out-of-extent reader reference, `NoGrantedStorage` for a backing it does not hold, plus session `domainId`, release-owner identity via `GraphicsSharedAllocation::belongsToReleaseOwner()`, and allocation-identity checks across `publishTransaction()`, `authorizes()`, and `checkBorrowed()`), encodes the whole message, and only then seals the new writer credits all-or-nothing (`GraphicsSharedCreditWallet::takeSubmittedLeasesExact()`, submit-once); every refusal before `Sent` leaves frames, credits and leases untouched. Each peer session assigns a process-unique admission `domainId` disjoint from local `GraphicsEngine` domains (while the host also assigns a cross-host unique `welcome.domainId`) so sessions from distinct hosts never collide. The encoded message lives in a bounded, reusable `TxnRecord` outbox record owned by the session and independent of every writer lease (`GraphicsPeerOptions::maxTransactionRecords`, a proposed bound of `kProposedMaxTransactionRecords`; `OutboxFull` when every record is in flight, never a growing queue). A producer-only publish (`publish()` / `publishBatch()`) is unchanged and still anchors its message on its first writer lease. A reader reference in a frame built on the session's `context()` or `frameSource()` context is admitted without a copy only when the session's live leases authorize it (`GraphicsBorrowAuthority`, which both contexts enforce while `frameSource()` also refuses external admission); any other published backing is copied into a credit by the builder. After `Sent`, an uncertain delivery is the host's quarantine of the epoch until verified process exit, never a rollback of sealed bytes; `SealedNotSent` is the one peer-side case with sealed credits and no message, and dropping the frames releases them through the canonical Release. The host validates the whole table before sealing anything (a Writer must be a granted, unpublished lease of the session, a Published a writer lease it published and still holds, a Reader a live Reader lease of the session; named errors `PublishedReferenceRejected`, `StorageRoleMismatch`, `ReaderReferenceRejected`, `ReferenceOutsideOffer`), decodes every frame body against probe storage with each entry's real capacity, offered extent and alignment (`prevalidateTransaction()`), and only then seals the writers, secures its own local view of every named backing and decodes for real; the commit point is the call of `onFrame` and no failure at any earlier step is visible to the product (a pure writer batch keeps the device path and decodes once after its seal). Because the host's views, not the peer's leases, keep the storage alive, the peer's Release of a reference lease after the transaction cannot free what the host retained.
- **Cold demand before declaration:** A cold `ClassDemand` for a shape no control has declared yet, whose `onClassDemand` callback the Host just ran, is held unanswered instead of receiving an immediate `Capacity` with no cause. The declaration the callback triggers usually lands a moment later on another thread, and the Peer would otherwise keep relying on that cause-less result for its whole wait and later waits. When a class control for the shape is applied, the Host leaves the activation top-up to the held demand and answers it in the next I/O turn through the ordinary demand turn, so its `ClassDemandResult` and its `DemandResult` resource observation carry the real decision: a grant, or `Capacity` with its cause (configured limit, headroom pressure). A held demand that sees no declaration within 2 s (`kParkedDemandDeadline`) is answered exactly as before. At most one demand per shape is held, bounded by `kMaxBackingClasses` and reserved at session construction, and a session with no discovery owner answers at once.
- **Credit progress:** `GraphicsFramePlanePeerSession::creditProgress(bytes, alignment, provisionalHeld)` reports whether a credit can still arrive without the caller finishing: `Ready` (a free credit; reserve never waits), `WaitIndependent`, `SelfDependent` (every credit the class can hold is reserved, all of them are the caller's own unsubmitted outputs, and a class demand made under this reservation got a no-growth result), `ColdClass`, `Refused`. `waitForCredit(..., provisionalHeld)` sends one class demand when no credit is free and none is pending, so the Host can grow the class by one backing; after a no-growth result it returns `SelfDependent` at once instead of waiting, so an invocation that holds sealed-but-unsubmitted outputs never waits on a credit only its own completion could return; it drops its provisional frames and the credits come back through the canonical release. A no-growth result applies only to the reservation it was observed under: the wallet counts reserved credits that are submitted or dropped (`GraphicsWalletClassProbe::reservationReleases`), and once that count moves a later attempt demands again with a new sequence. One wait never re-asks. Supply grows within bounds: the Host allocates at most four new backings per I/O turn across every class and caller (`kNewBackingsPerTurn`), where a turn is everything between two channel pumps (the initial grants before the first pump, then the messages one pump delivers and the top-up that follows them); once that bound is spent it asks the broker for reuse-only grants (`grantWriter(..., reuseOnly)`, which fails with `Capacity` instead of allocating when no idle backing is available or the candidate is lost before it is pinned, and raises no fairness reclaim), so it still regrants idle backings and defers the rest of a warm-up or a below-baseline refill to the next turn, while the one growth backing of a demand at target is exempt. An `Allocation` or `BackingStoreCapacity` failure retries on a 250 ms to 1 s backoff without another demand (the wire result for the latter stays `Capacity`). While budget pressure lasts the Host frees every idle backing of its writer (`retireExcessBackings(peer, epoch, true)`), so credits returned through `Reclaim` and frames the consumer releases give their memory back without any target change; the first retire after recovery counts against the targets again. Declared classes are metadata only on both sides: the Peer grows its producer pools and wallet credit storage (`GraphicsSharedCreditWallet::ensureCreditCapacity()`) geometrically to the high-water mark of installed writable backings, ahead of the `Grant` that deposits the credit, and the broker grows its lease nodes as leases are granted, so steady state stays allocation-free. A frame a builder already published locally but nobody submitted no longer strands its credit: when the class is empty the wallet reclaims every reserved credit that only the wallet still references and continues it behind a fresh writable alias (`GraphicsSharedAllocationPool::renewWritableAlias()`), where it used to reclaim only credits whose builder never published. The host never prepares a class by itself: `ClassDemand` reaches the product through `onClassDemand`, so a cold class makes progress only when the product answers with `prepareClasses()` and the session then asks for the credit with a reserve; `demandClass()` alone is no progress.
- **Targeted offers:** `GraphicsFramePlaneHostSession::offerFrames()` / `offerFrame()` offer retained, Published frames to exactly one Read-capable session with opaque correlation bytes (at most `kMaxRouteBytes`, carried as the Frame route bytes). Everything is validated before anything is sent: the session is live and holds Read capability, any supplied `GraphicsHostMaterializer` belongs to the same broker (`MaterializationRegistration` on mismatch), every span lies inside its backing, every backing is Published, and a backing the broker recognizes as its own view (`GraphicsSharedBroker::identifyLocalView()`, by the view's bind-time provenance and never by address) is still Published or Shared at its generation. Any provisional materializations created during the call are rolled back on encode or enqueue failure while leaving pre-existing cached representations intact. `GraphicsOfferResult` carries a typed `GraphicsOfferStatus` (`Enqueued` is acceptance for sending, not receipt; `NotReader`, `SessionEnded`, `InvalidFrame`, `CorrelationTooLarge`, `NotPublished`, `StaleBacking`, `NeedsMaterialization` and the `Materialization*` refusals leave no lease and no install behind) and the logical `GraphicsOfferId`; `onOfferReleased` reports when the peer let go of the last lease of an offer. Automatic broadcast reaches only plain `Reader` sessions created by `createReaderInvitation()`; `ReadWrite` and offered-only readers receive frames only through targeted offers. An offer is the existing `Install` and `Frame` messages built from the frame by `encodeGraphicsFrameBody()` with a resolver over the frame's unique backings; each reader lease records the byte range of its backing the offer carried (the hull of the referenced spans, in payload offsets), which is what a Reader reference of that lease may reach.
- **Host materialization:** a backing that is not broker-visible Shared (heap, Local, external, or a Host-owned Shared block the broker does not know) is copied once per unique extent into broker-visible Shared storage by `GraphicsHostMaterializer`, which owns one in-process writer peer registered with the common broker for an explicit host producer (`GraphicsSharedBroker::registerPeer()` with no class and `grantWriterExact()`). The destination is therefore a real broker backing (state, generation, leases, quarantine and arena eviction all by the broker) charged to that producer and the global budget through the arena, never to a peer writer wallet; an exact grant takes no class slot or credit, so the bound is the budgets alone, and an Idle backing of the same producer and exact size is regranted instead of allocated. The source frame is held for the whole copy, only the referenced hull of the source backing is copied (aliases, offsets and metadata survive because the frame body still names the same spans), and a failure of any extent returns the extents this offer created and leaves representations that were already cached alone. A representation is reused for a repeated offer of the same source backing identity, generation, extent and layout. The cache holds its heap source weakly: an entry keeps the source address as an identity only and a `GraphicsAllocationLife` (`GraphicsAllocation::life()`, a counted handle that reports whether that allocation object is still alive and is expired by the allocation's destructor), never a reference, so a source its owner released is freed at once and an entry whose life expired is dropped at the next lookup, offer, `trim()` or capacity refusal, never matched (a new allocation that reuses the address, including a recycled pooled wrapper, cannot hit a stale entry). Representations are also released least recently used idle first on a capacity refusal, by `evictAll()` and on destruction, after which its bytes stay charged until the last remote holder released the backing and the arena evicts the idle backing under budget pressure. The original heap backing and the Shared copy are each charged once while both exist. Capacity, registration (the host peer is no longer an active writer epoch), allocation and copy (write or seal) failures are separate `GraphicsOfferStatus` values with counters in `GraphicsMaterializeStats`.
- **Per-offer records:** the host keeps one pooled `OfferRecord` per offered Frame message and one `ReaderLease` index entry per broker Reader lease it created (one per unique backing), over the single read-only `InstalledBacking` a backing has per session. Offers of the same backing and generation overlap, release in any order, repeat after release and may reference different extents; a release is checked against its own lease and offer, an offer ends with its last lease and a backing is regranted only after every holder of its generation ended. Records, index nodes and encode buffers are recycled, so a steady stream of offers or broadcast frames allocates nothing; the host never depends on one `onBackingFreed` per backing (a backing mapped writable and read-only is reported once per mapping).
- **Reader view provenance:** a read-only allocation a peer binds for an offered frame carries the peer's admission domain id (never 0) and a `GraphicsSharedProvenance` (`PeerReadLease`, the connection epoch, backing id, lease id and generation), and a reader session decodes frames in a context that owns no storage and admits only such views. The peer records, per lease, the byte ranges of the backing that the offered frames referenced, and `GraphicsFramePlanePeerSession::checkBorrowedSpan()` answers `Authorized` only for a view of a live Reader lease of this peer and epoch and only for bytes inside those ranges; domain equality alone is never enough, and a foreign peer or epoch, a view without provenance, a closed session and a span in a gap or beyond the offer are refused with a distinct `GraphicsBorrowCheck`. A view of the peer's own replayed output is a separate read-only view with its own lease, and the writable allocation it also holds has no provenance. Reuse of an authorized span by a builder without a copy is a later stage.
- **Regrant after offers:** the broker selects only `Idle` backings for regrant, and a backing becomes idle on the arena's `BecameIdle` event after its holders are gone, so a backing offered to any session, directly or as a materialized copy, is regranted only after every Reader lease, writer lease and local view of its generation ended. The generic broker `share()` API never had a per-reader restriction and the host no longer adds one.
- **Disconnect and death:** a `Closed` or `Error` channel, a protocol error, or a receive failure calls `markEpochDisconnectedUncertain()` (an `Install` mapping failure no longer ends the session; see Descriptors and mappings above); EOF alone proves nothing, so the affected backings stay charged, quarantined and are not regranted. When the pinned process has exited the host builds the proof from it and calls `declareEpochDead()`, which ends reader and retained writer leases of the epoch and lets quarantined backings retire. `Goodbye` is a graceful shutdown: the peer releases everything first and the host calls `closeEpoch()`; if any lease remains the session ends as `LeftoverLeases` and is handled as uncertain. Protocol errors are named (`GraphicsProtocolError`): `UnexpectedMessage` (including a replayed `Hello`), `UnknownMessageType`, `MalformedMessage`, `UnsolicitedDescriptor`, `MissingDescriptor`, `UnknownLease`, `LeaseMismatch`, `DuplicateLease`, `PublishRejected`, `StorageIndexOutOfRange`, `FrameDecodeFailed`, `ReleaseRejected`, `UnknownBacking`, `InstallRejected`, `GrantRejected`, `RouteTooLarge`, and `InvalidBatch`.
- **Threads and callbacks:** Each session has one I/O thread and only that thread pumps its duplex channel. Other threads enqueue preprepared intrusive links and wake the pump; freeing a backing or final holder does not wait for socket writes. The host also has a process watcher. Consumer callbacks run on the session I/O thread, so GUI marshalling is the consumer's responsibility; callbacks must not destroy or shut down their own session. Shutdown joins session threads, and delivered frames remain valid.
- **Outbox and lock order:** Each session owns a FIFO intrusive outbox. Install precedes dependent Grant or Frame, a Retire follows any visible Install, and peer Release links precede Goodbye, including releases of unused wallet credits. Link batches are validated and committed atomically; an invalid link yields `OutboundStateViolation` without admitting a prefix. A started link remains owned until the pump completes or cancels it. Recipient transaction, installed and reader-index locks precede the short outbox lock; broker and arena calls and hook-bearing reference destruction occur outside these locks. Host routing loads an immutable session roster, published on topology changes and exchanged to empty at shutdown. Freed callbacks run outside broker and arena locks.
- **Transaction fault injection:** the probe build of the frame-plane tests (`GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES`) can fail a transaction at the Peer (`PeerBeforeSeal`, `PeerSeal`, `PeerEnqueue`) and the Host (`HostReceive`, `HostDecode`, `HostRetain`, `HostCommit`) boundaries; a peer fault is a typed result with nothing lost, a host fault ends the session as an uncertain disconnect with no callback and the input's accounting intact.
- **Process conformance tests:** `GraphicsEngineFramePlaneProcessTests` runs real peer processes (`GraphicsFramePlaneTestPeer`) against the host with no renderer: killed-producer frame retention, reader fan-out and reader death, reader write fault, wrong-nonce and foreign-process-id refusal, a test-only host-role protocol driver (`tests/FramePlaneProtocolDriver.h`) that sends a reader a Frame whose lease generation disagrees with the backing generation word (the reader ends with `FrameDecodeFailed`, exposes nothing to its consumer and sends no Release), the read-only descriptor refusing a writable mapping through the operating system and `SharedRegion`, no regrant of a quarantined backing until the pinned exit proof, and fan-out delivery to healthy readers while one reader stalls, a bidirectional peer process that writes through the read-only mapping of its own offered output (the operating system terminates it while its writable mapping accepts the same store, and the one epoch retires both leases after the pinned exit), a real worker process that publishes reference-only, mixed and already-published transactions of a materialized frame it was offered and is killed in the middle of a transaction storm (the host holds only complete results and every lease ends), a real worker process that is offered a materialized heap frame with correlation bytes, overlapping offers and interleaved releases and reports its view domain, provenance and authorized extents, the same worker killed while offers keep coming (the pinned exit ends the epoch and nothing stays quarantined, leased or charged), and a matched single-session versus paired-session worker scenario that prints latency and the worker and host handle, view and thread counts (`GE_S4A1_ITERATIONS` sets the iteration count). The in-process `GraphicsEngineFramePlaneTests` cover the bidirectional peer holding a writer grant and a reader lease together and releasing them in both orders, repeated and overlapping offers, stale-generation refusal, self-output replay, a device frame offered on to the peer without broadcast, and `Retire` dropping both mappings of a backing mapped writable and read-only, targeted offers with their typed refusals, host materialization with its accounting, layout, alias, failure, eviction and disconnect cases, and reader view provenance.

## FrameWire Neutral Codec

`GraphicsEngine::FrameWire` (`src/frameplane/GraphicsFrameWire.h` and `src/frameplane/GraphicsFrameWire.cpp`) provides the little-endian wire codec for canonical `GraphicsFrame` bodies across Image, Range, PointCloud, and Surface resources, using explicit stable wire enums, UTF-8 strings, and bounded counts. The target links only `GraphicsEngine::Contracts` and enforces `graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameWire)` at configure time with `AUTOMOC`/`AUTORCC`/`AUTOUIC` disabled, so it builds under `GRAPHICSENGINE_BUILD_RENDERER=OFF` without Qt, VTK, OpenGL, OS transport handles, or `.gfd` scene-file dependencies.

`encodeGraphicsFrameBody()` resolves each non-empty span once through `GraphicsWireStorageResolver` into a storage index and byte offset before writing the descriptor record, avoiding sample copies and keeping backing internals opaque to the codec. `decodeGraphicsFrameBody()` validates resource/span/string limits, UTF-8, enum codes, checked image/geometry dimensions, required and non-duplicate span roles, and arithmetic bounds before importing authorized immutable byte slices through `GraphicsWireSpanImporter`, constructs typed `GraphicsSpan<T>` views via `GraphicsFrameBuilder::slice()`, checks surface triangle indices against vertex count, and publishes an immutable `GraphicsFrame` through `GraphicsFrameBuilder::publish()` on the caller's context. Resources decode straight into recycled content elements from that context's `GraphicsFrameContentPool`, so decoded payloads alias the importer's storage and names reuse string capacity with no steady heap allocation, and a refused body publishes nothing and returns its content reset.
