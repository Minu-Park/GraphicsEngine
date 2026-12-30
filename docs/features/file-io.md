# File loading, saving and native scalar data

## Scene codec contract

- `GraphicsSceneFileIO::writeGraphicsFrame/readGraphicsFrame` encode native resources,
  registration, units, views and provenance through caller-owned binary devices.
  File save/load uses the same codec. Readers require a non-sequential device so
  remaining bytes can be checked before payload allocation; consumers own complete
  message limits, transport, device lifetime and publication. Without an explicit
  backing owner, decoded storage has no dependency on the source buffers. With a
  backing owner and QBuffer, aligned image pixels and sample arrays retain a view
  into that span; unaligned image pixels are copied into owned storage. Consumers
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
be decoded. Ordinary PNG image input does not require the depth PNG decoder. RGB and RGBA PNG with 16-bit samples enter the neutral frame as RGB16 and straight RGBa16, with their exact decoded codes; Qt RGBX64 padding is not an alpha plane. A premultiplied Qt 64-bit image is converted to straight alpha at 16-bit precision, subject to the precision and transparency limits of the premultiplied source. General Open recognizes color PPM content in `.pnm` (including color PNM saved by GE), keeps P3/P6 with `maxval=255` as an image, and leaves grayscale PNM and explicit depth import on the existing PGM path. Color PNM with another `maxval` is refused rather than allowing Qt to scale or narrow its stored codes.

The optional VTK file I/O add-on is selected at build time with
`GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS`. It extends Open with STL, PLY, OBJ
and VTP geometry plus VTI/VTS organized range, and enables explicit PNG depth
import. It extends Save with the existing PLY, VTP, VTI and VTS choices when
the active resource supports them. PLY reading and writing are native: the
reader accepts ASCII and binary little/big-endian bodies, float and integer
coordinates, color, normals, scalar properties, polygon faces and an optional
`comment PlaygroundCoordinateUnit` hint, checking every count and index against
the remaining bytes before allocating. Neither enabling
the add-on nor removing it selects a renderer or hides the standard Open/Save
operations. Formats absent from the build are not listed
by the relevant chooser and a manually entered unavailable format is not written.

Image and scene writers return `GraphicsFileSaveResult`, including the actual
destination when a default extension was added. `GraphicsFileIOUtilities` owns
default-extension handling and atomic publication of completed staging files
through `QSaveFile`; the caller owns staging-file cleanup. TIFF and VTK writers
share that publication path. Decoded and native TIFF writers use the same
platform-aware opener, preserving Unicode paths on Windows. Point-cloud and
surface PLY exports validate their own inputs before one shared serializer. PLY
and VTP exports include every scalar field of the points, in its order and in
the type of its samples: an 8-bit field stays 8 bits. A field with a scale, an
offset or missing samples is written as a floating-point number that holds its
values exactly, with NaN for a missing one. VTP also keeps 64-bit integers. PLY has no
such type and writes them as `double`. If that would round one, or if one of the
integers in a VTP field is invalid and another needs its 64 bits, the save fails with a
GFD recommendation. Points derived from a Range follow the same rules, because their Intensity,
Confidence and scalar fields have the stored type, calibration, invalid value and validity of the
Range. PLY names must be single
property tokens and must not collide with the reader's built-in vertex
attributes. A name that the format cannot represent, which for VTP is one with `<`, `>`, `&` or a quotation
mark, or a VTP field named `RGB` next to colors causes the save to fail with a GFD recommendation rather than silently omitting the field. Neither
format retains the full GE measurement descriptors.
A physical Range exported as a mesh has its calibrated `Height` and
the same independent Intensity, Confidence and named point fields as a point-cloud
export. A missing observation of such a field does not remove valid
geometry. GFD, VTI and VTS keep the masks and the complete descriptor of every field: its ID, name, unit,
value domain, sample kind and number of bits. A comparison of results therefore sees the same measurement after
the file is opened again. A VTI or VTS file that states only a part of a descriptor gives that part, and the rest
has its default. GFD remains the native format for complete resource metadata.

Coordinates are written with every digit that they have. PLY, VTP and VTS have no integers of
64 bits for them. If `double` would round X, Y or Z, the save fails with a GFD recommendation. The
heights of a Range in a VTS file are not affected, because their stored samples have an array of
their own. PLY declares `float`
properties with nine significant digits if `float` holds every coordinate, and
otherwise `double` with 17; VTP follows the same rule, and VTS stores Float64
points. A 1 nm pitch therefore survives far from the origin. The VTI origin
and spacing are Float64, and the organized-range `Z` point array exported in
VTI and VTS is Float64 as well. The stored samples of a Range keep their integer type of
up to 64 bits in both, together with the invalid value, even when some samples
were not received. VTK stores them in the smallest signed or unsigned 8, 16, 32 or
64-bit array that can hold the channel's declared width. When that container widens
the channel, `Playground…StoredBits` retains its actual significant bits separately
from the optional measurement descriptor. On reopening, GE restores the original
channel width if the stored integers fit it; a contradictory stored-width declaration
is refused rather than truncating values. Files without this metadata retain their
array's declared width. A missing integer is zero with a zero in the validity array,
distinct from a measured zero with a valid mark. A mesh saved as points keeps its coordinate unit. PLY
records a known unit in a comment and loads files without it as `Unspecified`.
When a physical Range has no declared unit, its derived point cloud and surface
keep bare coordinates and export no fabricated millimetre unit; known Range
lengths still convert to millimetres for geometry.

PLY and VTP coordinates and scalar properties become channels of the type that
the file declares, and XYZ text loads as Float64. Direct point clouds and
surfaces also preserve complete, homogeneous UInt8, UInt16, UInt32, Float32
or Float64 RGB channel values in both directions, with no display conversion.
PLY uses the declared scalar types of named RGB vertex properties; VTP uses a
named RGB array for colors wider than UInt8. GE preserves these explicit
typed values, but other applications may expect conventional UInt8 RGB.
Legacy UInt8 VTP color detection
and mixed-type PLY byte-color import remain compatible. In VTP, an array named
`RGB` or `RGBA` with a supported color type takes precedence over every other
array; unnamed byte-color inference is used only when no such array exists.
Alpha is not part of the geometry color field. Save refuses other direct color contracts with a GFD
recommendation rather than silently quantizing them. Range-derived geometry
continues to export display RGB8; use GFD for original Range color channels.
VTI and VTS retain their existing RGB8 interchange behavior. An ASCII PLY number outside its declared integer type is
refused. Use GFD or VTS to save and reopen affine Range calibration without losing
its double origin and basis. VTI export also supports the existing uniform
axis-aligned grids, including a reversed X or Y spacing, and orthogonal affine
grids in the XY plane, including a reflected orientation. The Save offer and
writer share this qualification. The writer uses the basis norms as positive
spacing and the normalized declared directions, keeping the signs in the
direction matrix; it does not orthogonalize or coerce a basis. Orthogonality
uses a normalized dot-product tolerance of eight binary64 epsilons to admit
normal arithmetic roundoff. A round trip keeps the coordinates and signs;
tilted or sheared grids are refused. VTI retains exact authored native calibration
metadata; its standard ImageData coordinates use the existing millimetre
conversion for known length units and bare numbers for Unspecified. Import of an ordinary oriented VTI plane uses the
actual world position of the first sample of the extent and its in-plane
column/row basis, instead of rounding a regular grid into per-sample Float32
XY. Explicit GE-authored XY metadata still takes precedence and ordinary
axis-aligned VTI behavior stays unchanged. A VTI plane whose direction has a Z
component is not silently treated as an axis-aligned Range; it is refused with
a reason that recommends GFD. VTS writes Double world points
and the affine calibration fields for reopening in GE. This is not a general
tilted/irregular 3D surface or arbitrary precision guarantee.
In VTS, a missing depth return does not erase separately known physical X/Y,
so independent Intensity and Confidence measurements retain their calibrated locations.

VTI and VTS hold the stored numbers of a Range in the arrays `Range`, `Intensity` and `Confidence`, each in the
smallest VTK type that keeps every value. `PlaygroundZScale`, `PlaygroundZOffset` and `PlaygroundZInvalidValue`, and the
same names for the other two, tell what the numbers mean. `ValidMask` arrays hold the
declared validity combined with whether each integer sample was received. Optional
`PlaygroundZStoredBits`, `PlaygroundIntensityStoredBits` and `PlaygroundConfidenceStoredBits`
retain a widened integer channel's significant bits. Only colors
are converted: `RGB` has bytes, because programs that read VTK files expect them.

A scalar field is an array with its own name. Characters that VTK cannot write become `_`, and `_` is appended to a name
that the file uses for something else. `PlaygroundScalarField0Array` names the array of the first field, and
`PlaygroundScalarField0Name`, `…Id`, `…DisplayName`, `…Unit`, `…Scale`, `…Offset`, `…InvalidValue` and optional `…StoredBits` hold the rest.
Every other array with one number for each sample, as other programs write them, is loaded as a scalar field too. An
array of a VTP file without a name gets one, and `_` is appended to a name that is already used.

`GraphicsSaveFormatPlan` owns scene-format definitions, offer gates, dialog order, default suffixes and writer dispatch. The `.gfd` writer receives the whole scene from the click-time snapshot (every source root in descriptor order) and the geometry writers receive the active resource cohort. A missing path suffix uses the selected filter, then the mode default; an explicit suffix wins. `resolvedDestination()` gives this final path to both the writer and the Save action. The Save dialog asks before it replaces only the name as typed, so the Save action asks through `GraphicsEngineMessageBox::confirmReplace()` when the final path differs and already exists; a refusal saves nothing. A host supplies the question in its message presenter, and Qt's standard question is the fallback. Image aliases, filter patterns and concrete writer selection share the image writer's catalog. Image-aware filters resolve PNM availability from the source color model.

`GraphicsLoadFormatPlan` owns extension-to-decoder policy and dialog patterns for
two explicit contexts. General file input reads PNG as images, grayscale PGM/PNM as
depth, and recognized 8-bit PPM content (`maxval=255`) in `.pnm` as a color image.
Explicit scene import reads PNG as depth when the VTK add-on is enabled and keeps
its PGM/PNM decoder grayscale-only.
TIFF uses the native image
decoder in both contexts. It reads 8, 16, 32 and 64-bit unsigned integers, 8, 16,
32 and 64-bit signed integers, and 32 and 64-bit floating-point numbers. General-file dialog image and scene/range groups are
derived from that context's routes, so choosing a filter does not imply a change
in raster meaning. Format recognition is suffix-based except for the general PNM content distinction,
and does not guarantee successful decoding or runtime plugin availability. Payload parsing and import
calibration remain in their owning loaders.

PGM/PNM parsing and PNG decoding reserve the stored codes directly in the
caller's `GraphicsFrameContext` before decoding sample payloads. The Range keeps
these codes; the import options become the scale, offset and invalid value of its Z. Each decoder retains its row order, format checks and
calibration error boundary; ASCII PGM parses tokens directly into the reserved
buffers without an extra 16-bit array, and binary PGM reads one scanline at a
time. Depth PNG checks its chunk structure, CRCs and size proof before Qt
decodes into reserved buffers, preserving row order and `sBIT` reporting; bytes
after `IEND` are ignored. VTI,
VTS and VTP run a shared XML pre-validator before VTK: counts are non-negative
and bounded, extents and tuple products match stored data, offsets and
raw/base64/compressed block framing are complete, and malformed metadata is
refused with a specific message. Every compressed block must reach its declared size
within the bound of its codec: 1032 for zlib, 256 for LZ4 and 8192 for LZMA. PolyData
topology is checked before triangulation, and reader exceptions become decode failures.

Image, scene and native-container/interchange readers construct failed results
through `GraphicsFrameFileLoadResult::failure` and `frameFailure`. Admission
failures (`Capacity`, `Allocation`, `Disconnected`) propagate through both
`GraphicsSceneFileError` and `GraphicsFrameFileLoadResult::frameError` without
falling back to unmanaged or `Local` storage; optional channels distinguish
absent data from admission refusal.

File provenance comes from the builder metadata set by `GraphicsFileIO::setFileMetadata()`: UTF-8 absolute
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
explicit `GraphicsFrameContext&` or `GraphicsFrameAssembler&` with no default
`Local` argument, and `GraphicsViewer(GraphicsFrameContext&, QWidget*)`
requires an explicit construction context for its own file opens, range
projections, and derived point-cloud frames. Standalone utilities (`loadImage`,
preview helpers, disk-export scratch) and tests pass
`GraphicsFrameContext::local()` explicitly. Compatible Qt image decodes (`QImageReader::read(&target)`),
TIFF RGBA fallback (`assembler.reserve<std::uint32_t>`), `.gfd` image reads,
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
the file, and a stated payload size may exceed the pixels by at most three
bytes; RLE BMP stays within the format bound. JPEG pixels
cannot exceed 512 times the file size. Low-bit TIFF pages decode their strips or
tiles into scratch storage before the RGBA destination is reserved. Depth PNG
accepts 8- and 16-bit
grayscale only; 12-bit data is read from its 16-bit container with stored values
unchanged, and 1/2/4-bit gray is rejected. Depth import reports `rangeField.bitsPerSample` as the
significant sample precision: PNG uses a valid grayscale `sBIT` when present and
otherwise the container width, while PGM uses the bits required by `maxval`
(for example 12 for 4095). Stored sample codes and any source left alignment are
preserved rather than unshifted. TIFF strips/tiles must lie inside the
file and the stored bytes of all pages cannot exceed it, which bounds page count by
file size.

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

`GraphicsSceneFileIO` owns the `.gfd` round-trip container. Header parsing is separate from the aligned frame-record codec, which operates at the current absolute device offset. The whole-scene container is all little-endian: the magic `GFR2` (no explicit coverage report) or `GFR3` (at least one explicit raster coverage report), followed by a zero byte (5 bytes), three `uint16` GraphicsEngine version components (major, minor, patch) identifying the version that wrote the file, a nonzero `uint32` source count, then per source a source ID blob and a display-name blob (each a `uint64` length plus bytes, empty for the implicit source), a `uint32` descriptor index, a `uint64` record length and the aligned frame record. The frame-level `writeGraphicsFrame` is the one-source scene with an empty ID, so its stream begins with the magic, the running version triplet and the source count `01 00 00 00`, followed by 16 zero bytes of empty blobs, a zero index and the record length; the container header through that first record length is 43 bytes. A file whose stored version is above the running GraphicsEngine version is refused before payload allocation as needing a newer GraphicsEngine. Any future change to this encoding must ship with a GraphicsEngine version increase and must keep reading every layout written since 1.0.0, selected by the stored GraphicsEngine version. That promise starts with the released 1.0.0 and this source-component-aware schema. No pre-release layout is imported. Each record stores all resource arrays, descriptors, registration/group and source-grid relationships, metadata with its attributes, [capture information](../architecture/frame.md#capture-information), and resource-local 3D initial views as native payloads. Each record ends with a source relationship table followed by the ordered source component list. Every part is placed at the alignment with which this computer reads its samples directly. The source layout is the same versioned, pointer-free layout record used by FrameRecord; the declared readable bytes of each part are stored in order as aligned payload blobs, including provided row padding. Images, Ranges, point clouds and surfaces are stored as their frame-record fields, which refer to source components, so the file holds every sample once. A part without a known format is preserved with its bytes. Original source bytes are never byte-swapped or repacked by GFD; their declared byte and bit order survive in the layout. Every part payload starts at `GraphicsSceneFileIO::kPayloadAlignment` (8 bytes, a fixed format constant identical on every platform) from the stream start so an in-place slot stream anchored on its stored pixels stays aligned. Owned file/device reads reserve destination spans in the caller's `GraphicsFrameContext` and read the payloads directly into them without staging buffers. On `Local` contexts, a read with an `owner` or `StorageResolver` borrows aligned arrays as `GraphicsSpan`s from the encoded `QBuffer` instead of allocating (a source part in the encoded stream is copied to an aligned place if necessary, and a resolver may provide it at any address; Managed contexts reject span-only `owner` borrows per the admission contract). Display mode and active resource are viewer state and are not stored. Range-derived point clouds and surfaces are not baked into the file. Leaf export uses only the active resource cohort; VTP is the loss-preserving geometry interchange choice, while VTI and VTS preserve the selected organized RangeFrame for regular and explicit-coordinate grids. ASCII PLY and the existing image writers remain explicit export choices. Range-only PLY exports use points in 2D/default modes, while VTP prefers a mesh when one can be formed. Both PLY and VTP attempt triangulation in Surface3D and fall back to valid points for sparse ranges without triangles. PointCloud3D selects points even when a surface is available. Exports without valid geometry fail rather than producing empty files.

GFR2 files retain their existing layout and do not assert measurement coverage. GFR3 adds one sized optional
canonical raster coverage record immediately after each resource descriptor and before its initial view. The same
tagged metadata encoding is used by FrameRecord; a report may contain at most 256 logical-pixel rectangles.
The file metadata record has an encoding-specific size budget; it is not a sample array. An explicit complete report,
an explicit empty Unknown region description, and no report are distinct. A scene with no report uses GFR2; a scene
with an explicit report (including explicit Unknown) uses GFR3. An image that refers to an original uses
the report of the original. An image with samples of its own can have its own report. Neither format
infers coverage from sample values, original byte length or padding.

The container has no fixed limit on array bytes, points, vertices, triangles, grid samples, scalar fields, strings, resources or sources of its own; every frame that was published can be saved and loaded again. Array and string sizes are stored as `uint64`, list counts as `uint32`. Stored counts are untrusted: the reader proves that the unread bytes can hold an array or string before allocating it, and lists grow only as their items are read, so a damaged count fails without a large allocation. Counts must also agree within a resource on both sides: a RangeFrame's per-sample channels hold at most one element per grid sample and its `rgb` three, a point cloud's or surface's `rgb` holds at most three elements per point or vertex, and `scalars` and each scalar field at most one. Raw transfers are split into parts of at most 1 GiB because `QDataStream` takes an `int` length before Qt 6.7; the split does not change the file. Each point-cloud and surface record stores its coordinate unit as one byte before its arrays, and every `GraphicsLengthUnit` value including `Unspecified` round-trips; out-of-range unit bytes are refused. Loading a file refuses bytes left after the declared sources; `readGraphicsFrame()` leaves them in the device. The values of a record follow [the rules of publishing](../architecture/frame.md#validation-and-frame-content), also for VTI/VTS fields and CSV spacing, so every published frame can be saved and every saved frame loads. Header image dimensions that contradict a format-stated payload size are refused, while PGM bytes and self-consistent changes remain loadable. Strings are stored as their bytes. Publishing checks that they are UTF-8 and at most 64 KiB long. The file has no checksum: damage to a length, count or enumerator is usually refused, but a changed sample or text loads as it is.

Geometry file import uses `GeometryRangeBuilder::restoreGrid` after decoding, checking grid geometry first and reserving the samples directly in the caller's `GraphicsFrameAssembler` before writing them so capacity, allocation, and disconnect errors propagate without building or admitting a temporary `Local` vector. A complete regular XY grid with one finite height per node restores a `RangeFrame`. It has the numbers of the points as they are stored: Z, the colors and every scalar field with its type, calibration, invalid value, validity and descriptor. `Intensity` and `Confidence` become the fields of the Range with these names. Only a `Height` that refers to the same Z channel with the same calibration and validity and no independent descriptor is left out; coincident independent measurements keep their stored numbers and descriptors under a distinct Range field name (for example `Height_`). PLY and VTP store a Height array as separate point data, not its alias identity: a complete Range-derived Surface reopened from these exchange formats therefore also restores that array as `Height_`. This is intentional because an independent file-authored Height can have identical numbers. GFD retains the original channel references. A field with different values for several points at one node is also left out. Missing floating-point color samples remain unavailable as NaN. Missing integer color samples are retained as an unreceived suffix when a nonempty measured prefix remains in restored grid order. A missing integer color sample followed by a measured one cannot be represented as a color channel without a validity field; restoration is also refused when an integer color has no samples to copy. In these cases only the original Point Cloud or Surface is retained. The coordinates form a grid if they differ from equal steps by no more than the rounding of Float32 and a thousandth of a step. The Range is uniform only if equal steps give each coordinate within the rounding of its stored type. Otherwise it has explicit X and Y with the original numbers, so it can be saved as VTS but not as VTI. A triangle mesh must also tile every grid cell with a pair of triangles. The Range and original Surface or Point Cloud share a group, so both views remain available. XYZ input accepts three space-delimited coordinates per nonempty line and skips lines beginning with `#`. A VTP coordinate unit is retained when declared. Original geometry is the only resource for arbitrary geometry imports. The separate `GeometryRangeBuilder::project` command accepts a `GraphicsFrameAssembler&`, projection plane, viewing side and positive spacing in source units, reserving the heights directly in the storage of that assembler; `GeometryRangeBuilder::projectIntoFrame` takes the destination `GraphicsFrameContext&`. It uses the closest intersection for a mesh and the nearest depth among points assigned to a grid cell for a point cloud. Empty cells are NaN. A projection has heights only, because several points can belong to one cell. Restored and projected Ranges name the components of the points in `derivedFromSources`. Requested grids above two million samples are refused.

For file inputs, both 3D views of one organized grid follow the row and column directions of their Range2D or scalar Image2D source, and a `clearData()` drops the projection with the disconnected source so a later unrelated payload cannot inherit it. Derived Surface3D and derived PointCloud3D share one screen projection, so switching between them keeps the orientation and the camera; direct meshes and point clouds follow only their explicitly linked original XY grid; separately projected ranges do not alter them. A producer-specified camera hint changes the camera the projection must be composed through, so a hinted file input composes the grid axes through that hint's own camera basis rather than applying a fixed transform. The RHI viewer installs the hint's `viewUp` as the camera up vector, which means the correct correction depends on the hint: the Camera adapters use `viewUp = {0,-1,0}`, which already sends world +Y down the screen and needs no extra flip, while the struct default `{0,1,0}` inverts both axes and needs a 180-degree correction. The first presented resource supplies the initial hint. While content remains, the established camera hint and projection basis are kept across mode switches, preserving the user camera and its Reset orientation; after `clearData()` the next source installs its own hint. `GraphicsScreenProjection::sourceGridTransform` derives the projection from the active grid alone rather than from a display mode: columns increase to the right and rows increase downward on screen, a pixel or scalar-image grid is reflected because its rows already run downward, and uniform pitches use their sign. Explicit XY grids use their finite non-collinear edge directions, so a rotated grid still presents its columns and rows on screen and its own geometric distortion is preserved rather than re-derived. A single-row or single-column grid keeps its orientation from the one edge it has. The projection is the normalized-device conjugation of the pixel-space rotation and reflection, `M = D⁻¹·(S·R)·D` with `D = diag(width/2, height/2)`, because normalized device coordinates are anisotropic: a rotation written directly in NDC adds a shear on a non-square viewport. The projection therefore adds no distortion of its own: the picture rotates as a rigid motion and square grid cells stay square at any window aspect, and the matrix is built from the current viewport on draw and resize. `RhiViewerWidget::setScreenProjection` stores the transform used by the pipeline to rotate and mirror only the finished image: world coordinates, scalar values, picking and geometry exports keep the original coordinate system, and camera position, view-up and zoom are never replaced, so the user's view survives a mode switch and Reset returns to the same orientation and initial distance scale while fitting current bounds. Mouse gesture deltas are mapped through the inverse projection before orbit and pan, and toolbar rotations use the same displayed directions, so content follows the pointer in every orientation; pan and dolly through real window positions stay unchanged. Reflected rendering preserves source face winding for back-face culling, including picking state. `GraphicsCameraState` deliberately carries no projection member: the projection is a property of the source grid, not of the camera, so `cameraState()` and `setCameraState()` read and write the camera alone and the stored projection is untouched by either. Capturing a camera from one view of a grid and applying it to another view of the same grid therefore reproduces the displayed orientation exactly, which the same-source round-trip regression covers with and without reflection. File loaders mark this policy with runtime provenance, including after opening a GFD file. Reading GFD from an arbitrary device does not add file provenance.

`GraphicsEngine::projectRange` runs an explicit projection on the worker and applies a complete replacement containing the original resources and the new range. Each viewer accepts one projection at a time, including while the result is applied; a concurrent request returns an already-finished `Busy` result. The busy state is released before the result is published on the returned future, so a continuation attached to that future can start a new projection while a reentrant call from a signal emitted during application still sees `Busy`. Completion is delivered on the GUI thread. Clearing or replacing the captured frame invalidates the request, and a change in selected geometry prevents stale publication. The user-facing file chooser emits `rangeProjectionRequested` only after loading explicit geometry without a range. The consuming application owns the dialog and calls the same command used by programmatic callers. Programmatic loads deliver the decoded resources without a dialog.

`RangeFrame::lengthUnit` distinguishes a declared source unit from `Unspecified`. An imported VTI/VTS without length metadata and geometry-derived Range without coordinate units retain that state; GFD, VTI and VTS preserve it on export. Range2D hover and pixel labels display calibrated Z (`z.offset + z.scale × sample`) and physical X/Y in the selected unit, evaluated in double precision without the Float32 rounding of the display accessors so a 1 nm step remains readable at a large origin. An unspecified source stays unitless on every path: hover, pixel labels, analysis series and statistics show bare numbers with no unit suffix and no conversion, including when Automatic is selected. A declared source still converts into the selected display unit. For axis-aligned VTI without explicit GE calibration fields, the imported uniform grid starts at the world position of the first X/Y extent indices (`origin + extent start × spacing`), not at VTK's index-zero origin. Explicit GE calibration fields retain their existing precedence.

`GraphicsImageFileWriter` owns the 2D Save path. It writes the full-resolution source representation rather than the zoomed or color-layer display view. PNG, TIFF, PGM, and PPM are lossless where their source precision is representable; BMP is uncompressed, and JPEG uses a high-quality lossy encode. TIFF uses libtiff when available and otherwise falls back to a Qt TIFF writer. Engine Save orders formats by the current display mode: Image2D and Range2D default to PNG and the other image writers, with `.gfd` later in the list; Surface3D and PointCloud3D default to `.gfd`, then applicable PLY/VTP/VTI/VTS interchange formats. The toolbar Save action becomes available when a complete `GraphicsFrame` with a saveable image or geometry is accepted, before deferred presentation applies it.

The internal `GraphicsViewerFileOperations` owns the Open and Save operations of one viewer: the dialogs, the decode worker with its one waiting Open, the save coordinator and the save progress text. The viewer commits a decoded scene and captures the data to save.

`GraphicsSaveCoordinator` admits one engine save at a time. The toolbar action `GraphicsEngine::saveCurrentData()` and the numeric image action `GraphicsEngine::saveCurrentImage()` share one request path: after the dialog the immutable request moves to the coordinator and the call returns to the GUI event loop; a dedicated single worker executes rendered conversion, format encoding and staged publication. The 2D backends only supply the save source and no longer own a save entry point. The engine checks the occupied slot before capturing a snapshot or opening the dialog and returns silently; the coordinator still rejects a reentrant submission as `Busy`, and neither path starts a second writer or presents a refusal. The coordinator retains the request on the submitting thread until completion, so shared source owners are released there rather than on the worker. Save conversion uses a bounded worker thread limit.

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
RGBA path. This polarity rule does not apply to `PHOTOMETRIC_MINISBLACK`, RGB
or palette pages. Signed int32, float32 and float64 MINISWHITE pages have no well-defined
white point, so their samples load unchanged. The writers write
`PHOTOMETRIC_MINISBLACK`, so a load-then-save round trip keeps the displayed
appearance.

For 8- and 16-bit RGB+A TIFF pages, the native decoder converts explicitly
associated alpha (premultiplied RGB) to straight RGBA at the original bit depth
before publishing the frame. Fully transparent associated pixels have no
recoverable RGB; unassociated samples are left unchanged. A fourth RGB sample is
alpha only when the ExtraSamples tag declares associated or unassociated alpha.
A missing tag or an unspecified fourth sample keeps RGB and the fourth sample as
a channel of unknown role; it is not opacity and does not affect the color. The
Viewer and the singular QImage reader see the same straight-alpha source. This also applies to
8-bit contiguous or planar-separate MINISBLACK Gray+A strips and tiles with explicitly declared
alpha. The native scanline and tile reader expands the stored gray sample into
RGB, preserves alpha, and straightens associated colors. It does not depend
on libtiff's RGBA convenience reader for these pages.

The save snapshot keeps the image and its frame in a `GraphicsImageHandle`.
The native writer reads the scalar channel with `GraphicsChannelReader`. An
integer channel is written as an integer TIFF in the smallest 8, 16, 32 or
64-bit container that holds its declared bits, signed or unsigned as declared;
values stay exact, and a declared width between those containers is widened to
the container width, which is the width a reopened file reports. Floating-point
channels keep 32 or 64 bits. The native save refuses missing samples and any
coverage report that leaves a cell Unavailable or Unknown, with a reason that
recommends GFD. The rendered image save keeps its existing display conversion.
Display windows live in copied display options and do not modify samples.
Cropped native tiles use the full source window. No presentation queue or worker
thread budget is changed.

| Entry/action | Export or analysis contract |
| --- | --- |
| `GraphicsEngine::saveCurrentData()` image formats in 2D | Active source at full source resolution, current scalar window and color view; excludes viewport zoom, overlays and ROI decoration. Range uses its resolved display mapping. |
| `GraphicsEngine::saveCurrentImage()` wide native scalar TIFF | Exact original scalar samples and declared integer type in its smallest 8, 16, 32 or 64-bit integer TIFF container (widened between containers), or 32/64-bit floating-point type; missing samples or non-Measured coverage refuse with a GFD recommendation; display window is ignored. Other formats are not offered for this numeric action. |
| `GraphicsEngine::saveCurrentImage()` other images | Full-resolution rendered source with current color view. |
| `saveCurrentData()` `.gfd`, PLY/VTP/VTI/VTS | Native frame/selected geometry according to each format; no scalar display-window mutation. |
| Numerical analysis and hover | Native image/Range payload and field validity; original precision, independent of scalar display window. |

`renderedSourceImage()` is the explicit rendered export API on the 2D backends.
`analysisSourceNativeImage()` supplies native numeric analysis. The private `fullResolutionSourceImage()`
supplies the QImage or Range2D raster used by the rendered export path. A TIFF chosen through the
ordinary `saveCurrentData()` image-format list is a rendered raster; the explicitly
native TIFF action above is numeric. 3D image export is unavailable; Save does not capture the viewport.

Save captures an immutable `GraphicsSaveSnapshot` before the dialog: the whole scene (`scene`, every populated source root in descriptor order, shared and never deep-copied), the active range, point-cloud and surface aliases and views, and, only in a 2D display mode, the 2D backend's source image (a native image, a `QImage` or a shared RangeFrame) with the current display mappings. In Surface3D and PointCloud3D, and for a scene with only 3D data, no image is captured and no image format is offered; Save never captures the rendered viewport. A fixed-buffer save snapshot detaches the scene roots and each selected image or Range before the dialog or asynchronous write. The selected handle keeps only that resource, its components and an image's explicit registration target Range, copies fixed spans once and keeps local and elastic samples shared. If detaching or publishing fails, the snapshot keeps no handle that holds a device buffer and reports the save failure. `materializeFrame` returns the shared frame directly when no override is present, and both `materializeFrame` and `materializeSelection` retain existing sample allocations by reference without copying sample bytes even across viewer and backend teardown. `prepare` computes the format offer, default extension and filters from the scene, the source format and the writer capabilities without rendering. `execute` resolves the destination and only then materializes active overrides for the chosen format and renders 2D image pixels. A `.gfd` save writes the captured scene directly, so it does not pay the rendered conversion; selected geometry and a changed active payload are copied only when that format is actually chosen. The selection and roots are pinned at the click: a selection or content change while the dialog is open does not change the saved data.

`graphicsSaveScratchTotals()` counts the justified Local scratch in `GraphicsSaveSnapshot` materialize, the range-derived point cloud and surface in `GraphicsSceneFileIO`, and the geometry preview grid. It counts new allocations only, so a frame that already owns its samples contributes zero copies. On the 2×2 uniform-range fixture the complete `.gfd` path records 0 calls (file 487 bytes); a view override calls `materializeFrame` once and still copies 0 bytes (file 547 bytes). PLY derives one 48-byte point cloud (file 299 bytes). VTP derives a surface of 3 allocations and 88 bytes (file 3009 bytes). VTI and VTS materialize the selection with 0 sample copies (files 3740 and 3970 bytes). A 2×2 PNG uses none of this scratch (file 100 bytes). A unit-spacing preview of four points copies 2 allocations and 20 bytes. A retained managed root still saves after the engine is destroyed. Export draws on no producer budget: materializing a view override or deriving export geometry uses Local scratch. Loading a saved file through a producer whose budget is too small returns `Capacity` and publishes no frame, and a save that fails leaves an existing destination unchanged.

`GraphicsSaveCoordinator` gives the save request one worker and one completion
point. The GUI half records snapshot, prepare and dialog stages; the worker half
owns `execute`, rendered conversion, writer encode/write/commit and the final
staged publication. The profiler is thread-local, so the request and worker
reports are separate. Destruction waits for the active job after rejecting new
submissions; a non-blocking drain/detach policy remains open.

Scalar Image Surface is a 3D display payload created from a `GraphicsImage` by the RHI
renderer's worker packing path. The source remains a GraphicsImage, with
pixel-index X/Y and raw-value Z. Double source samples avoid uint32 precision
loss in lookup and picking, and grid pick maps retain source sample identity
across invalid holes; image tabs remain visible while the 3D surface is active.
Eligibility is shared through `graphicsImageCanFormSurface`, based on readable
storage, supported scalar format and dimensions of at least 2x2. There is no
fixed sample-count ceiling. Geometry and picking maps scale with the full grid;
the Viewer prepares and packs the payload on its derived worker. A reported
allocation failure or geometry-container length failure discards the derived
payload without staging replacement arrays, resets pick maps/color pins and logs
`outcome=not-rendered` with `allocation-failed` or `geometry-size-overflow`.
Source storage is retained and later normal input can render again. The scalar
payload derives its status from triangle cells: zero polygons report
`No 3D frame`, including sparse finite samples with retained points/picking maps.
At least one triangle restores the pixel/value summary. Other render paths keep
their existing data-presence rules. This path adds no RangeFrame, physical
units, presentation queue or parallel region.


### File Loading

- Keep decoding off the GUI thread and reject stale completion.
- Preserve mesh topology and range invalid samples.
- Bound text/raster input size before allocation.
- Report errors through the caller-owned diagnostic path, not a native modal window.
