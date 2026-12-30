# Native 2D images and pixel presentation

## Pixel overlay and inspection

- `ImageViewWidget` paints pixel grids within the exposed image/tile bounds below measurement overlays. Thresholds are 8 logical viewport pixels for the grid and 40 for labels, with a font-fit check; Qt device pixel ratio scales the resulting content on HiDPI screens. Native tile conversion never enlarges aligned source cells: output dimensions are bounded by the aligned source tile, and Qt performs nearest enlargement for zoom/DPR. Direct native formats keep their source-storage view. Pixel labels read native source codes or unit-converted Range fields, independently of display mapping. Unsupported native formats omit labels. Pending tiles keep the displayed revision's captured labels until raster and labels are replaced together. This automatic overlay is presentation-only and adds no measurement, retention, or admission policy.

### 2D

The pixel grid is an inspection overlay painted over the current tile at a minimum cell dimension of eight logical pixels. Its translucent, one-device-pixel lines align with source cell boundaries and leave the underlying Rainbow raster intact. Labels start at a minimum cell dimension of 40 logical pixels when the text fits and report source values in the selected display units.

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. Native tiles cover the outward-rounded source-pixel extent of the full viewport for both live frames and pan; byte and Bayer alignment is the only further expansion, and acceptance uses that same viewport rectangle. Pixel hover is bounded to 10 Hz and guarantees one trailing update; ordinary QImage classification uses declared color metadata, while native tiled formats decode only the alignment-sized neighborhood around the pointed pixel. Backend presentation waiters drain after the triggering source mutation has fully reset its state, so a payload a waiter reinstalls survives a clear or replacement and the newest call wins; a mutation that exits by exception keeps its waiters queued ahead of later registrations for the next settled drain, and a throwing waiter likewise returns its remaining batch there. A live source keeps its installed hover provider across frame replacements, so a stationary pointer keeps reporting source coordinates and values instead of being cleared each frame. A frame that keeps the same visible sources, active page, and layout does not hide those pages; a Leave event does not clear hover while the pointer is still inside the viewport. After a real layout change, the page still under the pointer republishes its readout. `ImageViewWidget` retains Qt's default antialiasing dirty-region padding while using minimal viewport updates, so moving cosmetic overlay strokes repaint their former edge pixels. `MultiSourceImageBackend` retains independent source state for grid or tab layouts and reconciles stable resource IDs in place across frame revisions. Multiple 2D resources default to Tabs to bound conversion work; an explicit Grid selection remains active across later one/many-resource revisions. Tabs present only the active source; Grid intentionally presents every visible source. Page responsibilities stay separate inside the existing owners: `GraphicsViewer` reconciles a source root's resources with opaque page IDs (warm same-shape reuse or cold adopt/withdraw) before forwarding payloads; `MultiSourceImageBackend` owns page creation and disposal, layout eligibility (`isDisplayable`) with the default-page fallback and active-selection repair, attached presentation (`presentsPage`: Grid or the active page) for conversion, completion and paint accounting, and exact page-target resolution, which is distinct from the active-selection effects of interaction requests. Page retirement follows one two-phase sequence for explicit removal, source-update withdrawal or default reset, and full clear. Phase A cancels target observations, records a pending contribution as `Cancelled` before dropping its payload, moves deferred completions out, detaches a non-default page from the source vector and layout (the default page keeps its identity, position and slot), then repairs selection and rebuilds layout. Phase B clears the retained default backend before any other callback can run, hides each detached page so its view waiters settle, clears the other retired backends, drains the moved completions, and only then deletes detached pages; a payload reinstalled on the retained default after that first clear, including one installed by that backend's own waiter after its reset, survives untouched and is presented by the normal scheduled path; every step is guarded against a completion that re-enters or destroys the page. Queued conversion-idle and activation work also requires the emitting backend or page to still own the current entry for its text id. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

`ImageDisplayPlan` owns the 2D display decisions for native, QImage, and Range2D sources. It resolves the decoder, raster formats, color transform, native crop alignment, adaptive rendering profile, Mono row reader, and hover readout from the source and current view. JPEG resolves its raster transform after Qt determines the decoded format. `ImageViewBackend` retains the plan and copies it with native and range tile requests. `NativeImageConversion` decodes the full frame or crop, `ImageDisplayTransform` applies the selected raster stage, and `ImageHoverSampler` reads the original source using the selected readout. `NativeTileScheduler` maintains one running conversion, one latest-wins pending slot, generation and source revision guards, and the displayed tile that covered requests reuse. `NativePixelDecoding` supplies component, CFA, and YCbCr readers. The operation opens a `GraphicsImageReader` from a `GraphicsImageHandle`. Only the handle persists across operations. It retains the resource and its immutable frame, including when a tile worker or a zero-copy raster outlives the view.

`GraphicsImageReader` recognizes the arrangement of the channels that an image names. The usual ones, which are Mono
(also `float` and `double`), Bayer, BiColor, RGB with or without alpha and YCbCr 4:2:2 in one plane, have a family of their own, and the plan selects a
specialized row kernel that reads the original rows. Every other arrangement has the family `Channels`: planes, 4:4:4,
4:2:0 and 4:1:1, other bit depths, signed numbers below 32 bits, the byte order of another computer, rows that do not begin at
a byte, declared vendor formats, and images with missing samples. A channel declared with
`continuousRows` uses its canonical image-wide sequence; its unused row step
does not qualify it for a byte-strided direct row loop.

`displayableImage()` in `ImageChannelConversion` copies such an image once, when the backend installs it, into an
arrangement that the kernels read. Numbers and filter samples keep their value, and colors become 8-bit
RGB. The scalar window is evaluated from these numbers in double precision, and only the shade has 8 bits, so two
`double` samples that are the same as `float` keep their contrast. YCbCr uses matrix and range of `GraphicsImage::color` or of the name of the format. If neither states them, the
display assumes BT.601 with the full range, and the status bar says so, for example `YCbCr 8 (BT.601 full range assumed)`. Only the display uses the copy.
Readouts and analysis open the original, so they show its numbers, and a missing sample is shown as missing. A GFD file
stores the original; an exported image file is written from what the display reads, except for integers of more than 53
bits, which a TIFF file gets from the original. A
paint pass opens one reader for all pixel labels.

The Mono window is owned by one row kernel in `NativeImageConversion`. It reads
packed or word-aligned native rows in place and writes Grayscale8 directly for
full-frame, fit-sampled and tile presentations. The selected source rectangle
and presentation size drive the sample coordinates. `ImageDisplayTransform`
uses the same kernel for host-endian Grayscale16 QImages and regenerates a native
window from the retained source when the view changes. Every 16-bit Mono raster
uses the window stage. A source declaring at most 8 bits uses its complete declared
width with no shift, so its codes fill the Grayscale8 brightness range.

Bayer and BiColor rows are decoded in place from every packing as well. A row picks
its sample reader once (`withComponentReader()`), so 12-bit samples without gaps decode
as fast as 16-bit words, and a producer does not need to unpack an image before it
delivers it.

A BiColor pixel stores two components: green, and red or blue in turn along the row, the
same in every row (PFNC 2.1, section 3.1.8). The image is as wide as the pixels that the
camera counts. Display takes the color that a pixel does not have from its left and
right neighbor. Analysis measures the two stored codes as `G` and `R/B`.

For continuously received source payloads, `MultiSourceImageBackend` finishes the
selected tile conversion before applying the existing latest-payload slot to the
backend. New inputs replace only that slot; they do not advance the converting
backend's source serial. Once a source is waiting, pending old-source viewport
work is dropped and further viewport conversions are held until the next source
is selected. The widget keeps the latest pan/zoom state; source selection reads
that state for its first tile. Thus continuous viewport requests cannot delay
source selection beyond the running conversion. Clear or direct source selection
releases the viewport hold. Worker idle queues a presentation resume using the
existing monitor-pacing setting. There is no extra frame queue or GUI-thread
wait. Direct backend replacement, clear and display-policy invalidation retain
their stale-result guards. Deferred replacement completion waits for its own
conversion/paint, including all visible Grid pages. Clear and hidden 2D views do
not wait for a deferred source. This display-selection policy ensures progress
when arrivals outpace conversion without accepting a superseded selected revision.

At GUI completion, both generation and the backend's current source serial must
match before publishing either a tile or its resolved Range mapping. Same-size
native/range replacements advance that serial even before a new viewport request.
A superseded worker may observe the FirstFrame range in its serialized converter;
that sequence-level pin remains intentional, but only a current source result may
publish resolved mapping. Pan-only changes keep the same source serial. Previously
accepted raster/labels remain visible while the replacement runs; pending bounds,
idle callbacks and paint completion retain their existing authority.

Native tile results include a compact text snapshot only at the pixel-label zoom
threshold. Raster and labels commit together; accepting newer source frames does
not hide the labels of the still-displayed revision. The snapshot retains no
source storage. Geometry changes stage the next tile against its new bounds and
commit scene geometry with the first covering result, preserving the previous
presentation until then. Fit exit also keeps the preview until its tile is ready.
Prior tiles paint only outside the current tile, so alpha cannot be composited
twice in their overlap. Native RGBA/BGRA conversion preserves the declared alpha
component; RGBX remains opaque. Full-resolution RGBA32 can wrap 32-bit-aligned
rows as a read-only, straight-alpha QImage backed by the original allocation.
Manual all-channel display uses that view. Channel subsets and unaligned rows
use the native tile converter in manual mode, and Fit can decode a smaller
raster. Leaving sampled Fit restores full source resolution before using the
direct view. The status follows the installed raster and accepted tile state.
High-depth RGB/BGR and their existing alpha or alignment-component variants
using the packed RGB decoder read the accepted, byte-aligned source rectangle
directly from the original rows, including word-aligned packing. The tile
raster is converted without first copying an intermediate compact source crop;
source coordinates, nearest sampling, channel masks and alpha are unchanged.

For 8-bit Bayer without a channel transform and packed Mono12 with an 8-bit
display window, the manual path chooses between a full-frame conversion and
native tiles on every platform. `ImageRenderingPolicy` holds one fixed profile
per format. It estimates GUI submit p95 from source size and the presented p95
advantage of a full frame from source size and the aligned, bounded tile
raster. The coefficients come from paired native presentations of synthetic
frames (see the profile comments for the measured machines). Full conversion
requires an estimated GUI submit p95 of at most 1 ms, a 24 MiB budget for two
frames of conversion storage, and a format-specific positive timing margin.
The smaller retention margin avoids switching back and forth near the
boundary. The memory estimate includes aligned display rows and the unpacked
16-bit Mono source. GUI submit coefficients take the larger fit of the
measured machines, so 8-bit Bayer uses full frames up to about 3.9 MP when the
visible tile is large enough and packed Mono12 up to about 2.3 MP. Deep zoom and channel
subsets use tiles. Other converted formats have no measured profile and use
native tiles. The adaptive profiles and 24 MiB budget use the existing measured
coefficients and storage formula. The 8-bit Bayer RGB888 pool keeps up to 384 MiB.

The backend evaluates new source dimensions before installation and revisits
the route on zoom, settled viewport resize, and color changes. A full-frame
view pans using its installed raster. Native hover reads the logical pixel
from the source in every presentation, including downsampled Fit.

What the readout shows:

- Hover and zoom labels show the stored numbers of every channel, in all their bits, whatever the display does with them.
  A one-bit image shows 0 and 1 while its pixels are black and white. Signed and floating-point samples keep their sign
  and precision; a sample that is missing or not finite is shown as missing. A detailed readout of a stored `double`
  shows the shortest text that reads back as that same number, for example `0.30000000000000004` and `0.3`. Stored
  `float` samples keep nine significant digits and compact pixel labels keep their few digits. Calibrated Range values
  keep fifteen significant digits.
- A mono image of up to 8 bits is displayed with all of its bits. A deeper one goes through the selectable 8-bit window.
- Bayer shows the code and the color of the filter, and hover adds the interpolated RGB. BiColor shows the two measured
  codes, green and red or blue, and never the interpolated color. For a verified BiColor row arrangement whose received
  bytes do not qualify for direct rows, generic channel readers retain the same phase. Presentation interpolates from
  available neighboring measured colors, using the same interpolation for fully received neighborhoods; missing original
  codes remain unavailable, not measured zero.
- YCbCr shows luma and the chroma codes that the pixel shares with its neighbors. For 4:2:2 images, hover adds the RGB
  value.
- RGB shows the original codes, with alpha if the image has it. Unused bytes or bits of a format such as `BGR8a32` are no
  channel and are not shown.
- The content that the producer reports names the number of an image with one channel: Confidence, Intensity, Range code,
  Disparity code or Disparity error code. Without a reported content label, a single Luma channel reads as Luma Y and
  a plain mono channel as Mono in either reader path. The name says nothing about units, calibration or validity.
- Raster coverage is separate from the numbers. A cell that was not measured shows that instead of its number, and a
  measured zero stays a zero.
- JPEG images show the values of the decoded picture.

[Format coverage](pfnc-coverage.md) lists which standard formats are read directly or through a copy. A GFD file whose only
content is one original component [opens with an image or a Range that refers to it](../architecture/frame.md#standard-source-format-identities-and-layouts).
Live frames show only the resources that their producer added.

### Native Image

- Validate storage, total size, dimensions, stride, bit depth, and pixel format before dereference.
- Preserve the source stride and storage lifetime through ROI and zoom paths.
- Do not convert a live native frame to `QImage` merely to enter the renderer.
- Test malformed sizes, overflow, padding, and retained-frame lifetime.

The interactive viewer of Float32 and Float64 scalar images marks explicit non-finite values in magenta, distinct from any valid grayscale shade. Numeric readout and finite-only measurements keep their existing unavailable-value semantics; the marker is not part of the original data or saved scalar raster. Fully finite images keep the unchanged grayscale presentation.
