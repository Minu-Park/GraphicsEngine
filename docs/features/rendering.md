# VTK and 3D rendering

### 3D

Organized picks retain a row and column across grid-size changes; a cropped or invalid sample hides the marker until it returns. In the native Viewer, a click marks the exact selected source point, not the cursor position. The contrast marker does not intercept input and follows the last submitted camera through orbit, zoom and resize. The marker and readout follow the picked original row and column of the same Range resource only on submission. A queued frame does not change them; an invalid or cropped sample hides the marker and is unavailable until that sample returns. A different Range resource clears the previous selection. Direct cloud, mesh and scalar-image selections do not follow unrelated frames. A range-derived cloud maps compact point IDs in both directions with the same renderer-independent, checked row-prefix and renderable-sample predicate as its geometry. The lookup borrows the original immutable range and does not need another per-point ID array. `SurfaceRenderPath::rangeGridSize()` exposes the current grid dimensions for this lookup. Range2D FirstFrame ranges pin the first valid observations, matching the 3D policy. Range-derived point-cloud auxiliary scalars use the independent Intensity/Confidence validity predicates, with invalid samples represented as NaN for coloring while their valid geometry is retained.

The native Surface and Point Cloud readout includes the selected Range sample's original
RGB triplet when that frame carries RGB, not the rendered pixel color.

The coordinates of a 3D readout, native or VTK, use the length display unit of the active tab.
`Automatic` uses the unit of the source, as the 2D readout does. A source without a length unit shows
bare numbers, and pixel-grid X/Y stay pixels. Micrometres and nanometres have three decimals;
millimetres have three to six, so a 1 nm step is readable in every unit. A unit change updates the
text of the current pick.

A caller can construct an oriented plane with `GraphicsReferencePlane::fromPointAndNormal(pointMm, normal)`
and call `GraphicsViewer::setRangeInspectionReferencePlane(plane)` after a calibrated Range pick in the
native Viewer (Surface or Point Cloud). Deviation is the perpendicular distance in the unit of the readout,
positive on the side the normal points towards. It uses the original calibrated XYZ, never the render origin,
camera, color, or raw depth count. The readout follows the picked source sample only when its frame is
submitted. Invalid or cropped samples, pixel-grid XY, and sources without a declared length unit do not
produce a plane deviation. The reference belongs to the picked Range resource; another source does not
inherit it. Pass `std::nullopt` to clear the reference. Legacy VTK and 2D views do not offer this inspection;
standard renderer selection and file I/O are unchanged. The calculation itself is renderer-independent,
available from the RangeGeometry SDK, and requires no Qt or VTK.

In the native 3D viewport, right-click **Set reference plane from 3 points**, then left-click three
visible calibrated Range samples on one displayed frame. The order sets the sign via the right-hand
rule from first-to-second towards first-to-third; reversing the last two points reverses the sign.
Masked, repeated, and collinear picks do not advance the selection. If a different frame submits before
the third point, start again (pause a live source to collect all three points). Incomplete reference picks
do not move an existing point marker. On success, the marker and readout select the third sample.
A previous plane remains
active until a replacement is complete or you choose **Clear reference plane**. **Cancel plane selection**
discards only the partial replacement. This does not fit an entire surface or hold a frame in memory.


`View3DBackend` hosts the selected 3D renderer; `VtkViewWidget` owns the VTK renderer, actors, interaction, reset-view state, and completion. `RangeFrameGeometryBuilder`, `RangeSurfaceGeometry`, `SurfaceRenderPath`, and `PointCloudRenderPath` derive backend-native geometry from `RangeFrame` predicates (`hasPhysicalXY`, `hasUniformPhysicalXY`, `canDerivePointCloud`, `canDeriveSurface`). Both render paths share Rainbow lookup and Fixed/FirstFrame/per-frame range policy in `graphics/vtk/VtkScalarColorMapping.h`. CPU Surface preparation observes finite scalar ranges in cancellable chunks through the common `GraphicsFiniteRange.h` scan; GUI binding consumes those observations without another full-grid scan. `SurfaceRenderPath` keeps VTK's automatic vertex-buffer shift/scale; `PointCloudRenderPath` applies it only while `PointCloudRenderOptions::recenterCoordinates` is on, and rebinds its owned coordinates on each switch because VTK keeps a buffer's last shift/scale after the method is disabled. A `PixelGrid` `RangeFrame` is a Range2D source and a Surface3D height map via `heightMapXAt`/`heightMapYAt` (column/row + physical Z); `xScale` is not a pixel pitch. Range2D hover and analysis use physical X/Y when `hasPhysicalXY()` is true (UniformPhysical or ExplicitXY). Pixel aspect still uses UniformPhysical pitch only. Derived point-cloud views from UniformPhysical/ExplicitXY stay in the current renderer revision; they are not written back into `GraphicsFrame`. Physical sample coordinates are `physicalXAt` / `physicalYAt` / `physicalZAt`.

Surface and PointCloud cell storage uses signed 32-bit offsets/connectivity when both the point count and connectivity length fit, and 64-bit storage otherwise. `VtkCellStorage.h` centralizes index-width selection; direct mesh/cloud builders fill their final VTK arrays directly, while range surfaces bind prepared CPU arrays; direct meshes retain no legacy cell staging vector and clouds retain no duplicate identity-index vector. This changes representation only: all coordinates, scalars, point IDs, triangle order, invalid gaps and picking identities remain exact. The renderer-neutral range surface builder prepares occupancy, row-major sample/point maps, triangles, calibrated coordinates, field-valid colors and scalar ranges using ordinary CPU vectors on the shared worker. `RangeSurfaceGeometry` supplies VTK's index types to that builder; the native data path does not include VTK. A renderer that inspects source values uses the sample map with its retained original range, not coordinates transformed for display. The scalar-image surface remains a separate double-precision pixel/value path. Unchanged topology is shared read-only with the next build; changed topology never modifies the displayed maps. GUI `SurfaceRenderPath::setPreparedRange()` binds those vectors to external VTK arrays without a copy. Direct `setRangeFrame()` consumers run the same builder synchronously and can reuse their exclusive coordinate capacities. VTK mutation, bounds/render and camera changes remain on the GUI thread. Direct mesh and scalar Image Surface construction are still synchronous; this is not spatial chunking or LOD.


Scalar Image Surface prepares pixel topology and exact double source-sample lookup without renderer types. The VTK path binds that topology and fills its double arrays without changing the original sample, including wide signed/unsigned Mono32 and finite float values.

### Colors and appearance

This section describes the native Viewer. `resolveColorSource()` selects RGB, a scalar field or height for every view. When the selected
quantity is missing, an explicit Original or Rainbow choice draws the black invalid-data color, and
Automatic takes another available one. A vertex whose scalar is not a number is black too; an
infinite scalar takes the end color of the ramp.

- **Range.** `FrameAuto` spans the finite values of the shown frame. `FirstFrame` keeps the range of
  the first frame with values until the color settings change or the view is cleared; Surface and
  Point Cloud, and each quantity, have their own. `Fixed` uses the configured range of the quantity.
- **Surface.** Flat shading lights each triangle, Gouraud each vertex and Phong each pixel. Edges
  are drawn over the surface in the edge color. Wireframe draws only the lines, in the mapped colors,
  and takes precedence over edges. Both need `QRhi::NonFillPolygonMode`; a device without it draws
  the filled surface only.
- **Point cloud.** `renderPointsAsSpheres` cuts each point to a disc and lights it as a sphere. Picking
  uses the same disc.
- **Opacity.** Values between 0 and 1 blend without writing depth. Zero draws nothing and offers no
  pick target.

A color, opacity, edge or shading change redraws without packing or uploading positions. Scalars other
than height are a separate buffer of one Float32 per vertex, and only the selected field is packed. The
derived-geometry worker packs it with the geometry of a new frame. Selecting another field packs and
uploads that field on the GUI thread for the geometry already shown.

Direct clouds and meshes may contain non-finite positions. Their valid points are drawn, and triangles
that touch an invalid vertex are left out.

### VTK and OpenGL

- Install the default surface format before visible widgets.
- Keep every VTK widget and renderer mutation on the GUI thread.
- Do not add another retained point/cell array without measuring peak bytes.
- Verify reset view, interaction, Surface3D, PointCloud3D, and teardown with a real native window.

### Experimental native Viewer

When explicitly built with `GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER`, the
existing Viewer builds the RHI 3D widget, not the legacy VTK/OpenGL widget. The
RHI target has no VTK include or link requirements. Standard Open/Save, including
native GFD, does not depend on VTK. Set
`GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=OFF` with the RHI-only renderer to build
without VTK. GE mesh projection in this Viewer is already VTK-free. When the
add-on is enabled, its existing codecs compile separately in the private
`GraphicsEngineVtkFileCodecs` target and the same Viewer offers the additional
[file formats](file-io.md#file-io). The resulting Viewer binary links the add-on
and its VTK dependencies, but the RHI target is unchanged. It is a build choice,
not a separately installed or runtime-loaded plugin, and does not choose the
active renderer. The normal build retains its existing VTK renderer and file
add-on defaults. Use `GeNativeViewerValueProbe` in an RHI build with a native
display; keep the legacy variant for its routing and widget tests.

To include the product probe in CTest, explicitly configure an RHI-enabled Viewer with `GRAPHICSENGINE_BUILD_TESTS=ON` and `GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY=ON`. Run `ctest --test-dir <build> -L native-display --output-on-failure` on a real native desktop. This opts into actual RHI (Metal/D3D11/Vulkan), not offscreen, a fallback, or a skipped test. The standard VTK-only test roster is unchanged.

On Windows, a probe that still runs after `GE_TEST_STALL_SECONDS` (70 s in CTest, below its 90 s limit) writes the stacks of all its threads to stderr, between `STALL_STACKS process` and `STALL_STACKS end`. `--output-on-failure` puts them in the log. Set the variable yourself when you run the executable directly. Keep the output with the report, because the limit then ends the process.

`GraphicsRhiDrawCoreTests` covers the same production `DrawCore` without a widget or exposed window. It creates an offscreen QRhi device (Metal on macOS, D3D11 on Windows with `QSG_RHI_PREFER_SOFTWARE_RENDERER=1` selecting WARP, Vulkan on Linux), draws into an RGBA8 texture with a DepthStencil buffer at the widget's default sample count, calls `didSubmit()` as the host does, and reads the pixels back. It is registered in every RHI-enabled test build regardless of `GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY`, and checks occlusion order, submitted-frame picking for mesh, point-cloud, calibrated Range and scalar-image sources, logical point size, opacity, back-face culling, screen projection, graphics reset, and refused cameras. `QT_QPA_PLATFORM=offscreen` is only the Qt platform; QRhi still uses the real graphics API, so this complements the exposed-window probe above rather than replacing it. When no usable device exists the test skips with the reason, unless `GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE=1` (or the existing `GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1` gate) requires one, which turns that skip into a failure.

The preview supports left-drag orbit, middle-drag or Shift-left-drag pan, and wheel dolly through the existing camera and screen-projection contract. Orbit follows the legacy azimuth and elevation directions, including a reflected grid; mouse modifiers and wheel behavior are unchanged. An explicit resource view hint selects perspective or parallel projection for the initial native camera; without a hint the native preview retains its existing parallel initial view. An unusable part of a hint (a non-finite or zero look direction, a non-finite, zero or parallel view-up, or a distance scale that is non-finite or would move the camera beyond 1e15 scene units) is replaced with a usable one, while valid values are kept. The look direction sets only the direction; `distanceScale` sets the distance. The VTK Viewer applies the same distance limit and also keeps the fitted distance then. A perspective fit accounts for the viewport aspect ratio. Surface normals, the view matrix and orbit use double precision without an absolute length threshold, because a sample pitch of 1 nm is 1e-6 in the millimetre scene. The initial fit uses the real content extent down to a 1e-8 half-extent floor (0.01 nm), ten times the smallest near plane and parallel scale that `DrawCore::setCamera` accepts, with the former unit extent retained only for content with no extent, so microscopic data fills the viewport in both projections. A click uses the source payload, viewport and camera projection from the same last submitted frame, including perspective. The first visible face along that pixel's clipped depth segment supplies a source vertex, not an interpolated measurement. Masked holes and deeper layers do not select a value. When Surface back-face culling is enabled, a reversed face is neither drawn nor inspected. A reflected screen projection preserves the source face winding, and inspection uses the culling state of the submitted frame. Surface opacity zero hides both the native surface and its pick targets when submitted. Range-derived geometry subtracts its local origin from calibrated double coordinates before packing Float32 vertices; inspection still reads the original sample. Explicit camera clipping applies to the current bounds. When the Viewer refits perspective depth planes against the content, it also bounds the near plane from below at one thousandth of the far plane, preserving depth resolution when the eye is inside the content bounds. An eye outside the bounds lowers that limit to half the smallest depth visible content can have, so no content in front of it is clipped; parallel depth planes are unchanged. When a subsequent frame changes those bounds, the Viewer refits depth planes without moving, reframing, or changing the projection mode of the camera. Orbit and perspective dolly also refit depth against the moved camera. Applying an explicit camera state, panning in the screen plane, or changing parallel zoom alone does not refit it. This is a CPU scan, not a guarantee of latency on large frames; unsupported VTK gestures and cross-platform graphics-backend qualification are separate parity work.

Range-derived Surface and PointCloud payloads for the RHI backend are packed on the same derived-geometry worker that builds the geometry, so the previous frame stays visible while packing runs and no vertex scan remains on the GUI thread at install. Direct mesh, direct point cloud, scalar image and `setRangeFrame` preparation stay synchronous.

`DrawCore` uploads geometry above 32 MiB (`uploadPieceBytes`) over several frames, one piece per frame, so the GUI thread is not held for the whole upload. Smaller geometry is uploaded in the frame that first draws it.

- Until the last piece, the previous geometry stays visible with its own camera, screen projection and depth range, and picking reads it. Without previous geometry the view shows the background. The new geometry and its camera appear in one frame.
- Orbit, pan and zoom move both geometries. An explicit camera, a view reset and the screen projection apply to the new geometry only.
- Presentation completion, `renderFinished` and the rendered count wait for the frame that draws the new geometry. Large frames therefore complete some display frames later than their upload time alone. Live pacing follows this completion.
- When newer geometry of the same kind arrives, the running upload finishes and is shown first; only the newest one waits behind it. A change between points and triangles, a clear, or hiding the geometry stops the upload. A hidden widget pauses it.
- During the upload, GPU buffers exist for both geometries, and the payloads of the shown, uploaded and waiting geometry stay in memory.

The native Point cloud view applies the shared opacity setting without re-uploading
positions. Translucent points blend over the view without writing depth. When a
zero-opacity frame has been submitted, it contributes no pixels and cannot be picked;
a queued opacity change does not change inspection of the previous visible frame.

Point size is rounded to whole logical pixels, as for the VTK view, then mapped
to the actual framebuffer in each direction. When the point primitive cannot
draw the requested footprint, the native backend draws an instanced quad with the
same point buffer and depth. A size change does not repack geometry. Picking
uses the drawn footprint and original source of the last submitted draw, not
the newly requested size or a wider VTK picker tolerance.

For both choices in one binary, build with `GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER=ON` (instead of the native-only option). Launch the application with `GRAPHICSENGINE_VIEWER_BACKEND=rhi` to select the RHI path. An unset value or `vtk` keeps the existing VTK default; a bad value warns and selects VTK. The chosen backend is logged and captured before Viewer surface setup, so restart to switch. Before creating a window, hosts can use `GraphicsViewer::requiresOpenGLWidgetComposition()` to decide whether the selected Viewer needs a Qt OpenGL widget compositor. The query uses the same startup choice and fallback as the Viewer and does not describe any other host widget.

No second 3D renderer is created, and a failed native GPU setup is not silently redirected to VTK. A dual build links VTK for the legacy renderer even when the file add-on is disabled. Use the RHI-only build with the file add-on disabled to avoid VTK entirely.

The Windows VTK fixture requires a desktop OpenGL 3.2+ context. If Qt auto-selection falls back to an older software context, set `QT_OPENGL=desktop` only for that test process and verify the real context. This does not change the Viewer’s selector or the application’s default environment.
