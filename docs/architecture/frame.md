# Frame identity, storage and lifetime

## Validation and frame content

`GraphicsFrame::isValid()` and `validationFailureReason()` share an allocation-free
rule evaluator returning an error enum and borrowed resource context. Only the
rejection formatter constructs strings; valid admission copies no IDs. Every text must be UTF-8 and at most 64 KiB
long, and a frame has at most 4096 resources of one kind and 65535 scalar fields in a resource. Duplicate
IDs retain quadratic comparisons over normally small resource collections.
`graphics_frame_detail::payloadProblem()` holds the rules of one payload and the text for
each. A frame that passes can be written to a GFD file and to the frame wire, apart from the
size limits of the wire, so a producer learns about a mistake when it publishes and not when
somebody saves.

- `GraphicsFrame`: the Qt-free authoritative payload containing identified collections of `GraphicsImage`, `RangeFrame`, `PointCloudData`, `SurfaceMeshData`, and original `GraphicsSampleComponent` resources, resource-local views, registration/group relationships, and shared metadata.
- Frame content ownership: `GraphicsFrameContentPool` (header-only Core with no frame record or IPC dependency) is a bounded, thread-safe slot pool of `GraphicsFrameContent`. Each content it hands out is owned by a `std::allocate_shared` control block placed inside its slot; the control block's allocator holds the pool, so the pool outlives every outstanding frame, and the slot returns to the free list only when the control block is deallocated. The last frame reference, on any thread, calls `GraphicsFrameContent::reset()`, which drops every span, view, relationship and metadata value while keeping constructed elements and string capacity. A `GraphicsFrameContext` carries an optional pool owned by its source: the Local context and each `GraphicsLocalFrameContextSource` own pools of `kLocalContentPoolCapacity` (8) slots, a frame-plane producer session owns one pool of its granted credit count plus two slots shared by `context()` and `frameSource()`, and the host and reader sessions decode into bounded session pools. `GraphicsFrameAssembler` takes its content from the context's pool on first use and `publish()` hands it to the frame without allocating. A context without a pool, or with an exhausted pool, takes a heap content instead; that fallback is never a failure and is counted in `Stats::fallbacks`, `GraphicsFrameContentPool::unpooledAllocations()` (per binary module on Windows), `GraphicsLocalFrameContextSource::contentPoolStats()`, and `GraphicsFramePlaneStats::contentPoolFallbacks`. The assembler keeps up to four reserved allocations inline and records any further ones in `GraphicsFrameContent::reservedRecords`, a reusable list that rides in the pooled slot (cleared at publish, abort and reset, never copied by `revise()`), so a steady frame with any number of reserves, such as a Camera Stereo frame, allocates nothing once the slot is warm. Each `GraphicsProducer::context()` owns a pool of `kLocalContentPoolCapacity` (8) slots, the Local rule, because a Managed producer is bounded by bytes rather than slots or credits; the pool moves with the producer and outlives it while frames are outstanding.
- Resource recycling: `GraphicsFrameContent` holds each resource kind in a `GraphicsResourceList`, which recycles by count. Only the first `size()` elements belong to the frame; elements past it stay constructed for reuse, `clear()` resets used elements without destroying them, and storage grows only past the high-water mark. Canonical source slots may retain cleared identity string capacity internally; inserting a default source or a source with an absent report exposes no reported identity. A retained published frame keeps its own metadata and spans. `GraphicsFrame::images()`, `ranges()`, `pointClouds()` and `surfaces()` return a `GraphicsResourceView` over the used prefix. The `add*()` calls of the assembler and the content take `std::string_view` names and a const or rvalue payload and copy-assign both into the next recycled element; an rvalue payload hands over its span references and is left in its default state, a const payload is copied and the caller keeps its references. Metadata that is assigned to `metadata()` reuses its strings in the same way. A producer that keeps its names, metadata and payload descriptors for the run therefore allocates nothing per frame once its pool slot is warm; descriptors can also be assigned on `content().ranges.back()` after adding a fresh payload.

## Creating frames

`GraphicsEngine/GraphicsFrame.h` is the one header that a consumer and GraphicsEngine code
include for the frame types. The rules that a producer sees are in [the API design](engine-api.md#creating-a-frame). Its implementation:

- `GraphicsFrameBuilder` is the public class. It calculates sizes and offsets and leaves
  storage and publication to `GraphicsFrameAssembler`, which places samples through
  `reserve<T>()`, `copy()`, `adopt()` and `borrow()`.
- Names that no consumer needs are in the namespaces `graphics_frame_detail`, `graphics_channel_table`,
  `graphics_channel_detail` and `graphics_format_detail`, which can change in any version: the
  assembler, allocations, contexts, content pools, write regions, layout planning and the tables of formats. GraphicsEngine
  code and a host that supplies frame memory include `src/engine/GraphicsFrameInternals.h`,
  which brings them into the global namespace and is not installed.
- `GraphicsFrameContextSource::beginFrame()` and `contentPool()` are private virtual
  functions. A host implements them, and only the builder and GraphicsEngine code call
  them, through `GraphicsFrameContextAccess`.
- `add*()` with a shape puts the resource into the content and keeps a pending record.
  Obtaining memory adds up all pending records, calls `beginFrame()` with exactly that
  size when the builder has a host source, reserves one block and gives each resource its
  part. The block is sealed at once; its samples stay writable until `publish()`.
- Eight pending records fit in the builder. A frame that adds more resources before the
  first access allocates a list for the rest; otherwise a warm stream allocates nothing.
- With a host source the content is needed before `beginFrame()`, so it comes from
  `GraphicsFrameContextSource::contentPool()`. The default is the pool of the Local
  context; a source that lets more frames exist at once returns its own, as the frame plane
  producer session does.
- A source whose private `fixedBufferBytes()` is not zero already owns the buffer of this
  frame. The builder binds it at construction. Aligned samples inside the buffer stay where they are, with every
  byte that the source delivered, also the padding of rows. Several resources can refer to the same bytes. Missing
  samples are not written anywhere; a part ends at its last delivered byte.
  Further resources are written to zeroed scratch memory and placed into free parts of the
  buffer at `publish()`. Misaligned samples or a resource that does not fit
  move the whole frame to `beginFallbackFrame()` with one copy, and samples that lie
  partly outside the buffer are an error.
- A frame in a fixed buffer keeps a device buffer busy. Whatever keeps a frame without a
  bound, such as a viewer snapshot or Save, first copies it with `detachFixedBufferFrame()`;
  display and frames in ordinary or elastic shared memory are not copied. A Save snapshot
  also detaches each selected image or Range into a frame with only that resource, its
  source components and, for an image, its explicit registration target Range. Registration,
  coverage and bytes stay the same, elastic and local samples stay shared, and a copy or
  publication failure clears the handles and reports the failure instead of keeping the
  device buffer.
- A `GraphicsImage` holds no samples. Its `channels` refer to a source component of the same frame. `addImage()` with a
  `GraphicsImageSource` or a shape adds that component as `<image id>.samples`; `addImage()` with a component uses an
  original that the producer declared. Generated sample, triangle and edit component IDs (`.samples`, `.triangles`,
  `.edited`) share the frame's namespace with images, ranges, point clouds, surfaces and source components. When a
  generated name is already used when the component is added, the builder adds the first free `-2`, `-3` and so on
  suffix. The resulting ID is immediately available in the resource’s channel references and is not reassigned:
  later declarations must avoid it, just as they must avoid other existing IDs. Declare potentially conflicting
  producer IDs first. A later declaration that reuses an assigned name remains a duplicate-ID error at publication;
  automatically renaming it would invalidate channel references already copied by the producer.
- Rows of a `GraphicsImageSource` that are copied are stored without padding. Aligned samples in the memory of
  `reserve(bytes)` are used in place and keep the source stride. No path converts a sample or changes the order of its
  bytes.
- A `RangeFrame` holds no samples. Its fields refer to channels of source components in the
  same frame: to the original that a camera delivered, or to samples that the producer adds
  with `addZ<T>()`, `addX<T>()`, `addIntensity<T>()`, `addColor<T>()`, `addValidity()` and
  so on. T is the type of the stored numbers, any integer, `float` or `double`, and `scale` and `offset` of the field tell what
  they mean, so nothing is converted. Added samples lie in the component `<range id>.samples`,
  one part for each call. `addX()` and `addY()` select the `ExplicitXY` mode.
  A regular grid in `AffinePhysical` mode has metadata only: the six double
  origin/basis coefficients on `RangeFrame` give physical XY of every original
  row-major sample, with no extra X/Y spans, sample allocation or copy. Z,
  validity, auxiliary fields, source relationships and storage accounting keep
  their existing meaning. A consumer must
  understand the basis rather than treat it as a diagonal grid. Before an embedding
  application enables affine input, verify that its display and API descriptions and any
  script input and output projections preserve both basis vectors and the source length unit.
  Geometry-engine acceptance alone is not that integration acceptance.
- `addZ(samples)` and the same form of the other calls describe existing samples: dense numbers
  of this computer, row by row. They must stay readable until publication. Samples that are
  aligned and wholly inside the fixed buffer or the latest reservation stay where they are;
  others are copied once into the memory of the frame. In a fixed frame there must be enough
  free bytes for everything else that the frame adds. Otherwise the builder takes the usual
  whole-frame fallback. A retained fixed frame prevents the device slot from being returned
  until the last reader releases it.
- Samples with row padding, another byte order or several values side by side need no copy
  either: declare the original with `addSourceComponent()` and refer to its channels.
- `PointCloudData` and `SurfaceMeshData` follow the same rules. Every channel of their fields
  has one row with a sample for each point, for example a coordinate component of a device.
  `addXyz<T>()` and `addColor<T>()` add their three values side by side, and the derived
  geometry of a Range has Float64 coordinates if Float32 would round them. The corners of the
  triangles are integers of any size, three columns for each triangle, and publication checks
  that each of them is the index of a point.
- A cloud with 0 points and a surface with 0 points or 0 triangles are results: the device looked and measured nothing.
  Such a frame is published with everything else that belongs to it, so a producer needs no code of its own for the
  case. The `add*()` calls add no samples then and accept a null address, the fields refer to none, and scalar fields
  keep their names. A viewer shows an empty scene. An image and a Range always have a size; their samples can be invalid.

## Images

A [`GraphicsImage`](../../include/GraphicsEngine/frame/GraphicsImage.h) has a size and names the channels that make up the
picture: one channel, or red, green and blue with an optional alpha, or luma and both chroma channels. `publish()` refuses
other combinations. What the numbers are and where they lie belongs to the source component, so an image of any format and
an original of any format are the same thing, and nothing is stored twice.

```cpp
builder.addImage("image", {pixels, width, height, GraphicsPixelFormat::Mono12p});  // samples in one plane

auto original = builder.addSourceComponent("planes", layout, {{y, yBytes}, {uv, uvBytes}});
builder.addImage("image", original);                                               // any described layout
```

- `GraphicsPixelFormat` has the names and numbers of PFNC and GigE Vision. The name fixes the arrangement: `Mono12` has one
  sample in the low bits of each 16-bit word, `Mono12p` has no gaps, and `Mono12Packed` has two samples in three bytes.
  Nothing is guessed from the stride.
- A code that this version does not know is kept with its image, because a device can report a format that is newer than
  the producer. The reader of the image tells why it cannot read it, and a later version can. The size of a row follows
  from the code, whose bits 16 to 23 state the bits of a pixel in both standards. Padding is not removed. Only the code 0
  is refused, and so is a component that reports no format at all.
- Such an image names channel 0 and sets `channelsUnknown`, because this version cannot know how many channels there are. A
  version that knows the format names all of them when it reads the record or the file, and drops a `significantBits` that
  contradicts the format. If the channels do not make up a picture, the image keeps the mark and is not shown. Without the
  mark channel 0 means that channel only. `addImage()` sets the mark, and a producer that then names a known channel itself
  needs to do nothing more.
- `GraphicsImageSource::byteOrder` states the order of the bytes of samples in words. Unspecified means the order of this
  computer. The frame keeps the order of the source.
- A pixel is what GenICam counts as one: three components of RGB, two of YCbCr 4:2:2 and BiColor, one of Mono and Bayer.
- `significantBits` tells that a sensor delivers fewer bits than its samples have, for example 12 in `Mono16`. `publish()`
  refuses more bits than the samples have. `edit()` keeps the statement, because its copy holds every stored value.
- `color` describes matrix, range and position of chroma where the name of the format does not. A frame never says what a
  view assumes without either.
- Samples behind the readable bytes are missing, not zero. A shortened transfer can end anywhere, also before the last rows.
  `GraphicsImageSource::bytes` is the number of bytes that arrived. Left out, every row is complete. Zero means that nothing
  arrived, as in a source component, and `publish()` refuses such an image.
- A part of a component that was not received at all has zero bytes: `{{y, yBytes}, {}}`. It keeps its place, so the numbers
  of the other parts and of the channels do not change, and all its samples are missing. At least one part needs bytes.
- Compressed JPEG samples are a component with an encoded part, and the image names its channel 0.

Inside the engine, code keeps an image with its frame as a `GraphicsImageHandle` and opens a `GraphicsImageReader`
(`src/data/GraphicsImageReader.h`) for one operation. The reader recognizes the usual arrangements and gives loops their
rows. Every other arrangement has the family `Channels` and is read through channel readers. `stored(channel, x, y)` returns
NaN for a sample that is missing or not finite, and `visit()` selects a typed reader once for a loop. The
[2D view](../features/image.md) shows an image of the family `Channels` through a converted copy; everything that reads
values uses the original.

### Physical image grids and Range height views

An image can optionally own a calibrated `GraphicsPlanarGrid`, independently of the sample source, color, numerical
validity, raster coverage, camera intrinsics and pose. The unit is stated explicitly (mm, µm or nm); there is no
calibration when the optional grid is absent. A default-emplaced grid, unknown unit, non-finite origin or zero,
non-finite or nearly collinear basis is refused. The same normalized direction test is used by affine Range
validation: each step is scaled before normalization, and the absolute cross product of the two unit directions
must exceed exactly 64 times double epsilon. The test concerns the reported double values, not an estimate of
producer quantization. Extreme finite step ratios are not rejected because of an overflowing or underflowing
unnormalized determinant.

The origin is the center of pixel (0,0); the column and row steps are the independent physical displacements of
one column and row, including rotation, reflection, scale and shear. `physicalAt()` and `pixelAt()` map fractional pixel
centers without clipping, `distance()` returns a length and `area()` returns square length units. The latter two do
not need rounded absolute physical positions; an unrepresentable result is absent. Scaled double intermediate
products and cancellation-aware addition avoid losing a representable result merely because of an enormous
opposing origin and step. The results have double precision; neither the grid nor its inverse restores subpixel
information that has already rounded away from a supplied coordinate. `GraphicsLengthUnit.h` is
independent of the resource definitions. The optional grid holds no samples and its coordinate reference is a
separate string for pooled reuse. An empty reference means a local mapping; a reference is not a coordinate
transform. An orphan reference is cleared before publication/record text validation and is not serialized.

`GraphicsFrameBuilder::edit()` is a declared same-grid sample edit: the explicit calibration and reference stay.
A crop, reflection, transpose, resize or other spatial change, even one preserving the dimensions, must explicitly
compose its new mapping or call `image.clearPhysicalGrid()`. Use `image.setPhysicalGrid()` and
`GraphicsPlanarGrid::reindexed(oldOrigin, oldColumn, oldRow)` to compose a new grid in old pixel-center coordinates.
For a crop at (x,y), use origin (x,y) and steps (1,0),(0,1); for a horizontal flip, origin (width−1,0),
steps (−1,0),(0,1); for transpose, origin (0,0), steps (0,1),(1,0). Newly added/derived images do not
automatically inherit a calibration from the sample source.

`effectiveImageGrid(frame, id)` uses an explicit image grid even where an independently calibrated Range has
another reference or grid. It never compares or overwrites reported facts. In its absence only a same-view
registered uniform/affine Range with a known metric unit can supply an effective grid. The corresponding
Range column is `(imageColumn + 0.5) * rangeWidth / imageWidth - 0.5`, and likewise the row: pixel centers
and outer pixel edges, not just endpoints, correspond. Provenance and the supplying resource ID distinguish
this mapping from an explicit image calibration, and no Range reference ID is invented. With unreported
unit, explicit irregular XY or no matching registration there is no effective affine map.

`rangeHeightView(frame, rangeId)` returns a shallow-owning `GraphicsRangeHeightView` of an existing Range; it
does not publish another resource or allocate an image sample array. Its dimensions, measurement description
and length unit are the Range's; `read()` is the same calibrated field reader as `frame.read(range.z)`, exposing
stored exact values, scale/offset, invalid value and validity channel. A pixel-grid or explicit-XY Range still
has a height raster, but no uniform/affine grid is inferred. Its reported coverage is the Range's own
report or, if none, an applicable report of the exact Z source part and identical raster grid (the report
about a different part or smaller grid says nothing about it). No report remains unreported, independently
of numerical validity. Borrowed descriptions and coverage live while the owning immutable frame/view lives.

The public data and coordinate contract does not change the existing 2D pixel-domain UI, profile axes or
ROI selection. Independent height-image measurement binding and any resampled/irregular-grid projection
are separate features.

## Standard source format identities and layouts

The source-description contract in `GraphicsSampleLayout.h` and the identity
inventory in `GraphicsFormatRegistry.h` are the foundation for representing
machine-vision source data without converting it to a legacy display format.
The original reported encoding identity is a source fact: a standard PFNC or
GenTL identity where reported; vendor namespaces are retained when applicable.
An absent report is distinct from a numeric code zero. A documented exact
standard physical layout can be stated separately without relabelling that
reported identity or claiming a conversion.
`GraphicsSampleComponent` retains the exact ordered readable byte spans of that
source.

- A `GraphicsFormatIdentity` has an authority and an unsigned 64-bit code, with
  an optional transport namespace and vendor authority. A standard registry key
  is an exact PFNC or GigE Vision key with no additional namespace/vendor scope.
  Transport-native codes and labels can be retained without treating them as
  canonical aliases. GenTL buffer payload-type and multipart-data-type IDs
  have separate standard domains (`GenTL.PayloadType` and
  `GenTL.PartDataType`), not PFNC pixel-format keys. The registry does not guess an interpretation from the
  encoded pixel width or a display name. A known identity is not a declaration
  of decoder, display, numeric analysis or storage conformance.
- `GraphicsSampleComponentLayout` has the optional reported format of the logical
  component, optional sample extent and source identifiers, and an ordered list
  of parts. Each part describes its own format where reported, sampling extent, bit and
  byte order and physical storage kind: raster, array, encoded or opaque. A
  format label, source container/part/flow offsets and optional reported IDs
  are provenance, not addresses in local frame memory. Zero and an absent
  identifier are distinct. The existing capture, calibration and frame
  identity contracts remain the owners of that metadata.
  Optional `standardLayoutFormat` on a component or part states a documented
  exact physical encoding as a canonical PFNC or GigE Vision key. It is not a
  second reported ID and needs no additional sample array. Omit it when the
  report itself establishes the same standard encoding. In a single-part
  raster, explicit compatible component and part facts must agree. A missing or unrecognized
  identity still preserves the original readable bytes without inventing semantic values. Encoded codec identity
  remains separate from these pixel layout identities.
- A plane has its own sampling grid and row layout; do not assume one
  byte-strided image for a planar or semiplanar component. A line-padded raster
  may report a physical row stride in bits. An image-continuous packed raster
  can have groups crossing a row boundary, so the descriptor does not pretend
  that the row has a single affine stride. The first-bit offset belongs to the
  source part, including linear arrays. An encoded or opaque part does not need
  fictitious raster geometry. The readable byte extent belongs to the
  associated byte span, not to a separate descriptor length.
- `addSourceComponent()` takes existing immutable input bytes; it retains
  the actual readable extent including declared padding. Byte parts
  inside reserved/fixed storage stay in place, even at unaligned byte offsets. Other parts move directly into
  the final allocation. No conversion, row clearing or endian swap modifies
  original source bytes.
- A resource refers to the channels of a source component directly, for example an image with
  `builder.addImage("image", original)` and a Range with `range->z.samples = original.channel(0U)`, whatever the stored
  type and the row padding are. Several resources can use the same samples.
- `derivedFromSources` of a descriptor names the component, and optionally its ordered part, from which a producer
  calculated the samples of a resource. It is provenance only: such a resource has samples of its own. A resource that
  refers to a component needs no such entry. A Range that GraphicsEngine restores or projects from points names the
  components with the samples that it used.
- The content that a producer reports, such as Range, Disparity, Confidence or Intensity, names the numbers of an image in
  the readout. Neither it nor a standard identity establishes a unit, a calibration or a number that marks a missing
  measurement. A Range states those.

Opening a GFD file that has one source with exactly one component and no resource adds the resource that shows it. The new
resource refers to the samples of the file and copies nothing:

- An organized Range, if the component has three complete channels A, B and C and its capture attributes report calibrated
  Cartesian millimeters without scale, offset and invalid marker: content Range, the texts
  `Scan3dOutputMode=CalibratedABC_Grid`, `Scan3dCoordinateSystem=Cartesian` and `Scan3dDistanceUnit=Millimeter`, and for each
  coordinate the reals `Scan3dCoordinateScale[CoordinateA]` = 1 and `Scan3dCoordinateOffset[CoordinateA]` = 0 and the boolean
  `Scan3dInvalidDataFlag[CoordinateA]` = false. Coverage must be absent or complete.
- Otherwise an image, if the component is one that an image can name.
- Otherwise nothing. The original stays in the frame.

Reading a file in general, frame records and live frames add nothing.

### Channels and the reader

`graphicsChannelLayout()` turns the layout of a source component into channels
([`GraphicsSampleChannels.h`](../../include/GraphicsEngine/frame/GraphicsSampleChannels.h)).
A channel says what the stored numbers are (role, unsigned, signed or floating
point, number of bits, pixels that share a sample) and where each of them is.
`GraphicsChannelReader` reads them, whatever the format is. An integer has 1 to 64 bits, a
floating-point number 16, 32 or 64:

```cpp
const GraphicsSampleComponent& source = frame.sourceComponents()[0].payload;
const GraphicsChannelLayout layout = graphicsChannelLayout(source.layout);
if (const auto red = layout.find(GraphicsChannelRole::Red))
{
    const GraphicsChannelReader reader(source, layout, *red);
    if (!reader) return reader.problem();            // for example an unreported byte order
    std::optional<double> stored = reader.value(x, y);
}
```

- Values are the numbers that the producer stored. Calibration is not applied.
- `value()` and `visit()` give a `double`, which holds integers of up to 53 bits. A
  larger one becomes the nearest `double`; `exactValue()` returns it as a
  `GraphicsNumber`, and `readRow<std::int64_t>()`, `readRow<std::uint64_t>()` and `view()`
  do not round either. `hasWideIntegers()` tells that a channel has such samples.
  `GraphicsFieldReader::physical()` and its loops apply the scale and the offset of a field to
  the integer itself, so 2^53 + 1 with the offset -2^53 is 1.
- `readRow()` converts a row and refuses a type that cannot hold every value,
  unless the caller allows the loss. An exact floating destination whose
  significand can hold the wide integer channel receives the stored integer
  directly, without conversion through double; missing samples remain NaN.
  A floating `AllowLoss` read retains the double-valued conversion.
  `view<T>()` gives the samples themselves if
  the memory already holds aligned numbers of that type. `visit()` compiles a
  loop for the kind of storage and is meant for whole images.
- The channels of a standard format come from the table in
  [`GraphicsStandardChannels.h`](../../include/GraphicsEngine/frame/GraphicsStandardChannels.h).
  `RGB10V1Packed` and `RGB12V1Packed` have no entry, because the published
  documents do not define their byte arrangement, and neither have the six
  deprecated identities.
- For any other format the producer declares `layout.channels`, and
  `layout.mosaic` for a color filter. `publish()` refuses a declaration that is
  not complete, and tells why. A channel without a position is kept as known but
  unreadable. Frame records and GFD files store declared channels with the layout.
- Declared channels always count, also for a standard format. A later version can
  describe a format that a producer had to describe itself, and a stored frame must
  keep its meaning. A producer leaves them out for a format that GraphicsEngine knows.
- A missing fact, such as the distance between rows or the byte order of 16-bit
  words, is a `problem` with a text. It is never guessed.
- A default states nothing either. A declared position with words of more than 8 bits names their byte order, and
  `publish()` refuses one without it or one that contradicts the order that its part reports. The height of a Range is
  `Native` until its producer calls it calibrated, like every other field. A distance of 0 between the rows or the
  samples of a declared channel is one that its producer left out, and is refused if there is more than one of them.
- `publish()` refuses a field whose scale is 0, because every sample would then have the same value.
- Some descriptions look odd and are accepted on purpose. `significantBits` can be 12 for `Mono32f` samples of a 12-bit
  sensor. The matrix of an RGB image has no effect. `lengthUnit` with a `PixelGrid` is the unit of Z. A mosaic channel
  without a pattern can be read, but its colors are unknown. Two scalar fields can have the same descriptor id, because
  only their names tell them apart. The points of a cloud can be more or fewer than the cells of its source grid.
  A viewer replaces a direction or a distance of an initial view that it cannot use.
- A sample beyond the received bytes is missing: `value()` returns nothing and a
  loop gets NaN. No read leaves the readable bytes of a part. `isComplete()` is true
  exactly when every sample of the channel can be read from those bytes, also for
  big-endian words and rows whose length is not a multiple of a word.
- A reader keeps the memory of its frame. Use it within one operation.

The channels describe positions inside line-padded, image-continuous and planar
storage, also with rows from the bottom up, other bit orders and samples split
into several bit ranges. In image-continuous storage a group of samples may
begin in one row and end in the next, as the pixel pairs of a GigE Vision packed
image with an odd width do. Tiled, interlaced and compressed samples have no
position.

A `GraphicsField` ([`GraphicsField.h`](../../include/GraphicsEngine/frame/GraphicsField.h))
refers to the channel of one measured quantity and holds its calibration, so the
samples stay as the producer stored them. The frame opens it:

```cpp
GraphicsField height;
height.samples = {"range", 0};      // source component and channel
height.scale = 0.001;
height.offset = 100.0;
height.invalidValue = -32768;       // compared exactly with the stored value

const GraphicsFieldReader z = frame.read(height);
if (!z) return z.problem();
z.value(x, y);                      // as stored, also for an invalid sample
z.physical(x, y);                   // value * scale + offset, nothing for an invalid sample
```

- A value that is not finite, before or after the calibration, and a sample
  beyond the received bytes are invalid without a declaration. `validity` refers
  to a channel of the same size in which zero marks an invalid sample. A mark
  that is missing or not finite says nothing, so it marks an invalid sample too.
- `visit()` gives a loop the calibrated values, with NaN for invalid samples.
  `visitAs<T...>()` does the same for a large loop, which is compiled only for
  the storage types T and once for all others.

A Range consists of such fields, and display, analysis and export read it through
field readers. A point cloud and a surface consist of them too. An image names channels without a calibration.

A component that a resource refers to belongs to it. A frame that keeps only some
resources, and a frame that leaves a fixed buffer, take the referenced components
along. `publish()` refuses a reference to a component or channel that the frame does
not have, and a channel whose size differs from the resource.

### Registry reference snapshot

The table records the standard names and numeric identities as facts, without copying
the descriptive publication text:

- [GenICam PFNC 2.5](https://www.emva.org/wp-content/uploads/GenICam_PFNC_2_5.pdf)
  (2026-11-04), in particular §§3.2, 6.1.1, 6.7 and 7.3 for component order,
  word layout and line/image boundaries.
- [GenICam Pixel Format Names and Values](https://www.emva.org/wp-content/uploads/GenICamPixelFormatValues.pdf),
  value-list edition 2026-05-13, SHA-256
  `0202752362f5b9eff0cc7f2b6597370595536eadbc36567edfc9cc541150fbf9`.
- [PFNC.h](https://www.emva.org/wp-content/uploads/PFNC.h), value-list edition
  2026-05-13 (generated 2026-08-31), SHA-256
  `6d9dd799df936e2c3c9646ecc49db13418428c7af582f928daa4d9e1b0d85e7e`.
  Its notice permits free use and modification. The header's 276 published named
  format macros (excluding non-format masks) agree with the values document;
  the document supplies 12 further GigE Vision 2.0 identifiers.
- [Basler CameraGrayArea pixel layout](https://docs.baslerweb.com/visualapplets/files/manuals/content/Hardware%20Platform.CameraGrayArea.html)
  documents the GigE Vision paired Mono10/12 byte arrangement and its Bayer
  equivalence; these IDs are distinct from PFNC continuous packing.
- [GenTL 1.6](https://www.emva.org/wp-content/uploads/GenICam_GenTL_1_6.pdf)
  pp. 149, 163, defines the separate buffer payload type and multipart data
  type identities used for JPEG images.
- [GenDC 1.2](https://www.emva.org/wp-content/uploads/GenICam_GenDC_v1_2.pdf)
  §§2.2.4–2.2.8 and [SFNC 2.8](https://www.emva.org/wp-content/uploads/GenICam_SFNC_v2_8.pdf)
  establish the component/part and capture context for the layout.

The registry includes 272 active imaging, coordinate and confidence identifiers,
10 generic data identifiers and six deprecated identifiers. The latter are
classified, not silently substituted by another format. Keep the table sorted
by authority and unsigned code; changing the pinned values edition requires
updating the reference hashes and the inventory test from the new official
list. No independent vendor-specific format-name table is needed for these
published standard IDs.
The [format coverage](../features/pfnc-coverage.md) lists what each identity stores and how it is shown.

## Installed frame types

`GRAPHICSENGINE_CONTRACT_HEADERS` in `CMakeLists.txt` is the complete list of
installed headers, all under `include/`. It holds what a producer needs to build a frame:
the frame, image, Range and mesh types, the channels and their reader, the builder, the
`GraphicsFrameContextSource` that a host passes to it, and `GraphicsSourceDescriptor`. The inline code of
these types also needs the internal types of `graphics_frame_detail`, such as the context
and the allocations, so their headers are installed too. A consumer includes `GraphicsEngine/GraphicsFrame.h`; the
headers under `GraphicsEngine/frame/` are parts of it and not paths of their own. The
image reader, import, accounting, presentation and display options are internal
and stay under `src/`.

These types are C++ of one build. Modules that were built apart, such as a plugin and its host, do not pass them to each
other, not even in one process: a frame crosses as a [frame record](frame-record.md), and the samples stay where they
are. This separates the C++ layout of each build from the transported representation, but it does not guarantee
that an older reader supports newly defined frame semantics. See [later versions](frame-record.md#later-versions).
From 1.0.0 the following stays within a major version:

- Source that uses the public names keeps compiling. A new member of a structure is therefore appended.
- An enumerator that a frame record or a GFD file stores keeps its value, and a new one is only appended.
- A new way to store samples gets a new enumerator, for example of `GraphicsSampleStorageKind` or `GraphicsSampleType`,
  and never only a new field. An older reader skips a field that it does not know, but it does not read samples whose
  enumerator it does not know. See [later versions](frame-record.md#later-versions).
- Declared channels of a source component keep their meaning when the table of standard formats grows.
- A format that is added to the table must not make a reader refuse a frame. An earlier version accepted every frame with
  it, because it could not check what it did not know. The new version drops a report that contradicts the entry, and tells
  what it cannot read. An image with `channelsUnknown` already works this way.
- `publish()` and the readers of records and files accept everything that an earlier 1.x version accepted. A rule can
  be dropped, but a new one would refuse the frames of a released producer and the files that it saved. A rule that is
  dropped helps a producer only when it is built again, because the builder is compiled into it.

The headers compile after system headers that define ordinary words as macros, such as `None` in X11 or `min` in
Windows. A public name must therefore not be such a word; `GraphicsPlatformMacroCompileTests.cpp` defines the common ones.

The headers need C++17 or newer, and files of different language modes can meet in one program. A header therefore has no
`static const` object of a class type: use `graphics_frame_detail::defaultValue<T>()`, which explains why.
`GraphicsEngineFrameLanguageMode17FirstTests` and `…20FirstTests` link both modes in both orders.

## Capture information

`GraphicsResourceDescriptor::capture` holds when, by which camera, from which position
and under which conditions a resource was taken. `GraphicsCaptureInfo.h` declares it.
Every part is optional, and an empty value means that it is not known. Zero is such an
empty value only where it cannot be an answer: a tick rate, for example. `region`, `pose`,
the calibration and its `stereoBaseline` are `std::optional`, and a distortion model can be
`Unspecified`, which differs from `NoDistortion`.
The append-only `GraphicsContentKind::DisparityError` (value 10) describes a
reported disparity-error diagnostic. Its code is independent of disparity,
Confidence, Intensity, inferred physical units and raster coverage. Capture
content does not establish a source encoding or decoder.

- A producer sets only what the device reported with the frame, or a setting that cannot
  have changed since. Otherwise it leaves the value out.
- `time` is the time stamp that the device reported for the capture. Devices mean
  different moments by it, and the frame does not say which. Times of the clock `Device`
  can be compared only for one device that did not restart its clock. `Tai` and `Utc` can
  be compared between devices, but the frame does not say how well these were
  synchronized.
- The time is kept in the ticks of the device. A device with an unknown
  tick rate still gives an order; `nanoseconds()` returns a value only when the rate and
  the clock are known.
- `region` is the position of the first pixel on the sensor. The first pixel of the sensor is
  `(0, 0)`; without a value the position is not known. Cropping moves `region` and
  `principalPoint`; other values stay.
- `principalPoint` counts from the center of the first pixel, so `(0, 0)` is that center. A device that counts from the
  edge of the pixel reports values that are 0.5 larger, and its producer subtracts them.
- `pose` maps a point of the resource into the system that `poseReferenceId` names. Its
  translation has the length unit of the resource. The pose of an image is that of the
  camera, in millimeters, with X right, Y down and Z forward. A Range on a `PixelGrid`
  has no physical X/Y, so publishing it with a pose fails.
- `attributes` holds capture conditions as named values with a unit. The constants in
  `GraphicsAttributeName` are GenICam SFNC names, and a producer can add its own. A list
  holds at most 256 attributes. `GraphicsFrameMetadata::attributes` is the same list for
  values of the whole frame.
- Publishing refuses a pose or calibration that is not finite, a rotation that is not a
  unit quaternion, a focal length that is not positive, a baseline that is not finite, and an empty or repeated
  attribute name. It also refuses values that contradict each other: ticks with `NoClock`, coefficients with
  `NoDistortion`, a negative baseline, which is a distance, and a Boolean attribute that is neither 0 nor 1. An
  attribute may hold a non-finite number, because a device can report one. An enumerator that the reader does not know
  is kept.
- GFD files and [frame records](frame-record.md) carry every field.
- A Range that is projected from a mesh or point cloud keeps the capture information
  without `region` and calibration, because its samples no longer lie on camera pixels.
  It keeps the pose only in the XY plane, where the axes stay the same.
- The Viewer does not apply pose, distortion or region.

`GraphicsAttributeList` keeps its elements and their strings for the next frame, as
`GraphicsResourceList` does, so a steady stream allocates nothing. That is also why
`poseReferenceId` is not a member of the optional pose.

`GraphicsFrameContent::fileOrigin` says whether a file loader made the frame and which kind of
resource the file held. A Viewer uses it to choose the first view. It is no metadata of the
frame, so a consumer does not see it; GraphicsEngine code reads it with
`GraphicsFrameAccess::fileOrigin()`. A frame record carries it and a GFD file does not.

## Raster coverage metadata

A producer may attach an explicit `GraphicsRasterCoverageReport` to the existing
resource descriptor. It describes measurement coverage of one known logical
raster grid in pixel row/column units, not physical calibration, numerical
validity, raw byte extent or padding. No report is no coverage assertion.
An explicit Complete report covers the grid; an explicit reported-region
list with no entries is all Unknown. Reports have at most 256 disjoint
nonempty rectangular regions in the initial contract; edge-touching rectangles
are disjoint. Each region is Measured,
Unavailable or Unknown; unreported cells in a region description are Unknown.
The report does not fabricate measurement coverage from sample values or
transport lengths. A frame whose report breaks these region rules is refused
when it is published, as it is when a record or a file is read. So is a report
that does not describe the grid of its resource: one for a part that the
component does not have, a part index on anything but an original source
component, a region that reaches outside the grid, or a report for a resource
that declares no rows and columns. The reason names the resource and the rule.

The original source resource owns its explicit report. An optional ordered
source part index identifies that part's explicitly declared grid; index
zero is distinct from no index. An image that refers to the samples of an original
uses the report of the original, rather than
storing a second one. An independently derived or standalone image may
supply a separate explicit report of its own grid. Derived source references
alone do not establish coverage. `GraphicsFrame::imageRasterCoverage(id)`
returns the borrowed applicable report and its authoritative resource ID
from the same immutable frame; keep that frame while using the borrowed view.
An absent result is not implicit Complete.

`GraphicsFrameBuilder::edit()` replaces samples by a copy with the same grid. An
image without its own report keeps the one that applied to it: the builder copies it
from the original to the image, whether it is Complete, a list of regions or all Unknown.
Without a report there is still none. An own report and the report of the
original do not change. New samples of another size, such as a crop, have no
report until the producer supplies one for the new grid.

The copy has declared channels and no format name. The matrix and the range that the name of a
YCbCr format means, as `YCbCr709_422_8` and also `YCbCr422_8` do, are written to `GraphicsImage::color`,
so an edited image has the same colors. What the producer reported stays.

[FrameRecord](frame-record.md) and [GFR3](../features/file-io.md) retain the
same metadata without changing the original sample arrays. The data-only
selected-image analysis path excludes explicit unavailable/unknown cells from
measured statistics after existing numerical decoding; no-report behavior
and numerical validity remain independent. Viewer presentation and provider
measurement reports require their own normal acceptance.

## Native resource contracts

- `GraphicsImage`: a size and the channels of a picture. Its samples lie in source components of the same frame.
- `GraphicsWriteLayout.h`/`appendGraphicsAligned()`: overflow-checked size and offset planning for a producer that stores several arrays in one reservation.
- `RangeFrame`: the grid of a measured height with its unit and X/Y calibration, intensity, confidence, colors and any
  number of named scalar fields. The samples lie in source components of the same frame.
- `PointCloudData` and `SurfaceMeshData`: points with a unit, coordinates, colors and named scalar fields, and the
  triangles of a surface. Their samples lie in source components of the same frame too, one row with a sample for each
  point; the triangles are a component of their own with three columns. Every scalar field of a Range, cloud or surface
  has a name that occurs once in its resource; a Range also keeps `Height`, `Intensity` and `Confidence` for itself.
