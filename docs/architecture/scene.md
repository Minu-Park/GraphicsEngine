# Scene authority and source routing

## Source state and observations

- Single-kind file imports carry their original component in runtime frame metadata. Display reconciliation prefers an available explicit viewer preference, then the original file component while it is present. Generic scenes use the current compatible mode and normal fallback order. Successful fallbacks log at debug level. A scene with no displayable payload still warns. File-import provenance stays outside the GFD encoding.
- `GraphicsViewer::activeSourceSnapshot()`, `sourceSnapshot(binding)` and `sceneSnapshot()`: GUI-thread sharing of the immutable source roots without copying payloads. A snapshot names the source binding, its committed revision, its descriptor and the original root; the scene snapshot lists every populated source in descriptor order plus the active qualified key. No combined frame is ever built, and a consumer-held root survives replacement, clear and engine destruction.
- `GraphicsEngine::viewState()` copies selection and availability from the actual scene aliases on the GUI thread. Range channel availability belongs to the selected RangeFrame, rather than all resources in the root. The active 2D source is separate from the selected 3D resource; 2D zoom is absent outside a populated 2D mode. This query does not retain payloads or represent 3D camera state.

- View state includes populated 2D pages in the owning backend's current mode filter and order, plus the existing multiple-source layout availability. Page ids are the opaque `page.<slot>.<serial>` identities of the page identity rule below, taken from the view state and never derived from a resource or source name. `setActive2DSource()` and `setSourceLayout()` use existing activation/layout paths, reject unavailable targets/modes and stay on the GUI thread. They do not enable additional reception or retain new frame histories.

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


Inside `GraphicsViewer`, `AuthoritativeSourceState` owns the committed source topology,
roots, revisions, page identities (`PageEntry::committedRevision` records the exact
revision forwarded to each page) and measurement generations, while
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
`applyDerivedBuildResult`) update derived point/triangle counts and transient
live-mesh/pixel-text mirrors in `ActiveViewProjection`.


## Scene Routing

Input FPS remains hidden until a source has accumulated one second of input.
A pause longer than one second restarts this warm-up. The displayed rate measures
accepted view inputs, rather than the camera's hardware frame clock.

Each commit replaces the committing source's root, which is that source's complete resource collection; the other sources keep theirs. One active resource defines the presentation cohort: the exact resource is retained, an explicit image/range registration edge is honored, and other kinds resolve only from the same non-empty group. When an image names a Range as its registration target, the group of that Range decides the cohort for its companion point cloud and surface; an image without a target uses its own group. Image and range resources share the multi-source tab/grid backend; selecting either switches to its 2D mode and cohort. An unrelated group is never used as a missing-kind fallback.

When a replacement frame retains the active resource ID, that resource and cohort remain selected. Otherwise the engine selects the first image, range, point cloud, or surface in that order. The statusbar mode menu lists only modes backed by the active cohort; selecting another 2D source activates its cohort. Retained backend images and prior-frame render caches do not make a mode available.

The status bar carries the mode control, the view control, the image summary and FPS. Width pressure drops FPS, then mode, then view; the summary keeps its natural styled width through its minimum size hint. The 2D zoom percentage is a read-only toolbar label between the zoom-out and zoom-in actions, present only while a 2D image is displayable; 3D toolbars carry no zoom slot. Pointer readouts and short-lived engine messages (save progress, info, errors) are shown by the viewport overlay bubble instead of the status bar. The overlay is pinned to the viewport's bottom-right corner with one fixed inset on both axes, elides long text in the middle and keeps the full text in its tooltip; a message takes precedence over the pointer readout until it is cleared. Engine long tasks (file loading and RangeFrame/PointCloud/SurfaceMesh VTK conversion and display updates) show their text with an inline spinner in the same bubble and repaint it synchronously before the GUI-thread upload starts; save progress still takes precedence. `setLongTaskOverlaySuppressed(true)` hides that busy badge and skips the forced repaint while `longTaskStarted`/`longTaskFinished` keep their pairing; a consumer streaming live frames uses it so per-frame derived 3D updates do not flash the badge. Lifting suppression while a task is still running reveals the badge, and a view detached from a suppressed viewer inherits the setting.

Pointer sampling keeps its backend cadence and active-source routing. The viewer forwards hover text from the active backend to the viewport overlay, which elides overflow and exposes the full sample as its tooltip and accessible name; empty samples hide the bubble. For native image and organized Range tiles, original-value hover is available only when the retained source serial matches the accepted tile and its rectangle contains the queried pixel. During source replacement, an in-progress tile installation, or on a previous/uncovered tile, hover reports logical pixel coordinates and `Unavailable` rather than sampling the newest input. The accepted tile refreshes stationary hover at the same bounded cadence; zoom-label snapshots, source retention, admission and producer credit are unchanged. `GraphicsViewer::showViewportMessage()` lets consumers publish their own info, warning or error text through the same surface, and `clearViewportMessage()` restores the pointer readout. The periodic status refresh updates only fields whose text changed.


### Scene Routing

- Use Snapshot unless a producer intentionally specifies Patch Set/Keep/Clear semantics.
- Reject stale route generations without clearing the currently visible scene.
- Preserve explicit user display-mode selection while a same-kind stream continues.
- Test mixed ColorImage, RangeFrame, PointCloud, and SurfaceMesh cohorts.
