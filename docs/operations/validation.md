# Validation and focused regression coverage

## Test environment

On Windows, CTest supplies the system Fonts directory to Qt's offscreen plugin when
`QT_QPA_FONTDIR` was not explicitly set at configure time. Without discoverable fonts,
Qt 6.12 can use incorrect text metrics and report spurious horizontal-scroll failures.
An explicit `QT_QPA_FONTDIR` remains under the runner's control. This affects only the
test environment; native application font selection is unchanged.


## Headless backend and frame-plane checks

The headless `GraphicsEngineBackendTests` cover injected adaptive budgets, the supported
production shared allocation path and agreement between `GraphicsEngine::adaptiveSupport()`
and that path. The opt-in `GRAPHICSENGINE_TEST_NATIVE_BUDGET=1` native sampler smoke and the
`GRAPHICSENGINE_TEST_LARGE_MEMORY=1` real-mapping smoke in `GraphicsEngineFramePlaneTests` are
the Windows evidence for `Supported`; run both at a candidate before a consumer activates Adaptive. The same variable
enables `gfdLargeFramesKeepTheirValues` in `GraphicsEngineSceneFileLoaderTests`, which saves and
loads real GFD arrays up to 2 GiB and above; it needs about 5 GiB of memory and 2.2 GiB of
temporary disk. On Linux, run the backing-store exhaustion case in a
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
needs the VTK widget, uses the same opt-in gate and is likewise skipped by default; run it by
invoking that executable directly with the same environment (for example
`QT_QPA_PLATFORM=cocoa GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1` on macOS). Before
rendering, both it and the three VTK slots verify the actual
`QVTKOpenGLNativeWidget` context is desktop OpenGL 3.2 or newer, so under
`GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1` a non-qualifying driver (for example an
RDP session offering only GL 3.0) fails promptly with the context diagnostics
instead of hanging in render/grab waits; every wait in the slot is bounded by
a finite timeout. For the RHI Viewer, the same sequence is checked by
`detachedRangeDrawsAfterDetachNewFrameAndAttachBack` in the
[native product probe](../features/rendering.md#experimental-native-viewer). The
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
in an enclosing workspace, `build` standalone), and restore the shell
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
