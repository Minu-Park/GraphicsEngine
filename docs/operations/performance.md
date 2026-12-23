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
| W1 range (2 MP, 12 MP) | Range2D conversion; Surface apply with stable and changing invalid patterns; `GraphicsEngine::setFrame` in Range2D and Surface3D |
| W2 point cloud (12 MP) | `buildPointCloud`; `PointCloudRenderPath` apply; `setFrame` in PointCloud3D (GUI-thread time only); `setFrame` until the derived cloud is rendered |
| W3 image (3840×2160) | Mono8, Mono12Packed, RGB24, YCbCr422, BayerRG12, RGB48 at Fit, 100%, and 200% until presented; full-frame display transforms at 100% (Mono16 window, RGB24 and BGR24 red-only) |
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
keep the same machine, Qt/VTK build, Qt platform, format and destination volume.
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

The default platform is `offscreen` (raster painting, no GL render). Qt creates no OpenGL context there, so VTK render calls return without uploading or drawing, and VTK stages measure data apply, not GPU rendering. Options that act only inside the GL render, such as `PointCloudRenderOptions::recenterCoordinates`, cannot be judged from these reports; measure them on the native platform or in a hidden VTK render window. Allocation counts cover C++ `operator new` only: QImage and `malloc()` are excluded, and on Windows only allocations made by the executable are counted. Peak RSS is cumulative for the process. Record macOS, Windows, and Linux reports separately.

#### Cross-platform OpenMP evidence

OpenMP results do not transfer between platforms. MSVC's default `/openmp` loads `vcomp140.dll` (OpenMP 2.0), while macOS uses LLVM `libomp`; their idle-worker wait behavior differs, and the OS schedulers differ in quantum and wake-up latency. A full-width `schedule(static)` region waits for its slowest chunk, so one preempted chunk or one efficiency-core share becomes a tail stall. The macOS process also requests performance cores (`QOS_CLASS_USER_INTERACTIVE`); other platforms run at the default priority.

- Each report records `meta.platform`: compiler, `_OPENMP` spec, the loaded OpenMP runtime path, CPU model, core classes (performance levels on macOS, `EfficiencyClass` on Windows), thread QoS, AC power on Windows, and any `OMP_*`/`KMP_*`/`GOMP_*` variables. `compare_perf.py` warns when these differ between reports.
- Each run records `maxMs` in addition to p50/p95/p99.
- A change that adds or widens an OpenMP region needs no `REGRESSION` on macOS and Windows. On Windows, also judge the tail with `--metric p99` and `--metric max`.
- Keep the machine on AC power with its default power plan, close other heavy applications, and leave `OMP_*` and `KMP_*` unset unless the variable is the subject of the measurement.

Windows run, from an x64 Visual Studio developer prompt with Qt and VTK available (PowerShell):

```powershell
cmake -S . -B build-perf -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_BUILD_PERF_TESTS=ON `
  -DCMAKE_PREFIX_PATH="<Qt msvc2022_64 prefix>;<VTK install prefix>"
cmake --build build-perf --target GraphicsEnginePerfTests
foreach ($i in 1..3) { .\build-perf\GraphicsEnginePerfTests.exe --out "candidate-$i.json" }
python tests\perf\compare_perf.py --baseline baseline-1.json baseline-2.json baseline-3.json --candidate candidate-1.json candidate-2.json candidate-3.json
python tests\perf\compare_perf.py --metric p99 --baseline baseline-1.json baseline-2.json baseline-3.json --candidate candidate-1.json candidate-2.json candidate-3.json
```

The Qt and VTK runtime DLLs must be on `PATH` (or deployed beside the executable) before the executable starts.

To measure an older revision with the current workloads and metadata, overlay only `tests/perf` onto a worktree of that revision. The `v1.6.0` sources with the perf target are `d9f4915`; overlaying `CMakeLists.txt` as well would reference later source files. The overlaid report's `gitDescribe` ends in `-dirty`, which is expected.

```powershell
git worktree add --detach ..\ge-baseline d9f4915
git -C ..\ge-baseline checkout main -- tests/perf
cmake -S ..\ge-baseline -B build-perf-baseline -G Ninja -DCMAKE_BUILD_TYPE=Release -DGRAPHICSENGINE_BUILD_PERF_TESTS=ON `
  -DCMAKE_PREFIX_PATH="<Qt msvc2022_64 prefix>;<VTK install prefix>"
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
latency distribution. Its hash covers geometry counts, not sample equality.
The report identifies offscreen completion as `offscreen-noGPU`; native callback
completion, cumulative process peak RSS, sampled CPU payload and GPU/transient
peaks remain different measurements. No production API or private friend probe
is added, and no blanket one-percent gate is imposed.


### P6 same-machine baseline manifest

Configure a Release renderer build with `GRAPHICSENGINE_BUILD_TESTS=ON` and `GRAPHICSENGINE_BUILD_PERF_TESTS=ON`. Record the commit, machine, Qt and VTK versions, display visibility and environment with every report. Run the ingress normal and mixed commands and the presentation offscreen and native commands below in three independent sequential processes per condition. Use the same inputs, warmup and platform for both revisions; retain the JSON and external peak RSS. The ingress apply hook is not a paint measurement, and Grid paints can exceed submitted frames. Record unavailable per-source paint and device workload metrics as missing rather than inferring them from applied counts. Device and Script workloads require their own consumer harness and hardware.

Run 2 compares the candidate against `c3d3c54` (the matched Run 1 baseline) and, for the integration comparison, against `83e4b7f`, with one reading per condition from three separate processes. The compared metrics are applied and rendered frames per second (accepted, applied and rendered kept separate), p50, p95 and p99 apply and paint latency, GUI heartbeat p95 and maximum, retained, pending and peak pending bytes, C++ allocation counts, process peak RSS, drop reasons, per-source order and fairness, and output hashes. The commands are:

```text
GraphicsEngineIngressPerfTests --seconds 8 --warmup 2 --out ingress-normal-N.json
GraphicsEngineIngressPerfTests --mixed --seconds 8 --warmup 2 --out ingress-mixed-N.json
GraphicsEnginePresentationPerfTests --out presentation-offscreen-N.json
GraphicsEnginePresentationPerfTests --native --out presentation-native-N.json
GraphicsEnginePerfTests --filter W5 --out perf-w5-N.json
GraphicsEnginePerfTests --filter W6 --out perf-w6-N.json
GraphicsEnginePerfTests --filter W7.sceneMemory --scene-diagnostics on --out perf-w7-on-N.json
GraphicsEnginePerfTests --filter W9.save --out perf-w9-N.json
```

Run the ingress commands on a native Qt platform and the presentation offscreen and `--native` commands as described below, for N = 1 to 3 per revision on the same machine. Compare the pooled JSON with `compare_perf.py` (regression above 5 percent with every candidate run slower, improvement from 10 percent, any unintended output-hash change fails). The per-frame ceiling row of the earlier plan does not exist: there is no per-frame ceiling, and `GraphicsEngineIngressPerfTests` has no ceiling option. A one-, two- and four-source supplement with a hot and a cold source is not provided by the current tools and is recorded as missing until a tool provides it.

### Viewer entry-point characterization

The following tests pin the entry points of the single-ingress viewer: `setFrame` with a source binding is the only frame-data ingress and Open, projection, clear, Save and observation go through the entry points below. Names without a suite prefix are `GraphicsEngineFrameRoutingTests`. Native exact-revision render completion remains unpinned by the offscreen suite and needs a real Qt/VTK viewport on Windows and macOS.

Per-source observations use producer identities, not resource or page ids. A revision replaced before paint contributes superseded rather than painted. Observations do not extend the ingress conservation identity; multiple drawing surfaces may count one source separately. Global cancelled and staleDiscarded remain ingress outcomes, while the per-source observations below also cover conversion and pending paint outcomes. Snapshots are independently loaded relaxed atomics, not an atomic cross-counter snapshot.

| Counter | Exact observation | Test evidence |
|---|---|---|
| Global painted | Each image paint or completed VTK render with newly installed content, summed over surfaces; unchanged repaints excluded. | `paintedFramesCountOncePerPresentedRevision`; `twelveSourcesLatestOnlyPaintOnceAfterOnePaint` |
| Global rendered | Completed VTK renders with newly installed content; also included in global painted. | `VtkViewWidgetTests::vtkRenderIncrementsRenderedSupersededCancelledAndResets`; `GraphicsViewer` 3D offscreen render remains unpinned. |
| Global paintCalls | Every image-view paint and completed VTK render, including unchanged repaints. | `paintedFramesCountOncePerPresentedRevision` |
| Global superseded | Conversions or installed revisions superseded or coalesced before completion. | `revisionReplacedBeforePaintCountsSuperseded` |
| Per-source painted | New image content painted on a target for the contributing producer; an unchanged repaint does not increment it. | `sourcePaintedOncePerRevision`, `twelveSourcesLatestOnlyPaintOnceAfterOnePaint`, `mixedSceneMapsResourceIdsToProducerSources` |
| Per-source rendered | New VTK content rendered on a target for the contributing producer. | `VtkViewWidgetTests::vtkRenderIncrementsRenderedSupersededCancelledAndResets` |
| Per-source superseded | Submitted conversions, queued visible payloads or installed revisions replaced before completion. | `revisionReplacedBeforePaintCountsSuperseded`; `VtkViewWidgetTests::vtkRenderIncrementsRenderedSupersededCancelledAndResets` |
| Per-source cancelled | Submissions or queued/in-flight conversions dropped by clear, re-registration or shutdown; pending paint contributions cleared also count. | `hiddenCommitCancelStaleAndResetObservationCounters` and `VtkViewWidgetTests::vtkRenderIncrementsRenderedSupersededCancelledAndResets` pin clear; other paths unpinned. |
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
| `presentationTarget` and `observePresentation` | `exactImageTargetCompletesOnlyItsSerial`, `pageTargetTracksItsOwnSource`, `renderObserverNeverCompletesFromDifferentTarget`, `GraphicsEnginePresentationSchedulerTests::targetReceiptEnqueueDoesNotAllocate`; the originating revision across renderer switches is not pinned because it requires a native GL context |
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

Scalar allocation recovery is covered by
`GraphicsEngineSurfaceRenderPathTests::scalarImageSurfaceAllocationFailureClearsAndRecovers`.
It injects `std::bad_alloc` into the first and second large scalar grid-map
allocations using real owned input, checks empty geometry/picking maps and
unchanged source bytes, then renders a normal scalar input again. The test
executable compiles the production `SurfaceRenderPath.cpp` directly so its
replacement `operator new` also intercepts these vector allocations in Windows
shared-library builds. Injection is thread-local and disabled outside the call;
this is not a runtime allocation hook or an OS out-of-memory-killer guarantee.

### Native presentation comparison

`GraphicsEnginePresentationPerfTests` is a private, non-CTest target under
`GRAPHICSENGINE_BUILD_PERF_TESTS=ON`. Build Release. It measures stable/changing
organized surfaces, range-derived clouds and direct cloud/mesh engine paths.
W2 also records standalone CPU build/apply, which are not additive with engine
end-to-end time. Use `--filter W1.range.stable`, `--filter W2.range-pointcloud`
or `--filter direct-mesh` to isolate a workload in its own process. A filter that
selects nothing fails. Output hashes cover coordinates, active scalars and exact
cell topology; cell indices are canonicalized to signed 64-bit values so storage
width changes can be compared. Compare hashes by workload and stage: standalone
W2 and engine output can have different active scalars. Record process peak RSS
externally (for example `/usr/bin/time -l` on macOS); it includes the fixture,
Qt/VTK and resident driver allocations and is distinct from retained payload
bytes or total GPU memory. Debug is off and caller fixture copies are outside
timing.

For each side collect three independent reports, with three runs per stage,
five warmups and 30 measured iterations (the defaults), on the same commit:

```powershell
$env:QT_OPENGL = 'desktop'
GraphicsEnginePresentationPerfTests --out offscreen-1.json
GraphicsEnginePresentationPerfTests --native --out native-1.json
```

Repeat with report suffixes 2 and 3, without overlapping builds or workloads.
A small smoke may use `--width 320 --height 240 --warmup 1 --iterations 2 --runs 1`;
it is not 12 MP performance evidence. Native mode requires a native QPA platform,
a real desktop GL context with a successful GLSL 1.50 compile/link probe, and no
VTK render errors. It explicitly requests desktop OpenGL in the harness only;
Qt's software fallback must not silently become a GPU baseline. Reports record
renderer/vendor/driver GL version, Qt/VTK, actual viewport, DPR and OpenMP threads.
Check every stage's geometry hash across processes and platforms before comparing.

`engine.setFrame` measures GUI apply. `engine.present` includes worker completion,
VTK return and, in native mode, immediate same-context `glFinish`. The VTK render
observer records wall time in Render before that finish, including driver work
and any waits within Render; `gpu.finish.wait` is the remaining
completion wait, not a GPU timestamp. `vtk.render.plusFinish` combines those
observed render/finish intervals. `qt.frameSwap.latency` ends at Qt's swap signal,
not physical display/compositor completion. Offscreen reports mark unavailable
GPU/swap stages explicitly and retain identical stage names. No acquisition,
admission, routing, ownership or OpenMP policy is changed by this harness.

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
