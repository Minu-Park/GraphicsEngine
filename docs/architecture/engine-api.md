# GraphicsEngine definitions and target API

This is the target contract of GraphicsEngine. The parts that differ
from current code are listed in [What changes](#what-changes); until they land,
the source and the linked owner documents describe the behavior.

## Principle

A consumer can use GraphicsEngine without knowing how it works inside, and sees as few
types and functions as possible. A name is public only when a consumer needs it to say
what they want. There is one obvious way to do each thing.

## Definitions

`GraphicsFrame` is the center. Every other part is named by what it does with one.

| Name | Definition |
| --- | --- |
| **GF**, `GraphicsFrame` | The in-memory form of the graphics data handled at one time: images, Ranges, point clouds and meshes with their units, coordinates and metadata. Immutable once published |
| **GFD** | The file format that stores GFs. One file holds one or more sources, each with one GF |
| **Bridge**, `GraphicsBridge` | The API that sends GFs to another process and receives them |
| **Bridge protocol** | The messages and shared memory rules that two Bridges follow. Not visible to a consumer |
| **GE**, `GraphicsEngine` | The owner of the memory that GFs use: allocation, reuse and release |
| **GV**, `GraphicsViewer` | The display of GFs |

A Bridge sends a GF, not memory. Samples stay in shared memory; the message says
where they are and grants the right to read them.

## Responsibilities

A consumer supplies a GF and says what to do with it: show it, save it, measure
it or send it. Everything needed to carry that out belongs to GraphicsEngine.

| Part | Owns | Does not own |
| --- | --- | --- |
| Consumer | Frame content, which Viewer shows which frame, when to save, measure or send, which peer may connect, process launch and exit | Budgets, pools, producer registration, credits, shared memory |
| GE | Frame memory | What is displayed; the frames themselves |
| GFD files, analysis, Bridge | Storing, calculating and exchanging frames, with memory from GE | Display |
| GV | Display: sources, queueing, pacing, rendering, ROI editing, result panels | Frame memory, file formats, calculation |

GV depends on GE. GE knows no Viewer type and never displays a frame by itself.
Whatever a Viewer does with a frame other than displaying it is also available
without a Viewer, through the same code.

## Layers

| Target | Contents | Dependencies |
| --- | --- | --- |
| `GraphicsEngine::Contracts` | GF types, frame builder and context. Headers only | C++ standard library |
| `GraphicsEngine::Engine` | GE, GFD files, analysis calculation | Contracts, threads, OS primitives |
| `GraphicsEngine::Bridge` | `GraphicsBridge` and its protocol | Engine |
| `GraphicsEngine::Formats` | Conversion between GFs and foreign formats: PNG, JPEG, BMP, WebP, TIFF, PGM/PNM, XYZ, range CSV; STL, PLY, OBJ, VTP, VTI, VTS with VTK | Engine; Qt Gui, libtiff and optionally VTK, all private |
| `GraphicsEngine::Viewer` | GV and its panels | Engine, Formats, Qt Widgets, optionally VTK |

Contracts, Engine and Bridge need neither Qt nor VTK, and their public headers
use standard library types only. Cpu, RangeGeometry, MeshProjection, FrameRecord,
NativeIpc and FramePlane are internal parts without a public contract.

## Delivery

There is one SDK, the **GraphicsEngine SDK**, with the version of GraphicsEngine. A new
part is added to it as another target in a later version. No part becomes an SDK of its
own with its own name, version or package.

The SDK is delivered as source. A consumer adds the repository to its CMake build at a
release tag and links the target it needs, so compiler, Qt and VTK are its own choice.
Installed binary packages are not offered.

Contracts is the exception: its headers can be installed, because a consumer may ship
them in its own SDK for separately built plugins. The installed CMake package is named
`GraphicsEngine`, so later parts can join it without a new package. Such a plugin and its
host exchange [frame records](frame-record.md) and shared samples, never GF objects, so
the C++ object layout is not the wire interface. [Frame types](frame.md#installed-frame-types)
says what stays within a major version. Separately built consumers still need the matching
Bridge protocol, and a protocol match by itself does not make an older reader understand a
new resource mode. [Later versions](frame-record.md#later-versions) says what such a reader does.

The current module source baseline is the annotated `v1.0.0` tag at
`32638099abe5a983edc79f1989331abc15b44e17`, with CMake project version 1.0.0.
Earlier version labels in the [release-note history](../../RELEASE_NOTE.md) describe
historical development snapshots; the former tags were retired when this baseline
was established. They are not current release refs. The source tag does not turn
pending notes into a separately published binary release.

GraphicsEngine SDK 1.0.0 promises the GF types (the installed Contracts target).
Source-build Engine, Viewer and the existing native FramePlane are available at
this revision, but that does not establish the proposed standalone Bridge API as
an installed SDK contract. A separately published consumer SDK can include the
Contracts and consumer-owned transport support under its own approved distribution
terms and identity; this does not make it another GraphicsEngine release or grant
a license to the wider GraphicsEngine source. The other parts
remain governed by their source contracts until a later owner-approved release
adds them to the installed SDK.

## Capture information

Each resource has its own `GraphicsCaptureInfo`, because one frame can hold data from
several cameras. A later version can add members to it.
[Frame types](frame.md#capture-information) describes the rules. The choices are:

- **Capture conditions are attributes, not members.** Devices report different sets, and
  a new name needs no new member.
- **Files and transfers carry every field.** Size is not a reason to leave one out.
- **Display is unchanged in 1.0.0.** The Viewer does not apply pose, distortion or
  region.
- **Later data gets a member and a field number.** Normals, mesh textures and other new
  data can come in any 1.x. An older reader can skip an unknown optional field when the
  remaining resource retains its meaning. For a new mode requiring additional semantic
  information, tagged-field skipping is not semantic compatibility; see [frame record](frame-record.md#tagged-records).

## Creating a frame

One header is enough to read, create and fill a frame:

```cpp
#include <GraphicsEngine/GraphicsFrame.h>
```

It is the only promised path of the GF types. The headers that it includes can be split
or joined in a later version.

Data that already exists becomes a frame in one call, which copies it once:

```cpp
auto frame = GraphicsFrame::fromImage({pixels, width, height, GraphicsPixelFormat::Mono8});
auto frame = GraphicsFrame::fromRange(z, width, height);
auto frame = GraphicsFrame::fromPointCloud(xyz, pointCount);
auto frame = GraphicsFrame::fromSurface(xyz, pointCount, triangles, triangleCount);
```

`GraphicsFrameBuilder` creates a frame with several resources, or lets the producer write
samples into their final place without a copy:

```cpp
GraphicsFrameBuilder builder;             // a plugin passes the source that its host gave it

builder.addImage("image", {pixels, width, height, GraphicsPixelFormat::Mono8, stride, bytes});
auto range = builder.addRange("range", width, height);
range->lengthUnit = GraphicsLengthUnit::Millimeter;
range->z.scale = 0.01;                    // a stored code of 100 is 1 mm
range->z.invalidValue = 0;
auto codes = range.addZ<std::uint16_t>(); // stored as the device delivers them
range.capture().attributes.setReal(GraphicsAttributeName::ExposureTime, 1500.0, "us");
builder.metadata().frameId = "1042";      // describes the whole frame
if (range)                                // false when the memory was refused
    decode(packet, codes.data());

auto frame = builder.publish();           // the frame, or the first error
if (!frame)
    log(frame.reason());                  // "range resource=range: scales and offsets must be finite"
```

`addIntensity<T>()`, `addConfidence<T>()`, `addColor<T>()`, `addX<T>()` and `addY<T>()` add what else was measured.
`addScalarField<T>("Reflectance", {"reflectance", "Reflectance", "%"})` adds any other measurement by name; `Height`,
`Intensity` and `Confidence` are the fields that every Range can have and no names for it. `addValidity(range->z)` adds a
byte for each sample when no stored value can mark an invalid one. With a pointer, for example `range.addZ(heights)`,
the calls use numbers that exist already.

An image that the producer fills needs only its shape:

```cpp
auto image = builder.addImage("image", width, height, GraphicsPixelFormat::Mono8);
if (image)
    for (int y = 0; y < height; ++y) camera.readLine(image.row(y));  // rows are image.stride() bytes apart
```

A builder can also begin with an existing frame. It shares all samples of that frame, and copies only the channels
that are edited:

```cpp
GraphicsFrameBuilder builder(frame);
auto z = builder.edit<float>(frame.firstRange()->payload.z);  // a copy of the stored numbers
z.row(10)[5] = 0.0F;
auto edited = builder.publish();                              // `frame` has not changed
```

The type must be able to hold every stored number of the channel, so nothing is rounded. The original samples stay in
the new frame, and the edited resource names them in `derivedFromSources`. An edited image keeps the
[raster coverage](frame.md#raster-coverage-metadata) that applied to it and its explicit
[physical grid](frame.md#physical-image-grids-and-range-height-views). The edit is a same-grid declaration;
a caller that changes spatial correspondence needs to update or remove that grid.

A source component preserves the actual reported encoding identity, when available, and every declared
readable part (including reported row padding). A source with an unrecognized or unreported encoding
can retain its bytes without a meaning. An image, a Range, a point cloud or a surface refers to the samples of a
described component, and nothing is stored twice:

```cpp
auto original = builder.addSourceComponent("original", layout, {{data, readableBytes}});
builder.addImage("image", original);      // one channel, or the channels of one color
auto frame = builder.publish();
```

A Range refers to the channels of an original in every documented layout:

```cpp
auto range = builder.addRange("range", width, height);
range->z.samples = original.channel(0U);  // the first channel of the format
range->z.scale = 0.001;
```

The original layout and bytes stay available through `frame.sourceComponents()`.
The component and part `format` fields are optional actual source reports
(zero is a real reported value). If a producer has documentation proving the
same physical bytes use a particular standard layout despite a different or
missing report, it may declare the canonical PFNC or GigE Vision key in
`standardLayoutFormat`. Keep a reported vendor identity intact. Do not infer a
standard interpretation solely from the type or byte count. A producer that knows the arrangement of a format without a
standard identity declares `layout.channels`; otherwise the bytes stay in the frame without a meaning.

For a compressed JPEG image, the only part has the kind `Encoded` and the GenTL payload type
(`GraphicsFormatAuthority::GenTLPayloadType`, code 5) or part data type (`GraphicsFormatAuthority::GenTLPartDataType`,
code 10). Set the size of the component, and add an image of it like any other. The bytes stay compressed.

When a producer calculates new samples, for example a corrected image, and keeps the original too, it names the origin:

```cpp
corrected.descriptor().derivedFromSources.push_back({"original", 0U});  // without 0U the whole component
```

Aligned samples in a fixed buffer are used in place, and several resources can share them. No byte that the source
delivered changes at publication. Samples of an image behind its last delivered byte are missing. Which samples were
measured is a different question, and a raster coverage report answers it; the builder never derives one from the number of bytes.

The points of a cloud or a surface work the same way. `addPointCloud()` and `addSurface()` take the number of points,
and each call adds what was measured, in the type of the device:

```cpp
auto cloud = builder.addPointCloud("points", pointCount);
cloud->lengthUnit = GraphicsLengthUnit::Millimeter;
auto xyz = cloud.addXyz<float>();
auto intensity = cloud.addScalarField<std::uint16_t>("Intensity",
    {"geometry.intensity", "Intensity", "ADU", MeasurementValueDomain::Native, MeasurementSampleKind::Point, 16});
if (cloud)
    decodeCloud(packet, xyz.data(), intensity.data());
```

Each scalar field has a name of its own within its resource. Its description follows the existing optional
frame-field metadata contract, and `cloud->scalarFields.back().values` takes a scale and an offset. A surface also has
`addTriangles()`. A device that delivers X, Y and Z as an original component needs no samples at all; `cloud->x`,
`cloud->y` and `cloud->z` refer to its channels, like the fields of a Range.

- **Add, then fill.** `add*()` states the shape. The first access to samples, or
  `publish()`, obtains the memory for everything added so far in one block. A device
  plugin therefore no longer calculates sizes and offsets.
- **`add*()` returns the resource.** It gives write access to the samples and, with `->`,
  to the same members that a reader sees. A field without samples is empty.
- **`metadata()` returns the metadata of the whole frame.** It can be filled in several
  steps: a host may set the source name before a producer sets the frame number.
  `frameIndex` is optional, so a counter that starts at 0 differs from no counter.
- **A Range claims no distances by itself.** Its mode is `PixelGrid` until the producer
  sets `UniformPhysical` with the X/Y scales and offsets, or adds the `XY` channel, which
  selects `ExplicitXY`. A regular oriented physical grid can instead select
  `AffinePhysical` without adding XY planes. Its double-precision origin is
  `(xOffset, yOffset)`, column step `(xScale, yColumnStep)`, and row step
  `(xRowStep, yScale)`, all in `lengthUnit`. The independent basis vectors
  must be finite and non-degenerate under the shared normalized affine-basis rule; the two cross terms default to zero.
  The physical position of a sample does not depend on whether its Z observation is valid. `PixelGrid` still
  claims no physical XY. `publish()` refuses calibration or X/Y values without
  their mode, because a view would silently ignore them.
- **An image can own a metric pixel-center grid without a Range.** Set the optional grid and coordinate reference
  with `image.setPhysicalGrid()`; an absent grid is pixels, not millimeters. For a same-view registered image with
  no explicit grid, `effectiveImageGrid(frame, id)` can return a scaled Range grid with distinct provenance.
  `rangeHeightView(frame, id)` is an owning, read-only scalar height raster of a Range through the existing field
  reader, without making a second image or copying Z samples. See the [coordinate contract](frame.md#physical-image-grids-and-range-height-views).
- **An image source is read when the memory is obtained**, so it must stay valid until
  `publish()` returns. `bytes` limits what is read; samples behind the end are missing, and without it
  every row is complete. The source also states the byte order, and nothing is converted. A null data
  pointer or zero bytes are an error, so a camera that delivers nothing cannot become an image with
  undefined samples.
- **Samples that nobody writes have no defined value.** The builder does not clear memory
  that the producer fills, because that would cost a write of every sample. A Range marks
  samples without a measurement with a validity channel, an invalid value or a NaN in Z.
- **One place for errors.** The builder keeps the first error, and `publish()` returns it
  with a `reason()` that names the resource and the rule. After an error a resource can
  still be described, but its sample pointers are null, so a producer tests the
  resource before it fills one. Refusal is normal in a live stream: a host refuses memory
  while its readers still hold all of it. A producer that wants to leave out a bad image
  checks `GraphicsImageSource::failure()` before adding it.
- **Adding after filling** works for a builder without a host source, which allocates
  again. A host source gives the memory of a frame once, so there it is an error.
- **A published frame can be stored.** Publishing refuses what a file or another process could
  not take: sizes that do not match, scales, offsets and initial views that are not finite,
  scales of zero, ids with a control character, explicit X/Y without coordinates, texts that are not UTF-8 or
  longer than 64 KiB, and an unknown unit, coordinate mode or registration.
- **The builder is done after `publish()`.** Its resources and metadata can still be used
  without harm, but have no effect. Keep the frame while using what it returns: `images()`,
  `metadata()` and a resource refer to it. A `GraphicsChannelReader` keeps its samples alive
  by itself.
- **Memory first, description later.** A device that writes into its destination before
  the layout is known calls `builder.reserve(bytes)` and later adds an image source that
  points into that memory. It is used in place when it is aligned.
- **Read through channels.** An image tells which channels it has, and a reader gives their numbers, whatever the format,
  the packing and the row padding are:

  ```cpp
  const GraphicsImage& image = frame.value().firstImage()->payload;
  const GraphicsChannelReader gray = frame.value().read(image.channels[0]);
  std::vector<double> row(image.width);
  for (int y = 0; y < image.height; ++y)
      if (gray.readRow(y, 0, row.data(), image.width)) process(row);
  ```

  `view<T>()` gives the samples themselves when they are aligned numbers of type T, with the distance between their rows.
  Do not calculate that distance from the width.
- **Calculate from what arrived.** A producer that computes samples, such as depth from disparity, opens the channels of
  the received bytes with `readGraphicsSamples(layout, parts, channel)`. It takes what `addSourceComponent()` takes and
  copies nothing, so the bytes must stay readable while the reader is used.
- **Keep what is missing.** A plane that did not arrive is a part with zero bytes, `{}`, among the other parts. Do not
  leave it out, which would give the next planes other numbers, and do not fill it, which would invent measurements.

Write regions, sealing, allocators, contexts, pools and layout planning are not public.
Their types are in the namespace `graphics_frame_detail`, which has no compatibility
promise for source code. A consumer only passes a `GraphicsFrameContextSource` on.

## Two entry points, one path

```cpp
GraphicsEngine engine;
GraphicsViewer viewer(engine);

viewer.show(frame);                          // the Viewer hands it to its engine

if (auto managed = engine.importFrame(frame)) // or hand it over explicitly
    viewer.show(managed.value());
```

Both forms give the same managed frame, the same charge and the same display.
`show()` calls `importFrame()` on its engine first, and `importFrame()` is the
only admission path. The rules follow from that:

1. **Any valid frame is accepted.** A frame from the local heap, adopted or
   external storage, another engine or another process is never refused because
   of where its memory came from.
2. **Import is idempotent.** Importing a frame that this engine already manages
   returns the same handle, copies nothing and charges nothing. `show()` after
   an explicit import therefore costs no second import.
3. **Import binds in place where it can.** Heap, adopted and whole-block
   external storage is charged once and not copied. Storage is copied only when
   it belongs to another engine, or when it is a span borrowed from an owner
   whose block the engine cannot identify.
4. **The engine does not hold frames.** `importFrame()` returns a handle. Memory
   is reusable when the last handle is gone, whether that handle was held by the
   consumer or a Viewer. There is no remove call.
5. **Refusal is a result.** When the budget cannot hold a frame, `importFrame()`
   returns `Capacity`, and `show()` returns a storage refusal and queues nothing.
   There is no unmanaged fallback.

Import explicitly when one frame goes to several Viewers and its storage must be
copied: each `show()` of the original would copy it again, while the imported
handle is shared. For storage that binds in place the two forms cost the same.

## Filling engine memory directly

A native producer can avoid the copy that rule 3 would need by filling memory
that the engine already owns:

```cpp
GraphicsFrameBuilder builder(engine);
// add, fill, publish
```

The published frame is already managed, so `importFrame()` and `show()` return
or use the same handle. The frame type and the calls after it do not change.

## Engine configuration

`GraphicsEngine()` needs no arguments. It selects Adaptive budgeting where
`adaptiveSupport()` is `Supported` and Fixed budgeting elsewhere. A consumer that
needs another limit passes a `Config`.

Producer registration is internal. GraphicsEngine uses it to keep separate
statistics for the application, each Viewer and each Bridge, which
`stats()` reports by name.

## Lifetime, threads and errors

- The engine must outlive its Viewers and Bridges. Frames may outlive all of
  them: a retained frame stays readable after its engine, Viewer or Bridge is
  gone, and its last handle frees the memory.
- Every `GraphicsEngine` call, file call and analysis call may be made from any
  thread and runs on the calling thread. None of them starts a hidden queue.
  `GraphicsViewer` calls other than `show()` stay on its GUI thread.
- A call that can fail returns a typed result with an error code. Memory refusal
  is the same `GraphicsFrameError` everywhere, so a load, an import and a received
  frame report a full budget in the same way. Text for people is separate from
  the code and is not part of the contract. GraphicsEngine throws no exceptions
  across its public API.

## Viewer calls

- `show(frame, options)` replaces the complete payload of one source. Source,
  revision, route and outcome options keep the
  [presentation admission contract](presentation.md#admission-contracts).
- `show()` works from any thread. Import runs on the calling thread, before the
  frame enters the presentation queue.
- LatestOnly or Ordered is chosen per Viewer. A frame dropped by LatestOnly
  releases its handle like any other holder.
- `show(document)` replaces all sources with those of a loaded document.
- Files that a Viewer opens and geometry that it derives use its engine too.

## Files

GFD is GraphicsEngine's own format, so GraphicsEngine reads and writes it. All
other formats are conversions and belong to `GraphicsEngine::Formats`.

```cpp
struct GraphicsDocument                       // everything one file holds
{
    struct Source { GraphicsSourceDescriptor descriptor; GraphicsFrame frame; };
    std::vector<Source> sources;              // in display order
};

auto loaded = GraphicsFile::load(engine, path);   // frames are already managed
auto saved  = GraphicsFile::save(path, document); // or save(path, frame)
```

- Loading reserves engine memory before it reads the payload. No unmanaged copy
  of a frame exists at any point, and a file that does not fit the budget is
  refused without a partial document.
- Saving reads immutable frames, so it needs no engine and does not stop display.
  It writes a temporary file and replaces the target only when complete.
- Paths are `std::filesystem::path`. Opening a file through a stream or a
  consumer buffer is not offered; frames move between processes through a
  [Bridge](#bridge).
- GFD stores the GraphicsEngine version that wrote it and has no number of its
  own. Files written by 1.0.0 or later stay readable by every later version. A
  file from a newer version than the reader is refused with `NewerVersion`.
- `GraphicsFormats::load()` and `save()` have the same shape and return the same
  document type, with import options where a format lacks calibration. A format
  that the build does not include returns `UnsupportedFormat`.

The Viewer keeps the file dialogs, the background worker, progress and the
choice of what to save. Its Open is a load on that worker followed by
`show(document)`. Saving an image as displayed, with color map and overlays, also
stays there because only a Viewer has that image.

## Analysis

```cpp
GraphicsAnalysisRequest request;              // operation, resource, field, region, bins
auto result = GraphicsAnalysis::run(frame, request);
```

- Operations are line profile, projection profile, histogram and measurement of an
  image component or a Range field. Regions are given in source pixels, and
  sampling, validity, units and bin rules are those of
  [analysis](../features/analysis.md).
- Input is any valid frame, managed or not. The calculation reads it in place and
  needs no engine. A frame that is being displayed can be measured at the same
  time because its content is immutable.
- The result holds numbers only: series by field and role, statistics rows, bins,
  units, and the request that produced them. Titles, colors, tab names, result
  ids and timestamps are added by the Viewer.
- JPEG is compressed content. Analysis reports `EncodedPayload` for it; the
  consumer or the Viewer decodes it with `GraphicsEngine::Formats` first.
- Comparison of two results and projection of a mesh or point cloud to a Range are
  calculations too and move with it. A projection creates a frame, so it takes the
  engine.

The Viewer keeps ROI editing, live bindings and their pacing, result history,
panels and plots. Each of its measurements calls `GraphicsAnalysis::run()` on the
accepted frame, so a value shown on screen and a value calculated by native code
from the same frame and request are identical.

## Bridge

Both ends use one type, `GraphicsBridge`, and both can send and receive. One end
has the engine that owns the shared memory and is called the host.

### Connecting

A peer that runs by itself connects by name:

```cpp
// host
auto listener = GraphicsBridge::listen(engine, "name", handlers);

// peer: no engine, no Qt
auto bridge = GraphicsBridge::connect("name", handlers);
bridge.value()->send(frame);
```

A peer that the host starts itself uses an invitation, whose token is passed to
the new process:

```cpp
// host
auto invitation = GraphicsBridge::invite(engine);
auto bridge = invitation.value().accept(childPid, handlers, timeout);

// peer
auto bridge = GraphicsBridge::join(token, handlers);
```

The two differ only until the peer is accepted. After that they are the same
session with the same calls and rules.

- A name is served by a named pipe on Windows and by a Unix socket in a directory
  that only the user can access on macOS and Linux. Remote machines cannot
  connect.
- Only a process of the same user can connect. The host takes the peer's process
  id and user from the operating system, not from the peer, and its handler accepts
  or refuses the peer. A name that is already in use returns `NameInUse`.
- On Windows the host must be able to open the peer process to hand over memory,
  so a host without administrator rights cannot serve a peer that has them.

### Sending

- `send()` takes any valid GF, like `show()`. A frame that is not in memory
  shared with the peer is copied into it once. Sending it again, or to another
  peer, reuses that copy while it is held. A received frame is passed on without
  a copy.
- One call may carry several frames and a short opaque tag. They arrive together
  in one handler call or not at all.
- The result is one of `Sent`, `Busy`, `Capacity`, `InvalidFrame` or `Closed`.
  `Sent` means handed to the Bridge, not received. `Busy` means that no shared
  memory became free in time: nothing was queued and the frame may be sent again
  or dropped. `Capacity` means that it cannot fit the budget at all.
- `send()` waits for free memory for at most the given time, one second when none
  is given; zero never waits. Inside a handler it never waits. A Bridge never
  drops or replaces a frame by itself and keeps no backlog of refused frames, so
  the consumer decides between dropping and retrying.
- `framesInUse()` returns how many sent frames the peer still holds. A consumer
  that wants to pace itself needs no other flow control call.

### Sending without a copy

`bridge.beginFrame(bytes, wait)` returns a frame context in shared memory.
Filled through the same `GraphicsFrameBuilder`, the frame is sent as it is. Size
classes, slots, credits and grants stay internal; `beginFrame()` and `send()`
prepare a new size on first use.

### Receiving

- `onFrames` delivers read-only frames and the tag on the Bridge's thread. A
  frame that the consumer copies out of the handler stays valid as long as it is
  held, also after the peer exits or the Bridge closes.
- A held frame keeps the sender's memory in use. `show()` and `importFrame()` in
  a peer copy it into the peer's own engine, so a Viewer does not hold it back. In
  the host, received frames are already in the host's engine.
- `onClosed` is called once, last, and says whether the peer closed the Bridge or
  ended without doing so. Its memory is recovered in both cases.

### Boundaries

- All shared memory belongs to the host's engine and counts against its budget,
  including what a peer sends. A peer needs no engine unless it also displays or
  stores frames.
- The consumer starts and reaps processes. A receiver never gets write access to a
  received frame.
- Host and peer compare GraphicsEngine versions when they connect, and a pair that
  cannot work together gets `VersionMismatch`. The protocol has no number of its
  own.
- Closing or destroying a Bridge waits for a running handler, so neither may be
  done inside one.

The [frame plane](frame-plane.md) implements the protocol internally and keeps its
session, lease and credit rules. Only the way a session is opened is new.

## What changes

| Current code | Target |
| --- | --- |
| `GraphicsProducer::importFrame()` after `registerProducer()` | `GraphicsEngine::importFrame()` |
| `GraphicsProducer::context()` | `GraphicsFrameBuilder(GraphicsEngine&)` |
| `GraphicsEngine(Config)` only; the consumer picks the mode and size | Default constructor with a default budget |
| `GraphicsViewer(GraphicsFrameContext&, parent)` | `GraphicsViewer(GraphicsEngine&, parent)` |
| `GraphicsViewer::setFrame()` | `GraphicsViewer::show()`; `setFrame()` is removed, with no alias |
| A Viewer on a managed context refuses other frames with `WrongStorageDomain` | The Viewer imports them; the status is replaced by a storage refusal |
| `registerProducer()` and `attachViewer()` are consumer calls | Internal; a Viewer registers itself with its engine |
| GFD code in the Viewer library on `QIODevice` and `QDataStream` | `GraphicsFile` in Engine, without Qt; the file bytes are unchanged |
| Image, TIFF, VTK and text loaders in the Viewer library | `GraphicsEngine::Formats` |
| `AnalysisCalculator` and its types on Qt values, with colors and titles in the result | `GraphicsAnalysis` in Engine on standard types; the Viewer adds presentation |
| FrameBridge `Host`, `ProducerHandle`, `HostSession`, `Peer`, roles, `WriterClass` and credits | `GraphicsBridge` |
| FrameBridge offers refuse unshared storage | One copy into shared memory |
| Only a process that the host started can connect | Any process of the same user can connect by name |
| FramePlane has its own protocol number | Peers compare GraphicsEngine versions |

## Order and acceptance

Each step leaves the module buildable and is accepted by itself.

1. **GF types (1.0.0).** An installed consumer that includes only
   `GraphicsEngine/GraphicsFrame.h` reads, creates and fills every resource kind. The
   five device plugins convert their frames without a hidden name, with one memory
   request per frame, no extra copy and no allocation in a steady stream. A check fails
   when the bytes of a [frame record](frame-record.md) change. [Capture information](#capture-information) survives a GFD round trip
   and a process transfer unchanged, and a steady stream that fills it allocates nothing.
2. **Entry points.** The same local frame shown directly and shown after an
   explicit import gives equal display, managed bytes and copy counts; a second
   import returns the same handle with no new charge; two Viewers share one
   backing; a refused import leaves nothing queued or charged; releasing the last
   handle returns managed bytes to the previous value.
3. **Bridge.** A heap frame and a frame filled in shared memory arrive equal, with
   one and zero payload copies, between a host and a separately built and started
   peer. Peer death, a full budget and a slow receiver give the results above in
   real processes on Windows, Linux and macOS, and all memory returns after the
   last handle. A process of another user cannot connect.
4. **Files.** A document round trip through Engine alone preserves every field,
   and the file is byte-identical to the one that the Viewer's Save writes. A file
   over budget is refused with no charge left behind.
5. **Analysis.** Results for the existing analysis test inputs are unchanged, and
   the Viewer and a program without Qt get the same numbers.

## Open decisions

These need an owner decision and are proposals until then.

- **Bridge release proposal:** the standalone `GraphicsBridge` target and API are a
  future release decision after the GF types. The earlier proposed SDK 1.1.0 label
  is not an assigned release version. The 1.0.0 source tag and a consumer's 1.0.0
  plugin SDK do not establish this standalone Bridge contract. Files and analysis
  do not hold back that future release.
- **Bridge versions (proposal):** versions with the same major number work together
  from the first release with Bridge on, so its messages may only be extended
  within a major version. This proposal does not change the existing native
  FramePlane protocol or its versioning rules.
- **Waiting in `send()`:** one second by default.
- **License:** the repository has no license file, which a source consumer needs.
