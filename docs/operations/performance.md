# Performance workloads and evidence

### Performance workloads

`GraphicsEnginePerfTests` is a private Release-only target (`-DGRAPHICSENGINE_BUILD_PERF_TESTS=ON`) and is not part of `ctest`. It calls the real engine paths from outside. Save stage timing uses the private `GraphicsSaveProfiler` sink; collection is inert unless a harness installs one, and no save report is emitted in normal product use. Re-run CMake configure before a measured run so the embedded `git describe` matches the measured sources.

```bash
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_BUILD_PERF_TESTS=ON
cmake --build build-perf --target GraphicsEnginePerfTests
./build-perf/GraphicsEnginePerfTests --out candidate.json          # all stages; --filter W3 for a subset
python3 tests/perf/compare_perf.py --baseline b1.json b2.json b3.json --candidate c1.json c2.json c3.json   # exit 1 on regression or output change
```

| Workload | Stages |
| --- | --- |
| W1 range (2 MP, 12 MP) | Range2D conversion; `prepareRangeSurface` apply with retained and rebuilt topology for stable and changing invalid patterns; `GraphicsEngine::setFrame` in Range2D and Surface3D |
| W2 point cloud (12 MP) | `buildPointCloud`; `ge::rhi::makeDrawPayload` organized point-cloud packing; `setFrame` in PointCloud3D (GUI-thread time only); `setFrame` until the derived cloud is presented through the RHI Viewer |
| W3 image (3840×2160) | Mono8, packed Mono12, RGB24, YCbCr422, packed BayerRG12, RGB48 at Fit, 100%, and 200% until presented; full-frame display transforms at 100% (Mono16 window, RGB24 and BGR24 red-only) |
| W4 concurrent | BayerRG12 200% tiles while background threads build 12 MP clouds and Range2D images |
| W5 ingress | Three-source LatestOnly flood for 3 s: throughput, coalescing, and per-source fairness |
| W6 source cache | Three registered 2 MP sources: named single-image sources and mixed image/range replacement through `setFrame` with source bindings on the GUI thread; input allocation and deferred paint excluded |
| W8 image (127 MP) | 13376×9528 BayerRG8 at Fit (1280×720, 1920×1080, 3840×2160, 7680×4320) and 100% native tiles (1280×720, 3840×2160); Mono8 Fit control at 3840×2160 |
| W9 save stages | `GraphicsEngine::saveCurrentData()` and `GraphicsEngine::saveCurrentImage()` request/coordinator-worker stages on PNG/TIFF/GFD paths for 640×480, 4096×4096, 127 MP BayerRG8, Mono16, Range2D and wide scalar inputs; stage timings, GUI heartbeat, peak RSS, Unicode and overwrite destinations, and a synthetic live-frame pump during the 127 MP save |

Each report runs 5 warm-up iterations and 60 measured iterations per stage (30 for 12 MP and 127 MP stages), repeated for 3 runs. For a shorter 127 MP run use `--filter W8 --heavy-iterations 10`. Offscreen raster results predict CPU conversion and paint cost, not GPU swap or physical acquisition; native mode remains a separate check.

`W9.save` is the issue #428 save harness. It drives the real save actions with
the module's file-dialog presenter; `--filter W9.save` runs only this workload.
Both save actions submit to `GraphicsSaveCoordinator`, so each record covers
the request session (snapshot, prepare, dialog, submit) and a second worker
session (`image.render`, writer encode/write/commit/publish). The profiler is
thread-local, so those two reports remain separate. `.image` stages drive
`GraphicsEngine::saveCurrentImage()`; they replace the earlier `.backend`
stages, which measured a synchronous backend call and are not comparable. The
`127mp.bayerrg8.png.engine.live` stage admits a shared 4096×4096 Mono8 frame
from a worker every 100 ms while the 127 MP save runs, and records submitted,
presented and coalesced counts plus `liveAppliedFps`. `presented` is a GUI
apply count, not a physical paint or camera-producer rate. `liveHashChecked`
is true only when the non-live 127 MP reference stage also ran; a live-only
filter records `liveHashChecked: false` and skips the snapshot-hash comparison.
Range2D stages
exercise the rendered Range export and VTI scene writer; the Unicode and
overwrite stages use a temporary directory only. Each
record also carries a 5 ms GUI event-loop
heartbeat, source/output bytes, output hash, C++ allocation counts and cumulative
peak RSS. The Qt writer splits encoder and destination-write intervals; libtiff
reports scanlines (compression plus buffered writes), finalize and staged publish
separately. An accepted save should keep the heartbeat near its 5 ms period
while the worker report carries the encode time. Judge p95 and max together with the
explicit save wall time. Run separate processes for repeated observations and
keep the same machine, Qt 6.12 build, Qt platform, format and destination volume.
Synthetic offscreen results do not establish physical-camera, native-display,
Windows or disk-throughput acceptance. Disk-full behavior is covered separately
by `GraphicsSaveFormatPlanTests` through a POSIX file-size limit.

Run-to-run variance between processes dominates on desktop CPUs. A single report per side therefore cannot support a verdict. On macOS the process requests performance cores (`QOS_CLASS_USER_INTERACTIVE`). Produce at least three reports per side from separate invocations and compare the pooled runs:

```bash
python3 tests/perf/compare_perf.py --baseline b1.json b2.json b3.json --candidate c1.json c2.json c3.json
```

- Center: the median of the pooled per-run p95 values.
- Regression: the center is more than 5% slower and every candidate run is slower than every baseline run.
- Improvement: the center is at least 10% faster and every candidate run is faster than every baseline run.
- Differences with overlapping ranges are reported as `noise`.
- Any change in output hash fails unless the change intentionally alters output (`--allow-hash-change`).

`GraphicsEnginePerfTests` defaults to `QT_QPA_PLATFORM=offscreen` when the variable is unset. Offscreen measures CPU conversion, `prepareRangeSurface`, worker packing, GUI apply and 2D raster paint; the RHI `QRhiWidget` has no usable device on the offscreen platform, so offscreen 3D presentation stages observe target settlement rather than a rendered RHI frame and do not establish GPU presentation. Set a native platform (`QT_QPA_PLATFORM=cocoa`, `windows` or `xcb`, on a native desktop or Xvfb with Vulkan) for RHI 3D presentation measurements. Allocation counts cover C++ `operator new` only: QImage and `malloc()` are excluded, and on Windows only allocations made by the executable are counted. Peak RSS is cumulative for the process. Record macOS, Windows, and Linux reports separately. Output hashes changed with the single RHI renderer: W1 and W2 hash the native prepared geometry or packed `DrawPayload` (positions, colors, normals, topology and indices) instead of VTK polydata, and `meta.vtk` is no longer recorded because VTK is only an optional file-codec dependency; `meta.qt`, platform and graphics fields remain. When crossing the VTK-to-RHI replacement, pass `--allow-hash-change` to `compare_perf.py` after deliberately confirming the new hashes. The 5% regression and 10% improvement thresholds are unchanged.

#### Worker pool

`GraphicsCpu::parallelParts()` and `parallelRows()` in `src/data/GraphicsWorkerPool.h` divide a calculation over the threads of one pool per process. Parallel loops use them.

- The calling thread always works on its own call, and at most as many workers help as the computer has logical processors less one. A call never waits for a free worker, so several Viewers, a build and an analysis can calculate at the same time without more threads. Workers go to the call with the fewest helpers.
- Idle workers sleep. Workers that spin keep all processors busy between the frames of a Live view: spinning workers used 189 s of processor time in 10 s for a 1.3-megapixel Range at 30 frames/s, and under 1 s with sleeping workers ([#342](https://github.com/Minu-Park/GraphicsEngine/issues/342)).
- A call is divided into about 16 parts per thread, so a slow or interrupted thread holds up only its own small part. A result must not depend on that division.
- On Windows a worker offers its processor to waiting threads after each part. Otherwise a display next to large calculations waits for whole time slices: with four parts per thread and no such offer, the slowest 1 % of a 4K display took 25 ms instead of 9 ms. macOS workers run at a lower QoS class than the display and do not yield: there it made the same display 40 % slower.
- The thresholds below which a loop stays on its thread belong to the loop. A call with a thread limit keeps it. A call from inside a parallel body stays on its thread.
- The pool starts with its first call and lives as long as the process.

#### Cross-platform evidence

Parallel results do not transfer between platforms. The OS schedulers differ in quantum and wake-up latency, and hybrid CPUs have different core classes. A thread that is preempted for a while or placed on an efficiency core holds up only its small part of the work. The macOS process requests performance cores (`QOS_CLASS_USER_INTERACTIVE`), and the Windows process turns off power throttling, which can keep a process without a visible window on efficiency cores; other platforms run at the default priority.

- Each report records `meta.platform`: compiler, CPU model, core classes (performance levels on macOS, `EfficiencyClass` on Windows), thread QoS, and AC power on Windows. `meta.workerThreads` records the worker pool thread count. `compare_perf.py` warns when these differ between reports.
- Each run records `maxMs` in addition to p50/p95/p99.
- A change that adds or widens a parallel loop needs no `REGRESSION` on macOS and Windows. On Windows, also judge the tail with `--metric p99` and `--metric max`.
- Keep the machine on AC power with its default power plan and close other heavy applications.

Windows run, from an x64 Visual Studio developer prompt with Qt 6.12 and the optional VTK file-codec dependencies available (PowerShell):

```powershell
cmake -S . -B build-perf -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_BUILD_PERF_TESTS=ON `
  -DCMAKE_PREFIX_PATH="<Qt 6.12 msvc2022_64 kit>;<VTK codec prefix>"
cmake --build build-perf --target GraphicsEnginePerfTests
foreach ($i in 1..3) { .\build-perf\GraphicsEnginePerfTests.exe --out "candidate-$i.json" }
python tests\perf\compare_perf.py --baseline baseline-1.json baseline-2.json baseline-3.json --candidate candidate-1.json candidate-2.json candidate-3.json
python tests\perf\compare_perf.py --metric p99 --baseline baseline-1.json baseline-2.json baseline-3.json --candidate candidate-1.json candidate-2.json candidate-3.json
```

The Qt 6.12 runtime DLLs must be on `PATH` (or deployed beside the executable) before the executable starts; VTK codec DLLs are needed only when file-codec tests or saves use them.

To measure an older revision with the current workloads and metadata, overlay only `tests/perf` onto a worktree of that revision. The historical `v1.6.0` tag (former commit `d9019c981418bcf595f6681e0922c9ed9bf7ba4e`) was retired when the `v1.0.0` source baseline was established. The benchmark source with the perf target is the distinct commit `d9f49152cdcde74283f969f428bf6a8f95d7fd7d`; use that exact revision, not the former tag or the current baseline. Overlaying `CMakeLists.txt` as well would reference later source files. The overlaid report's `gitDescribe` ends in `-dirty`, which is expected.

```powershell
git worktree add --detach ..\ge-baseline d9f4915
git -C ..\ge-baseline checkout main -- tests/perf
cmake -S ..\ge-baseline -B build-perf-baseline -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_BUILD_PERF_TESTS=ON `
  -DCMAKE_PREFIX_PATH="<Qt 6.12 msvc2022_64 kit>;<VTK codec prefix>"
cmake --build build-perf-baseline --target GraphicsEnginePerfTests
foreach ($i in 1..3) { .\build-perf-baseline\GraphicsEnginePerfTests.exe --out "baseline-$i.json" }
git worktree remove --force ..\ge-baseline
```

Alternate baseline and candidate invocations when the machine may drift (thermal or background load), and keep all six reports from one session.


## Performance Evidence

For a hot-path change, record the input dimensions and payload bytes, configuration, hardware, thread count, allocation count or peak bytes, conversion time, GUI apply time, render time, queue depth, and p50/p95 latency. Compare 2D-only, Range2D, Surface3D, and PointCloud3D where relevant. A faster microbenchmark is not enough if it increases GUI stalls, memory, or acquisition interference.


The private performance executable adds `W7.sceneMemory.2mp` and
`W7.sceneMemory.12mp` alongside the existing `W6.sourceCache`. Run
`GraphicsEnginePerfTests --filter W7.sceneMemory --scene-diagnostics on --out scene-on.json`
and repeat with `--scene-diagnostics off` for a matching control. Each invocation
has one lifecycle sample per resolution: image plus organized range, Surface,
PointCloud, smaller replacement, and Clear. The workload uses the public
`diagnosticSnapshot()` contract and an independent source-byte oracle, verifies
derived geometry readiness and zero live CPU payload after Clear, and reports
vector reservations separately. Failure returns a nonzero status and an `errors`
array; a filter containing `W7` must select and complete a lifecycle record.
This workload does not use the generic runs/iterations settings or produce a
latency distribution. Its `geometryWitness` records the installed RHI
`stagedInspectionRevision` and primitive kind (`hasTriangles`) for surface,
point cloud, replacement and clear; its hash covers that witness, not geometry
counts or sample equality. RhiViewerWidget exposes no public point/cell count, so
the previous VTK `geometryCounts` field is gone. The report identifies offscreen
completion as `offscreen-noGPU`; native presentation completion, cumulative
process peak RSS, sampled CPU payload and GPU/transient peaks remain different
measurements. No production API or private friend probe is added, and no blanket
one-percent gate is imposed.


### P6 same-machine baseline manifest

Configure a Release renderer build with `GRAPHICSENGINE_BUILD_TESTS=ON` and `GRAPHICSENGINE_BUILD_PERF_TESTS=ON`. Record the commit, machine, Qt 6.12 version, RHI API and display visibility/environment with every report. Run the ingress normal and mixed commands and the presentation command below in three independent sequential processes per condition. Use the same inputs, warmup and platform for both revisions; retain the JSON and external peak RSS. The ingress apply hook is not a paint measurement, and Grid paints can exceed submitted frames. Record unavailable per-source paint and device workload metrics as missing rather than inferring them from applied counts. Device and Script workloads require their own consumer harness and hardware.

Run 2 compares the candidate against `c3d3c54` (the matched Run 1 baseline) and, for the integration comparison, against `83e4b7f`, with one reading per condition from three separate processes. The compared metrics are applied and rendered frames per second (accepted, applied and rendered kept separate), p50, p95 and p99 apply and paint latency, GUI heartbeat p95 and maximum, retained, pending and peak pending bytes, C++ allocation counts, process peak RSS, drop reasons, per-source order and fairness, and output hashes. The commands are:

```text
GraphicsEngineIngressPerfTests --seconds 8 --warmup 2 --out ingress-normal-N.json
GraphicsEngineIngressPerfTests --mixed --seconds 8 --warmup 2 --out ingress-mixed-N.json
GraphicsEnginePresentationPerfTests --out presentation-N.json
GraphicsEnginePerfTests --filter W5 --out perf-w5-N.json
GraphicsEnginePerfTests --filter W6 --out perf-w6-N.json
GraphicsEnginePerfTests --filter W7.sceneMemory --scene-diagnostics on --out perf-w7-on-N.json
GraphicsEnginePerfTests --filter W9.save --out perf-w9-N.json
```

Run the ingress commands and `GraphicsEnginePresentationPerfTests` on a native Qt platform (the presentation tool now requires a native RHI display) as described below, for N = 1 to 3 per revision on the same machine. Compare the pooled JSON with `compare_perf.py` (regression above 5 percent with every candidate run slower, improvement from 10 percent, any unintended output-hash change fails). The per-frame ceiling row of the earlier plan does not exist: there is no per-frame ceiling, and `GraphicsEngineIngressPerfTests` has no ceiling option. A one-, two- and four-source supplement with a hot and a cold source is not provided by the current tools and is recorded as missing until a tool provides it.

### Viewer entry-point characterization

The following tests pin the entry points of the single-ingress viewer: `setFrame` with a source binding is the only frame-data ingress and Open, projection, clear, Save and observation go through the entry points below. Names without a suite prefix are `GraphicsEngineFrameRoutingTests`. Native exact-revision RHI render completion is exercised by `GeNativeViewerValueProbe` on a native Metal, D3D11 or Vulkan display; the offscreen suite uses an offscreen QRhi target for draw-core checks.

Per-source observations use producer identities, not resource or page ids. A revision replaced before paint contributes superseded rather than painted. Observations do not extend the ingress conservation identity; multiple drawing surfaces may count one source separately. Global cancelled and staleDiscarded remain ingress outcomes, while the per-source observations below also cover conversion and pending paint outcomes. Snapshots are independently loaded relaxed atomics, not an atomic cross-counter snapshot.

| Counter | Exact observation | Test evidence |
|---|---|---|
| Global painted | Each image paint or completed RHI render with newly installed content, summed over surfaces; unchanged repaints excluded. | `paintedFramesCountOncePerPresentedRevision`; `twelveSourcesLatestOnlyPaintOnceAfterOnePaint`; `GeNativeViewerValueProbe::rhiNormalDrawReportsRendered3DExactlyOnce` |
| Global rendered | Completed RHI renders with newly installed content; also included in global painted. | `GeNativeViewerValueProbe::rhiNormalDrawReportsRendered3DExactlyOnce`; `GraphicsRhiDrawCoreTests` covers offscreen draw-core submission. |
| Global paintCalls | Every image-view paint and completed RHI render, including unchanged repaints. | `paintedFramesCountOncePerPresentedRevision` |
| Global superseded | Conversions or installed revisions superseded or coalesced before completion. | `revisionReplacedBeforePaintCountsSuperseded` |
| Per-source painted | New image content painted on a target for the contributing producer; an unchanged repaint does not increment it. | `sourcePaintedOncePerRevision`, `twelveSourcesLatestOnlyPaintOnceAfterOnePaint`, `mixedSceneMapsResourceIdsToProducerSources` |
| Per-source rendered | New RHI content rendered on a target for the contributing producer. | `GeNativeViewerValueProbe::rhiNormalDrawReportsRendered3DExactlyOnce`; `GraphicsRhiDrawCoreTests::newColorsDuringAnUploadKeepTheUpload` |
| Per-source superseded | Submitted conversions, queued visible payloads or installed revisions replaced before completion. | `revisionReplacedBeforePaintCountsSuperseded`; `GraphicsRhiDrawCoreTests::newerGeometryWaitsForTheRunningUpload` |
| Per-source cancelled | Submissions or queued/in-flight conversions dropped by clear, re-registration or shutdown; pending paint contributions cleared also count. | `hiddenCommitCancelStaleAndResetObservationCounters` and `GeNativeViewerValueProbe::rhiHideAfterRequestSettles`; other paths unpinned. |
| Per-source staleDiscarded | Submissions or conversions discarded due to stale route, revision, mode, viewport or display options. | `hiddenCommitCancelStaleAndResetObservationCounters` pins route; other paths unpinned. |

`warmedGuiAdmissionAllocationIsSteadyAndSourceIndependent` compares the C++ allocations of repeated warmed GUI admit-and-apply cycles through the scheduler (implicit source, bound source, and a pointer-sized terminal observer must allocate the same); `targetReceiptEnqueueDoesNotAllocate` pins the receipt enqueue. `warmedContributionPathDoesNotAllocate` counts C++ allocations in the warmed contribution tracker submit, install and paint-completion sequence for 12 registered sources; it does not measure Qt painting, conversion or allocations inside shared libraries. `unboundedObservationSlotsNeverCapOrMove` checks stable source slots through 320 registrations. `resetPresentationStats` resets the observation counters and preserves slot identity; `hiddenCommitCancelStaleAndResetObservationCounters` checks the zero values.

| Current public entry point | Characterization evidence |
|---|---|
| Constructor and context | `viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange`, `viewerSaveSnapshotRetainsManagedFrameAcrossViewerAndEngineTeardown` |
| Producer admission, inspection and viewer registration | `GraphicsEngineBackendTests::eachTypedError`, `sharedAllocationLifecycleAndReadOnlyViews`, `sharedFramesAcrossTwoViewers` |
| `setFrame` | `guiSetFrameAppliesBeforeReturnWhenNotPaused`, `setFrameUsesConfiguredPolicy`, `hiddenViewerCommitsLatestDataAndRendersItOnReveal` |
| `setFrame` with a source binding | `presentsMixedSourceFrames`, `clearBarrierCancelsClaimedOldWorkOnly`, `terminalHandlerCanDestroyViewer`, `GraphicsEnginePresentationSchedulerTests::warmedGuiAdmissionAllocationIsSteadyAndSourceIndependent` |
| Named single-image sources | `buildsThreeIndependentPreviewSources` |
| Ordered and LatestOnly admission | `guiOrderedSubmissionKeepsFifoOrder`, `latestCoalescesPerSourceKeepsOrder` |
| `loadFile` and Open | `fileLoadUsesIngressAccounting`, `failedFileOpenPreservesCommittedScene`, `overlappingOpenAndClearFenceOldDecode`, `generalFileLoadPreservesImageAndDepthRouting`, `interactiveLoadOffersProjectionOnlyForUnorganizedGeometry` |
| `projectRange` | `viewerUsesExplicitContextForFileLoadsDerivedBuildsAndProjectRange` |
| `setSources` and `sources` | `validatesExplicitSourceRegistry`, `sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity` |
| Active resource, 2D source and source layout | `publicPageStateAndCommandsFollowModeFilter`, `activeResourcesAliasCurrentFrame` |
| `clearData` | `clearRemovesActiveResourceIdentity`, `presentationStatsAccountForEveryOutcome` |
| Shutdown and destruction | `destroyingEngineReleasesBlockedProducers`, `orderedShutdownDeliversTypedCancelledTerminal`, `shutdownWakesAllWaiters` |
| Statistics, configuration and display options | `presentationStatsAccountForEveryOutcome`, `paintedFramesCountOncePerPresentedRevision`, `configStateReadbackAnyThread`, `displayOptionsCarryPresentationConfig` |
| `presentationTarget` and `observePresentation` | `exactImageTargetCompletesOnlyItsSerial`, `pageTargetTracksItsOwnSource`, `renderObserverNeverCompletesFromDifferentTarget`, `GraphicsEnginePresentationSchedulerTests::targetReceiptEnqueueDoesNotAllocate`; the originating revision is pinned on the native RHI probe by `rhiNormalDrawReportsRendered3DExactlyOnce` and the large-geometry completion rows |
| Frame and source readbacks | `sharedCurrentFrameSurvivesReplacementAndDestruction`, `sourceSnapshotsPreserveInactiveDataAndSourceLocalIdentity` |
| Primary, file and projection notifications | `primaryChangesForNamedSourceAndSelection`, `generalFileLoadPreservesImageAndDepthRouting`, `interactiveLoadOffersProjectionOnlyForUnorganizedGeometry` |
| Viewport, display, camera and selection controls | `viewportOnlyHidesChromeWhileEngineHidden`, `publicPageStateAndCommandsFollowModeFilter`, `sourceGridTransformCoversUniformExplicitAndDegenerateGrids` |
| Analysis and Live controls | `analysisResultRetainsSnapshotAfterReplacementAndClear`, `livePresentationCallbackRunsOnceAfterPairedCommit` |
| Save and export | `viewerSaveSnapshotRetainsManagedFrameAcrossViewerAndEngineTeardown`, `activeSaveKeepsRequestedFrameAcrossSceneChanges`, `saveDispatchesToWorkerAndIgnoresConcurrentRequest`, `singleResourceSavePinsSelectionAtClick`, `dataSaveDoesNotCaptureViewport`, `GraphicsEngineSaveFormatPlanTests::gfdSaveWritesEverySourceOfTheScene` |
| GFD scene file | `GraphicsEngineSceneFileLoaderTests::multiSourceGfdRoundTripsOriginalIdentities`, `gfdForeignVersionIsRefusedWithReason`, `gfdCoordinateUnitsRoundTripThroughFileAndBorrowedBuffer`, `gfdGoldenSceneLoadsLiteralContent`, `gfdKeepsCaptureInformation` |
| Status bar mode widgets | `modeChromeReflectsScalarCapabilityAndClearsStaleChoices`, `GraphicsEngineChromeStatusTests::modeWidgetVisibilityIgnoresUpdateOrder` |

### Continuous native ingress comparison

`GraphicsEngineIngressPerfTests` is a private Release-only, non-CTest target under
`GRAPHICSENGINE_BUILD_PERF_TESTS=ON`. Run on the native Qt platform. It submits
immutable, fully allocated/touched 1920x1080 Mono8 frames at 60 Hz; `--mixed`
adds a 65536x32769 Mono8 frame (2 GiB + 64 KiB) at 1 Hz to the same LatestOnly
source. The soft pending cap is 64 MiB. Fixture allocation is outside timing.
The large seed must complete presentation and retain a full native raster
aliasing source storage. A final normal frame must recover through presentation.

```text
GraphicsEngineIngressPerfTests --seconds 8 --warmup 2 --out normal-1.json
GraphicsEngineIngressPerfTests --mixed --seconds 8 --warmup 2 --out mixed-1.json
```

Collect at least three independent processes per condition/revision, sequentially
without concurrent builds or workloads, and external peak RSS.
Apply latency ends at the `Applied` terminal event of the frame's ticket, not a per-frame paint/swap. The
5 ms precise heartbeat measures GUI event-dispatch intervals, including stalls.
Only seed, drain and recovery wait for the exact target receipt (`presentationTarget()` and `observePresentation()`); LatestOnly
may replace a large frame before it paints. Check normal/large progress, exact
terminal accounting, zero pending bytes after drain and one pending source slot.
The pending peak may be one exclusive large frame; retained producer fixtures
and visible/in-flight storage are outside that ledger. This is synthetic native
Image2D evidence, not device/file decode, Surface throughput or physical-display
latency. The tool reports errors rather than masking failed completion.

RHI draw-core packing and upload failures are covered by
`GraphicsRhiDrawCoreTests::failedPackingReportsItsReason`,
`workerPackingObservesCancellation`,
`workerPackingStopsWhenCancelledDuringPacking`, and
`largeGeometryReplacesThePreviousOneOnlyWhenUploaded`. They verify typed
packing failures, cancellation, previous-frame display during upload and exact
completion on the synthetic offscreen QRhi target; they are not a runtime
out-of-memory or OS-killer guarantee.

### Native presentation comparison

`GraphicsEnginePresentationPerfTests` is a private, non-CTest target under
`GRAPHICSENGINE_BUILD_PERF_TESTS=ON`. Build Release and run it on a native QPA
platform with a working RHI API (Metal, D3D11 or Vulkan); it no longer has an
offscreen or `--native` mode because the RHI `QRhiWidget` needs a native window
and graphics device. It measures stable/changing organized surfaces,
range-derived clouds and direct cloud/mesh engine paths on the single RHI Viewer.
W2 also records standalone CPU `buildPointCloud` and organized
`ge::rhi::makeDrawPayload` packing, which are not additive with engine
end-to-end time. Use `--filter W1.range.stable`, `--filter W2.range-pointcloud`
or `--filter direct-mesh` to isolate a workload in its own process. A filter that
selects nothing fails. Output hashes cover the deterministic packed `DrawPayload`
(vertex positions, normals, colors and exact triangle indices) produced for the
workload fixture; the engine widgets do not expose their installed payload, so
the hash is computed from the same fixture pipeline outside the measured runs.
Compare hashes by workload and stage. Record process peak RSS externally (for
example `/usr/bin/time -l` on macOS); it includes the fixture, Qt 6.12 and
resident driver allocations and is distinct from retained payload bytes or total
GPU memory. Debug is off and caller fixture copies are outside timing.

For each side collect three independent reports, with three runs per stage,
five warmups and 30 measured iterations (the defaults), on the same commit:

```powershell
$env:QT_QPA_PLATFORM = 'cocoa'   # or 'windows' / 'xcb' on a native display
GraphicsEnginePresentationPerfTests --out native-1.json
```

Repeat with report suffixes 2 and 3, without overlapping builds or workloads.
A small smoke may use `--width 320 --height 240 --warmup 1 --iterations 2 --runs 1`;
it is not 12 MP performance evidence. The run requires an exposed native RHI
widget, waits for real `QRhiWidget::frameSubmitted` submissions and fails on a
render failure or a missing device. Hosted WARP runs establish API
behavior, not hardware qualification; do not treat a software adapter as a GPU
baseline. Reports record the requested RHI API, actual viewport, DPR, QPA
platform, Qt version, and worker threads.

Kept metric/stage names are `engine.setFrame` and `engine.present`; the
`gpu.finish.wait` stage remains present but explicitly unavailable because Qt's
QRhiWidget does not expose GPU completion. The previous VTK-specific
`vtk.render.cpu` and `vtk.render.plusFinish`, and `qt.frameSwap.latency`
(QRhiWidget exposes no swap signal), are removed. `rhi.frameSubmitted` is added
and records elapsed time from the start of the iteration to the next submitted
QRhi frame; `engine.present` includes derived worker completion, RHI widget
submission and the exact presentation-target completion. The 5% regression and
10% improvement thresholds are unchanged. No acquisition, admission, routing,
ownership or thread policy is changed by this harness.

## 127 MP ownership smoke

A standalone Qt Core build with tests enabled includes
`GraphicsEngineFramePlaneProcessTests::retained127MpBayerSurvivesCleanProducerExit`.
The test publishes one 13376×9528 BayerRG8 frame from a real peer, checks
three bytes in the retained frame after a clean Goodbye and peer exit, and
checks that writer credits are already zero while the host still pins the
published backing. Dropping the frame must retire the read-only view and leave
no published bytes or quarantined backings; this does not require freeing idle
arena capacity. The test touches only three payload bytes and grants one 128
MiB credit. It runs only in standalone GraphicsEngine builds, not when
embedded by a host such as Playground. It does not measure frame rate or rendering.
