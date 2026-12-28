# Native 2D images and pixel presentation

## Pixel overlay and inspection

- `ImageViewWidget` paints pixel grids within the exposed image/tile bounds below measurement overlays. Thresholds are 8 logical viewport pixels for the grid and 40 for labels, with a font-fit check; Qt device pixel ratio scales the resulting content on HiDPI screens. Native tile conversion never enlarges aligned source cells: output dimensions are bounded by the aligned source tile, and Qt performs nearest enlargement for zoom/DPR. Direct native formats keep their source-storage view. Pixel labels read native source codes or unit-converted Range fields, independently of display mapping. Unsupported native formats omit labels. Pending tiles keep the displayed revision's captured labels until raster and labels are replaced together. This automatic overlay is presentation-only and adds no measurement, retention, or admission policy.

### 2D

The pixel grid is an inspection overlay painted over the current tile at a minimum cell dimension of eight logical pixels. Its translucent, one-device-pixel lines align with source cell boundaries and leave the underlying Rainbow raster intact. Labels start at a minimum cell dimension of 40 logical pixels when the text fits and report source values in the selected display units.

`ImageViewBackend` and `ImageViewWidget` own image presentation, zoom, ROI, overlay scrollbars, hover data, and color-channel views. Native tiles cover the outward-rounded source-pixel extent of the full viewport for both live frames and pan; byte and Bayer alignment is the only further expansion, and acceptance uses that same viewport rectangle. Pixel hover is bounded to 10 Hz and guarantees one trailing update; ordinary QImage classification uses declared color metadata, while native tiled formats decode only the alignment-sized neighborhood around the pointed pixel. Backend presentation waiters drain after the triggering source mutation has fully reset its state, so a payload a waiter reinstalls survives a clear or replacement and the newest call wins; a mutation that exits by exception keeps its waiters queued ahead of later registrations for the next settled drain, and a throwing waiter likewise returns its remaining batch there. A live source keeps its installed hover provider across frame replacements, so a stationary pointer keeps reporting source coordinates and values instead of being cleared each frame. A frame that keeps the same visible sources, active page, and layout does not hide those pages; a Leave event does not clear hover while the pointer is still inside the viewport. After a real layout change, the page still under the pointer republishes its readout. `ImageViewWidget` retains Qt's default antialiasing dirty-region padding while using minimal viewport updates, so moving cosmetic overlay strokes repaint their former edge pixels. `MultiSourceImageBackend` retains independent source state for grid or tab layouts and reconciles stable resource IDs in place across frame revisions. Multiple 2D resources default to Tabs to bound conversion work; an explicit Grid selection remains active across later one/many-resource revisions. Tabs present only the active source; Grid intentionally presents every visible source. Page responsibilities stay separate inside the existing owners: `GraphicsViewer` reconciles a source root's resources with opaque page IDs (warm same-shape reuse or cold adopt/withdraw) before forwarding payloads; `MultiSourceImageBackend` owns page creation and disposal, layout eligibility (`isDisplayable`) with the default-page fallback and active-selection repair, attached presentation (`presentsPage`: Grid or the active page) for conversion, completion and paint accounting, and exact page-target resolution, which is distinct from the active-selection effects of interaction requests. Page retirement follows one two-phase sequence for explicit removal, source-update withdrawal or default reset, and full clear. Phase A cancels target observations, records a pending contribution as `Cancelled` before dropping its payload, moves deferred completions out, detaches a non-default page from the source vector and layout (the default page keeps its identity, position and slot), then repairs selection and rebuilds layout. Phase B clears the retained default backend before any other callback can run, hides each detached page so its view waiters settle, clears the other retired backends, drains the moved completions, and only then deletes detached pages; a payload reinstalled on the retained default after that first clear, including one installed by that backend's own waiter after its reset, survives untouched and is presented by the normal scheduled path; every step is guarded against a completion that re-enters or destroys the page. Queued conversion-idle and activation work also requires the emitting backend or page to still own the current entry for its text id. `RangeFrameImageConverter` derives Range2D display pixels without changing the source measurement values.

`ImageDisplayPlan` owns the 2D display decisions for native, QImage, and Range2D sources. It resolves the decoder, raster formats, color transform, native crop alignment, adaptive rendering profile, Mono row reader, and hover readout from the source and current view. JPEG resolves its raster transform after Qt determines the decoded format. `ImageViewBackend` retains the plan and copies it with native and range tile requests. `NativeImageConversion` decodes the full frame or crop, `ImageDisplayTransform` applies the selected raster stage, and `ImageHoverSampler` reads the original source using the selected readout. `NativeTileScheduler` maintains one running conversion, one latest-wins pending slot, generation and source revision guards, and the displayed tile that covered requests reuse. `NativePixelDecoding` supplies component, CFA, and YCbCr readers. `GraphicsImagePixelFormatInfo` remains the shared source of storage layout facts for display, validation, I/O, and analysis.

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
from the source in every presentation, including downsampled Fit. Native Binary
(standard line-padded Mono1p) reports the original bit code 0 or 1 in hover
and zoom labels while display pixels remain black or white (0 or 255).
A complete explicitly LSB-first image-continuous PFNC Mono1p original can
also open as a separate row-packed Binary image. Its 0/1 codes and black/white
presentation match the native Binary view; the original image-continuous bytes
and identity remain separate, and applicable coverage describes the same grid.
An explicitly CPU-projected PFNC Mono2p or Mono4p (byte-strided lines or a
complete declared LSB-first image-continuous sequence) uses the existing Mono16
low-bit window with declared 2- or 4-bit source depth. Hover, zoom labels and
analysis retain original codes 0–3 or 0–15, respectively. The display follows
the existing left-shift window (maximum shade 192 or 240), not a change to
the measured code. Its packed source bytes remain separate.
A complete explicitly LSB-first image-continuous PFNC Mono10p, Mono12p or
Mono14p original likewise projects to Mono16 with its measured source depth.
The 8-bit display follows the existing selectable bit window (for example the
highest eight bits); hover, zoom labels and analysis retain the full native codes. Applicable explicit coverage
of the same grid remains distinct from measured values (including zero),
and absent coverage remains absent. The native line-padded aliases are unchanged.
The complete explicitly LSB-first image-continuous standard BayerGR/RG/GB/BG
10p, 12p and 14p source layouts similarly project into the existing native
same-phase, low-bit-word Bayer code storage. Hover preserves the raw CFA
channel and code; the displayed RGB is still the existing interpolated
presentation. Applicable coverage describes the same raw CFA sample grid.
Qualified Confidence8 or known little-endian Confidence16 originals can open
as independently labelled Confidence diagnostic rasters. The source confidence
codes, including measured zero, remain distinct from explicit raster coverage.
The full readout names Confidence; the existing numeric zoom labels and mono
code-container display window remain unchanged. This does not infer a paired
Range, intensity measurement or a Range validity mask.
Complete explicitly LSB-first Confidence1p originals with line padding or
image-continuous packing also use the native row-packed Binary diagnostic
display. The full readout names Confidence and retains the original 0/1 code;
the image presentation remains black/white and declared missing coverage is
still independent of a reported zero confidence code.
The distinct unpacked PFNC Confidence1 source (one LSB-aligned measured bit
per byte) uses the same independent Binary diagnostic presentation.
An already-typed native Mono32Float image explicitly described as Confidence
also names Confidence in full hover while retaining its precise original
Float32 value. Numeric zoom labels and missing-coverage text stay unchanged;
this does not add a raw Confidence32f alias or infer a normalized range.
A native scalar image explicitly described as Intensity names that measurement
in full hover, including the exact standard Mono8 and Mono16 image aliases
opened from a reported Intensity original. Measured code formatting, numeric
zoom labels and independent coverage are unchanged; an unreported role is
still Mono.
A qualified little-endian Coord3D_C16 original with explicitly reported
Range or Disparity content can likewise open as a standalone raw code
raster with the corresponding Range code or Disparity code label. No
physical calibration, units or validity semantics are inferred. A C16
original with no reported role remains raw-only.
An existing native unsigned scalar image explicitly described as
DisparityError reports the stored value as a Disparity error code in full
hover. The compact numeric labels and independent coverage remain unchanged.
A code of zero alone does not establish physical validity; neither disparity
units nor depth uncertainty are inferred. This semantic role is not a raw
vendor decoder or a standard pixel-format identity. An explicitly authored
code view retains its original source identity and provenance.
An explicitly projected PFNC Mono8s resource instead uses the existing signed
Mono32 scalar display and original integer readout. Signed values from -128 to
127 are preserved; changing the grayscale window changes only the display,
not those measurements or the original bytes.
For native
10-, 12-, 14- and 16-bit RGB/BGR, RGBA/BGRA and RGBX channels, hover and
zoomed pixel labels report the original codes (including alpha when present),
even though the displayed colors use an 8-bit raster. RGBX and BGRX32 (including the standard RGB8a32 and BGR8a32 exact native
source aliases) report the three measured color codes, never the fourth
alignment component as alpha. The X byte and row padding remain in the native
source, and the color presentation is opaque. Native BGRX32 accepts arbitrary
non-sample X bytes; PFNC BGR8a32 specifies zero alignment bytes. A separately
CPU-projected BGR24 view remains available. RGBA/BGRA retain actual alpha. Explicit GFD Open may request these qualified
CPU projections (Mono2p/4p, complete continuous Mono10p/12p/14p or standard
Bayer10p/12p/14p, Mono8s, BGR8a32, RGB planar, and generic YCbCr411) for one original
component with no existing typed resources. The original remains linked to
one derived image; existing views are not duplicated. Live input and
ambiguous or other raw-only layouts are not automatically projected.
For a single original raster already qualifying for an exact canonical image
alias, explicit GFD Open can present that same byte span instead of allocating
converted samples. The source's actual layout, readable extent and required
alignment must already match; no GFD read realignment or sample conversion is
requested, and encoded and Range parts are not auto-presented by this path.
BiColor hover and zoom labels report the two measured original codes
(G plus the actual R or B component at that column), never the interpolated
missing color. Generic full-scale YCbCr 4:2:2 reports original luma and the
shared Cb/Cr codes in zoom labels, and full hover also reports converted RGB.
Complete explicitly qualified generic PFNC YCbCr411_8 and
YCbCr411_8_CbYYCrYY line-padded originals can open through a separate existing
YCbCr422_8 display-code image. Its per-pixel original luma and associated
Cb/Cr readouts retain the same one chroma pair for all four luma columns;
the converted RGB is the existing generic full-scale presentation. The
repeated chroma associations are not additional independently measured
source samples. Original 411 identity, original bytes, padding, capture,
provenance and applicable same-grid coverage remain separate.
The YCbCr601 and YCbCr709 identities use different colorimetry and remain
original-source-only until their dedicated decoders are available. Compressed
JPEG reads from its full-size decoded source raster. An explicitly CPU-projected
PFNC RGB8/10/12/16_Planar resource uses the corresponding existing RGB native
presentation and exact RGB source codes without scaling between its original
channels and derived image. Higher-depth original codes remain distinct even
when the displayed 8-bit colors are identical. Its three original plane parts
remain separate in the frame. Opening a GFD
with one such fully described original component and no existing typed resource
can explicitly create this view in the Viewer file-open transaction. Unsupported
or ambiguous raw-only files still have no displayable view; live frames and
existing producer-projected views are not implicitly converted.



### Native Image

- Validate storage, total size, dimensions, stride, bit depth, and pixel format before dereference.
- Preserve the source stride and storage lifetime through ROI and zoom paths.
- Do not convert a live native frame to `QImage` merely to enter the renderer.
- Test malformed sizes, overflow, padding, and retained-frame lifetime.

The interactive Float32 scalar image viewer marks explicit non-finite values in magenta, distinct from any valid grayscale shade. Numeric readout and finite-only measurements keep their existing unavailable-value semantics; the marker is not part of the original data or saved scalar raster. Fully finite images keep the unchanged grayscale presentation.
