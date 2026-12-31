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
- A text is UTF-8 without a terminator, at most 65536 bytes unless a format sets another limit. A frame can have no other
  text: publishing it refuses one and names it.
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
| Every resource | 1 id, 2 display name, 3 group id, 4 registered resource id, 5 registration, 6 source grid resource id, 7 capture information, 8 initial view (optional), 9 derived source reference (list), 10 raster coverage (optional) |
| Image | 16 width, 17 height, 18–21 channel references, 22 color description, 23 significant bits, 24 physical grid (optional), 25 physical grid reference id (only with grid) |
| Physical image grid | 1 origin, 2 column step, 3 row step (two doubles each), 4 explicit length unit (required optional subrecord) |
| Physical image grid length unit | 1 positive local code (1 mm, 2 µm, 3 nm); missing, zero or unknown is refused |
| Color description | 1 matrix, 2 range, 3 position of chroma |
| Range | 16 width, 17 height, 18 length unit, 19 Z, 20 X/Y coordinate mode, 21–22 X and Y scale, 23–24 X and Y offset, 25 X row step, 26 Y column step, 27 X, 28 Y, 29 intensity, 30 confidence, 31–33 red, green and blue channel, 34 range field, 35 intensity field, 36 confidence field, 37 sensor type, 38 frame id, 39 scalar field (list) |
| Calibrated field | 1 channel of the samples, 2 scale, 3 offset, 4 invalid stored value (exact number, optional), 5 channel of the validity |
| Exact number | 1 integer from 0 to 2^64 - 1, 2 integer below zero, 3 any other number. At most one of them is there; without any, the number is zero |
| Channel reference | 1 source component resource id, 2 channel index; without a component id there is no channel |
| Point cloud | 16 number of points, 17 length unit, 18 X, 19 Y, 20 Z, 21–23 red, green and blue channel, 24 scalar field (list) |
| Surface | the fields of a point cloud, 25 number of triangles, 26 channel of the triangles |
| Scalar field | 1 name, 2 values (calibrated field), 3 field descriptor |
| Field descriptor | 1 id, 2 display name, 3 unit symbol, 4 domain, 5 sample kind, 6 bits per sample |
| Capture information | 1 ticks, 2 ticks per second, 3 clock, 4 content, 5 region (optional), 6 pose (optional), 7 pose reference id, 8 vendor, 9 model, 10 serial number, 11 calibration (optional), 12 attribute (list) |
| Region | 1 X, 2 Y |
| Pose | 1 rotation, 2 translation |
| Calibration | 1 focal length, 2 principal point, 3 distortion model, 4 distortion, 5 stereo baseline (optional number) |
| Attribute | 1 name, 2 unit, 3 type, 4 integer, 5 real, 6 text |
| Initial view | 1 look direction, 2 view up, 3 distance scale, 4 parallel projection |
| Raster coverage | 1 schema (1), 2 ordered source part index (optional number), 3 explicit complete, 4 reported region (list) |
| Reported region | 1 column, 2 row, 3 width, 4 height (logical pixels), 5 state (0 Unknown, 1 Measured, 2 Unavailable) |
| Derived source reference | 1 source component resource ID, 2 ordered part index (optional number; absent means entire component) |
| Source component | 16 source layout, 17 source part samples record (list, one per ordered part) |
| Source part samples | 1 samples (bytes); absent for a part that was not received |
| Source layout | 1 schema (1), 2 reported format identity (optional), 3 reported format name, 4 extent (optional), 5 component address, 6 part layout (list), 7 documented standard physical format (optional), 8 declared channel (list), 9 declared mosaic pattern (optional) |
| Channel | 1 role, 2 sample type, 3 bits, 4 columns per sample, 5 rows per sample, 6 sample position (optional) |
| Sample position | 1 part index, 2 first bit, 3 group step in bits, 4 columns of a group, 5 row step in bits (signed), 6 word bits, 7 byte order, 8 bit order, 9 bit range (list): 1 first bit, 2 bits, 10 a group of columns continues in the next row |
| Mosaic pattern | 1 columns, 2 rows, 3 color (list): 1 channel role |
| Format identity | 1 authority, 2 code (u64), 3 namespace code (optional u64), 4 vendor authority |
| Extent | 1 width, 2 height (optional u64) |
| Component address | optional u64 records: 1 container, 2 group, 3 source, 4 region, 5 component, 6 component type, 7 purpose |
| Part layout | 1 reported format identity (optional), 2 reported format name, 3 storage kind, 4 extent (optional), 5 raster (optional), 6 first bit offset, 7 byte order, 8 bit order, 9 encoding identity (optional), 10 part address, 11 documented standard physical format (optional) |
| Raster | 1 row boundary, 2 row stride bits (optional u64) |
| Part address | optional u64 records: 1 part, 2 part type, 3 data offset, 4 flow, 5 flow offset, 6 reported width, 7 reported height, 8 reported delivered height, 9 reported X offset, 10 reported Y offset, 11 reported X padding, 12 reported Y padding |
| Optional u64 | 1 number (may be zero; presence is conveyed by the containing record) |
| Samples | 1 storage, 2 offset in bytes, 3 count of values |

An enumerator has the value that it has in the frame types, so an enumerator never gets another value either.
The new physical image grid's length-unit subrecord is an intentional field-specific exception: its positive
local codes 1–3 distinguish millimeters from an omitted unit even though the existing enum's millimeter
ordinal is zero. The record is required when the grid is present. The independent reference is ignored and
cleared if the grid is absent, including orphan text that could not otherwise be decoded. An explicitly present
grid's reference follows the ordinary text rules. The selected grid's numeric basis is validated in the same
way as publication. A tagged reader that does not understand fields 24 and 25 can skip them, but that syntax alone does not
promise interpretation or lossless rewriting of the grid. All participants of the pre-release 1.0 contract
are built from the same final SDK; the existing FramePlane generation stays unchanged.
The Range coordinate mode 3 (`AffinePhysical`) uses fields 25 and 26 together with the
X/Y scales and offsets, and a consumer must understand that complete basis.

A record holds at most 4096 resources of a kind, 65535 scalar fields of a resource, 65535 ordered parts of a source
component and 256 attributes in a list. A raster coverage report has at most 256 regions; absent report is distinct from
an explicit complete report or an explicit empty region list (all Unknown). A reported region describes measurement
coverage, not numerical validity or raw sample extent. A matching coverage-aware reader is required to preserve the
new semantics; pre-release integration must not silently drop the optional field. The layout contains no pointer or storage address. The ordered sample span
length, not the format code or reported geometry, is the actual readable byte extent. Source identifiers and
reported zero values remain distinct from absent facts, including optional
reported pixel-format identity. A documented standard physical layout is a
separate optional canonical identity; it does not replace the original report
or add another sample array. No resource has samples of its own: the fields of a Range, a point cloud and a surface and the
channels of an image name source components of the same record, so every sample is stored once. A derived source reference
is provenance and does not claim that samples are shared. Zero and absent part indexes are distinct. The layout version is
mandatory even in a standalone record.
`writeGraphicsSampleLayoutRecord()` and `readGraphicsSampleLayoutRecord()` expose exactly this same nested record
when a consumer needs layout facts independently of the physical storage references.

## Later versions

A record of a later 1.x version can have enumerators that the reader does not know. The frame is still published. What
depends on such a value stays as it is, and the rest can be used:

| Unknown | Effect |
| --- | --- |
| Storage kind, row boundary, byte order or bit order of a part; sample type, byte order or bit order of a declared channel | The bytes are kept. The channels in that part, or that channel, cannot be read, and their readers tell the reason |
| Role of a channel | The channel can be read. An image with several channels of which one has such a role is not shown |
| Matrix or range of a YCbCr image | Each channel can be read. The image is not shown, because its colors would be guessed |
| Position of chroma, domain and sample kind of a field, clock, content, distortion model, type of an attribute | Kept, no effect |
| Length unit, X/Y coordinate mode, registration, state of a coverage region | Publishing refuses the frame, because its geometry could be misread |

A value inside the known ones that contradicts the others is a mistake of the producer and is refused as before. A later
version therefore gives a new way to store or to read samples a new enumerator. A new field alone would be skipped, and the
samples would be read in the old way.

## Writing and reading

- `writeGraphicsFrameRecord()` appends the record of a frame. It asks a `GraphicsSampleLocator` for the storage index and
  offset of each sample array. If it refuses one, the output stays as it was.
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
coverage metadata. Calibrated standalone image grids are part of the finalized pre-release 1.0 contract,
with no new FramePlane version; every participant uses the same final SDK. The additive fields do not
change the GFR2/GFR3 envelope; the GFR3 magic still selects coverage records. The existing literal file
fixtures remain unchanged. The Range-backed height view is not a serialized resource, since its owning
Range and original field already cross the record.
See [FramePlane](frame-plane.md) and [file I/O](../features/file-io.md).
