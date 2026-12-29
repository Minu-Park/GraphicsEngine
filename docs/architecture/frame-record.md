# Frame record

A frame record is a `GraphicsFrame` as bytes, without its samples. It carries a frame between separately built modules
and between processes with a compatible frame-record contract. The samples stay where they are; the record names
their places. The record, not the C++ object layout, is the interface between builds. See
[installed frame types](frame.md#installed-frame-types).

`GraphicsEngine::FrameRecord` (`src/framerecord/`) is an internal target. It links only `GraphicsEngine::Contracts` and
has no Qt, VTK or operating system dependency.

## Tagged records

`TaggedRecord.h` defines the bytes and has no knowledge of frames, so a host can use it for records of its own.

- A record is a sequence of fields: `u32 id`, `u32 size`, then `size` bytes. Everything is little-endian.
- A number has 8 bytes: a two's complement integer or an IEEE 754 double. A boolean and an enumerator are integers.
  Several doubles follow each other in one field.
- A text is UTF-8 without a terminator, at most 65536 bytes unless a format sets another limit.
- A field can be a record of its own, also one that another function writes and reads.

These rules permit additive tagged fields without changing the record syntax:

- The fields come in ascending order of their ids. Only the elements of a list repeat an id.
- A reader skips an id that it does not know.
- A missing field is zero, false, empty or not there, and a writer leaves out a field with that value. New data for
  which zero does not mean "unknown" therefore belongs in an optional record.
- An id never gets another meaning or type. New data gets a new id.

Skipping an unknown field is a property of the tagged syntax, not a promise that an older reader
understands every new resource interpretation. Optional information may be skipped when the remaining
resource retains its meaning. A reader must support a new mode or encoding when that information is
required to interpret the resource. See the matched SDK requirement for affine Range geometry in
[frame creation](frame.md#creating-frames).

One function describes a type for both directions, so a writer and a reader cannot disagree. A number that does not fit
the type of its field, a wrong size, a wrong order or a cut record is refused.

## Fields of a frame

The numbers never change after GraphicsEngine 1.0.0. `GraphicsFrameRecordTests` compares a frame that uses every field
with bytes written by hand from this table, and holds the values of the enumerators.

| Record | Fields |
| --- | --- |
| Frame | 1 source name, 2 cohort id, 3 frame id, 4 frame number (optional), 5 attribute (list), 6 loaded from a file, 7 kinds of resources in the file, 16 image (list), 17 Range (list), 18 point cloud (list), 19 surface (list), 20 source component (list) |
| Frame number | 1 number; without this record the source gave none |
| Every resource | 1 id, 2 display name, 3 group id, 4 registered resource id, 5 registration, 6 source grid resource id, 7 capture information, 8 initial view (optional), 9 original sample alias (list), 10 derived source reference (list), 11 raster coverage (optional) |
| Image | 16 width, 17 height, 18 stride, 19 pixel format, 20 packing, 21 bits per pixel, 22 declared mono source bits, 23 source format, 24 frame sequence, 25 pixels |
| Range | 16 width, 17 height, 18 length unit, 19 X/Y coordinate mode, 20–22 X, Y and Z scale, 23–25 X, Y and Z offset, 26 range bits, 27 intensity bits, 28 confidence bits, 29 range field, 30 intensity field, 31 confidence field, 32 sensor type, 33 frame id, 34 Z, 35 X, 36 Y, 37 valid mask, 38 intensity valid mask, 39 confidence valid mask, 40 intensity, 41 confidence, 42 raw range, 43 raw intensity, 44 raw confidence, 45 RGB, 46 X row step, 47 Y column step |
| Point cloud | 16 coordinate unit, 17 XYZ, 18 RGB, 19 scalar field (list) |
| Surface | the fields of a point cloud, 20 triangles, 21 scalars |
| Scalar field | 1 name, 2 field descriptor, 3 values |
| Field descriptor | 1 id, 2 display name, 3 unit symbol, 4 domain, 5 sample kind, 6 bits per sample |
| Capture information | 1 ticks, 2 ticks per second, 3 clock, 4 content, 5 region X, 6 region Y, 7 pose (optional), 8 pose reference id, 9 vendor, 10 model, 11 serial number, 12 calibration (optional), 13 attribute (list) |
| Pose | 1 rotation, 2 translation |
| Calibration | 1 focal length, 2 principal point, 3 distortion model, 4 distortion, 5 stereo baseline |
| Attribute | 1 name, 2 unit, 3 type, 4 integer, 5 real, 6 text |
| Initial view | 1 look direction, 2 view up, 3 distance scale, 4 parallel projection |
| Raster coverage | 1 schema (1), 2 ordered source part index (optional number), 3 explicit complete, 4 reported region (list) |
| Reported region | 1 column, 2 row, 3 width, 4 height (logical pixels), 5 state (0 Unknown, 1 Measured, 2 Unavailable) |
| Original sample alias | 1 typed sample channel (1 image pixels, 2 Range Z), 2 source component resource ID, 3 ordered part index |
| Derived source reference | 1 source component resource ID, 2 ordered part index (optional number; absent means entire component) |
| Source component | 16 source layout, 17 source part samples record (list, one per ordered part) |
| Source part samples | 1 samples (bytes) |
| Source layout | 1 schema (1), 2 reported format identity (optional), 3 reported format name, 4 extent (optional), 5 component address, 6 part layout (list), 7 documented standard physical format (optional), 8 declared channel (list), 9 declared mosaic pattern (optional) |
| Channel | 1 role, 2 sample type, 3 bits, 4 columns per sample, 5 rows per sample, 6 sample position (optional) |
| Sample position | 1 part index, 2 first bit, 3 group step in bits, 4 columns of a group, 5 row step in bits (signed), 6 word bits, 7 byte order, 8 bit order, 9 bit range (list): 1 first bit, 2 bits |
| Mosaic pattern | 1 columns, 2 rows, 3 color (list): 1 channel role |
| Format identity | 1 authority, 2 code (u64), 3 namespace code (optional u64), 4 vendor authority |
| Extent | 1 width, 2 height (optional u64) |
| Component address | optional u64 records: 1 container, 2 group, 3 source, 4 region, 5 component, 6 component type, 7 purpose |
| Part layout | 1 reported format identity (optional), 2 reported format name, 3 storage kind, 4 extent (optional), 5 raster (optional), 6 first bit offset, 7 byte order, 8 bit order, 9 encoding identity (optional), 10 part address, 11 documented standard physical format (optional) |
| Raster | 1 row boundary, 2 row stride bits (optional u64) |
| Part address | optional u64 records: 1 part, 2 part type, 3 data offset, 4 flow, 5 flow offset, 6 reported width, 7 reported height, 8 reported delivered height, 9 reported X offset, 10 reported Y offset, 11 reported X padding, 12 reported Y padding |
| Optional u64 | 1 number (may be zero; presence is conveyed by the containing record) |
| Samples | 1 storage, 2 offset in bytes, 3 count of values |

An enumerator has the value that it has in the frame types, so an enumerator never gets another value either. One that
the reader does not know passes through in the capture information. Elsewhere it decides how samples are read, so
publishing refuses the frame. The appended Range coordinate mode 3 (`AffinePhysical`) uses double fields 46
(`xRowStep`) and 47 (`yColumnStep`) together with the existing X/Y scale and offset fields.
Older modes keep the zero defaults and their original record bytes. An affine producer and consumer must
understand that complete basis.

A record holds at most 4096 resources of a kind, 65535 scalar fields of a resource, 65535 ordered parts of a source
component and 256 attributes in a list. A raster coverage report has at most 256 regions; absent report is distinct from
an explicit complete report or an explicit empty region list (all Unknown). A reported region describes measurement
coverage, not numerical validity or raw sample extent. A matching coverage-aware reader is required to preserve the
new semantics; pre-release integration must not silently drop the optional field. The layout contains no pointer or storage address. The ordered sample span
length, not the format code or reported geometry, is the actual readable byte extent. Source identifiers and
reported zero values remain distinct from absent facts, including optional
reported pixel-format identity. A documented standard physical layout is a
separate optional canonical identity; it does not replace the original report
or add another sample array. A source part referenced by an exact typed view is still stored
only once: image pixels (25) or Range Z (34) are omitted for that alias. The receiver reconstructs the immutable
typed view from the source part after placement, with the format, row layout, extent, native byte order and
alignment appropriate to the view. The supported exact views include standard single-raster Mono, Bayer and interleaved RGB/BGR in the documented
storage layouts, dense native-endian Coord3D_C32f and a single JPEG encoded
part with a standard GenTL payload-type or part-data-type identity and known
positive dimensions. JPEG uses the actual compressed span length, not a
raster-derived length, and is stored only once like other original samples.
All other source parts can be retained independently from any interpreted representation. A genuinely
converted resource retains its own sample array and a derived source reference; unlike a sample alias, a reference
does not claim that its samples occupy the original storage. Zero and absent part indexes are distinct. The layout version is
mandatory even in a standalone record.
`writeGraphicsSampleLayoutRecord()` and `readGraphicsSampleLayoutRecord()` expose exactly this same nested record
when a consumer needs layout facts independently of the physical storage references.

## Writing and reading

- `writeGraphicsFrameRecord()` appends the record of a frame. It asks a `GraphicsSampleLocator` for the storage index and
  offset of each sample array. It refuses a text that is not UTF-8 or too long, because no reader would take it, and then
  leaves the output as it was.
- `readGraphicsFrameRecord()` publishes the frame of a record on the context of the caller. It asks a
  `GraphicsSampleProvider` for the samples at each place, which refuses a place outside its storage. The samples of the
  frame are that storage, not copies. The error of the provider is passed on.
- `checkGraphicsFrameRecord()` applies the same rules without publishing and without reading a sample. A host uses it
  before it has mapped the storage. The one rule that it leaves out is that the triangles of a surface refer to existing
  points.

The content comes from the `GraphicsFrameContentPool` of the context and keeps the capacity of its existing resource
strings. The established typed-resource steady-stream regression still allocates nothing. Source layout metadata has
ordered part descriptors and optional identities of its own; no equivalent allocation-count claim is made for those
descriptors. A refused record publishes nothing and returns its content.

GFD files use their own aligned, streamed container for frame resources (without transport-wide typed-resource limits).
Source component layout records and source relation records use the same descriptor codec as FrameRecord, so their meaning
does not depend on the container. The original-layout/typed-relation shape is introduced in the coordinated pre-release
FramePlane protocol generation 8 and class retirement in generation 9. Generation 10 adds explicit raster
coverage metadata; the same exact Hello-version rule keeps it from silently disappearing on older readers.
See [FramePlane](frame-plane.md) and [file I/O](../features/file-io.md).
