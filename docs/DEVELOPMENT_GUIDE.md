# GraphicsEngine Development Guide

## Read Order

1. Read `../AGENTS.md`.
2. Read `GRAPHICS_ENGINE_STRUCTURE.md` for ownership and routing.
3. Inspect the public contract, owning backend, and focused tests for the change.

## Configure, Build, and Test

On Windows, CTest supplies the system Fonts directory to Qt's offscreen plugin when
`QT_QPA_FONTDIR` was not explicitly set at configure time. Without discoverable fonts,
Qt 6.12 can use incorrect text metrics and report spurious horizontal-scroll failures.
An explicit `QT_QPA_FONTDIR` remains under the runner's control. This affects only the
test environment; native application font selection is unchanged.

The #11/#12 regression set is `GraphicsEngineImageViewBackendRoiTests`,
`GraphicsEngineFrameRoutingTests`, and `GraphicsEngineVtkViewWidgetTests`.
`rangePixelLabelsRenderAtMaximumZoom` compares actual cell renders with/without
labels at 102400% for Range/Intensity/Confidence, aspect ratios 1/0.25/4,
calibrated 12345 µm values and invalid samples. It is included in the existing
image/ROI CTest target.
Pixel-cell cases verify source codes/Range units, missing samples, zoom thresholds,
viewport-bounded work, and current-source replacement. Set
`GE_PIXEL_OVERLAY_CAPTURE_DIR` to capture Mono8/16, float32, RGB and Range native
screenshots; run `pixelOverlayNativeFormatScreenshots` and
`pixelOverlayUsesZoomAndOnlyVisibleCurrentSourceCells` without
`QT_QPA_PLATFORM=offscreen`, at `QT_SCALE_FACTOR=1` and `2`.
Use the same configured Qt/VTK runtime paths as CTest. These synthetic captures
do not establish physical-device or packaged-runtime acceptance.

Bayer cell labels show `Raw R <code>`, `Raw G <code>` or `Raw B <code>` from the
original CFA sample, without demosaic or display-depth scaling. Hover and cell
labels share the same single-sample reader. Labels require both cell axes to
reach 40 logical pixels (4000% with square, unscaled image pixels) and enough
space for the full text in the current font. Bayer's Raw/channel qualifier can
therefore require higher zoom; the grid can appear earlier. This threshold remains separate from the Range/aspect
ratio investigation in consumer issue [#198](https://github.com/Minu-Park/Playground/issues/198).
`bayerPixelLabelsPreserveOriginalSamples` covers all four phases at 8/10/12/14/16
bits with packed, LSB- and MSB-aligned storage, padded rows, odd dimensions and
an odd requested ROI origin (aligned to the native tile grid). It compares direct sample text and tile snapshots against
original codes, checks the raster against full-frame decoding, and replaces the
source while retaining the previous accepted raster/label snapshot.
`nativePixelLabelCaptureMatchesPaintThreshold` compares painted output with and
without labels below/at/above the threshold for tiled Mono32 and direct Mono8,
and below the threshold/at readable 128x zoom for BayerRG8 on the same viewport.

For the source-neutral pixel overlay, run `transparentPixelLabelsUseDisplayedBackgroundContrast`
and `pixelOverlay4kPanPaintBudget` natively at both scale factors. The latter records
120 post-warmup 4096x4096 viewport pan/paint samples at 400%, 1600%, 6400% and 102400%;
`GE_PIXEL_OVERLAY_ENFORCE_PAINT_BUDGET=1` checks p95 against a 60 Hz CPU budget.
This measures viewport pan/paint, not acquisition, decoding or desktop-compositor completion.
`nativeMaximumZoomRasterBudget` separately measures 4K native `GraphicsImage`
inputs at 102400% over 20 post-warmup apply-through-paint samples per format.
Mono8/RGB24 must alias source storage; Mono12Packed/RGB48 must allocate at most
one raster sample per aligned source pixel and less than 1 MiB per viewport tile.
The same budget covers BayerRG8 and both YCbCr422 byte layouts. Nonuniform color
fixtures compare every tiny tile pixel with the full-frame decoder at all four
image corners and interior pan positions; rendered viewport cell colors are also
checked away from labels/grid. Reference decoding is excluded from timing.
The optional enforcement flag checks a 100 ms p95 responsiveness budget for this
asynchronous path, independently of the QImage-only CPU paint budget above.
Run both paths natively at scale factors 1 and 2; neither measures device throughput.

Viewport-edge coverage tests detect exposure with a test-only sentinel view background
that neither image fixtures nor overlays produce, not with the default white. A positive
control renders the same view with only the image item hidden (it also paints labels and
grid) and requires the sentinel at the sampled points. A changed view background or any
other item painted there, such as an underlay, fails the control instead of making the
check vacuous. From
40 logical px per cell the native tile path draws pixel labels in black or white by
source luminance, and each presented tile installs its own label provider over any
caller provider. When `nativeTileCoversPartialViewportPixels` compared against white,
white 64x glyphs over its dark fixture hit the sampled edge points on native Cocoa and
were reported as exposed background although the tile covered the viewport; offscreen
runs did not hit those points.


Multi-config generators:

```text
cmake -S . -B build -DGRAPHICSENGINE_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

CTest also stores each QtTest suite's verbose output in `Testing/QtTest/<CTest name>.txt` under the top-level build directory.

Single-config generators must also set `-DCMAKE_BUILD_TYPE=Release`. Use `CMAKE_PREFIX_PATH`, `Qt6_DIR`, and `VTK_DIR` to select compatible dependency installations. OpenMP is required by the current target. With Apple Clang, configure points FindOpenMP at Homebrew `libomp` (`/opt/homebrew/opt/libomp`, then `/usr/local/opt/libomp`), filling only `OpenMP_CXX_FLAGS`, `OpenMP_CXX_LIB_NAMES`, and `OpenMP_libomp_LIBRARY` entries that are unset or NOTFOUND. Pass these entries to use another runtime, and delete them from the cache after moving the runtime.

Focused test targets are:

- `GraphicsEngineImageValidationTests`
- `GraphicsEngineImageFileWriterTests`
- `GraphicsEngineFrameRoutingTests`
- `GraphicsEnginePresentationSchedulerTests`
- `GraphicsEngineSaveFormatPlanTests`
- `GraphicsEngineSaveCoordinatorTests`
- `GraphicsEngineSceneFileLoaderTests`
- `GraphicsEngineImageViewBackendRoiTests`
- `GraphicsEngineRenderOptionsTests`
- `GraphicsEngineHistogramBinPlannerTests`
- `GraphicsEngineSettingsPanelTests`
- `GraphicsEnginePlotViewWidgetTests`
- `GraphicsEngineAnalysisPanelManagerTests`
- `GraphicsEngineAnalysisComparisonTests`
- `GraphicsEngineVtkViewWidgetTests`

The headless `GraphicsEngineBackendTests` cover injected adaptive budgets, the supported
production shared allocation path and agreement between `GraphicsEngine::adaptiveSupport()`
and that path. The opt-in `GRAPHICSENGINE_TEST_NATIVE_BUDGET=1` native sampler smoke and the
`GRAPHICSENGINE_TEST_LARGE_MEMORY=1` real-mapping smoke in `GraphicsEngineFramePlaneTests` are
the Windows evidence for `Supported`; run both at a candidate before a consumer activates Adaptive. On Linux, run the backing-store exhaustion case in a
disposable mount namespace with a fresh 8 MiB tmpfs over `/dev/shm`. For an environment
that permits user and mount namespaces, run from the configured build tree with:

```sh
unshare --user --map-root-user --mount --propagation private sh -c '
  mount -t tmpfs -o size=8m tmpfs /dev/shm &&
  GRAPHICSENGINE_TEST_ISOLATED_SHM=1 ctest -R "^GraphicsEngineBackendTests$" --output-on-failure --timeout 30
'
```

The case checks fallible exhaustion, released charges, and a successful retry followed
by a peer-process write throughout the granted extent. The child has a five-second
deadline. Run the ordinary test suite separately to check native shared-allocation and
process behavior with the normal backing store.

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
field domain changes. The actual Playground host path is separately validated
through its normal StaticImageSourceController session in the parent development
guide; the harness validates GraphicsEngine-owned behavior in isolation.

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

Use `QT_QPA_PLATFORM=offscreen` for non-interactive widget tests. A passing offscreen suite does not establish native OpenGL composition, GPU-driver behavior, or visual acceptance.

### Native OpenGL VTK tests (explicit opt-in)

Three `GraphicsEngineVtkViewWidgetTests` slots genuinely need a native OpenGL
window and framebuffer: `debugRenderTimingFollowsNativeOptIn`,
`reflectedRenderKeepsFrontFacesWithBackfaceCulling`, and
`pointCloudGpuHeightColorMatchesCpuLookupTable`. They are not separate CTest
registrations; the default offscreen CTest run skips exactly these three and
runs every other slot unchanged, including
`vtkRenderIncrementsRenderedSupersededCancelledAndResets`, which is render
bookkeeping with no framebuffer oracle and stays in the default run.
`GraphicsEngineFrameRoutingTests::f4NativeDetachedSurface3DRenderAfterDetachFrameAttachBack`
uses the same opt-in gate and is likewise skipped by default; run it by
invoking that executable directly with the same environment (for example
`QT_QPA_PLATFORM=cocoa GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1` on macOS). Before
rendering, both it and the three VTK slots verify the actual
`QVTKOpenGLNativeWidget` context is desktop OpenGL 3.2 or newer, so under
`GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1` a non-qualifying driver (for example an
RDP session offering only GL 3.0) fails promptly with the context diagnostics
instead of hanging in render/grab waits; every wait in the slot is bounded by
a finite timeout. The
adjacent `f4TabActionButtonsLogicalMetricsAtEffectiveDpr` slot runs in the
default suite and additionally accepts `GRAPHICSENGINE_TEST_EXPECT_DPR`
(fresh process per scale factor) plus `PLAYGROUND_844_EVIDENCE_DIR` to save
the tab-strip grab under that directory.

Run the three slots by invoking the test executable directly with
`GRAPHICSENGINE_TEST_REQUIRE_NATIVE` set to exactly `1` and the native QPA
(`windows` on Windows, `cocoa` on macOS), using the same Qt/VTK runtime paths
as the configure step and a distinct `-o` report file per slot so native
outputs never collide with each other or with CTest's `Testing/QtTest`
reports. Substitute the configured build directory (for example `ge-build`
in a Playground workspace, `build` standalone), and restore the shell
variables afterwards (the cleanup lines in each block) so native settings
cannot leak into later default CTest runs:

```powershell
# Windows (PowerShell, multi-config build)
$savedPath = $env:PATH
$env:GRAPHICSENGINE_TEST_REQUIRE_NATIVE = '1'
$env:QT_QPA_PLATFORM = 'windows'
$env:PATH = "<Qt prefix>\bin;<VTK prefix>\bin;$env:PATH"
.\build\Release\GraphicsEngineVtkViewWidgetTests.exe debugRenderTimingFollowsNativeOptIn -o native-debugRenderTiming.txt,txt
.\build\Release\GraphicsEngineVtkViewWidgetTests.exe reflectedRenderKeepsFrontFacesWithBackfaceCulling -o native-reflectedRender.txt,txt
.\build\Release\GraphicsEngineVtkViewWidgetTests.exe pointCloudGpuHeightColorMatchesCpuLookupTable -o native-pointCloudGpuHeight.txt,txt
Remove-Item Env:GRAPHICSENGINE_TEST_REQUIRE_NATIVE, Env:QT_QPA_PLATFORM
$env:PATH = $savedPath
```

```sh
# macOS (single-config build)
saved_path="$PATH"
export GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1
export QT_QPA_PLATFORM=cocoa
export PATH="<Qt prefix>/bin:$PATH"   # plus the VTK runtime path if not already resolvable
./build/GraphicsEngineVtkViewWidgetTests debugRenderTimingFollowsNativeOptIn -o native-debugRenderTiming.txt,txt
./build/GraphicsEngineVtkViewWidgetTests reflectedRenderKeepsFrontFacesWithBackfaceCulling -o native-reflectedRender.txt,txt
./build/GraphicsEngineVtkViewWidgetTests pointCloudGpuHeightColorMatchesCpuLookupTable -o native-pointCloudGpuHeight.txt,txt
export PATH="$saved_path"
unset GRAPHICSENGINE_TEST_REQUIRE_NATIVE QT_QPA_PLATFORM
```

Failure behavior is deliberate and never a silent pass:

- Opt-in unset or empty: the three slots `SKIP` (including on a native QPA);
  the rest of the suite is unaffected. This is the default CTest behavior.
- Opt-in set to anything other than exactly `1`: the three slots `FAIL`.
- Opt-in `1` with `offscreen`, `minimal`, or any QPA other than `windows` on
  Windows / `cocoa` on macOS: the slots `FAIL`. Linux is unsupported for
  requested native runs and `FAIL`s the same way, while the default Linux
  run keeps skipping these slots.
- Opt-in `1` but the window is not exposed, or the actual
  `QVTKOpenGLNativeWidget` context is missing, invalid, cannot be made
  current, reports empty version/vendor/renderer strings, or is below
  OpenGL 3.2: the slots `FAIL`.
- Diagnostics are reported with what is available at the failure point: a
  wrong-QPA gate failure reports Qt/VTK/QPA, an unexposed-window failure adds
  that summary, and the actual GL version/vendor/renderer (with the effective
  widget device-pixel ratio) are included only once an OpenGL context exists.

For widget-scale evidence, run the focused routing/ROI slots in separate
fresh offscreen processes with `QT_SCALE_FACTOR=1` or `2` set before process
start and `GRAPHICSENGINE_TEST_EXPECT_DPR` set to the same numeric value
(`GraphicsEngineFrameRoutingTests f2bTabStripVisibilityZeroHeightAnd3DActiveTab`;
`GraphicsEngineImageViewBackendRoiTests f2aInactive2DBufferReleasePreservesViewportColorFirstFrameAndRois nativeTileCoversPartialViewportPixels:8x-aspect1.37-161x121`).
Those slots assert the realized widget DPR, independent logical
zoom/center/mapping, capped tile backing (one sample per aligned source
pixel, independent of DPR), and DPR-scaled rendered size, and print the
values as diagnostics.
The default CTest registration is unchanged; unset
`GRAPHICSENGINE_TEST_EXPECT_DPR` keeps the original logical coverage only.

## Change Checklist

### Native Image

- Validate storage, total size, dimensions, stride, bit depth, and pixel format before dereference.
- Preserve the source stride and storage lifetime through ROI and zoom paths.
- Do not convert a live native frame to `QImage` merely to enter the renderer.
- Test malformed sizes, overflow, padding, and retained-frame lifetime.

### RangeFrame

- Preserve native sample values, invalid markers, scale, offset, distance unit, and physical X/Y calibration.
- Keep display-unit conversion out of the measurement representation.
- Verify Range, Intensity, and Confidence routing independently.
- Avoid an unconditional full-frame copy or scan on the GUI thread.
- Range-derived Surface and PointCloud share one worker. Cover exact topology,
  independent auxiliary masks, immutable shared topology, superseded results,
  cross-mode cancellation, clear/destruction and exact-target completion. Keep direct
  Surface setters on the same CPU builder and preserve stable backing storage.
  Native measurements must include changing occupancy as well as stable grids;
  report overlap memory from the old visible and new prepared geometry.
- For viewport conversion, compare full/cropped/downsampled outputs for Range,
  raw Intensity and Confidence, masks, RGB and canonical Height. Keep Auto and
  FirstFrame ranges independent of the viewport. Verify conversion/paint
  completion, clear/destruction, exact image export and pixel labels at both
  native scale factors; cached ranges require an immutable source revision.

### Scene Routing

- Use Snapshot unless a producer intentionally specifies Patch Set/Keep/Clear semantics.
- Reject stale route generations without clearing the currently visible scene.
- Preserve explicit user display-mode selection while a same-kind stream continues.
- Test mixed ColorImage, RangeFrame, PointCloud, and SurfaceMesh cohorts.

### Live Presentation

- `Ordered` preserves admitted frames in a bounded FIFO (`maxPendingFrames`, four by default) with backpressure on workers; a conditional request, a document transaction (file Open, range projection) and a request on an active stepped route (`setSteppedRoute()`) always take the Ordered lane, whatever the configured policy.
- `LatestOnly` coalesces pending input and is valid only when newest-frame latency is the explicit policy.
- There is no producer policy argument and no wait-for-paint call. A producer observes the tagged terminal event of its ticket and, when it needs an exact paint or render, `presentationTarget()` followed by `observePresentation()` on the GUI thread.
- Destruction releases and waits for worker ingress calls already in flight. Call `beginPresentationShutdown()` earlier when an owner must stop admission before its own teardown, and stop using the engine pointer before destruction completes.
- Every admitted input must end in exactly one `GraphicsPresentationStats` outcome; add a counter test for any new drop or skip path.

### VTK and OpenGL

- Install the default surface format before visible widgets.
- Keep every VTK widget and renderer mutation on the GUI thread.
- Do not add another retained point/cell array without measuring peak bytes.
- Verify reset view, interaction, Surface3D, PointCloud3D, and teardown with a real native window.

### Analysis and Settings

- Analysis uses the same calibrated data contract as hover and rendering.
- Long-running analysis must not block the GUI thread.
- Settings controls apply directly; tests must verify enabled state, mode synchronization, and option propagation.
- Presentation styling stays consumer-owned; this library exposes stable semantic hooks only.
- In UI tests, assert fixed pixel dimensions only when the product contract specifies them; otherwise verify observable behavior using the layout resolved for the current font, Qt style, and display scale.

### File Loading

- Keep decoding off the GUI thread and reject stale completion.
- Preserve mesh topology and range invalid samples.
- Bound text/raster input size before allocation.
- Report errors through the caller-owned diagnostic path, not a native modal window.

## Performance Evidence

For a hot-path change, record the input dimensions and payload bytes, configuration, hardware, thread count, allocation count or peak bytes, conversion time, GUI apply time, render time, queue depth, and p50/p95 latency. Compare 2D-only, Range2D, Surface3D, and PointCloud3D where relevant. A faster microbenchmark is not enough if it increases GUI stalls, memory, or acquisition interference.

## Completion Gate

### Focused presentation regressions

`GraphicsEngineFrameRoutingTests` covers monitor pacing on/off and pending-timer
flush, GUI/API settings readback, live diagnostic counters, empty/single/scalar
mode chrome, eight-producer Ordered overload/shutdown, retained analysis
snapshots and repeated first-3D/hide/show/clear transitions on the same VTK child.
The unified ingress regressions are `setFrameUsesConfiguredPolicy`,
`setFrameWorkerOrderedTicketWait`,
`guiSetFrameAppliesBeforeReturnWhenNotPaused`, `guiSetFrameNeverBlocks`,
`guiSetFrameRejectedWhilePausedFull`, `guiSetFrameAppliesPastWaitingWorkerTicket`,
`setFrameCallFormsCompile`, `guiSetFrameCountsInStats`,
`displayOptionsCarryPresentationConfig`, `invalidPresentationConfigKeepsPrevious`,
`configStateReadbackAnyThread`. The hidden-viewer contract is covered by
`hiddenViewerCommitsLatestDataAndRendersItOnReveal`,
`hiddenViewerCommitsOrderedTicketsInOrder`, `hiddenViewerDefers3DConversionUntilReveal`,
`hiddenViewerDefersLiveAnalysisUntilReveal` and `hideReleasesLivePacingAfterCommit`.
`GraphicsEnginePresentationSchedulerTests` adds `guiSnapshotDrainIsBounded`,
`guiNeverJumpsQueuedWorkerItems`, `configuredGuiSyncRejectsOnlyAboveCeiling`,
`configuredGuiDrainsPastWaitingTicket` and `fencedGuiOrderedRejectsBehindWaitingTicket`
for the synchronous GUI snapshot and the waiting-ticket fence.
`GraphicsEngineSurfaceRenderPathTests::twelveMegapixelStableTopologyReusesOwnedArrays`
checks full 4000 x 3000 coverage, stable point/cell storage addresses, unchanged
VTK payload memory and updated coordinates. It is a storage regression, not a
process-RSS or GPU-throughput benchmark.

`GraphicsEnginePlotViewWidgetTests::histogramXAxisHoverColorsTextAndLeavesOtherPlotsUnchanged`
checks the rendered hover panel, cursor, bin popup, leave/reset, and non-Histogram
behavior. Set `GRAPHICSENGINE_TEST_CAPTURE_DIR` to retain native widget captures
from this test and `modeChromeReflectsScalarCapabilityAndClearsStaleChoices`.
Override the offscreen test environment with `QT_QPA_PLATFORM=windows`, `cocoa`
or `xcb` when invoking the executables directly for native-platform evidence.
Widget captures do not by themselves establish desktop-compositor or GPU
acceptance. First-3D tests install the recommended VTK surface format before
QApplication construction.

For MSVC AddressSanitizer validation, configure a separate Release tree with
`CMAKE_C_FLAGS=/fsanitize=address`, `CMAKE_CXX_FLAGS=/fsanitize=address` and
`CMAKE_EXE_LINKER_FLAGS=/INCREMENTAL:NO`. Build and run native-layout validation,
Qt-adapter and frame-contract tests with the matching compiler ASan runtime on
PATH. Record the exact suites; do not describe a targeted ASan run as a full
ASan/UBSan/TSan or cross-platform matrix.

Run `git diff --check`, the smallest focused tests, and the full configured suite for shared contracts. State separately whether native-window presentation, packaged runtime dependencies, and hardware-driven input were validated.

Optional diagnostic regressions in `GraphicsEngineSurfaceRenderPathTests` verify
partially overlapping source/derived span union, separate vector capacity,
non-contiguous VTK array exclusion without materialization, and live payload
replacement/Clear. Consumer integration tests must also verify default OFF,
central/auxiliary opt-in, OFF-to-ON epoch reset and final journal records. Native
VTK CPU Render execution and actual GPU/device performance remain distinct from
offscreen metadata and lifecycle checks.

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
| GFD scene file | `GraphicsEngineSceneFileLoaderTests::multiSourceGfdRoundTripsOriginalIdentities`, `previousGfdSchemaVersionIsRefusedWithReason` |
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

## Frame-plane benchmark

Configure with `GRAPHICSENGINE_BUILD_PERF_TESTS=ON`; the frame-plane benchmark also builds with `GRAPHICSENGINE_BUILD_RENDERER=OFF`. Run `GraphicsEngineFramePlaneBenchHost --profile A --runs 3 --verify --json result.json` from the Release output directory. Profiles A and B use 13376x9528 with 12 credits at 19.2 FPS and unpaced respectively; C uses A with 10 credits; D runs 1024x1024 unpaced and at 1000 FPS; F uses A with three host-side consumer threads and a 500 ms stall every five seconds. E is not implemented. Override with `--width`, `--height`, `--fps`, `--credits` (1 to the protocol's per-epoch writer-slot limit, `kMaxWriterSlots`), `--consumers`, `--slow-consumer-ms`, `--warmup`, `--duration` and `--runs`. Defaults are five seconds warmup and twenty seconds measurement. Unpaced runs wait for credits with 100 microsecond sleep requests instead of counting retries as drops; OS scheduling may extend these waits. `credit_wait_count` and `credit_wait_time_ns` report window count, total, p95 and maximum, with up to 100000 latency samples used for p95. `transport_fps` is window receipts per second.

`window` and `sessionStats.*_window` cover the measurement window; `totals` and `sessionStats.*_total` cover the session, except `totals.sequenceGaps`, which counts gaps in the window. The host and producer exchange boundary messages, so snapshots have process scheduling and IPC skew. `allocations_window` counts global C++ new calls from all threads in each executable; allocations inside DLLs are excluded. `steadyAllocsPerFrame` divides by host window receipts. `immutability_violations` checks one byte per 4 KiB page after publication. `copies_window` counts only instrumented payload copies in benchmark code after the single SDK-equivalent source copy; it does not observe copies within GE. F consumers are host threads holding independent frame references, not separate frame-plane reader sessions.

`cpuTimeNs` is process user plus kernel CPU over the window and `cpuPercentOneCore` is the corresponding percentage of one core. `workingSetBytes` and `commitBytes` are end samples; `peakWorkingSetBytes` and `peakCommitBytes` are process-lifetime OS high-water values, not window-only peaks. macOS does not report commit here. `publishToReceiveNs` and `producerCopyNs` contain nanosecond quantiles; F also reports each consumer's counts and latency. `--no-page-verify` disables the page pattern check for diagnosis while retaining header and sequence checks; `pageVerification` is false and `immutability_violations` is null in that mode, so it cannot satisfy the immutability gate. `GraphicsEngineFramePlaneBenchSmoke` checks D's JSON and hard gates. `--alloc-sites` records allocation return addresses in a fixed table for the first measured second and prints up to 15 symbolized sites per process to stderr, normalized by frames in that second; optimized code, CRT wrappers and DLL allocations can limit attribution.

Compare matching before and after JSON sets from this bench on the same machine with `python tools/compare_frameplane_bench.py --baseline before/*.json --candidate after/*.json`. The comparator treats D and F as trend-only for performance, checks their integrity gates, and fails when a required A/B measurement is missing. Alternatively use `python tools/compare_frameplane_bench.py --reference p0-windows --candidate after/A-*.json after/B-*.json` for the checked-in #673 Windows A/B/C/E reference; unreported reference maxima use the published means and unreported commit data has no comparison. Unmeasured C/E rows are reported as N/A. Use `--host-cpu-from <directory>` to take only B host CPU from matching `--no-page-verify` diagnostic runs; all other B metrics use the verified runs. Results are comparable only on the same machine and comparable builds.
