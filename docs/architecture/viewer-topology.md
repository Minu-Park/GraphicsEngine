# Viewer topology and logical data tabs

## Logical data tabs

Logical data-tab unit: each `PageEntry` is one independent tab anchored by
`(GraphicsSourceBinding, anchor kind, resourceId)` with a never-reused page ID as
its tab ID. Materialization is total and sticky in three steps: live 3D tabs and
retained closed-independent roles are kept first, valid non-anchor cohort
representatives are retained or explicitly revoked when their group loses its
last Image/Range member or the resource changes kind or group, and every remaining
surviving PointCloud/Surface is classified as a sole-of-kind non-anchor cohort
representative or materialized as a new independent tab. Mode switches never
create or remove tabs. The tab and slot records and these rules are the internal
`src/engine/source/SourceTabs.h`, which knows no widgets or hosts;
`GraphicsViewer::reconcileSourcePages` applies their result to the 2D pages and
to tabs held by Detached GVs. The unified attached-tab strip counts only tabs attached
to this host: zero or one attached tab hides the strip with zero reserved height,
and two or more show it in Tabs mode even while the active tab is in a 3D mode.
Strip order, Grid claims and the wanted and effective layout are host-owned
logical state in the internal `TabLayout` (`src/engine/source/TabLayout.h`):
tabs pinned by a user drag keep that relative order across revisions, mode
switches and inactive-buffer release, globally across source slots, and Grid
claims are computed in that effective order; tabs without a user position
(new and recreated-after-Close tabs) follow materialization order after the
ordered ones. Reordering changes no identity or state and admits no ingress.
A tab renamed during a drag changes only its text; the drag and its order continue.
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
(`TabLayout::recomputeClaims`): Image/Range-anchored tabs claim their own anchor first,
then 3D-anchored tabs in stable strip order claim at most one unclaimed cohort
2D target (Image2D before Range2D); genuinely 3D-only tabs never participate, and
`sourceLayoutAvailable` requires at least two claimed cells. An image anchor's explicit
registration target is part of the allocation-free warm topology comparison. A changed
registration re-enters reconciliation, including representative revocation and
Grid claims, without replacing surviving tab identities. Tab-local mode,
preference, channel, color view, visual options, appearances and saved 3D camera
live on the tab entry and are mirrored into the host only for the active tab
(`syncActiveTabState`, `loadTabState`, `switchActiveTab`), so editing one tab
never overwrites a sibling. Display option edits target the visible representation
(Image2D or Range2D) rather than an associated resource in another page. In
effective 2D Grid they target the active claimed cell, including a materialized
Grid-only page of a 3D-anchored tab, without changing the saved Tabs state. The
existing 3D-mode companion selection is unchanged. Per-tab fencing replaces the former viewer-wide view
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
and Live calculations and its pick readout independently of sibling tabs.


## Multi-host transfer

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
allocator, result store or worker pool); the owner records its Detached GVs and
the tabs that left it in the internal `DetachedTabs`
(`src/engine/source/DetachedTabs.h`), so reconciliation never recreates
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
single preinitialized `View3DBackend` (GE-07) via `loadTabState`; analysis
results are reprojected with `presentResults` as shared immutable handles and
captured Live bindings rebind onto the destination panel by exact retained plot
result ID, not the latest result of a shared region and mode. Live recalculation
may clear the exposed immutable result ID; its binding remembers the exact
retained record for transfer, without changing Live history or recalculation
policy. Commits forward the
exact shared root to every Detached GV hosting a tab of the committed source
(`applyAuthoritativeRevisionToDetachedHost`) regardless of the originating host's
visibility, and `forwardSourcePagePayloads` resolves pages by anchor identity so
detached resources are skipped locally without index assumptions. While a tab is
between hosts, its reservation in `DetachedTabs` (binding, anchor kind and
resource ID, without a host) stays on the Authoritative Source Owner, so a same-anchor commit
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
claims are recomputed on detach and attach (`TabLayout::recomputeClaims`), including a
3D tab temporarily claiming a detached 2D anchor and yielding it on Attach Back
without mutating its saved tab state.
