# Presentation admission and scheduling

## Display reconciliation and visibility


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
for a hidden target. The RHI widget settles every pending observer,
waiter and expected `renderFinished` exactly once on the GUI thread, without a
timeout: `Rendered3D` only for a submitted frame, `Cancelled` when the draw
fails, the backend is unusable or rendering fails, and `SkippedHidden` when the
widget is hidden or its top-level window is minimized or unexposed. A frame
that was encoded but never submitted is `Superseded` once newer content
replaces it. Settling does not discard the content revision: the latest payload
is drawn when the window is restored or the draw becomes possible, and its
source contribution completes exactly once then. `Cancelled` and
`SkippedHidden` release the Live barrier like any other settled target.

Settings controls and consumer setters share one settings snapshot
application; unchanged color policies do not reset FirstFrame ranges or rescan
3D scalars. Input cadence uses the same source-key resolver in 2D and 3D.


## Admission contracts

- `GraphicsSubmitOptions` (`GraphicsViewerTypes.h`): an optional `GraphicsSourceBinding` (null selects the implicit source), an optional expected `GraphicsSourceRevision`, an optional route token and an optional `onOutcome` observer. `setFrame()` returns a `GraphicsSubmitResult` with a typed status and, for an admitted request, a `GraphicsFrameTicket`; every admitted ticket receives exactly one `GraphicsFrameEvent` (`Applied`, `Superseded`, `Cancelled`, `StaleBinding`, `StaleRoute` or `RevisionConflict`), and only `Applied` carries the committed revision and root. `Applied` means the data commit, also for a hidden viewer.
- Source-aware ingress is `setFrame(frame, {binding})`. Each registered source owns one GUI slot (binding, descriptor, committed revision, immutable root, stable counter slot and installed pages); a commit replaces only the changed source, retains the qualified selection when its resource is still present and otherwise selects the first compatible resource of that source. Resource IDs are never rewritten: resources are qualified by their source, and the opaque page IDs of the image backend are separate from resource identity.
- `sourceBinding(id)` resolves a registered source ID on the GUI thread; `sources()` copies the registered topology. `setSources()` replaces the topology and gives every slot a fresh incarnation, so every older binding becomes stale even for an identical ID. Replacement is validate-then-commit: the old topology's callback-running teardown (Detached GV retirement, page withdrawal) runs first, and the new registry and slots are committed afterwards in one section that runs no callback. If a teardown callback re-enters with a newer clear, replacement or frame commit, `setSources()` returns `false` without registering anything and the newer state stands; `clearData()` likewise stops its trailing steps when overtaken (#844). Synchronous destruction of the viewer is supported only on the GUI thread, only while the viewer is not already being destroyed, and only from a GUI-thread frame terminal callback (`GraphicsSubmitOptions::onOutcome`), `primaryFrameCommitted`, `detachedViewEmptied` and the `DetachedViewPlacement` callback (a terminal delivered on a worker thread — a `Superseded` ticket displaced by a worker submission or a worker-requested shutdown cancellation — must not touch widgets and requests disposal on the GUI thread): after each, the viewer rechecks its own liveness before touching members, re-resolves slots by binding, and still delivers every claimed or locally held frame terminal exactly once. Other signals (progress, display-mode, option and request notifications such as `longTaskStarted` or `displayModeChanged`) can be emitted from inside rendering or Qt widget event delivery, so a host disposes the viewer from them with `deleteLater()` (#844 owner decision).
- Admission lanes: the configured policy (`GraphicsDisplayOptions::presentation`) selects LatestOnly or Ordered for live input. A conditional request (`expectedRevision`), a file or projection document transaction and a request on an active stepped route (`setSteppedRoute()`) take the non-coalescing Ordered lane. There is no producer policy argument and no wait-for-paint call; a producer observes `onOutcome` and, for an exact paint or render, `presentationTarget()` plus `observePresentation()`.

## Live presentation transaction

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
timer owned by the internal `LivePresentationCycle`
(`src/engine/presentation/LivePresentationCycle.h`, which also owns the
cycle work and counters, the analysis pool/watcher, the last cost and slack,
the rate cap and the cycle diagnostic timing) resumes the scheduler exactly
once when the last pending target settles. `GraphicsViewer` keeps job
collection, barrier-target construction and the commit orchestration, and
reaches the cycle through its pause/resume, any-Live-binding and
calculation-finished callbacks. The internal `LiveAnalysisBindings`
(`src/engine/analysis/LiveAnalysisBindings.h`) owns the bindings of one
viewer: the source, region and registration epochs that decide whether a
binding still matches what it was measured from, its Live control, and its
recalculation in place. It reads source data, regions and calculation
results through callbacks and knows no slots, tabs or hosts; traversal
across Detached GVs stays in `GraphicsViewer`.
The actual presentation rate follows the complete measured processing wall time.
UI slack is 25% of that time (rounded up), with a minimum of 2 ms. This is scheduling
headroom, not an input-latency guarantee. Turning off all Live outputs resumes the
ordinary presentation path. `setLiveAnalysisMaxHz()` optionally caps this complete
cycle: 0 (the default) uses adaptive pacing only; 1..1000 Hz adds a minimum cycle
period. A capped cycle uses the monotonic elapsed time from the start of that
cycle as the duration authority: a resume-timer notification before the
minimum period rearms the remaining whole milliseconds (rounded up), without
starting a new cycle. Adaptive-only mode and explicit resume/retirement paths
are unchanged. It does not impose a default 30 Hz analysis limit or change
monitor pacing.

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


## Presentation Ingress

The ingress is the concurrency authority for live data. Queue state, wake
flags, the pause state and `GraphicsPresentationStats` live in the internal,
Qt-free `engine/presentation/PresentationScheduler`; `GraphicsViewer` is the Qt
adapter that posts wake events, applies accepted frames on the GUI thread and
enforces thread affinity. The scheduler returns cancelled or coalesced items to
its caller so frame destruction never runs while its mutex is held.

`GraphicsPresentationConfig.h` exposes the capacity and policy types. The defaults are four pending FIFO frames and a 4 GiB soft pending-byte cap. These limits govern waiting frames, not total process memory; no per-frame ceiling applies. The ledger counts distinct shared storage, sources cannot evict one another, FIFO waiters hold ordered tickets, and config epochs gate application until older policy work drains. For host-local broker views, a private allocation capability identifies the bound backing by domain, broker, allocation, generation and its full payload layout; the byte ledger counts that backing capacity once, regardless of how many distinct local view wrappers refer to it. Every wrapper remains retained in its own pending, in-flight, current or analysis Storage entry until that entry is released; accounting identity grants no sharing or import rights. Allocations without this proven identity retain their existing exact wrapper identity. The capability is immutable, requires no broker or arena lock, and introduces no Viewer-to-Engine link dependency. A LatestOnly replacement has a fresh sequence and retains its slot's round-robin position. Explicit LatestOnly also obeys the pending byte cap and exclusive above-cap admission; FIFO modes use the pending frame limit.

Image pages and the RHI 3D surface track their own conversion serials and source-counter slots. In a 3D display mode the exact target of the active image or range is the 3D render of its derived geometry or scalar image surface, never the 2D page that is hidden then, so a producer that paces on it waits for the derived build and its render. Exact-target observers receive the matching paint or render outcome, or a superseded, cancelled, hidden or stale result. The application-owned dispatcher delivers completed observers at the next event-loop pass, never inside a paint or render callback, so callbacks may destroy the viewer without re-entering the paint stack. Native render completion requires a real RHI viewport for validation.

Target receipts (`PresentationTargetDispatcher`) are delivered on the GUI thread at the next event-loop pass in every pumping mode: `exec()`, nested loops, `processEvents()` and `QTest::qWait`/`QTRY_*`. Enqueueing a completed observer arms one coalesced wake, a posted event, when none is pending; the wake is never delivered inside a paint or render callback, so a receipt waits at most for the events already queued ahead of it and a loop that never blocks cannot delay it. A receipt enqueued while a batch is delivered arms the next wake. Arming allocates nothing: the wake event lives in static storage (two slots, rebuilt with placement new, with a no-op `operator delete`), observer nodes are intrusive (`SourceContributionTracker::ObserverBatch`, whose moves and empty construction allocate nothing, unlike `std::list` on MSVC) and recycled, and Qt's post-event list gets its capacity once at construction. Cancelled receipts of a destroyed viewer are still delivered afterwards, so a callback that refers to its viewer must guard it (`QPointer`), as Live pacing does.

A source commit that completes, but is cleared or replaced by a newer source commit inside a synchronous display
callback, still records its Applied outcome. Its in-flight accounting is removed without replacing the actual current
source attribution. Its collected owners are returned to the GUI transaction for ordinary release outside the scheduler
lock; the current root and retained/physical byte reporting therefore agree even before another event-loop pass.

`setFrame(frame, options)` is the only external frame-data ingress. It always uses
`GraphicsDisplayOptions::presentation`; file Open and range projection use the same scheduler
through a private GUI document or conditional request and never a second public path.

Open is one document transaction. `loadFile()` decodes on a worker owned by the internal `GraphicsViewerFileOperations` (at most one decode runs and one replaceable Open waits; a newer Open or a clear obsoletes both the running decode and the waiting Open) and submits the decoded scene as one Ordered document request. The committed scene is replaced only by the successful commit of that request: a failed, unsupported, corrupt, previous-schema, refused or obsolete Open keeps the previous topology, roots, revisions, selection and camera unchanged, and a standalone viewer adopts the stored source topology inside the document commit, after admission. `fileFrameDisplayed(GraphicsSceneSnapshot)` follows the committed scene only.

| Ingress | Caller | Policy | Return means |
| --- | --- | --- | --- |
| `setFrame` | general producers, any thread | configured (`GraphicsDisplayOptions::presentation`); conditional, document and stepped-route requests are Ordered | admission only; a GUI call that is not paused has applied before return |

- Ordered keeps up to `maxPendingFrames` pending frames, preserves FIFO order, and blocks a worker while full. A blocked worker whose route ends is refused as `StaleRoute`, never admitted as LatestOnly. LatestOnly keeps one pending frame per source and replaces it with that source's newest frame, presenting sources in the order they became pending.
- Configured GUI admission never blocks. When the view is not paused, it admits, drains the pending snapshot in admission order (including this frame), and applies before return. The snapshot is bounded to frames pending at admission; frames that arrive during the drain wait for the next wake. The snapshot leaves the pending set, so the call takes no FIFO credit from a worker that is still waiting for one; that worker is admitted after the GUI frame and is applied after it, in admission order, even when it was produced earlier. A LatestOnly frame supersedes its own source's pending slot (the displaced ticket reports `Superseded`) and is reported `Accepted` because it has applied. A paused view is a fence: the call applies nothing synchronously. While paused LatestOnly admits to its slot and follows normal wake order, and Ordered defers with a free FIFO credit or returns `RejectedCapacity` when the FIFO or byte cap is full. The explicit GUI Ordered path (conditional, document and stepped-route requests when unpaused) returns `RejectedCapacity` (`earlier-worker-ticket`) while a worker is waiting for a FIFO credit, so a GUI frame never takes a credit ahead of that worker. If a terminal callback submits another frame while that snapshot is still being applied, an older snapshot frame of the same source reports `Superseded` and does not replace the newer one. A pending document is dropped this way only by a newer document, never by a newer frame of one source.
- Range-derived Surface3D and PointCloud3D share one engine-owned CPU worker: one running build, one pending slot (latest wins), and a generation that identifies the newest request. A finished build is shown even when a newer frame of the same tab and display mode already waits, so the view keeps moving when frames arrive faster than they build; it may then be one build behind the committed frame. A cancelled build, or a superseded one without geometry, is dropped. A newest accepted direct cloud with zero points or surface with zero triangles instead installs its own blank render revision (not a stale or failed conversion); it removes drawable geometry while retaining the applicable view state only for the same qualified resource. Each build also carries its owning tab's `(tabId, tabGeneration, hostBindingGeneration)` fence plus `(sourceBinding, sourceRevision)`, so a build whose tab switches mode or away is discarded as stale without mutating the current tab. The tab generation in this fence advances only when the derived geometry itself becomes invalid: a view reset or a length-unit change keeps the running build. A view reset or the restored camera of a tab also applies to that build's result, unless the camera moved in between. The previous geometry stays until a result is applied. This is a derived display cache, not a second frame ingress: the authoritative frame and analysis still apply through the existing scheduler. Presentation completion in either 3D mode is parked while a build is in flight, so Live pacing waits for the exact derived render, never for a superseded one. Clear, a mode or payload change, and destruction invalidate the build and request cooperative cancellation. A mode switch cannot run a Surface and a PointCloud build simultaneously in this pool. Destruction joins the running job. Ordinary frame replacement retains running-plus-latest-pending behavior; it does not cancel running work. For organized Range point clouds the worker counts the renderable samples per row, then packs positions and RGB directly from the retained original grid and selects measurement colors from that grid. It no longer publishes a temporary PointCloudData or rounds its absolute XYZ before packing. Exports and other consumers that request a materialized point cloud retain the existing builder. Surface geometry preparation and packing still share the job, observing the same cancellation flag at a coarse interval and releasing intermediate arrays that only packing reads; the payload carries its vertex bounds, its inspection revision and resource are stamped on the GUI thread at install, and installing moves it without rescanning vertices. The same worker, pending slot and display rules also serve directly supplied point clouds, surface meshes and scalar image surfaces: the build only packs their vertices and shares the frame's samples. Their first geometry, its camera state and any later replacement therefore appear after `setFrame` returned, like range-derived geometry. Direct geometry inspection resolves the actual submitted scalar color source, never an encoded but unsubmitted recolor or source revision. Mesh inspection preserves the legacy primary S; a selected named Intensity or Confidence measurement is reported separately when both values exist. The explicit Scalar field keeps primary S precedence, and a same-geometry submitted recolor refreshes the selected value without moving the picked vertex.
- A route token invalidates stale producer generations before admission or GUI application.
- Shutdown rejects new frames and releases blocked waiters.

All accepted visual data enters through `GraphicsFrame`; worker-driven streams use presentation admission so ordering, backpressure, stale rejection, and teardown share one contract.


### Live Presentation

- `Ordered` preserves admitted frames in a bounded FIFO (`maxPendingFrames`, four by default) with backpressure on workers; a conditional request, a document transaction (file Open, range projection) and a request on an active stepped route (`setSteppedRoute()`) always take the Ordered lane, whatever the configured policy.
- `LatestOnly` coalesces pending input and is valid only when newest-frame latency is the explicit policy.
- There is no producer policy argument and no wait-for-paint call. A producer observes the tagged terminal event of its ticket and, when it needs an exact paint or render, `presentationTarget()` followed by `observePresentation()` on the GUI thread.
- Destruction releases and waits for worker ingress calls already in flight. Call `beginPresentationShutdown()` earlier when an owner must stop admission before its own teardown, and stop using the engine pointer before destruction completes.
- Every admitted input must end in exactly one `GraphicsPresentationStats` outcome; add a counter test for any new drop or skip path.
