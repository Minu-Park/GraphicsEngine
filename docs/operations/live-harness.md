# Native live harness and measurement scenarios

`GraphicsEngineLiveHarness` is a manual live-frame window built with these tests. It is not part of `ctest`. Run it on a native (non-offscreen) platform and record the platform, build type, and result for each scenario:

| Scenario | Steps | Pass criteria |
| --- | --- | --- |
| Selected format stream | Stream each format with Fit on, then Fit off and zoom in. For `Mono8/Mono32 + declared 12 bit`, open the color-layer control; for `Mono16 + declared 12 bit`, move the Mono window. | No crash or corrupted rows. 8-bit containers offer no Mono window and report the declared width only as format text; the 16-bit container keeps its window. |
| Three 2D sources | Switch tabs and Grid while frames continue; leave the pointer still. | No cross-source overwrite, focus stealing, or cleared readout. |
| Growing range sources | While the resource count cycles 1-6, switch tabs, hover every page, and change Range2D color settings; then switch to Surface3D and select Intensity and Confidence coloring. | No crash when settings change during growth or shrink. Hover reads the displayed page. In Surface3D, the moving stripe is black and the color range follows the unmasked values. |
| 12 MP range stream | Run from a Release build. Switch between Range2D, Surface3D, and PointCloud3D, and rotate or hover the 3D view while frames continue. | No crash, stale geometry, or NaN band left behind. Every 10th frame the moving NaN band leaves a hole in the surface. Surface3D stays interactive. PointCloud3D stays interactive while the cloud builds on a worker; the previous cloud remains until the next one is ready, and switching into PointCloud3D shows "Building point cloud..." only until the first cloud appears (`GE-39`). |
| Point cloud restart | Select FirstFrame color range, start, stop, and start again at least twice. | Each start re-pins the color range to the new Z offset instead of saturating. |
| Offset-origin point cloud | In PointCloud3D, zoom in and rotate while frames continue, first with Point Cloud > Recenter coordinates off, then on, then off again. | Off: the points shake while the camera moves. On: the shaking stops and the camera does not jump. Each switch takes effect without restarting the stream. |
| LatestOnly fast + slow | Run for at least 10 s, then Stop. | `slow presented` tracks `slow submitted` at 2 Hz. After Stop, `submitted` equals presented + skipped + coalesced + stale + cancelled. A hidden viewer counts its commits as presented; `GraphicsEngineFrameRoutingTests` covers hidden commits. |

Build `GraphicsEngineLiveHarness` in a Release tree before judging frame rate or responsiveness; an unoptimized test tree (empty `CMAKE_BUILD_TYPE`) is only valid for functional checks.

### Live measurement scenario

Use **Measurement stream** in GraphicsEngineLiveHarness. It feeds the existing
engine a native 640x360 Mono8 stream from the harness worker through `setFrame()`,
paced on the exact presentation-target observation of each frame. Draw ROIs and request Histogram, Projection, or Measure
through the normal image context menu. The engine's own ROI controller and
embedded AnalysisPanelManager create and own the geometry and result views.
There is no second window, engine, ROI implementation, or result-tab container.
GraphicsEngine owns the opt-in controls and their source-qualified bindings.
A graph's Static/Live switch sits inside the existing upper-right icon overlay;
Measure has a Live checkbox for each flattened output row. Same-domain updates
preserve table row identity and selection, and refresh the existing graph view.
Streaming Live views calculate from one incoming frame on a bounded worker and
commit together with that frame at an adaptive presentation cadence, using the original
source kind, range channel, field identity, and native ROI geometry. Static
views keep their displayed data. The immutable analysis result history remains
unchanged; live previews do not append one result per frame. This updates the
presentation cadence while preserving the selected admission semantics: LatestOnly
coalesces pending inputs; Ordered retains frames and slows the producer. The
optional `setLiveAnalysisMaxHz()` cap defaults to 0 (adaptive only).

`GraphicsEngineFrameRoutingTests::liveAnalysisCoalescesLatestFrame` exercises
monitor cap ON/OFF, three Live bindings plus a Static output, a nominal 1 kHz
synthetic stream, calculation bounds, trailing final values, immutable history,
pending cancellation and a 5 ms GUI heartbeat. All committed Live plots are
checked against the committed frame in the terminal `Applied` event.
`liveAdaptivePresentationKeepsUiResponsive` exercises a 4096x4096 Mono8 Histogram
and Measure, GUI events during worker calculation, increasing/decreasing UI slack,
and a same-process synchronous calculation baseline.
`livePresentationCancellationAndExactCompletion` checks the old paired display
while calculation is queued, the exact-target completion after commit/paint/slack, and clear
while a calculation is in flight. `livePresentationKeepsNamedSourcesIndependent`
checks per-source latest slots, source arrival order and exact source-local values.
It also checks fair resumes when Ordered and LatestOnly sources are mixed.
The exact-target pacing tests cover queued and already-running frames with Live
OFF/ON, check frame identity at paint completion, and reject a second GUI Ordered
admission while the single pending slot is occupied.
`deferredGuiOrderedCancelsSafely` covers clear, source re-registration, shutdown
and destruction while that GUI successor is deferred, including resume after clear.
The invalid-range Histogram regression also exercises the worker path. These
software workloads do not establish camera or full consumer-app acceptance. For hardware
acceptance, repeat with a high-FPS camera, representative ROI sizes and multiple
Live tools, recording ingress Pending/Skipped/Coalesced, separate Live CPU timing,
and interaction latency with monitor pacing both ON and OFF.

- Interactive context actions start Static. `--scenario measurement --seed-rois`
  starts the same harness and seeds two native Rectangle ROIs plus R1 Histogram,
  R1 Measure, R2 Histogram, R2 Projection, and R2 Measure through native menu actions.
- Each graph switch and Measure row checkbox controls that output independently.
  Static keeps the displayed data. Turning Live back on recalculates from the
  matching accepted source payload and current native ROI. Source or ROI
  removal disables the affected control until a new analysis is created.
- Native tab titles, close behavior, row deletion, and table clearing are
  retained. There is no Add tool control; use the actual ROI context menu.
- Moving, resizing, or rotating a region recomputes its Live tools. Static
  results retain their sampled geometry until Live resumes.
- The harness's existing Stop action stops the producer. Closing a native result
  tab stops that view's updates. Source changes disable measurement experiments.
- Same-domain plot refresh preserves zoom, Projection axis, pinned coordinates,
  and interval interaction. Pinned coordinates inspect the current dataset; a
  fixed-frame reference uses a separate immutable engine result.

Run `--scenario measurement --seed-rois --measurement-smoke --capture-dir
<absolute-directory>` for native ROI/menu/result-view, independent graph and
Measure-row Live/Static, row deletion, and rotation checks with captures of the
existing harness and `smoke.json`. This mode exits with a nonzero status on failure.
Run it on the native platform for widget composition evidence; manually evaluate
drag feel, keyboard focus, menu placement, and extended interaction. Build the
PlotViewWidget tests to check same-tool refresh state and reset behavior when the
field domain changes. The harness validates GraphicsEngine-owned behavior in isolation. Consumer integration paths have separate acceptance in the consuming repository.
