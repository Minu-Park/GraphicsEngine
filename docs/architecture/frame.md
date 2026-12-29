# Frame identity, storage and lifetime

## Validation and frame content

`GraphicsFrame::isValid()` and `validationFailureReason()` share an allocation-free
rule evaluator returning an error enum and borrowed resource context. Only the
rejection formatter constructs strings; valid admission copies no IDs. Duplicate
IDs retain quadratic comparisons over normally small resource collections.
`graphics_frame_detail::payloadProblem()` holds the rules of one payload and the text for
each. A frame that passes can be written to a GFD file and to the frame wire, apart from the
size limits of the wire, so a producer learns about a mistake when it publishes and not when
somebody saves.

- `GraphicsFrame`: the Qt-free authoritative payload containing identified collections of `GraphicsImage`, `RangeFrame`, `PointCloudData`, `SurfaceMeshData`, and original `GraphicsSampleComponent` resources, resource-local views, registration/group relationships, and shared metadata.
- Frame content ownership: `GraphicsFrameContentPool` (header-only Core with no frame record or IPC dependency) is a bounded, thread-safe slot pool of `GraphicsFrameContent`. Each content it hands out is owned by a `std::allocate_shared` control block placed inside its slot; the control block's allocator holds the pool, so the pool outlives every outstanding frame, and the slot returns to the free list only when the control block is deallocated. The last frame reference, on any thread, calls `GraphicsFrameContent::reset()`, which drops every span, view, relationship and metadata value while keeping constructed elements and string capacity. A `GraphicsFrameContext` carries an optional pool owned by its source: the Local context and each `GraphicsLocalFrameContextSource` own pools of `kLocalContentPoolCapacity` (8) slots, a frame-plane producer session owns one pool of its granted credit count plus two slots shared by `context()` and `frameSource()`, and the host and reader sessions decode into bounded session pools. `GraphicsFrameAssembler` takes its content from the context's pool on first use and `publish()` hands it to the frame without allocating. A context without a pool, or with an exhausted pool, takes a heap content instead; that fallback is never a failure and is counted in `Stats::fallbacks`, `GraphicsFrameContentPool::unpooledAllocations()` (per binary module on Windows), `GraphicsLocalFrameContextSource::contentPoolStats()`, and `GraphicsFramePlaneStats::contentPoolFallbacks`. The assembler keeps up to four reserved allocations inline and records any further ones in `GraphicsFrameContent::reservedRecords`, a reusable list that rides in the pooled slot (cleared at publish, abort and reset, never copied by `revise()`), so a steady frame with any number of reserves, such as a Camera Stereo frame, allocates nothing once the slot is warm. Each `GraphicsProducer::context()` owns a pool of `kLocalContentPoolCapacity` (8) slots, the Local rule, because a Managed producer is bounded by bytes rather than slots or credits; the pool moves with the producer and outlives it while frames are outstanding.
- Resource recycling: `GraphicsFrameContent` holds each resource kind in a `GraphicsResourceList`, which recycles by count. Only the first `size()` elements belong to the frame; elements past it stay constructed for reuse, `clear()` resets used elements without destroying them, and storage grows only past the high-water mark. Canonical source slots may retain cleared identity string capacity internally; inserting a default source or a source with an absent report exposes no reported identity. A retained published frame keeps its own metadata and spans. `GraphicsFrame::images()`, `ranges()`, `pointClouds()` and `surfaces()` return a `GraphicsResourceView` over the used prefix. The `add*()` calls of the assembler and the content take `std::string_view` names and a const or rvalue payload and copy-assign both into the next recycled element; an rvalue payload hands over its span references and is left in its default state, a const payload is copied and the caller keeps its references. Metadata that is assigned to `metadata()` reuses its strings in the same way. A producer that keeps its names, metadata and payload descriptors for the run therefore allocates nothing per frame once its pool slot is warm; descriptors can also be assigned on `content().ranges.back()` after adding a fresh payload such as `GraphicsRangeFrameWriter::takeFrame()`.

## Creating frames

`GraphicsEngine/GraphicsFrame.h` is the one header that a consumer and GraphicsEngine code
include for the frame types. The rules that a producer sees are in [the API design](engine-api.md#creating-a-frame). Its implementation:

- `GraphicsFrameBuilder` is the public class. It calculates sizes and offsets and leaves
  storage and publication to `GraphicsFrameAssembler`, which places samples through
  `reserve<T>()`, `copy()`, `adopt()` and `borrow()`.
- Names that no consumer needs are in the namespace `graphics_frame_detail`: the assembler,
  allocations, contexts, content pools, write regions and layout planning. GraphicsEngine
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
  frame. The builder binds it at construction. An image inside the buffer that needs no
  conversion stays where it is. Its row padding and its missing samples, those behind
  `GraphicsImageSource::bytes`, are cleared at publication, but never a byte that a resource
  of the frame holds: any byte of an original part, a sample of a Range plane, or a delivered
  sample of another image. An image whose missing samples lie in such bytes would show them
  as its own, so it becomes a copy like a further resource; the original keeps its place
  while the copy fits into free bytes.
  Further resources are written to zeroed scratch memory and placed into free parts of the
  buffer at `publish()`. A conversion, a misaligned image or a resource that does not fit
  moves the whole frame to `beginFallbackFrame()` with one copy, and an image that lies
  partly outside the buffer is an error.
- A frame in a fixed buffer keeps a device buffer busy. Whatever keeps a frame without a
  bound, such as a viewer snapshot or Save, first copies it with `detachFixedBufferFrame()`;
  display and frames in ordinary or elastic shared memory are not copied.
- `GraphicsImageSource` rows that are copied or converted are stored without padding,
  except for `Raw`, whose rows are known only from the stride. Samples in the memory of `reserve(bytes)` that need no conversion are used in place and
  keep the source stride. Missing samples there follow the rule of the fixed buffer; a copy
  takes new memory, which a host source does not give, so that frame is refused. `writeGraphicsImage()` always keeps the source stride. Both use
  the same sample conversions.
- A shape-only Range with `GraphicsRangeChannel::XY` starts in `ExplicitXY` mode. Its channels
  have the placement that `planGraphicsRangeWrite()` gives to `GraphicsRangeFrameWriter`.
  A regular grid in `AffinePhysical` mode has metadata only: the six double
  origin/basis coefficients on `RangeFrame` give physical XY of every original
  row-major sample, with no extra X/Y spans, sample allocation or copy. Z,
  validity, auxiliary fields, source relationships and storage accounting keep
  their existing meaning. Its FrameRecord mode is the appended value 3, with
  off-diagonal double fields 46 and 47; absent zero-valued fields in the older
  modes retain their original record bytes. Producers and consumers of the
  new mode must use the exact matched source SDK and engine core and understand
  its basis rather than treat it as a diagonal grid. The source-compatible
  addition of two members changes the C++ layout; an older compiled SDK consumer
  is not an affine-compatible consumer. This pre-release contract extension
  does not change the numerical frame transport generation or imply mixed-version
  compatibility. Before an embedding application enables affine input, rebuild
  its host, workers, and every producer plugin against the exact accepted SDK,
  and separately verify its display/API descriptions and any script input and
  output projections preserve both basis vectors and the source length unit.
  Geometry-engine acceptance alone is not that integration acceptance.
- `GraphicsRangeSource` describes existing dense, native-endian Float32 Z, X, Y, intensity and
  confidence planes. They have exactly `width * height` samples, with no interleaving or row padding.
  A supplied X or Y implies the explicit XY pair; the other coordinate can be filled by the producer.
  Supplied source planes are read-only inputs, so their writable Range accessors return null.
  Unspecified planes and optional validity masks, raw codes and RGB still use the normal writable
  channel API. Calibration, validity, capture and frame metadata are unchanged.
- A source plane aligned and wholly inside the latest reservation or fixed buffer uses a typed span
  of that very allocation, not an independently borrowed pointer. Other planes are copied; the source
  must stay readable until publication. In a fixed frame, deferred input planes are read directly into
  final storage when publishing, even if the producer requested writable extra channels earlier.
  There must be enough free bytes in the actual fixed slot for every extra channel to fit. Otherwise
  the builder takes the usual whole-frame fallback; a misaligned in-buffer plane also requires fallback.
  A retained fixed frame prevents the device slot from being returned until the last reader releases it.
  Integer, interleaved, padded or transformed data continues to use the shape-only writing path.

## Pixel format and packing

For the typed `GraphicsImage` representation, `GraphicsImagePixelFormat` says what the samples mean, and
`GraphicsImagePacking` how samples of 10, 12 and 14 bits lie in memory. Other typed depths use `Packed`, including bit-packed
`Binary`. The original acquisition component has its own physical layout, described in
[standard source format identities and layouts](#standard-source-format-identities-and-layouts).

| Packing | Memory of one row | GenICam name of 12-bit mono |
| --- | --- | --- |
| `Packed` | samples without gaps, lowest bit first | `Mono12p` |
| `LowBits` | one sample in the low bits of each 16-bit little-endian word | `Mono12` |
| `HighBits` | one sample in the high bits of each such word | none |
| `PackedPairs` | two samples of 10 or 12 bits in three bytes, high bits outside, low bits in the middle byte | `Mono12Packed` (GigE Vision) |

- Format, packing and width give the bytes of a row (`GraphicsImageValidation::minimumRowBytes()`). A stride below that,
  or a packing that the format cannot have, is refused. No reader guesses the packing from the stride.
- Each typed raster image row starts at a byte. A source that continues the bits of one row into the next, such as
  `Mono12p` of width 5 without padding, can retain its original image-continuous layout and bytes as a
  source component without a row stride. A producer that needs a separate typed image in this case writes
  the rows to a supported layout and keeps their source provenance; original retention does not require
  this conversion.
- The frame keeps the packing: the builder uses samples in place or copies them, and never unpacks. Display, analysis
  and `unpackImageCodes()` read every packing and get the same codes.
- A pixel is what GenICam counts as one: three components of RGB, two of YCbCr 4:2:2 and BiColor, one of Mono and
  Bayer. Width and row size count pixels.
- Mono samples of 12 bits in words can also be `Mono16` with 12 `significantBits`. Both keep the codes.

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
source. The existing `GraphicsImagePixelFormat` table describes interpreted
2D views; it is not another authority for assigning standard source format
identities.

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
  raster, explicit compatible component and part facts must agree; a
  conflicting known standard report or unqualified part does not grant a typed
  alias. A missing or unrecognized identity still preserves the original
  readable bytes without inventing semantic values. Encoded codec identity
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
  inside reserved/fixed storage stay in place, even at unaligned byte offsets when
  no typed alias requires a stronger alignment. Other parts move directly into
  the final allocation. No conversion, row clearing or endian swap modifies
  original source bytes.
- `addSourceImageView()` and `addSourceRangeView()` create exact typed
  sample aliases of previously declared source components. The supported
  projections are byte-strided single-part standard PFNC Mono1p (line-padded,
  LSB-first Binary), Mono8/10/12/14/16,
  Mono32 and Mono32f in explicitly reported native-endian word layout
  (Float32 requires an IEC 60559 binary32 host), Mono10/12/14p,
  all four Bayer CFA patterns in the equivalent depths and
  packings, RGB/BGR8/16, RGB8a32 (RGBX32) and BGR8a32 (BGRX32; alignment bytes, not alpha),
  RGBa/BGRa8/16, unpacked RGB/BGR and RGBa/BGRa
  10/12/14 (low-bit words, named component order with alpha last), and their
  10p/12p forms in explicitly line-padded contiguous LSB rows,
  BiColorRGBG/BGRG8/10/12 in the stated packed/word layouts, generic full-scale
  YCbCr422_8 and YCbCr422_8_CbYCrY in complete two-pixel byte-strided groups,
  plus dense
  native-endian Coord3D_C32f. RGB10p32 and image-continuous packing are not
  interpreted as the contiguous byte-strided color rows. BiColor retains two measured
  components per logical pixel in the original horizontal phase. The YCbCr
  identities preserve the actual Y, Cb and Cr codes, including chroma shared
  by each pair; limited-range YCbCr601/709 and planar/semiplanar layouts are
  not directly aliased to the generic 422 storage layout.
  Ten additional GigE Vision Mono/Bayer 10/12-bit packed-pair IDs use their
  own standard namespace and the existing grouped-pair reader, restricted
  to complete two-pixel groups in byte-strided rows. The table is keyed by
  exact PFNC or GigE Vision identities (or the corresponding GenTL
  PFNC32/GEV namespace), not source-reported labels; word images require known
  little-endian layout for 16-bit sample readers, native-endian layout for
  Mono32/Mono32f and dense C32f, and an incompatible reported packed bit order
  is not silently changed. PFNC does not establish word byte order from the
  ID alone; an opposite or unknown order remains an original source without
  an exact native wide-scalar view. The full Float32 hover and numeric
  analysis/pick read the original sample; the existing compact zoom
  text intentionally uses fewer display digits. A single encoded JPEG source part can also reference the
  existing JPEG image decoder without copying the stream: the actual encoding
  is the standard GenTL payload type 5 or part data type 10, with independently
  reported positive width and height. Its compressed byte span is authoritative;
  no raster row stride or invented image geometry is implied. An encoded part
  may retain a separately reported logical pixel format. If its dimensions
  are unavailable, keep the original bytes and do not create a typed alias.
  The typed view is reconstructed from the source after physical placement, so a physical
  frame visitor and both containers see the original sample array once. The
  view's writable data/Z accessor is null; its sample span is only resolved in
  the published frame. Range calibration and other writable channels remain
  independent. A normal fixed slot that cannot hold every extra channel still
  takes the existing whole-frame fallback.
  The explicit single-source GFD Open path may add an existing exact raster
  image alias for one otherwise unpresented original component, using the
  same source view shape and actual readable extent and storage alignment.
  It revises the loaded frame without allocating another sample array; the
  assembler still resolves the alias and validates the normal publication.
  If the original cannot already be aliased, this operation does not repack,
  realign, change its interpretation or invent another view. Encoded payloads
  and Range Z are not added by this route. Existing typed resources, the
  general GFD reader and live ingress are unchanged.
- Standard PFNC BGR8a32 byte-strided, line-padded rows now have an exact
  native BGRX32 alias. The fourth alignment byte is not alpha; PFNC 2.5
  §6.5 specifies zero alignment bytes, and all physical bytes remain in
  the original source. The native type also permits an arbitrary non-sample
  X byte when a producer explicitly authors BGRX32, without relabeling that
  original as PFNC BGR8a32. The existing explicit internal BGR24 CPU
  projection remains available when a three-channel derived view is needed,
  with whole-component provenance rather than an alias. Ordinary GFD Open
  prefers a qualifying exact native alias. Vendor-declared RGBA/BGRA alpha
  remains a distinct semantic; no FG vendor identity is changed to BGR8a32
  merely because the fourth byte happens to be zero.
  RGB8/10/12/16 planar and BGR8a32 projections keep an explicit report of
  the same whole-component pixel grid on the derived image. For single-part
  BGR8a32 a report of part zero describes the same grid. A report of an
  individual RGB plane remains on the original and is not inferred to
  describe coverage of all three channels. An absent report remains absent.
- The separate PFNC RGB10p32 identity (0x0220001D, §6.3.1 Figure 6-7)
  describes three successive 10-bit RGB codes followed by two alignment
  bits in every 32-bit pixel, not the densely packed RGB10p layout. A
  complete explicitly little-endian, LSB-first, line-padded raster qualifies
  for a separate RGB10 LowBits image on explicit single-original GFD Open.
  The existing full-depth RGB readout retains the exact three measured
  codes independently of 8-bit display quantization. The alignment bits
  and row padding stay in the immutable original, and an applicable
  explicit same-grid component/part-zero coverage report is retained
  on the derived image. No direct alias, new alpha channel, or automatic
  Live interpretation is implied.
- When a typed representation genuinely requires conversion, its descriptor
  may declare `derivedFromSources` referring to the original component ID and
  optionally its ordered part index (zero is distinct from the whole component).
  Such a relationship is provenance, not a sample alias: converted samples
  retain their own actual layout. A byte-compatible alias already identifies
  its source and need not repeat that reference.
- A complete explicitly LSB-first image-continuous PFNC Mono1p original
  qualifies for a separate existing row-packed Binary image on explicit
  single-original GFD Open. It uses the established complete-source code
  interpretation and native typed Binary row representation; original bytes,
  identity, capture, provenance and applicable same-grid report are retained.
  Measured codes stay 0/1; display remains black/white. Existing byte-strided
  Mono1p aliases, source admission and live producer views are unchanged.
- Explicit internal CPU projection of standard PFNC Mono2p and Mono4p
  uses the existing little-endian Mono16 code container with the original
  `declaredMonoSourceBits` of 2 or 4. It requires one described raster part
  with the standard LSB-first packing order, using either an existing line-padded
  byte stride or an explicit LSB-first complete image-continuous sequence
  without a row stride. The new continuous interpretation requires the tight
  logical sample stream rounded to whole bytes, including the final partial
  byte when present; the established line-padded interpretation is unchanged.
  The continuous view reads logical sample indices through the row boundary. The packed bytes and any declared padding stay immutable in the original source
  component; a single separately allocated derived image retains the exact
  measured codes and capture facts, with whole-component provenance. No new
  direct alias, SDK format or live conversion is implied.
  An ordinary complete original with unreported bit order still retains its
  data and metadata as a raw-only source; the new continuous file-open
  interpretation does not guess a presentation from an unreported fact.
  No change to GF source admission or original storage is needed.
- The same complete, explicitly LSB-first image-continuous interpretation
  also supports standard PFNC Mono10p, Mono12p and Mono14p with no row stride,
  using the existing little-endian Mono16 code container and original 10-,
  12- or 14-bit source depth. Their already-supported byte-strided, line-padded
  native aliases are unchanged. A separately projected image has the same
  logical grid and retains any applicable exact original part or component-grid
  coverage as its own explicit report. The original reported identity,
  bitstream, capture and provenance remain unchanged.
- The same single-code projection also handles complete, explicitly LSB-first
  image-continuous standard BayerGR/RG/GB/BG 10p, 12p or 14p. It uses the
  existing exact standard identity table to keep the CFA phase and measured
  bit depth in a same-phase little-endian low-bit-word Bayer image. Original
  bytes, capture, provenance and applicable same-grid coverage remain intact.
  The existing Bayer renderer's interpolated RGB values are a presentation,
  not additional measured color components. Line-padded Bayer native aliases
  remain unchanged. Other image-continuous layouts remain original-source-only
  in this operation.
- A complete byte-strided PFNC Confidence8 or explicitly little-endian
  Confidence16 source can produce a standalone diagnostic code image on
  explicit single-source GFD Open. The existing Mono16 storage retains the
  exact 8- or 16-bit confidence codes; the derived descriptor identifies
  Confidence content, with original identity, bytes, padding, capture and
  provenance retained. Same-grid coverage remains independent of numeric
  confidence zero. It is not an intensity image, a Range validity mask, a
  direct alias or an inferred association with another component.
- A complete PFNC Confidence32f (0x012000C8) raster with explicitly
  native-order IEEE binary32 words can explicitly open one separate
  Mono32Float diagnostic code image. The exact Confidence identity
  supplies this standalone role; an independently reported conflicting
  content role is not re-labelled. The original typed words, padding,
  capture and applicable same-grid coverage remain untouched. The
  existing full-precision Confidence hover retains the measured floating
  value while compact text remains intentionally short. No normalized
  confidence scale, Range association, validity inference, physical
  measurement or automatic storage alias is introduced.
- A complete explicitly LSB-first PFNC Confidence1p original with byte-strided
  lines or image-continuous packing can similarly open as an independent
  existing row-packed Binary code image. Its descriptor names Confidence;
  preserve original 0/1 codes, bytes, capture, provenance and applicable
  same-grid coverage without inferring a separate Range or validity mask.
  Complete byte-strided unpacked PFNC Confidence1 shares this diagnostic
  representation; its one measured LSB-aligned bit occupies a whole original
  byte, unlike Confidence1p. Only the defined numeric codes 0 and 1 produce
  a measured Binary value; other numeric codes cannot produce this projection.
  The original byte-aligned source remains intact.
- A complete, explicitly little-endian, byte-strided Coord3D_C16 source
  qualifies for a separate diagnostic code image only with explicit
  Range or Disparity capture content. The same PFNC ID can describe those
  distinct producer roles (for example blaze Range and stereo Disparity).
  The code image keeps original bits, the explicit responsibility label,
  applicable coverage and original provenance. It does not interpret the
  codes as millimetres, infer calibration or mark numeric zero invalid.
  If the semantic role is unreported, an original-only C16 stays raw-only.
  A preexisting producer typed image or Range is not duplicated.
- The same code-only diagnostic meaning applies to exact complete PFNC
  Coord3D_C8, Coord3D_C10p and Coord3D_C12p byte-strided originals, only
  with explicitly reported Range or Disparity content. C8 has one byte
  per measured code; C10p/C12p require the explicitly LSB-first packed
  code sequence. The qualified declaration is a byte stream, with no
  multi-byte word order. Each existing Mono16 derived view preserves
  all measured 8-, 10- or 12-bit codes, the actual source capture,
  original bytes and padding, applicable independent same-grid coverage
  and whole-component provenance. Unreported roles stay original-only.
  Neither the standard identity nor the code view establishes calibration,
  physical coordinates/units or a numeric invalid marker.
- A complete PFNC Coord3D_C32f original with explicitly native-order
  IEEE binary32 words and reported Range or Disparity content can open
  one separate Mono32Float diagnostic image with exact original values,
  original byte padding, capture and independent applicable same-grid
  coverage retained through whole-component provenance. The precise
  floating hover labels the reported code role, not a calibrated physical
  coordinate. No normalized scale, units, numeric invalid marker or Range
  association are inferred. An unreported role stays original-only. The
  separately existing dense native C32f Z alias and producer-authored
  Range calibration/channels remain unchanged and take precedence over
  this raw-only Open projection.
- The same explicit CPU projection path supports a separately declared
  PFNC Mono8s single byte-strided raster, preserving its two's-complement
  signed code in existing native-endian Mono32Signed storage, with declared
  source depth eight. Original bytes and padding remain unchanged and linked
  by whole-component provenance. This is not an unsigned Mono8 alias.
- Complete line-padded generic PFNC YCbCr411_8 or
  YCbCr411_8_CbYYCrYY originals can explicitly project a separate
  YCbCr422_8 display-code image on single-original GFD Open. Each qualified
  four-column 411 group retains the four exact luma codes and associates its
  original shared Cb/Cr with both 422 presentation pairs. The original
  identity, full bytes, row padding, capture and applicable same-grid
  coverage remain intact with whole-component provenance. This is not an
  exact 422 storage alias or additional independent chroma measurements.
  Distinct BT.601/709 color interpretations use the separate RGB presentation
  below; other unsupported layouts stay raw-only. No Live projection or change
  to the original source contract.
- Complete line-padded PFNC YCbCr8 and YCbCr8_CbYCr (generic 444);
  YCbCr601_8_CbYCr and YCbCr709_8_CbYCr (limited 444);
  YCbCr601_422_8, YCbCr709_422_8 and their CbYCrY variants;
  YCbCr601_411_8_CbYYCrYY and YCbCr709_411_8_CbYYCrYY have separate
  RGB24 color presentations for explicit single-original GFD Open.
  PFNC 2.5 §§3.1.2–4 and 8.2.1–3 specify the independent three-code
  pixels of 444, co-sited two-/four-column groups of 422/411,
  and the distinct generic full-scale versus BT.601/709 nominal-range
  Y' (16–235), Cb/Cr (16–240) color transforms (Equations 5 and 9 for
  limited input to full-scale RGB). The generic 444 transform reuses
  the existing generic color computation. Limited transforms round to
  the nearest 8-bit RGB code and saturate, without modifying original
  codes or substituting generic colorimetry. Original identity, capture,
  bytes/padding and applicable same-grid coverage remain intact with
  whole-component provenance. RGB hover reports derived RGB values,
  not original Y/Cb/Cr codes. This is partial color-presentation support;
  original-code readout, other depths/colorimetries and Live acquisition
  remain separate.
- Complete generic PFNC YCbCr420_8 and YCbCr422_8 semiplanar originals in
  either documented YY_CbCr or YY_CrCb plane order can explicitly project
  a separate YCbCr422_8 code image on single-original GFD Open. The exact
  enclosing identity defines the ordered Y and interleaved chroma planes in
  this qualified declaration. The chroma grid is half-width, and half-height
  for 420 or full-height for 422. Chroma is associated with the corresponding
  original luma pairs; only 420 repeats its co-sited chroma on the second
  logical row. No additional independent chroma measurements are created.
  Original planes, padding, capture and any applicable explicit whole-grid
  coverage remain intact with a whole-component derived reference. This is
  not a storage alias, a new vendor-format mapping or a Live conversion.
- Complete PFNC Coord3D_ABC32f and Coord3D_ABC32f_Planar originals can
  explicitly open one independent organized ExplicitXY Range when the
  source-local calibration establishes Cartesian millimetre XYZ with identity
  calibration. The interleaved form has one A/B/C raster; the planar form
  declares three ordered, equal-grid Coord3D_A32f/B32f/C32f raster parts.
  Both require explicitly reported native IEEE Float32 byte order and
  line-padded rows. PFNC describes the encoding, not the physical coordinates.
  [SFNC 2.8 §21.4](https://www.emva.org/wp-content/uploads/GenICam_SFNC_v2_8.pdf#page=413)
  specifies selected-axis physical coordinate = code × scale + offset.
  This first qualified native subset uses existing source capture attributes
  with the following exact source-local convention (all facts describe the
  selected source/extraction, not guessed device defaults):
  - Range capture content; text `Scan3dOutputMode=CalibratedABC_Grid`,
    `Scan3dCoordinateSystem=Cartesian`, `Scan3dDistanceUnit=Millimeter`.
  - For each of CoordinateA, CoordinateB and CoordinateC, Real
    `Scan3dCoordinateScale[CoordinateA]` = 1,
    `Scan3dCoordinateOffset[CoordinateA]` = 0, and Boolean
    `Scan3dInvalidDataFlag[CoordinateA]` = false (substitute the corresponding
    coordinate selector in each attribute name). The Real attribute unit
    is empty or explicitly `mm`. Other scales, offsets, invalid-marker policies,
    coordinate systems and missing required facts remain original-only.
  The original source bytes, actual row padding, part identities and complete
  capture remain unchanged. The Range uses the existing XYZ planes,
  millimetre unit, numerical validity and whole-component provenance, not
  a storage alias, inferred transform or invented confidence/validity mask.
  An absent coverage report asserts nothing. An explicit Complete whole-grid
  report (also part zero in the single interleaved source) is copied to the
  same-grid Range. Noncomplete coverage or coverage for only one coordinate
  plane is not projected because existing Range consumers do not interpret
  those reports. This is an ordinary authored GFD qualification; actual
  producer calibration/invalid-data metadata and Live acceptance are separate.
- An explicitly requested, internal CPU projection of standard PFNC
  RGB8/10/12/16_Planar can add one derived RGB24, RGB10/12 low-bit or RGB48 image
  to a revised frame. It requires three separately described R, G, and B
  raster parts of the matching depth in that order, the same declared sample
  grid, and byte-strided rows. The unpacked word variants require actual
  little-endian byte order; opposite or unreported byte order stays raw-only. Reported or documented standard identities use
  the same registry resolution. Each original part retains its actual bytes,
  stride, capture and frame metadata; only the interleaved output is newly
  allocated, with a whole-component source reference instead of a sample alias.
  An opaque or ambiguously described plane arrangement remains original-source-only.
  The Viewer file service may explicitly request one of these qualified CPU
  projections (for example RGB planar, Mono2p/4p, Mono8s, BGR8a32 or generic YCbCr411) when a GFD Open
  contains one source with exactly one original component and no existing
  typed resources. It uses the corresponding decoder's exact row qualification,
  not the format ID alone. The original data remain in the committed root
  alongside the derived view. The generic GFD reader and live frame ingress
  do not automatically project raw-only resources. Existing producer-created
  views are not duplicated; multiple or ambiguous raw components remain
  original-source-only. The number of supported direct aliases is unchanged.
- Other interpretation and decoder coverage are separate integration work.
  Preserve an unrecognized identity and its bytes; do not present it as known
  Mono, RGB or coordinate format. Layout metadata and ordered sample aliases
  are additional resource descriptors; the existing allocation-free warm typed
  stream claim does not assert the same for all source descriptor combinations.

### Channels and the reader

`graphicsChannelLayout()` turns the layout of a source component into channels
([`GraphicsSampleChannels.h`](../../include/GraphicsEngine/frame/GraphicsSampleChannels.h)).
A channel says what the stored numbers are (role, unsigned, signed or floating
point, number of bits, pixels that share a sample) and where each of them is.
`GraphicsChannelReader` reads them, whatever the format is:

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
- `readRow()` converts a row and refuses a type that cannot hold every value,
  unless the caller allows the loss. `view<T>()` gives the samples themselves if
  the memory already holds aligned numbers of that type. `visit()` compiles a
  loop for the kind of storage and is meant for whole images.
- The channels of a standard format come from the table in
  [`GraphicsStandardChannels.h`](../../include/GraphicsEngine/frame/GraphicsStandardChannels.h).
  `RGB10V1Packed` and `RGB12V1Packed` have no entry, because the published
  documents do not define their byte arrangement, and neither have the six
  deprecated identities.
- For any other format the producer declares `layout.channels`, and
  `layout.mosaic` for a color filter. `publish()` refuses a declaration that is
  not complete or that belongs to a standard format, and tells why. A channel
  without a position is kept as known but unreadable. Frame records and GFD
  files store declared channels with the layout.
- A missing fact, such as the distance between rows or the byte order of 16-bit
  words, is a `problem` with a text. It is never guessed.
- A sample beyond the received bytes is missing: `value()` returns nothing and a
  loop gets NaN. No read leaves the readable bytes of a part.
- A reader keeps the memory of its frame. Use it within one operation.

The channels describe positions inside line-padded, image-continuous and planar
storage, also with rows from the bottom up, other bit orders and samples split
into several bit ranges. Tiled, interlaced and compressed samples have no
position.

A `GraphicsField` ([`GraphicsField.h`](../../include/GraphicsEngine/frame/GraphicsField.h))
refers to the channel of one measured quantity and holds its calibration, so the
samples stay as the producer stored them. The frame opens it:

```cpp
GraphicsField height;
height.samples = {"range", 0};      // source component and channel
height.scale = 0.001;
height.offset = 100.0;
height.invalidValue = -32768;       // compared with the stored value

const GraphicsFieldReader z = frame.read(height);
if (!z) return z.problem();
z.value(x, y);                      // as stored, also for an invalid sample
z.physical(x, y);                   // value * scale + offset, nothing for an invalid sample
```

- A value that is not finite, before or after the calibration, and a sample
  beyond the received bytes are invalid without a declaration. `validity` refers
  to a channel of the same size in which zero marks an invalid sample.
- `visit()` gives a loop the calibrated values, with NaN for invalid samples.
  `visitAs<T...>()` does the same for a large loop, which is compiled only for
  the storage types T and once for all others.

Display, analysis and export read a Range through field readers, although the
Range still holds its samples itself. Image, PointCloud and Surface resources do
not use fields yet.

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
  type identities used for the supported JPEG encoded view.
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
The [per-identity PFNC/GEV coverage matrix](../features/pfnc-coverage.md)
separates recognition, qualified interpretation and ordinary test evidence.

## Installed frame types

`GRAPHICSENGINE_CONTRACT_HEADERS` in `CMakeLists.txt` is the complete list of
installed headers, all under `include/`. It holds what a producer needs to build a frame:
the frame, image, Range and mesh types, the channels and their reader, the builder, the
`GraphicsFrameContextSource` that a host passes to it, and `GraphicsSourceDescriptor`. The inline code of
these types also needs the internal types of `graphics_frame_detail`, such as the context
and the allocations, so their headers are installed too. A consumer includes `GraphicsEngine/GraphicsFrame.h`; the
headers under `GraphicsEngine/frame/` are parts of it and not paths of their own. The
image and Range writers, import, accounting, presentation and display options are internal
and stay under `src/`.

These types are C++ of one build. Modules that were built apart, such as a plugin and its host, do not pass them to each
other, not even in one process: a frame crosses as a [frame record](frame-record.md), and the samples stay where they
are. This separates the C++ layout of each build from the transported representation, but it does not guarantee
that an older reader supports newly defined frame semantics. See [frame record](frame-record.md#tagged-records)
and the exact matched SDK requirement for the pre-release affine mode in [frame creation](#creating-frames).
From 1.0.0 the following stays within a major version:

- Source that uses the public names keeps compiling. A new member of a structure is therefore appended.
- An enumerator that a frame record or a GFD file stores keeps its value, and a new one is only appended.

The headers need C++17 or newer, and files of different language modes can meet in one program. A header therefore has no
`static const` object of a class type: use `graphics_frame_detail::defaultValue<T>()`, which explains why.
`GraphicsEngineFrameLanguageMode17FirstTests` and `…20FirstTests` link both modes in both orders.

## Capture information

`GraphicsResourceDescriptor::capture` holds when, by which camera, from which position
and under which conditions a resource was taken. `GraphicsCaptureInfo.h` declares it.
Every part is optional, and an empty value means that it is not known.
The append-only `GraphicsContentKind::DisparityError` (value 10) describes a
reported disparity-error diagnostic. Its code is independent of disparity,
Confidence, Intensity, inferred physical units and raster coverage. Capture
content does not establish a source encoding or decoder.

- A producer sets only what the device reported with the frame, or a setting that cannot
  have changed since. Otherwise it leaves the value out.
- `time` is the start of the capture in the ticks of the device. A device with an unknown
  tick rate still gives an order; `nanoseconds()` returns a value only when the rate and
  the clock are known.
- `region` is the position of the first pixel on the sensor. Cropping moves `region` and
  `principalPoint`; other values stay.
- `pose` maps a point of the resource into the system that `poseReferenceId` names. Its
  translation has the length unit of the resource. The pose of an image is that of the
  camera, in millimeters, with X right, Y down and Z forward. A Range on a `PixelGrid`
  has no physical X/Y, so publishing it with a pose fails.
- `attributes` holds capture conditions as named values with a unit. The constants in
  `GraphicsAttributeName` are GenICam SFNC names, and a producer can add its own. A list
  holds at most 256 attributes. `GraphicsFrameMetadata::attributes` is the same list for
  values of the whole frame.
- Publishing refuses a pose or calibration that is not finite, a rotation that is not a
  unit quaternion, a focal length that is not positive, and an empty or repeated
  attribute name. An attribute may hold a non-finite number, because a device can report
  one. An enumerator that the reader does not know is kept.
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
when it is published, as it is when a record or a file is read.

The original source resource owns its explicit report. An optional ordered
source part index identifies that part's explicitly declared grid; index
zero is distinct from no index. An exact image alias reads the same
authoritative original report for its matching logical grid, rather than
storing a second report. An independently derived or standalone image may
supply a separate explicit report of its own grid. Derived source references
alone do not establish coverage. `GraphicsFrame::imageRasterCoverage(id)`
returns the borrowed applicable report and its authoritative resource ID
from the same immutable frame; keep that frame while using the borrowed view.
An absent result is not implicit Complete.

[FrameRecord](frame-record.md) and [GFR3](../features/file-io.md) retain the
same metadata without changing the original sample arrays. The data-only
selected-image analysis path excludes explicit unavailable/unknown cells from
measured statistics after existing numerical decoding; no-report behavior
and numerical validity remain independent. Viewer presentation and provider
measurement reports require their own normal acceptance.

## Native resource contracts

- `GraphicsImage`: shared storage plus validated dimensions, stride, bit depth, and pixel format for native 2D input.
- `GraphicsWriteLayout.h`/`appendGraphicsAligned()`: overflow-checked size and offset planning for a producer that stores several arrays in one reservation.
- `GraphicsRangeFrameWriter`: fills one organized range in caller-provided or ordinary storage. Its failed-rule code distinguishes invalid dimensions and unsupported block size from refused destination storage. When a destination request was possible, `blockBytes()` gives the required allocation size even if the request failed.
- `GraphicsImageWriter.h`/`writeGraphicsImage()`: the one-copy path from a device buffer into a `GraphicsImage`. Plain copy, row-wise 16/32-bit byte-order swap, 16-bit mono shift, and 16-to-8-bit clamp write caller-provided storage or ordinary memory once. `writeGraphicsImageWithFailure()` validates the output layout before requesting destination storage and reports either the failed rule or an empty storage callback result. Consumers with borrowed storage can call `GraphicsImageValidation::layoutFailure()` for the layout part of `isValid()` and check their storage pointer separately. The validation reports fixed codes without formatting or copying diagnostic data.
- `RangeFrame`: organized range values, optional auxiliary channels, invalid semantics, and physical calibration metadata.
- `PointCloudData` and `SurfaceMeshData`: owned 3D geometry.
