# GraphicsEngine Development Guide

## Read Order

1. Read `../AGENTS.md`.
2. Read `GRAPHICS_ENGINE_STRUCTURE.md` for ownership and routing.
3. Inspect the public contract, owning backend, and focused tests for the change.

## Configure, Build, and Test

Multi-config generators:

```text
cmake -S . -B build -DGRAPHICSENGINE_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Single-config generators must also set `-DCMAKE_BUILD_TYPE=Release`. Use `CMAKE_PREFIX_PATH`, `Qt6_DIR`, and `VTK_DIR` to select compatible dependency installations. OpenMP is required by the current target.

Focused test targets are:

- `GraphicsEngineImageValidationTests`
- `GraphicsEngineImageFileWriterTests`
- `GraphicsEngineFrameRoutingTests`
- `GraphicsEngineSaveFormatPlanTests`
- `GraphicsEngineSceneFileLoaderTests`
- `GraphicsEngineImageViewBackendRoiTests`
- `GraphicsEngineRenderOptionsTests`
- `GraphicsEngineSettingsPanelTests`
- `GraphicsEnginePlotViewWidgetTests`
- `GraphicsEngineAnalysisPanelManagerTests`
- `GraphicsEngineVtkViewWidgetTests`

`GraphicsEngineLiveHarness` is a manual live-frame window built with these tests. It is not part of `ctest`.

Use `QT_QPA_PLATFORM=offscreen` for non-interactive widget tests. A passing offscreen suite does not establish native OpenGL composition, GPU-driver behavior, or visual acceptance.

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

### Scene Routing

- Use Snapshot unless a producer intentionally specifies Patch Set/Keep/Clear semantics.
- Reject stale route generations without clearing the currently visible scene.
- Preserve explicit user display-mode selection while a same-kind stream continues.
- Test mixed ColorImage, RangeFrame, PointCloud, and SurfaceMesh cohorts.

### Live Presentation

- `Ordered` preserves admitted frames with one pending slot and backpressure.
- `LatestOnly` coalesces pending input and is valid only when newest-frame latency is the explicit policy.
- `Strict` waits for paint/render completion for non-GUI callers. A GUI-thread call applies directly and returns without waiting on its own event loop; use `whenPresentationFinished()` when an explicit GUI-thread completion callback is required.
- Call `beginPresentationShutdown()` before destroying a route that can have blocked producers.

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

### File Loading

- Keep decoding off the GUI thread and reject stale completion.
- Preserve mesh topology and range invalid samples.
- Bound text/raster input size before allocation.
- Report errors through the caller-owned diagnostic path, not a native modal window.

## Performance Evidence

For a hot-path change, record the input dimensions and payload bytes, configuration, hardware, thread count, allocation count or peak bytes, conversion time, GUI apply time, render time, queue depth, and p50/p95 latency. Compare 2D-only, Range2D, Surface3D, and PointCloud3D where relevant. A faster microbenchmark is not enough if it increases GUI stalls, memory, or acquisition interference.

## Completion Gate

Run `git diff --check`, the smallest focused tests, and the full configured suite for shared contracts. State separately whether native-window presentation, packaged runtime dependencies, and hardware-driven input were validated.
