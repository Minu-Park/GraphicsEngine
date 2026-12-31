# 3D rendering

### 3D

Organized picks retain a row and column across grid-size changes; a cropped or invalid sample hides the marker until it returns. In the Viewer, a click marks the exact selected source point, not the cursor position. The contrast marker does not intercept input and follows the last submitted camera through orbit, zoom and resize. The marker and readout follow the picked original row and column of the same Range resource only on submission. A queued frame does not change them; an invalid or cropped sample hides the marker and is unavailable until that sample returns. In an organized Surface3D, a finite isolated sample that belongs to no drawn triangle is also unavailable; its original row/column anchor stays so the marker returns when an incident triangle does. PointCloud3D still displays and picks those isolated valid points. The surface anchor lookup tests its adjacent quads using the same triangulation rule, without another vertex map. A different Range resource clears the previous selection. Direct mesh and scalar-image selections do not follow unrelated frames. A direct (unorganized) point-cloud pick is retired when a later frame of that cloud is submitted; unlike the former VTK viewer it does not keep a nearest original anchor across live frames. A range-derived cloud maps compact point IDs in both directions with the same renderer-independent, checked row-prefix and renderable-sample predicate as its geometry. The lookup borrows the original immutable range and does not need another per-point ID array. Range2D FirstFrame ranges pin the first valid observations, matching the 3D policy. Range-derived point-cloud auxiliary scalars use the independent Intensity/Confidence validity predicates, with invalid samples represented as NaN for coloring while their valid geometry is retained. Organized Range pick text includes valid original Confidence as well as Intensity and named measurements, rather than their rendered colors. Detailed picked auxiliary readouts, including direct point-cloud and surface fields, keep uncalibrated stored integer digits and Float64 round-trip precision. The field reader still determines validity and calculates calibrated values; their established formatting and compact labels are unchanged. Full Range2D Intensity and Confidence hover preserve the source Float32 values; compact zoom labels retain their shorter display precision. A scalar-image Surface3D cell that its coverage report marks Unavailable or Unknown is no vertex, belongs to no triangle and cannot be picked; without a report the finite-sample rule is unchanged, and the ordinary 2D preview does not change.

The Surface and Point Cloud readout includes the selected Range sample's original
RGB triplet when that frame carries RGB, not the rendered pixel color. A directly supplied point cloud also reports the original selected named scalar
when the submitted draw uses that field for color, together with its name.
A recolor refreshes an existing direct pick only when the new draw submits;
an absent field or colors that do not use a named scalar have no scalar readout.

The coordinates of a 3D readout use the length display unit of the active tab.
`Automatic` uses the unit of the source, as the 2D readout does. A source without a length unit shows
bare numbers, and pixel-grid X/Y stay pixels. Micrometres and nanometres have three decimals;
millimetres have three to six, so a 1 nm step is readable in every unit. A unit change updates the
text of the current pick.

A detailed 3D readout of a stored sample uses the same text as the 2D detailed readout: an integer
shows all its digits, also above 2^53, and a stored `double` shows the shortest text that reads back
as the same number. A stored `float` keeps nine significant digits. Calibrated coordinates and
auxiliary measurements keep their existing presentation policy, as do compact labels.

A caller can construct an oriented plane with `GraphicsReferencePlane::fromPointAndNormal(pointMm, normal)`
and call `GraphicsViewer::setRangeInspectionReferencePlane(plane)` after a calibrated Range pick in
the Viewer's 3D views (Surface or Point Cloud). Deviation is the perpendicular distance in the unit of the readout,
positive on the side the normal points towards. It uses the original calibrated XYZ, never the render origin,
camera, color, or raw depth count. The readout follows the picked source sample only when its frame is
submitted. Invalid or cropped samples, pixel-grid XY, and sources without a declared length unit do not
produce a plane deviation. The reference belongs to the picked Range resource; another source does not
inherit it. Pass `std::nullopt` to clear the reference. 2D views do not offer this inspection.
The calculation itself is renderer-independent,
available from `GraphicsEngine::RangeGeometry`, and requires no Qt or VTK.

In the 3D viewport, right-click **Set reference plane from 3 points**, then left-click three
visible calibrated Range samples on one displayed frame. The order sets the sign via the right-hand
rule from first-to-second towards first-to-third; reversing the last two points reverses the sign.
Masked, repeated, and collinear picks do not advance the selection. If a different frame submits before
the third point, start again (pause a live source to collect all three points). Incomplete reference picks
do not move an existing point marker. On success, the marker and readout select the third sample.
A previous plane remains
active until a replacement is complete or you choose **Clear reference plane**. **Cancel plane selection**
discards only the partial replacement. This does not fit an entire surface or hold a frame in memory.

`View3DBackend` hosts the RHI 3D renderer (`RhiViewerWidget` and `DrawCore` in `src/graphics/rhi/`) directly; the RHI viewer is the only 3D renderer. `RhiViewerWidget` owns drawing, camera state, interaction, reset-view state, picking and presentation completion. `GraphicsViewer` owns source selection and derived-build lifecycle, and `View3DBackend` forwards worker-packed payloads, status text and camera commands to it.

`RangeFrameGeometryBuilder` and the range geometry preparation code derive backend-neutral geometry from `RangeFrame` predicates (`hasPhysicalXY`, `hasUniformPhysicalXY`, `canDerivePointCloud`, `canDeriveSurface`). A `PixelGrid` `RangeFrame` is a Range2D source and a Surface3D height map via `heightMapXAt`/`heightMapYAt` (column/row + physical Z); it claims no physical X/Y, and physical calibration must agree with the declared coordinate mode. Range2D hover and analysis use physical X/Y when `hasPhysicalXY()` is true (UniformPhysical, ExplicitXY or AffinePhysical). Pixel aspect uses the absolute uniform Y/X pitch ratio or the affine row/column basis-vector length ratio; other modes use the existing unit aspect, and a negative uniform pitch is a reversed orientation with the same aspect ratio. Derived point-cloud views from these physical modes stay in the current renderer revision; they are not written back into `GraphicsFrame`. Original physical readout and analysis use the double-precision coordinate accessors; the existing Float32 `physicalXAt` / `physicalYAt` / `physicalZAt` accessors remain available for geometry output. The Range2D CPU Height Rainbow path evaluates calibrated Z in double precision for observed color bounds and color normalization (known units in mm, unspecified values bare), without changing original measurement or validity channels.

Range-surface preparation observes finite scalar ranges in cancellable chunks through the common `GraphicsFiniteRange.h` scan. The shared worker builds occupancy, row-major sample/point maps, triangles, calibrated coordinates, field-valid colors and scalar ranges using ordinary CPU vectors; direct mesh and cloud packs keep original point identities, while direct mesh and scalar Image Surface construction are packed on the same worker. Unchanged topology is shared read-only with the next build; changed topology never modifies the displayed maps. Range-derived surface and point-cloud payloads, directly supplied clouds and meshes, and scalar-image surfaces are packed into `ge::rhi::DrawPayload` on the derived-geometry worker, so the previous frame stays visible while packing runs and no vertex scan remains on the GUI thread at install. Packing observes cancellation and releases the prepared intermediates that only packing reads. A rendered scalar image keeps the immutable `GraphicsImage` as its source and exact double sample lookup; pickup and coloring read the original sample, including wide signed/unsigned Mono32 and finite float values.

GPU state is created and mutated only on the GUI thread. Surface and PointCloud payloads carry carried vertex bounds, the sample source and the inspection revision stamped at install. Unknown or non-finite positions are skipped while original sample indices stay intact. Camera preparation uses the real content extent, including microscopic content down to the 1e-8 half-extent floor (0.01 nm), with the former unit-extent fallback only for content with no extent. A requested hint selects perspective or parallel projection; unusable parts of a hint are replaced while valid values are kept. The look direction sets only the direction and `distanceScale` sets the distance, subject to the 1e15 scene-coordinate bound. A parallel fit uses the extents of the bounds along the axes of the displayed picture, after the camera orientation and the screen projection, so a turned file grid fits a narrow viewport. A perspective fit accounts for the viewport aspect ratio and bounds the near plane so microscopic content remains visible. Explicit camera clipping applies to the current bounds; subsequent bounds changes or depth motion refit depth planes without moving, reframing, or changing the projection mode of the camera. Orbit, pan, zoom, and reset operate through the shared `GraphicsCameraState` contract.

The viewport supports left-drag orbit, middle-drag or Shift-left-drag pan, Ctrl+left-drag spin, and wheel dolly. Orbit follows the existing azimuth/elevation directions, including a reflected source grid, and toolbar rotations use the same displayed directions. Spin rotates the camera orientation around the current view axis so the content follows the pointer in normal and reflected screen projections; it keeps the camera position, focal point and clipping range unchanged without refitting, including for nanometre content. The screen projection is a property of the source grid, not of the camera: `setScreenProjection()` rotates and mirrors only the displayed image while world coordinates, scalar values, picking and exports keep the original coordinate system. Projection changes never replace or refit the camera; `resetView()` fits the current bounds and re-applies the grid projection. While a loaded source remains, it keeps the hint of its established camera across mode switches so Reset returns to the same orientation; after `clearData()` the next source installs its own hint. A pixel or scalar-image grid is reflected because its rows already run downward; explicit XY grids use their finite non-collinear edge directions; uniform pitches use their sign. The normalized-device conjugation `M = D⁻¹·(S·R)·D` keeps the rotation rigid and square cells square at any aspect ratio, and is rebuilt for the current viewport on draw and resize. `GraphicsCameraState` carries no projection member, so camera state can be copied between views of the same grid with and without reflection.

Each click uses the source payload, viewport and camera projection from the last submitted frame. For a filled surface, the first visible face along that pixel's clipped depth segment supplies a source vertex, not an interpolated measurement. Masked holes and deeper layers do not select a value. When Surface back-face culling is enabled, a reversed face is neither drawn nor inspected. A reflected screen projection preserves the source face winding, and inspection uses the culling state of the submitted frame. Surface opacity zero hides both the surface and its pick targets when submitted. Point cloud opacity blends submitted points without writing depth and zero-opacity points cannot be picked. Point size is rounded to whole logical pixels and mapped to the framebuffer in each direction; spheres and point lighting are rendered by the RHI pipeline. Geometry payloads subtract a local render origin before packing Float32 vertices while inspection still reports the original samples. Organized Range Surface3D builds topology from the original grid and packs positions and RGB from its original sample IDs; auxiliary color fields also read the retained Range. Worker and synchronous preparation do not build intermediate compact XYZ or measurement arrays. Standalone materialized geometry remains a separate operation.

`DrawCore` uploads geometry above 32 MiB (`uploadPieceBytes`) over several frames, one piece per frame, so the GUI thread is not held for the whole upload. Smaller geometry is uploaded in the frame that first draws it.

- Until the last piece, the previous geometry stays visible with its own camera, screen projection and depth range, and picking reads it. Without previous geometry the view shows the background. The new geometry and its camera appear in one frame.
- Orbit, pan and zoom move both geometries. An explicit camera, a view reset and the screen projection apply to the new geometry only.
- Presentation completion, `renderFinished` and the rendered count wait for the frame that draws the new geometry. Large frames therefore complete some display frames later than their upload time alone. Live pacing follows this completion.
- When newer geometry of the same kind arrives, the running upload finishes and is shown first; only the newest one waits behind it. A change between points and triangles, a clear, or hiding the geometry stops the upload. A hidden widget pauses it.
- During the upload, GPU buffers exist for both geometries, and the payloads of the shown, uploaded and waiting geometry stay in memory.

The point-cloud view applies the shared opacity setting without re-uploading positions. A submitted frame with zero opacity contributes no pixels and cannot be picked; a queued opacity change does not change inspection of the previous visible frame.

When the file I/O add-on is enabled (`GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS`), VTK is compiled only into the private file-codec target for the additional formats listed in [file-io](file-io.md#file-io). It is not linked into or required by the RHI renderer, and disabling the add-on produces a Viewer with no VTK dependency. Mesh projection is always VTK-free.

### Colors and appearance

`ScalarFieldChoice` selects the quantity: height, intensity, confidence or, with `ScalarFieldSource::Scalar`, the scalar
field with the name in `scalarField`. Without a name a Range in 2D shows its selected channel, and points show their first
field. `resolveColorSource()` selects RGB, a scalar field or height for every view. When the selected quantity
is missing, an explicit Original or Rainbow choice draws the black invalid-data color, and
Automatic takes another available one. A vertex whose scalar is not a number is black too; an
infinite scalar takes the end color of the ramp.

A scalar-image Surface3D has its pixel values, not the named fields of a Range shown previously.
Explicit Rainbow with a named scalar is unavailable, as is Confidence unless the image reports
Confidence content or, without reported content, its single channel declares that role. Height and
unnamed Scalar remain the height/pixel choices; Automatic falls back to that image's own pixel range.
Explicit Intensity uses its own Intensity range when the selected image or its exact single-channel
source reports Intensity content, or the selected stored channel declares that role. Conflicting
reports and other declared channel roles or content (for example Confidence, coordinates,
Disparity, DisparityError or Luma) make explicit Intensity unavailable. A compound source's content
is not assigned to an individual channel. The historical Intensity alias remains for ordinary
unreported monochrome/grayscale values and still uses Scalar bounds, including FirstFrame.
Other non-height pixel choices retain their existing Scalar range. Automatic does not change to the
Intensity range, and an unavailable explicit quantity does not pin a pixel range in its place.

- **Range.** `FrameAuto` spans the finite values of the shown frame. `FirstFrame` keeps the range of
  the first frame with values until the color settings change or the view is cleared. Surface and
  Point Cloud have their own, and so do each quantity and each named scalar field that is shown. A frame
  without the selected quantity therefore does not change its range: the colors are the same when the
  quantity returns. Numbers with another meaning are another quantity, also under the same name: another
  unit, codes instead of calibrated values, or codes of another type or bit count. `sameMeasurementScale()`
  decides this as it does for the [comparison of results](analysis.md); a changed display name does not matter.
  `Fixed` uses the configured range of the quantity, which all named scalar fields share. The 2D Range view
  follows the same rules.
- **Empty direct measurements.** An accepted zero-point cloud or a surface with no triangles clears
  the drawn geometry and inspection, reports the actual point/triangle counts, and installs a blank
  render revision. For the same qualified source and resource, its camera, established view and
  FirstFrame ranges remain available to the next drawable measurement; an explicit Reset while
  empty fits the next drawable bounds. A different resource, an explicit Clear or a failed draw
  does not inherit this empty-measurement preservation. This does not make an invalid derived
  image or Range surface into a successful direct measurement.
- **Surface.** Flat shading lights each triangle, Gouraud each vertex and Phong each pixel. Edges
  are drawn over the surface in the edge color. Wireframe draws only the lines, in the mapped colors,
  and takes precedence over edges. Both need `QRhi::NonFillPolygonMode`; a device without it draws
  the filled surface only. A click in a wireframe selects a vertex of a drawn triangle within 1 % of the
  viewport diagonal, and nothing inside a face or on a line far from a vertex. The vertex closest to the
  click wins; of those that share a pixel, the front one.
- **Point cloud.** `renderPointsAsSpheres` cuts each point to a disc and lights it as a sphere. Picking
  uses the same disc.
- **Opacity.** Values between 0 and 1 blend without writing depth. Zero draws nothing and offers no
  pick target.

A color, opacity, edge or shading change redraws without packing or uploading positions. Scalars other
than height are a separate buffer of one Float32 per vertex, and only the selected field is packed. The
derived-geometry worker packs it with the geometry of a new frame. Selecting another field packs and
uploads that field on the GUI thread for the geometry already shown. The range minimum reaches the shader in two
parts, so a narrow range far from zero, such as 1000.00001 to 1001.00001, keeps its colors. Auxiliary scalar
Rainbow ranges (automatic, fixed and FirstFrame) are found and applied in `double`, using exact 64-bit integers, and
each vertex stores only its Float32 position in the color table; the original observed range stays separate from that
display representation and readouts keep the source values. The positions belong to one range, so a change of the range
settings packs the shown field again. New frames cost the GUI thread nothing: the worker gets the Fixed or pinned
FirstFrame range with the request.

Direct clouds and meshes may contain non-finite positions. Their valid points are drawn, and triangles
that touch an invalid vertex are left out.

`GraphicsRhiDrawCoreTests` covers the production `DrawCore` through an offscreen QRhi device (Metal on macOS, D3D11 on Windows with `QSG_RHI_PREFER_SOFTWARE_RENDERER=1` selecting WARP or the explicitly selected adapter, Vulkan on Linux), drawing into an RGBA8 texture with a DepthStencil buffer, submitting with `didSubmit()`, and comparing pixels and inspection results against independent fixtures. It covers colors and appearance, masked range auxiliary fields, large-offset Fixed and FirstFrame ranges against a double-precision color oracle, occlusion, picking for every payload kind, exact Mono16/Mono32 scalar-image values, invalid scalar-image storage, staged frames, projection, culling, point size and opacity, upload replacement, cancellation, camera rejection, and an independent serial oracle for prepared range-surface topology and positions. When no usable device exists the test skips with the reason unless `GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE=1` (or `GRAPHICSENGINE_TEST_REQUIRE_NATIVE=1`) requires one.

The widget and presentation probe is `GeNativeViewerValueProbe`. Build with `GRAPHICSENGINE_BUILD_TESTS=ON` and `GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY=ON`, then run `ctest --test-dir <build> -L native-display --output-on-failure` on a real native desktop (cocoa on macOS, windows on Windows, xcb/Wayland on Linux). It exercises actual Metal/D3D11/Vulkan widget rendering, camera gestures, picking and readouts, detach/attach rendering, hidden/minimized/covered presentation states, diagnostics and lifecycle outcomes. On Windows a probe still running after `GE_TEST_STALL_SECONDS` (70 s in CTest, below its 90 s timeout) writes all thread stacks to stderr between `STALL_STACKS process` and `STALL_STACKS end`; keep that output with the report.
