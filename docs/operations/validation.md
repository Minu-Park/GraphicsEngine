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


### Memory checks

The `ge-memory` preset builds the headless tree on Linux with AddressSanitizer, which includes its
leak check, and UndefinedBehaviorSanitizer. Any finding fails the test that caused it:

```sh
cmake --preset ge-memory
cmake --build --preset ge-memory
ctest --preset ge-memory
```

It runs every headless test except `GraphicsEngineEmbeddedPluginSdkTest`, which only builds and
installs a package. The hosted Linux lane runs the same preset. The checks see only code that these
tests run: nothing of Qt, the Viewer or its renderer. They do not look for data races or for reads
of uninitialized memory. A test that replaces the global `operator new` must also replace its
`std::nothrow` forms, because those of AddressSanitizer do not call the replacement.


### Native RHI display probe and draw-core tests (explicit opt-in)

The RHI Viewer is the only 3D renderer. `GeNativeViewerValueProbe` drives the
actual product Viewer on Metal (macOS), D3D11 (Windows) or Vulkan (Linux). It is
registered with the `native-display` label only when the build enables
`GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY=ON` (with tests, the renderer and the
DEFAULT profile). Run it on a real native desktop:

```text
ctest --test-dir <build> -L native-display --output-on-failure
```

The probe covers native file open/save capability,
submitted scalar-image and derived-range reads, live detach/attach, clip-depth
refits, large range offsets, direct geometry picking and the color/display
settings. It requires a real exposed window and never treats a skipped or
unexposed case as a pass: a missing native API or failed exposure fails the run.
The hosted Windows lane uses the pinned Qt 6.12 MSVC kit on explicitly selected
D3D11 WARP (`QSG_RHI_PREFER_SOFTWARE_RENDERER=1`). It establishes
software-rasterizer API behavior, not hardware qualification. No hosted lane runs
the probe on Linux.

`GraphicsRhiDrawCoreTests` exercises the same production `RhiDrawCore` without a
widget or exposed window. It creates an offscreen QRhi device (Metal on macOS,
D3D11 on Windows, Vulkan on Linux), draws into an RGBA8 texture with a
DepthStencil buffer at the widget's default sample count, calls `didSubmit()` as
the host does, and reads pixels back. It is registered in every RHI test build
regardless of `GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY`. Its rows cover
occlusion order, submitted-frame picking for mesh, point-cloud, calibrated Range
and scalar-image sources, logical point size, opacity, back-face culling, screen
projection, graphics reset, upload replacement/cancellation, worker packing,
surface appearance and the unit readout. Set
`GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE=1` (or the existing
`GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1`) to turn a missing device into a failure
instead of a skip; the Windows lane sets it. `QT_QPA_PLATFORM=offscreen`
is only the Qt platform; QRhi still uses the real graphics API. On Linux that
platform cannot create a Vulkan instance, so the test switches to `xcb` when
`DISPLAY` is set, for example under `xvfb-run`; it opens no window. Edges and
wireframe require `QRhi::NonFillPolygonMode`; `surfaceAppearance` fails instead
of skipping when that feature is unavailable, and the hosted lane requires its passing
witness.

The Workbench surface pixel probe exercises the product `RhiViewerWidget` in an
exposed native window:

```text
QT_QPA_PLATFORM=cocoa ./build/workbench/workbench/GeWorkbench --verify-pixels surface --quit-after-ms 25000
xvfb-run -a -s '-screen 0 1280x1024x24 -nolisten tcp' \
  ./build/workbench/workbench/GeWorkbench --verify-pixels surface --quit-after-ms 25000
```

It rejects blank and stale framebuffers, verifies three spread calibrated
readouts (row/column and X/Y/Z within the readout rounding, and not matching the
other fixture revision's Z) against the committed RangeFrame, and verifies the
fixture's exact 3529-point/6788-triangle topology through the CPU range geometry
builder. `ctest -L native` in the Workbench build runs the merged RHI draw, pick,
PixelGrid and signed/unsigned Mono32 checks described in the
[Workbench instructions](../../workbench/README.md).

Failure behavior is deliberate and never a silent pass:

- Opt-in unset or empty: `GeNativeViewerValueProbe` is not registered; the rest
  of the CTest suite is unaffected.
- Missing RHI device with `GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE=1`:
  `GraphicsRhiDrawCoreTests` fails instead of skipping.
- Missing native QPA, failed window exposure, wrong backend or failed pixel
  readback: the native probe and Workbench surface probe fail.
- Hosted Windows uses pinned Qt 6.12 archives and the locked VTK/TIFF codec
  prefix without its older Qt winning at runtime. The lane script verifies archive hashes, the required test roster, the exact
  materialized candidate tree and the selected adapter log.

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
snapshots and repeated first-3D/hide/show/clear transitions on the same 3D view.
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
`GraphicsEnginePlotViewWidgetTests::histogramXAxisHoverColorsTextAndLeavesOtherPlotsUnchanged`
checks the rendered hover panel, cursor, bin popup, leave/reset, and non-Histogram
behavior. Set `GRAPHICSENGINE_TEST_CAPTURE_DIR` to retain native widget captures
from this test and `modeChromeReflectsScalarCapabilityAndClearsStaleChoices`.
Override the offscreen test environment with `QT_QPA_PLATFORM=windows`, `cocoa`
or `xcb` when invoking the executables directly for native-platform evidence.
Widget captures do not by themselves establish desktop-compositor or GPU
acceptance.

For MSVC AddressSanitizer validation, configure a separate Release tree with
`CMAKE_C_FLAGS=/fsanitize=address`, `CMAKE_CXX_FLAGS=/fsanitize=address` and
`CMAKE_EXE_LINKER_FLAGS=/INCREMENTAL:NO`. Build and run native-layout validation,
Qt-adapter and frame-contract tests with the matching compiler ASan runtime on
PATH. Record the exact suites; do not describe a targeted ASan run as a full
ASan/UBSan/TSan or cross-platform matrix.

Run `git diff --check`, the smallest focused tests, and the full configured suite for shared contracts. State separately whether native-window presentation, packaged runtime dependencies, and hardware-driven input were validated.

`GraphicsRhiDrawCoreTests` covers the production draw core's offscreen pixel
output and lifecycle on synthetic QRhi targets, including surface appearance,
picking, upload replacement and worker packing. Actual native-window execution,
GPU/device performance, physical display scan-out and hardware qualification
remain distinct from those offscreen metadata and lifecycle checks and must be
measured on the native display.
