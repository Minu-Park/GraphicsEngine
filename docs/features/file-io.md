# File loading, saving and native scalar data

## Scene codec contract

- `GraphicsSceneFileIO::writeGraphicsFrame/readGraphicsFrame` encode native resources,
  registration, units, views and provenance through caller-owned binary devices.
  File save/load uses the same codec. Readers require a non-sequential device so
  remaining bytes can be checked before payload allocation; consumers own complete
  message limits, transport, device lifetime and publication. Without an explicit
  backing owner, decoded storage has no dependency on the source buffers. With a
  backing owner and QBuffer, aligned image pixels retain a view into that span;
  unaligned typed samples and all vector payloads use owned storage. Consumers
  must keep the span valid and never recycle or modify published retained views.
  An optional neutral `StorageResolver` can supply independently owned,
  aligned image or sample-array spans when reading a QBuffer; a resolved sample
  array must satisfy alignof(T) or the read fails. The consumer validates its
  external references and publication lifetime; the module owns neither IPC nor
  slot reuse.
  File encoding and default decoding retain their existing storage contract.


### File I/O

**GFD is the native GE format and the default 3D scene save.** The Viewer can open
and save GFD without VTK. Other VTK-independent inputs are XYZ point clouds,
recognized range CSV, PGM/PNM depth, native TIFF, and PNG/JPEG/BMP/WebP images
for the Qt readers present in the runtime. The existing image writers remain
available. An image's supported suffix does not guarantee that its payload can
be decoded. Ordinary PNG image input does not require the depth PNG decoder.

The optional VTK file I/O add-on is selected at build time with
`GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS`. It extends Open with STL, PLY, OBJ
and VTP geometry plus VTI/VTS organized range, and enables explicit PNG depth
import. It extends Save with the existing PLY, VTP, VTI and VTS choices when
the active resource supports them. PLY reading and writing are native: the
reader accepts ASCII and binary little/big-endian bodies, float32/float64 and
integer coordinates without narrowing them before the frame conversion,
vertex color, normals, scalar point properties, polygon faces triangulated
through the shared topology path, and a `comment PlaygroundCoordinateUnit`
unit hint. Every element, property and list count, and every face index, is
checked against the remaining body bytes before allocating. Neither enabling
the add-on nor removing it selects a renderer or hides the standard Open/Save
operations. Formats absent from the build are not listed
by the relevant chooser and a manually entered unavailable format is not written.

Image and scene writers return `GraphicsFileSaveResult`, including the actual
destination when a default extension was added. `GraphicsFileIOUtilities` owns
default-extension handling and atomic publication of completed staging files
through `QSaveFile`; the caller owns staging-file cleanup. TIFF and VTK writers
share that publication path. Decoded and native TIFF writers use the same
platform-aware opener, preserving Unicode paths on Windows. Point-cloud and
surface PLY exports validate their own inputs before one shared serializer.

Geometry exported from a Range writes the calibrated Float64 coordinates of the
source samples, not the Float32 millimetres of the derived cloud or mesh: PLY
declares `double` properties with 17 significant digits, and VTP and VTS store
Float64 points. A 1 nm pitch therefore survives far from the origin. Directly
supplied clouds and meshes hold Float32 coordinates and are written as `float`
with nine significant digits, which reproduces the exact value. The VTI origin
and spacing are Float64. A mesh saved as points keeps its coordinate unit. PLY
stores a known coordinate unit in a `comment PlaygroundCoordinateUnit` header
comment; files without that comment load as `Unspecified`.

Import does not keep that precision for every format: PLY and VTP geometry
loads into the Float32 coordinates of `PointCloudData` and `SurfaceMeshData`.
Use GFD, VTI or VTS to save and reopen a Range without losing its calibration.

`GraphicsSaveFormatPlan` owns scene-format definitions, offer gates, dialog order, default suffixes and writer dispatch. The `.gfd` writer receives the whole scene from the click-time snapshot (every source root in descriptor order) and the geometry writers receive the active resource cohort. A missing path suffix uses the selected filter, then the mode default; an explicit suffix wins. Image aliases, filter patterns and concrete writer selection share the image writer's catalog. Image-aware filters resolve PNM availability from the source color model.

`GraphicsLoadFormatPlan` owns extension-to-decoder policy and dialog patterns for
two explicit contexts. General file input reads PNG as images and PGM/PNM as
depth; explicit scene import reads PNG as depth when the VTK add-on is enabled.
TIFF uses the native image
decoder in both contexts. General-file dialog image and scene/range groups are
derived from that context's routes, so choosing a filter does not imply a change
in raster meaning. Format recognition is suffix-based and does not guarantee
successful decoding or runtime plugin availability. Payload parsing and import
calibration remain in their owning loaders.

PGM/PNM parsing and PNG decoding reserve `zValues`, `validMask` and optional
`rangeRaw` directly in the caller's `GraphicsFrameContext` before decoding
sample payloads. Each decoder retains its row order, format checks and
calibration error boundary; ASCII PGM parses tokens directly into the reserved
buffers without an extra 16-bit array, binary PGM reads one scanline at a time,
and depth PNG validates the complete chunk stream, CRCs and declared size before
reserving and decodes with Qt into the reserved buffers, keeping its lower-left
row order and `sBIT` precision reporting. VTK XML range and geometry loads run
one shared pre-validator before any `vtkXML*Reader`: it parses the root header,
requires non-negative counts, bounded component counts, addressable extents and
tuple products covered by the piece extents and stored data, valid offsets,
complete raw/base64 inline and appended block framing, and plausible compression
headers for `UInt32`/`UInt64` header types and zlib, LZ4 and LZMA compressors.
Malformed metadata is refused with a specific diagnostic before VTK allocation;
valid files written by GraphicsEngine or ParaView keep loading in ASCII, inline
binary and appended modes. PolyData topology (OBJ, VTP and PLY faces) is checked
for in-range point ids and matching point tuple counts before triangulation, and
third-party reader exceptions are reported as decode failures.

Image, scene and native-container/interchange readers construct failed results
through `GraphicsFrameFileLoadResult::failure` and `frameFailure`. Admission
failures (`Capacity`, `Allocation`, `Disconnected`) propagate through both
`GraphicsSceneFileError` and `GraphicsFrameFileLoadResult::frameError` without
falling back to unmanaged or `Local` storage; optional channels distinguish
absent data from admission refusal.

File provenance comes from `GraphicsFileIO::metadataForPath`: UTF-8 absolute
source path, path cohort and filename stem. TIFF retains its explicit page-group
cohort; structured range interchange retains the stored range frame ID, and
native containers preserve serialized metadata. TIFF writers share field setup,
protected row storage, checked directory/flush completion and atomic publication;
decoded pixels keep LZW compression and native wide scalars remain uncompressed.

`GraphicsInputFileLoader::loadFrame`, `GraphicsSceneFileLoader::load`,
`GraphicsSceneFileIO::{readGraphicsFrame,loadGraphicsFrame,loadVti,loadVts}`,
`VtkPolyDataGeometry::{pointCloudFrom,surfaceMeshFrom}`,
`graphicsImageFromQImage`, `GraphicsThirdPartyRangeCsvAdapter::load`,
`RangeFrameGeometryBuilder::{buildPointCloud,buildSurfaceMesh}`, and
`GeometryRangeBuilder::{restoreGrid,project,projectIntoFrame}` take an
explicit `GraphicsFrameContext&` or `GraphicsFrameBuilder&` with no default
`Local` argument, and `GraphicsViewer(GraphicsFrameContext&, QWidget*)`
requires an explicit construction context for its own file opens, range
projections, and derived point-cloud frames. Standalone utilities (`loadImage`,
preview helpers, disk-export scratch) and tests pass
`GraphicsFrameContext::local()` explicitly. Compatible Qt image decodes (`QImageReader::read(&target)`),
TIFF RGBA fallback (`builder.reserve<std::uint32_t>`), `.gfd` image reads,
VTI/VTS/VTK polydata channels, depth PNG/PGM, range CSV, and derived
point-cloud/surface/range builders reserve and write directly into destination
context storage before decoding or writing samples.

`GraphicsInputFileLoader` owns neutral image decoding. `GraphicsSceneFileLoader`
returns owned `GraphicsFrame` values for native scene, range, depth, point-cloud,
and mesh files; third-party format compatibility lives under
`engine/thirdparty` and is not referenced by `GraphicsEngine`. Long-running
loads use worker execution and stale-result rejection. File parsing preserves
topology and invalid values and must bound allocation before materializing large
input.

Decoders apply no fixed byte, sample or page cap. A header is untrusted, so each
decoder proves, before allocating sample buffers, that the stored bytes can produce
the declared sample stream: binary PGM payloads and uncompressed TIFF strips/tiles
must be present; ASCII PGM needs at least two bytes per sample; a compressed stream
may declare at most its codec's maximum expansion of the stored bytes (Deflate/PNG
1032, LZW 3641, PackBits 64). Only codecs with such a proven bound are accepted:
TIFF supports no compression, LZW, Deflate and PackBits, and rejects others (CCITT,
JPEG, ZSTD, LZMA and so on) as unsupported. Uncompressed BMP payloads must fit
the file and agree with a stated payload size; RLE BMP expansion is bounded by
the format (at most 128 decoded bytes per stored byte). JPEGs must have at least
one bit per 8x8 luma block, so declared pixels cannot exceed 512 times the file
bytes. Low-bit TIFF pages decode their strips or tiles into a scanline/tile
scratch buffer before the RGBA destination is reserved, so malformed compressed
data fails without requesting the full raster. Depth PNG accepts 8- and 16-bit
grayscale only; 12-bit data is read from its 16-bit container with stored values
unchanged, and 1/2/4-bit gray is rejected. Depth import reports `rangeBits` as the
significant sample precision: PNG uses a valid grayscale `sBIT` when present and
otherwise the container width, while PGM uses the bits required by `maxval`
(for example 12 for 4095). Stored sample codes and any source left alignment are
preserved rather than unshifted. TIFF strips/tiles must lie inside the
file and the stored bytes of all pages cannot exceed it, which bounds page count by
file size. PNG depth checks its chunks and deflate size proof before Qt decodes.

The proof bounds the stream, so the decoder's allocation is at most the stored bytes
times the codec expansion times the output bytes per stream byte. Highly
compressible genuine files reach these factors, so a small file can still produce a
large frame within them. Worst cases per stored byte: PGM 8 (8-bit P5); PNG
1032 x 8 (8-bit gray plus the `RangeFrame`); native TIFF pages the codec expansion;
TIFF pages decoded through the RGBA path (palette, packed and other <=8-bit color,
including 1-bit bilevel) the codec expansion x 32, decoded in place at 4 bytes per
pixel, so at most 3641 x 32 for LZW. Genuine inputs larger than available memory
report `DecodeFailed` when allocation throws; platforms that overcommit memory may
terminate instead. Qt image formats decode into storage that already has the
declared size and format, so `QImageReader`'s process-wide allocation limit does not
apply and is not changed. An exception that leaves a decoder also reports
`DecodeFailed`: the current scene stays and a waiting Open runs. Presentation ingress applies its pending queue limits after loading.

`GraphicsSceneFileIO` owns the `.gfd` round-trip container. Header parsing is separate from the aligned frame-record codec, which operates at the current absolute device offset. The whole-scene container is all little-endian: the magic `GFRM` followed by a zero byte (5 bytes), a zero `uint16` marker, three `uint16` GraphicsEngine version components (major, minor, patch) identifying the version that wrote the file, a nonzero `uint32` source count, then per source a source ID blob and a display-name blob (each a `uint64` length plus bytes, empty for the implicit source), a `uint32` descriptor index, a `uint64` record length and the aligned frame record. The frame-level `writeGraphicsFrame` is the one-source scene with an empty ID, so its stream begins with the magic, the zero marker, the running version triplet and the source count `01 00 00 00`, followed by 16 zero bytes of empty blobs, a zero index and the record length; the container header through that first record length is 45 bytes. A file is readable only when its stored version is at least 2.0.0 and at most the running GraphicsEngine version: a nonzero marker is a legacy file in the retired format, a version below 2.0.0 is refused as invalid, and a version above the running build is refused as needing a newer GraphicsEngine, each before payload allocation. Any future change to this encoding must ship with a GraphicsEngine version increase and must keep reading every layout written since 2.0.0, selected by the stored GraphicsEngine version. Each record stores all resource arrays, descriptors, registration/group and source-grid relationships, metadata, and resource-local 3D initial views as native payloads. Every sample array is written in little-endian host order at `alignof(T)` alignment with explicit writer padding, and every image payload starts at `GraphicsSceneFileIO::kPayloadAlignment` (8 bytes, a fixed format constant identical on every platform) from the stream start so an in-place slot stream anchored on its stored pixels stays aligned. Owned file/device reads reserve destination spans in the caller's `GraphicsFrameContext` and read image and sample payloads directly into them without staging buffers. On `Local` contexts, a read with an `owner` or `StorageResolver` borrows aligned arrays as `GraphicsSpan`s from the encoded `QBuffer` instead of allocating (a misaligned sample array fails the read, and Managed contexts reject span-only `owner` borrows per the admission contract). `GraphicsImage` is written by row layout and descriptor rather than PNG/`QImage`. Display mode and active resource are viewer state and are not stored. Range-derived point clouds and surfaces are not baked into the file. Leaf export uses only the active resource cohort; VTP is the loss-preserving geometry interchange choice, while VTI and VTS preserve the selected organized RangeFrame for regular and explicit-coordinate grids. ASCII PLY and the existing image writers remain explicit export choices. Range-only PLY exports use points in 2D/default modes, while VTP prefers a mesh when one can be formed. Both PLY and VTP attempt triangulation in Surface3D and fall back to valid points for sparse ranges without triangles. PointCloud3D selects points even when a surface is available. Exports without valid geometry fail rather than producing empty files.

The container has no fixed limit on array bytes, points, vertices, triangles, grid samples, scalar fields, strings, resources or sources; a frame that fits in memory can be saved and loaded again. Array and string sizes are stored as `uint64`, list counts as `uint32`. Stored counts are untrusted: the reader proves that the unread bytes can hold an array or string before allocating it, and lists grow only as their items are read, so a damaged count fails without a large allocation. Counts must also agree within a resource on both sides: a RangeFrame's per-sample channels hold at most one element per grid sample and its `rgb` three, a point cloud's or surface's `rgb` holds at most three elements per point or vertex, and `scalars` and each scalar field at most one. Raw transfers are split into parts of at most 1 GiB because `QDataStream` takes an `int` length before Qt 6.7; the split does not change the file. Each point-cloud and surface record stores its coordinate unit as one byte before its arrays, and every `GraphicsLengthUnit` value including `Unspecified` round-trips; out-of-range unit bytes are refused. The reader refuses bytes left over after the declared sources and range calibration whose scales or offsets are not finite or whose scales are zero or subnormal; VTI/VTS calibration fields and third-party CSV grid spacing follow the same rule. Header image dimensions that contradict a format-stated payload size (such as a BMP whose file/image size no longer matches its declared pixels) are refused, while self-consistent metadata edits, PGM bytes and non-finite mesh or cloud vertices remain loadable. The writer refuses an out-of-range Range length unit or XY mode, measurement-field domain or sample kind, or image bit alignment instead of saving a file the reader rejects.

Geometry file import uses `GeometryRangeBuilder::restoreGrid` after decoding, checking grid geometry first and reserving `zValues` directly in the caller's `GraphicsFrameBuilder` before writing samples so capacity, allocation, and disconnect errors propagate without building or admitting a temporary `Local` vector. A complete uniform XY grid with one finite height per node restores a `RangeFrame` directly from the original Z samples. A triangle mesh must also tile every grid cell with a pair of triangles. The Range and original Surface or Point Cloud share a group, so both views remain available. XYZ input accepts three space-delimited coordinates per nonempty line and skips lines beginning with `#`. A VTP coordinate unit is retained when declared. Original geometry is the only resource for arbitrary geometry imports. The separate `GeometryRangeBuilder::project` command accepts a `GraphicsFrameBuilder&`, projection plane, viewing side and positive spacing in source units, reserving `zValues` and `validMask` directly in the destination builder; `GeometryRangeBuilder::projectIntoFrame` takes the destination `GraphicsFrameContext&`. It uses the closest intersection for a mesh and the nearest depth among points assigned to a grid cell for a point cloud. Empty cells have an explicit invalid mask. Requested grids above two million samples are refused.

For file inputs, both 3D views of one organized grid follow the row and column directions of their Range2D or scalar Image2D source, and a `clearData()` drops the projection with the disconnected source so a later unrelated payload cannot inherit it. Derived Surface3D and derived PointCloud3D share one screen projection, so switching between them keeps the orientation and the camera; direct meshes and point clouds follow only their explicitly linked original XY grid; separately projected ranges do not alter them. A producer-specified camera hint changes the camera the projection must be composed through, so a hinted file input composes the grid axes through that hint's own camera basis rather than applying a fixed transform. `applyInitialViewHint` installs the hint's `viewUp` as the camera up vector, which means the correct correction depends on the hint: the Camera adapters use `viewUp = {0,-1,0}`, which already sends world +Y down the screen and needs no extra flip, while the struct default `{0,1,0}` inverts both axes and needs a 180-degree correction. The first presented resource supplies the initial hint. While content remains, projection uses the established initial camera basis even when another mode has a different hint, preserving the user camera and its Reset orientation. An unhinted initial file input uses the current VTK camera basis, including after clear; scalar-image surfaces follow the same rule. File mode switches retain the established projection type, while live inputs retain their hint-driven behavior. `GraphicsScreenProjection::sourceGridTransform` derives the projection from the active grid alone rather than from a display mode: columns increase to the right and rows increase downward on screen, a pixel or scalar-image grid is reflected because its rows already run downward, and uniform pitches use their sign. Explicit XY grids use their finite non-collinear edge directions, so a rotated grid still presents its columns and rows on screen and its own geometric distortion is preserved rather than re-derived. A single-row or single-column grid keeps its orientation from the one edge it has. The projection is the normalized-device conjugation of the pixel-space rotation and reflection, `M = D⁻¹·(S·R)·D` with `D = diag(width/2, height/2)`, because a camera user transform multiplies anisotropic normalized device coordinates: a rotation written directly in NDC adds a shear on a non-square viewport. The projection therefore adds no distortion of its own: the picture rotates as a rigid motion and square grid cells stay square at any window aspect, and the matrix is rebuilt at render start and on a settled resize because it depends on the viewport. `VtkViewWidget::setScreenProjection` installs the result as a camera projection transform, which rotates and mirrors only the finished image: world coordinates, scalar values, picking and geometry exports keep the original coordinate system, and camera position, view-up and zoom are never replaced, so the user's view survives a mode switch and Reset returns to the same orientation and initial distance scale while fitting current bounds. `ScreenProjectedInteractorStyle` maps pointer deltas back through the inverse projection before orbit and spin, and toolbar rotations use the same displayed directions, so content follows the pointer in every orientation; pan and dolly convert real window positions through the composite projection and stay unchanged. Only the Surface actor swaps front-face winding while reflected, so backface culling keeps the source mesh's front faces; the PointCloud actor has no faces to reorient. `GraphicsCameraState` deliberately carries no projection member: the projection is a property of the source grid, not of the camera, so `cameraState()` and `setCameraState()` read and write the camera alone and the applied projection is untouched by either. Capturing a camera from one view of a grid and applying it to another view of the same grid therefore reproduces the displayed orientation exactly, which the same-source round-trip regression covers with and without reflection. File loaders mark this policy with runtime provenance, including after opening a GFD file. Reading GFD from an arbitrary device does not add file provenance.

`GraphicsEngine::projectRange` runs an explicit projection on the worker and applies a complete replacement containing the original resources and the new range. Each viewer accepts one projection at a time, including while the result is applied; a concurrent request returns an already-finished `Busy` result. The busy state is released before the result is published on the returned future, so a continuation attached to that future can start a new projection while a reentrant call from a signal emitted during application still sees `Busy`. Completion is delivered on the GUI thread. Clearing or replacing the captured frame invalidates the request, and a change in selected geometry prevents stale publication. The user-facing file chooser emits `rangeProjectionRequested` only after loading explicit geometry without a range. The consuming application owns the dialog and calls the same command used by programmatic callers. Programmatic loads deliver the decoded resources without a dialog.

`RangeFrame::lengthUnit` distinguishes a declared source unit from `Unspecified`. An imported VTI/VTS without length metadata and geometry-derived Range without coordinate units retain that state; GFD, VTI and VTS preserve it on export. Range2D hover and pixel labels display calibrated Z (`zOffset + zScale × sample`) and physical X/Y in the selected unit. An unspecified source stays unitless on every path: hover, pixel labels, analysis series and statistics show bare numbers with no unit suffix and no conversion, including when Automatic is selected. A declared source still converts into the selected display unit.

`GraphicsImageFileWriter` owns the 2D Save path. It writes the full-resolution source representation rather than the zoomed or color-layer display view. PNG, TIFF, PGM, and PPM are lossless where their source precision is representable; BMP is uncompressed, and JPEG uses a high-quality lossy encode. TIFF uses libtiff when available and otherwise falls back to a Qt TIFF writer. Engine Save orders formats by the current display mode: Image2D and Range2D default to PNG and the other image writers, with `.gfd` later in the list; Surface3D and PointCloud3D default to `.gfd`, then applicable PLY/VTP/VTI/VTS interchange formats. The toolbar Save action becomes available when a complete `GraphicsFrame` with a saveable image or geometry is accepted, before deferred presentation applies it.

The internal `GraphicsViewerFileOperations` owns the Open and Save operations of one viewer: the dialogs, the decode worker with its one waiting Open, the save coordinator and the save progress text. The viewer commits a decoded scene and captures the data to save.

`GraphicsSaveCoordinator` admits one engine save at a time. The toolbar action `GraphicsEngine::saveCurrentData()` and the numeric image action `GraphicsEngine::saveCurrentImage()` share one request path: after the dialog the immutable request moves to the coordinator and the call returns to the GUI event loop; a dedicated single worker executes rendered conversion, format encoding and staged publication. The 2D backends only supply the save source and no longer own a save entry point. The engine checks the occupied slot before capturing a snapshot or opening the dialog and returns silently; the coordinator still rejects a reentrant submission as `Busy`, and neither path starts a second writer or presents a refusal. The coordinator retains the request on the submitting thread until completion, so shared source owners are released there rather than on the worker. Save conversion uses a bounded OpenMP team.

An accepted save emits `saveStarted(jobId, path)` after `GraphicsEngineChrome` shows a status-bar bubble immediately after the summary label. The bubble contains a GE-local palette-painted wait spinner and the elided file name, exposes the full destination through its tooltip and accessible description, and disables Save until completion. On the GUI thread the engine hides the bubble and restores normal Save availability before emitting exactly one `saveFinished(jobId, path, success, error)`. Success then has no result UI and keeps the existing `qInfo` record. Failure keeps the existing `qWarning`, and after `saveFinished` a live engine shows `GraphicsEngineMessageBox::saveFailed()`: the critical box names the chosen destination, states that any existing file there was not changed, and carries the writer error as detail. The Open and Save dialogs run nested event loops; if the viewer is closed inside one, the request is dropped and the engine is not used afterwards. A save is not a long task: it emits neither `longTaskStarted` nor `longTaskFinished`, so a consumer's long-task presentation does not cover the viewer while a file is written and an overlapping load or derived build keeps its own begin/end pairing. The request holds the data captured when Save was invoked; `clearData()`, frame replacement and source switching during the write do not change the file. Destroying the engine rejects new submissions and waits for the active save before the rest of teardown, so the published file is complete, staging siblings are removed, and no completion is presented for a destroyed viewer. That wait lasts as long as the remaining encode; saves cannot be cancelled.

Analysis results publish one `shared_ptr<const AnalysisDataset>` containing series,
measurement rows, field/axis descriptors, units and accepted result time. Plot,
Measure table, result retention and consumer queries use this same contract;
there is no secondary plot/compatibility representation. `AnalysisCalculator`
reads decoded/native/range sources, with shared mode dispatch and rectangle
sampling. `AnalysisResultFactory` stamps provenance and readiness and copies
source counts (or authoritative metric-row counts), without inferring source
observations from rendered series. `AnalysisMode::Measure` is the only scalar-row
operation; the former Statistics alias and migration adapters are removed.

The engine derives `GraphicsFrameView` from the accepted root and active resource
IDs when needed; it retains no scene-state mirror. Global display options own
color policy. Surface/point appearances are retained independently, while renderer
option snapshots derive color settings on demand. Direct renderer color edits
update that global authority, so their values are not silently discarded. Named
image-preview and mixed-resource ingress retain their existing routing contracts.


## Native scalar image files

`GraphicsInputFileLoader::loadFrame` is the image-file authority. TIFF is decoded
through libtiff directly into native resources, all IFDs in one atomic frame.
Scene-file TIFF routing delegates to this same authority; no float TIFF is
implicitly calibrated as Range. The singular QImage compatibility loader
refuses wide or multi-image input. Unsupported pages reject the complete file.

TIFF polarity is normalized at this decode boundary because GE frames have no
polarity field and larger samples are brighter everywhere: an unsigned 8, 16 or
32-bit `PHOTOMETRIC_MINISWHITE` mono page loads as `maximum - sample` (per page,
for strips and tiles alike), so the frame is min-is-black, matching the low-bit
RGBA path. `PHOTOMETRIC_MINISBLACK`, RGB and palette pages are unchanged. Signed
int32 and float32 MINISWHITE pages have no well-defined white point, so their
samples load unchanged. The writers write `PHOTOMETRIC_MINISBLACK`, so a
load-then-save round trip keeps the displayed appearance.

`GraphicsImageScalar.h` supplies exact uint32/int32/float32 reads to conversion,
hover, and analysis. Display windows live in copied display options and do not
modify samples. Cropped native tiles use the full source window. The image
writer has an explicit native scalar TIFF path; regular preview conversion
remains separate. No presentation queue or OpenMP budget is changed.

| Entry/action | Export or analysis contract |
| --- | --- |
| `GraphicsEngine::saveCurrentData()` image formats in 2D | Active source at full source resolution, current scalar window and color view; excludes viewport zoom, overlays and ROI decoration. Range uses its resolved display mapping. |
| `GraphicsEngine::saveCurrentImage()` wide native scalar TIFF | Exact original uint32/int32/float32 samples and type; display window is ignored. Other formats are not offered for this numeric action. |
| `GraphicsEngine::saveCurrentImage()` other images | Full-resolution rendered source with current color view. |
| `saveCurrentData()` `.gfd`, PLY/VTP/VTI/VTS | Native frame/selected geometry according to each format; no scalar display-window mutation. |
| Numerical analysis and hover | Native image/Range payload and field validity; original precision, independent of scalar display window. |

`renderedSourceImage()` is the explicit rendered export API on the 2D backends.
`analysisSourceNativeImage()` supplies native numeric analysis. The private `fullResolutionSourceImage()`
supplies the QImage or Range2D raster used by the rendered export path. A TIFF chosen through the
ordinary `saveCurrentData()` image-format list is a rendered raster; the explicitly
native TIFF action above is numeric. 3D image export is unavailable; Save does not capture the viewport.

Save captures an immutable `GraphicsSaveSnapshot` before the dialog: the whole scene (`scene`, every populated source root in descriptor order, shared and never deep-copied), the active range, point-cloud and surface aliases and views, and, only in a 2D display mode, the 2D backend's source image (a native image, a `QImage` or a shared RangeFrame) with the current display mappings. In Surface3D and PointCloud3D, and for a scene with only 3D data, no image is captured and no image format is offered; Save never captures the rendered viewport. `materializeFrame` returns the shared frame directly when no override is present, and both `materializeFrame` and `materializeSelection` retain existing sample allocations by reference without copying sample bytes even across viewer and backend teardown. `prepare` computes the format offer, default extension and filters from the scene, the source format and the writer capabilities without rendering. `execute` resolves the destination and only then materializes active overrides for the chosen format and renders 2D image pixels. A `.gfd` save writes the captured scene directly, so it does not pay the rendered conversion; selected geometry and a changed active payload are copied only when that format is actually chosen. The selection and roots are pinned at the click: a selection or content change while the dialog is open does not change the saved data.

`graphicsSaveScratchTotals()` counts the justified Local scratch in `GraphicsSaveSnapshot` materialize, the range-derived point cloud and surface in `GraphicsSceneFileIO`, and the geometry preview grid. It counts new allocations only, so a frame that already owns its samples contributes zero copies. On the 2×2 uniform-range fixture the complete `.gfd` path records 0 calls (file 487 bytes); a view override calls `materializeFrame` once and still copies 0 bytes (file 547 bytes). PLY derives one 48-byte point cloud (file 299 bytes). VTP derives a surface of 3 allocations and 88 bytes (file 3009 bytes). VTI and VTS materialize the selection with 0 sample copies (files 3740 and 3970 bytes). A 2×2 PNG uses none of this scratch (file 100 bytes). A unit-spacing preview of four points copies 2 allocations and 20 bytes. A retained managed root still saves after the engine is destroyed. Export draws on no producer budget: materializing a view override or deriving export geometry uses Local scratch. Loading a saved file through a producer whose budget is too small returns `Capacity` and publishes no frame, and a save that fails leaves an existing destination unchanged.

`GraphicsSaveCoordinator` gives the save request one worker and one completion
point. The GUI half records snapshot, prepare and dialog stages; the worker half
owns `execute`, rendered conversion, writer encode/write/commit and the final
staged publication. The profiler is thread-local, so the request and worker
reports are separate. Destruction waits for the active job after rejecting new
submissions; a non-blocking drain/detach policy remains open.

Scalar Image Surface is an additional display representation owned by
`SurfaceRenderPath::setScalarImage`. The source remains a GraphicsImage, with
pixel-index X/Y and raw-value Z. Double points/scalars avoid uint32 precision
loss. Grid pick maps retain source sample identity across invalid holes, and
image tabs remain visible while the VTK surface is active. Eligibility is shared
through `graphicsImageCanFormSurface`, based on readable storage, supported scalar
format and dimensions of at least 2x2. There is no fixed sample-count ceiling.
Exact geometry and picking maps scale with the full grid; construction remains
synchronous on the GUI thread, without LOD or spatial partitioning. A reported
allocation failure or geometry-container length failure discards the derived
geometry without allocating replacement VTK arrays, resets pick maps/color pins
and logs `outcome=not-rendered` with `allocation-failed` or
`geometry-size-overflow`. Source storage is retained and later normal input can
render again. VTK allocation-return failures are checked before filling arrays.
The scalar backend derives its status from triangle cells: zero polygons report
`No 3D frame`, including sparse finite samples with retained points/picking maps.
At least one triangle restores the pixel/value summary. Other render paths keep
their existing data-presence rules. This does not make large synchronous
construction nonblocking. This path
adds no RangeFrame, physical units, presentation queue, or OpenMP region.


### File Loading

- Keep decoding off the GUI thread and reject stale completion.
- Preserve mesh topology and range invalid samples.
- Bound text/raster input size before allocation.
- Report errors through the caller-owned diagnostic path, not a native modal window.
