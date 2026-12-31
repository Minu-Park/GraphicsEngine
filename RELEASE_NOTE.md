# GraphicsEngine Release Note

## Unreleased

- All parallel loops of GraphicsEngine use a worker pool whose idle threads sleep: the geometry of organized Ranges (surfaces, point clouds and their row index), and image and range conversion. A surface with fewer than 65,536 samples stays on the calling thread. The headless profile uses the pool too. GraphicsEngine no longer needs an OpenMP runtime.
- Presentation admission counts separate host-local views of one broker backing only once while retaining each view’s own lifetime, so a reference-only frame no longer adds duplicate pending bytes.
- A completed source commit that a synchronous display callback clears or replaces no longer reinstates the old frame's presentation byte accounting. Applied outcomes remain counted, and current retained bytes reflect the actual source root.
- Fixed-buffer publication accepts atomic batches using more than sixteen distinct granted slots, within the existing frame and storage-reference limits.

- Exact floating row reads no longer round a wide integer through double when the destination type can hold the original code.

- Single Luma measurements and continuous-row samples keep their declared meaning in direct and generic readers. Incomplete BiColor views keep the measured green and alternating color codes, and interpolate fully received neighborhoods consistently.

- Native TIFF saves of integer scalar images keep the declared signed or unsigned integer type in the smallest 8, 16, 32 or 64-bit container that holds its bits, so 33–53-bit values no longer become Float64; declared widths between containers are widened to the container width and values stay exact.
- A native TIFF save that would lose missing samples or cells whose coverage is Unavailable or Unknown is refused with a recommendation to save as GFD. The rendered/displayed image save keeps its existing preview.
- A four-sample RGB TIFF is RGBA only when ExtraSamples declares associated or unassociated alpha; an unspecified fourth sample stays an unknown-role channel and is not used as opacity.
- Opening 16-bit RGB and RGBA PNG keeps exact 16-bit color codes and genuine alpha instead of quantizing to 8-bit or adding alpha to RGB.
- Planar-separate 8-bit MINISBLACK Gray+A TIFF strips and tiles decode to straight alpha just like contiguous ones, preventing double premultiplication.
- General Open recognizes color PNM (P3/P6 with `maxval=255`), including files saved by the color PNM writer. Other color sample ranges are refused rather than silently quantized; grayscale PNM and explicit depth import retain their previous behavior.
- VTP import prefers an explicitly named typed RGB or RGBA array over unnamed byte-color detection; ordinary legacy byte RGB files still load.
- Native image analysis keeps each channel's own number type, bit count, role, name and unit: RGB565p/BGR565p use 5/6/5 bits and 32/64/32 bins, mixed channel types keep their own domains, and single Confidence or DisparityError channels keep that identity.
- Scalar-image Surface3D excludes cells whose coverage report marks them Unavailable or Unknown from geometry and picking, while an absent report and the 2D preview remain unchanged.
- 3D Rainbow auxiliary scalar ranges are measured and applied in `double` with exact 64-bit integers, storing only the Float32 color-table position per vertex, so nearby Float64 values stay distinguishable under automatic, fixed and FirstFrame ranges.
- Finite extreme Float64 samples retain representable projection and Measure statistics, weighted plot means and wide scalar display contrast without overflowing intermediate sums, variances or window widths.
- Tilted VTI planes are refused with a GFD recommendation instead of loading as an axis-aligned Range; in-plane oriented and axis-aligned VTI files keep their coordinates.
- A detailed readout of a stored `double` shows the shortest text that reads back as the same number. Detailed 3D readouts show stored integers with all their digits, also above 2^53, and a stored `double` with the same shortest text; stored `float`, calibrated values and compact labels keep their existing digits.
- Explicit Rainbow no longer substitutes scalar-image pixels for a missing named Range measurement or Confidence; Automatic and the existing pixel selections retain their behavior.
- Scalar-image Surface3D keeps the ordinary unreported grayscale Intensity alias and Scalar bounds, uses Intensity bounds for genuine reported Intensity, and draws unavailable explicit Intensity black when the selected measurements have a different declared meaning.
- Organized Surface3D inspection hides an isolated sample's marker until an incident triangle returns, while PointCloud3D keeps valid isolated points available. Detailed 3D auxiliary readouts retain exact native integer and Float64 digits without changing calibrated formatting.
- A Range with a negative uniform X or Y spacing keeps its pixel aspect ratio and can be saved as VTI and reopened with the same coordinates and signs. Orthogonal reflected affine grids in the XY plane are also offered for VTI.
- An unknown or out-of-range channel role never counts as another role when an image's color channels are validated.
- `GraphicsChannelReader::isComplete()` now agrees with reading every sample for big-endian words, reversed rows and row steps that are not a multiple of the word.
- Saving a fixed-buffer frame now releases its device slot even when the selected image is registered to a Range or sits beside unrelated fixed data. The saved image keeps its registration, coverage and bytes, and a copy failure reports a failed save instead of holding the old buffer.
- Analysis of the same image from the current view, live refresh and retained input now reports the same resource ID, canonical numeric source format, coverage and producer frame ID; an unknown producer stays unknown.
- An image registered to a Range now takes the cohort group of its target Range for companion point clouds and surfaces across display modes and Leaf Save; an image without a target keeps its own group.
- Independent Histogram and Line Profile results of the same region retain their own result and Live binding identities when their data tab moves between viewers.
- Changing an image registration target triggers cohort and Grid-claim reconciliation even when the resource IDs, names and declared groups stay unchanged.

- Native image analysis, display, previews, scalar surfaces and save operations now read the channels of the same retained frame. The image payload and file layouts are unchanged.

- The frame headers can describe the samples of an original source component as channels and read their exact stored values through one reader, `GraphicsChannelReader`, for all published PFNC and GigE Vision formats whose arrangement is documented. A producer that calculates samples opens the received bytes with `readGraphicsSamples()`, without a copy.
- Integers of up to 64 bits are read, added, edited and stored exactly. `GraphicsChannelReader::value()` stays `double` and gives the nearest one for more than 53 bits; `exactValue()`, `readRow()` and `view()` give the integer. `GraphicsField::invalidValue` is a `GraphicsNumber`, which holds any 64-bit integer or `double` and is compared exactly; assigning an ordinary number works as before. `Data64` and `Data64s` images are shown, measured and read out. GFD, VTI, VTS, VTP and TIFF files keep these integers. VTK files with 64-bit integers were rounded without a message before. PLY refuses integers that its `double` would round, and so do PLY, VTP and VTS for coordinates. A scale and an offset apply to the integer itself, so the difference between a large number and a large offset is right.

- A clean reader Goodbye no longer leaves outstanding leases from Frame messages that were still queued and had never started transmission; started and completed Frame leases retain the original disconnect handling.

- A frame that a host still holds can be offered to a reader, for example a script, after its device released the buffers or its process ended. Such an offer was refused as `StaleBacking` before, so a script could fail once when it was applied to the image that was still shown after Live had stopped.

- `publish()` refuses a text that is not UTF-8 or longer than 64 KiB, and more than 4096 resources of one kind, and names what is wrong. Such a frame was published before and could then not be handed to a script or another process.
- Generated sample, triangle and edit IDs now use a free suffix across all resource kinds already present when the component is added, so an existing valid producer ID such as `camera.edited` does not prevent editing. Assigned component IDs and channel references stay intact; later declarations must avoid them.

- Channels that a producer declares always count, also for a standard format. A frame with declared channels therefore keeps its meaning when a later version describes the format itself. `publish()` refused them for a known format before, so an old file could have become unreadable.

- A frame of a later version that uses an enumerator this version does not know, for example a new storage kind or sample type, is no longer refused as a whole. The bytes stay, and only the channels concerned cannot be read. See [later versions](docs/architecture/frame-record.md#later-versions).

- A plane of a multipart image that was not received is a part with zero bytes. It keeps its place among the others, and its samples are missing. `publish()` refused the whole component before, so the received planes were lost too.

- A validity sample that is missing or not finite never makes a sample valid. NaN and infinity in a floating-point validity channel counted as valid before.

- `publish()` refuses an image whose `significantBits` are more than its samples have, for example 16 for Mono8. A histogram of such an image had 65536 codes before.

- Results of two scalar fields with the same name are compared only if their numbers mean the same: unsigned with unsigned of the same bit count, and codes not with calibrated values. A field without a description was compared by its name alone before. Values with a unit or a calibration stay comparable.
- Line Profile Inspect and comparisons keep the selected sample position even when a channel is unavailable; the readout and delta show n/a instead of borrowing a neighboring ordinate. Projection axis switches immediately restore the comparison readout of previously selected intervals.

- `publish()` refuses point clouds and surfaces with two scalar fields of the same name or one without a name, as it does for a Range. Only the first of two such fields could be shown before.

- With the range of the first frame, 2D and 3D colors keep one range for each field and each meaning of its numbers. A field with another unit, calibrated values instead of codes, or codes of another type gets its own range, also under the same name, and finds the earlier one when it returns. A changed display name keeps the range. The same holds for height, Intensity, Confidence and the values of an image in 3D. The name alone decided before, and in 3D a new first field took over the range of the previous one if the settings named none.

- The lists of scalar fields show those of the visible tab and follow a changed display name. A chosen field that the frame does not have stays in the list as unavailable.
- Editing 2D contrast, Fit on update and display mapping applies to the visible image or Range page (the active claim in Grid), rather than an unrelated registered companion.

- The frame headers can be included after X11 headers, which define `None` as a macro. The enumerators have their own names now: `GraphicsFrameError::NoError`, `GraphicsMaterializeReason::NotCopied`, `GraphicsClock::NoClock` and `GraphicsDistortionModel::NoDistortion`. The stored values are unchanged.

- The status bar tells when the colors of a YCbCr image are assumed, because neither the producer nor the name of the format states matrix or range. The frame does not contain the assumption.

- An image keeps its colors when its samples are edited. `GraphicsFrameBuilder::edit()` writes the matrix and the range that the name of a YCbCr format means to `GraphicsImage::color`. Previously the edited copy was shown with BT.601 and the full range.

- A Range has any number of further measurements besides intensity and confidence, for example a reflectance, a width or a second echo. `RangeFrame::scalarFields` names them, and `addScalarField<T>()` adds one with a type, calibration, unit and validity of its own. The channel menu of the 2D view and the Rainbow field in the settings offer them by name; hover, statistics, histograms and profiles read their original numbers. Derived points keep them, and so do GFD, VTI and VTS files, including those in VTI and VTS files of other programs. The Rainbow field also offers the named fields of point clouds and surfaces. `RangeFrameChannel` is no longer a public type.
- VTI and VTS preserve signed and unsigned Range fields, including incomplete integer channels and complete 33–53-bit channels. Their arrays use the smallest exact integer container, widened containers retain the original significant bits separately from the measurement descriptor, and missing integer samples have invalid marks rather than changing the field to Float64.

- A VTP file is no longer written with a scalar field name that contains `<`, `>`, `&` or a quotation mark. VTK does not escape them, so the file could not be opened. Saving recommends GFD instead.

- Capture information tells facts that a device did not report from a reported zero: `GraphicsCaptureInfo::region` and `GraphicsCameraCalibration::stereoBaseline` are optional, and `GraphicsDistortionModel::Unspecified` is the default model. A Range that is projected from a mesh or point cloud has no region instead of the region (0, 0). `time` is documented as the time stamp that the device reported, without a promise which moment of the capture it means.

- A producer can declare the channels of a format that GraphicsEngine does not know. Frame records and GFD files keep them. `GraphicsField` refers to a channel and holds its calibration, and `GraphicsFrame::read()` opens a channel or a field.

- A Range no longer holds sample arrays. Its Z, X, Y, Intensity, Confidence and colors refer to channels of source components in the same frame, each with its own scale, offset, invalid value and validity. The numbers stay as the device delivered them, in any layout that the channel reader reads, and display, analysis and files read those same numbers. `GraphicsFrameBuilder::addRange()` takes the size only, and `addZ<T>()`, `addIntensity<T>()`, `addColor<T>()` and the like add samples of any type. `GraphicsRangeChannel`, `GraphicsRangeSource`, `addSourceRangeView()`, the raw code arrays, `rangeBits` and the separate `*ValidMask` members are gone.
- Restoring a Range from regular points preserves independent Height measurements, even when they share Z samples or have coincident values. A Range-derived Surface reopened from PLY/VTP also retains the file’s separate Height array as `Height_`, because those formats do not preserve its Z-alias identity. An unreceived integer RGB suffix remains missing, and an interior integer color gap keeps the original geometry without synthesizing a Range with false colors.

- Point clouds and surfaces no longer hold sample arrays either. X, Y, Z, colors, named scalar fields and triangles refer to channels of source components, in the type of the device or the file. `addPointCloud()` and `addSurface()` take the counts only, and `addXyz<T>()`, `addColor<T>()`, `addScalarField<T>()`, `addValidity()` and `addTriangles()` add samples. `coordinateUnit` is now `lengthUnit` and is unspecified unless it is set. `scalars` of a surface, `GraphicsPointCloudChannel`, `GraphicsSurfaceChannel` and `scalarValues()` are gone; the heights of a derived surface are its scalar field `Height`.

- An image no longer holds pixels, a stride and a format of its own. `GraphicsImage` has a size and names one channel, red, green and blue with an optional alpha, or luma and both chroma channels of source components in the same frame. An image and an original are the same thing now, and every sample is stored once. `GraphicsFrameBuilder::addImage()` takes a `GraphicsPixelFormat`, whose names and numbers are those of PFNC and GigE Vision (`Mono12p`, `Mono12Packed`, `RGB8`), or a source component with any described layout. `GraphicsImagePixelFormat`, `GraphicsImagePacking`, `GraphicsImageValidation`, `addSourceImageView()`, `graphicsSourceCanAliasImage()` and the `derive…View()` functions are gone. Files and frame records of earlier development versions cannot be read. See [images](docs/architecture/frame.md#images).

- The 2D view shows every described format: planes, YCbCr 4:4:4, 4:2:2, 4:2:0 and 4:1:1 with the colors of BT.601, BT.709 or BT.2020, bit depths from 1 to 32, signed and floating-point samples, words of the other byte order, rows that do not begin at a byte and declared vendor formats. Hover, pixel labels and analysis read the original numbers of all of them. A missing sample of a shortened image is shown as missing and no longer as zero. An original whose last rows did not arrive is no longer refused. The status uses the official name of the format. See [format coverage](docs/features/pfnc-coverage.md).

- A Float64 image is displayed from its own numbers without a copy, so samples that differ by less than Float32 can express keep their contrast. Its hover, its 3D surface and its analysis read the same numbers. Saving its samples writes a native 64-bit TIFF file, and such a file can be opened. Previously the display used Float32, and only a rendered image could be saved.

- The preview of an image depends on its samples and no longer on their place in memory: one number of 8 or 16 unsigned bits, or RGB with or without alpha of 8 bits. An image whose last samples did not arrive has a preview again, in which they are zero. Only the requested part of an image is read.

- An image that is edited with `GraphicsFrameBuilder::edit()` keeps the raster coverage that its original reported, because the grid does not change.

- Opening a GFD file with one original component shows it as an image without a copy whenever an image can name its channels.

- Channels with big-endian words and a row length that is not a multiple of the word are read correctly.

- Analysis of 32-bit images takes about half the time, and measurements of all images do.

- Geometry derived from a Range keeps Float64 coordinates where Float32 would round them, so a nanometre survives far from the origin in the cloud, the mesh and their exports.

- PLY and VTP keep the types of coordinates, complete homogeneous UInt8/16/32 and Float32/64 point colors, and scalar fields in both directions. Range-derived geometry retains display RGB8; unsupported direct color contracts recommend GFD. Saving refuses a second field with the same name instead of losing one, and an ASCII PLY number outside its declared integer type is refused.

- The hover text of a point or a mesh shows every scalar field with its name. A mesh showed its first field as `S`.

- Opening a channel that a producer declared no longer copies the layout of its component, so publishing a stream of surfaces allocates nothing for each frame.

- Frame records and GFD files store Ranges, point clouds and surfaces, and VTI and VTS files a Range, as their fields and stored numbers. Files of earlier development versions cannot be read.

- The 3D views place a uniform grid without the rounding of absolute coordinates.

- Native unsigned diagnostic images with explicitly reported disparity-error content show Disparity error code in full hover. Original codes and declared coverage stay separate; no physical disparity or depth uncertainty is inferred.

- The frame data contract can retain explicit measured, unavailable and unknown raster regions separately from original bytes and numerical validity. Coverage-bearing files preserve the report in GFR3; no-report files keep the existing GFR2 layout. Selected-image data-only analysis respects explicit coverage without replacing samples. FramePlane generation 10 carries the same metadata contract.

- Publishing a frame whose raster coverage report has overlapping, empty or too many regions is refused with a reason that names the resource and the rule. Such a frame was accepted before and could then not be saved or sent. A report for a part that the component does not have, or with a region outside the grid, is refused too. It was ignored before.

- A Range that a point cloud or mesh file gives because its points are a complete grid has the colors and all scalar fields of the points, with their types, calibration and validity, and names their samples as its origin. Its X and Y are the original coordinates. Coordinates that are not equally spaced within the rounding of their type are explicit now, where Float64 ones were moved to equal steps before. Such a Range is saved as VTS and not as VTI.

- Points that are derived from a Range keep the stored type, scale, offset, invalid value and validity of its fields, so 16-bit intensities stay 16-bit integers in PLY and VTP files, and VTP keeps 64-bit integers. Previously they became floating-point numbers. VTI and VTS files keep the value domain, the sample kind, the bits and the ID of all fields, so a comparison sees the same measurement after a file is opened again.

- The interactive Float32 scalar viewer distinguishes unavailable non-finite values from valid black samples without changing the measured source or saved raster.

- Physical Range point-cloud and surface derivation now retains an unspecified source length unit instead of labeling bare coordinates as millimetres. PLY and VTP preserve that unitless meaning when reopened.

- Range2D Height Rainbow coloring and its resolved automatic range retain double-precision calibrated Z, so ordinary small height steps at nonzero offsets remain distinguishable. Masks and native auxiliary fields keep their existing meaning.

- Organized Range can retain a double-precision affine physical XY grid without allocating per-sample X/Y arrays. Ordinary in-plane oriented VTI imports preserve the world grid and original measurements; GFD and VTS retain the affine basis, as does VTI export for positively oriented orthogonal in-plane affine grids. Source-coordinate readout and analysis follow that basis.

- The 2D ROI context menu opens asynchronously and cancels unselected actions when dismissed or when the view is hidden. Reopening keeps the normal region selection behavior.

- Native image and organized Range tile hover no longer reports a future source value over an earlier displayed tile. An unconfirmed original is explicitly unavailable; the accepted current tile refreshes the stationary pointer readout.

- Publishing a frame in a fixed buffer no longer changes a delivered byte. Before, the padding and the missing samples of an image were cleared, and with them samples of an original, a Range or another image that lay in the same place.

- Saving under a name without a suffix asks before it replaces an existing file with the final name, for example `result.png` for `result`. The progress text names the final file. A host can supply this question as `question` in `GraphicsEngineMessageBox::Presenter`.

- Settings preserves the precise manual Height, other Rainbow field, and 32-bit image display ranges when unrelated options change. Range inputs accept fine decimal and scientific notation.

- The Y-axis range editor of a plot takes a complete number such as `1.5` before it applies it. A Live histogram no longer replaces a bin width or bin count while it is being edited.
- A configured Live analysis rate cap keeps each normally paced cycle active until its monotonic minimum period has elapsed, even if the resume timer notifies early.

- Rectangle ROI Projection on uniform calibrated Range grids now uses the actual rotated angle for physical profile distances instead of rounding the local directions to integer grid steps.

- Opening 8-bit contiguous MINISBLACK grayscale TIFF images with associated alpha now preserves their intended translucent color, matching equivalent straight-alpha images.

- Opening a cropped axis-aligned VTI without GE calibration fields keeps the correct X/Y world coordinates when the extent starts away from zero.

- Saving and reopening an explicit-coordinate Range as VTS keeps known X/Y locations when depth is missing, preserving calibrated distances for independent Intensity and Confidence measurements.

- A producer can add existing dense Float32 Range planes using `GraphicsRangeSource`. Aligned planes in the fixed frame buffer stay in place when all other resources fit; calibration, masks and original measurements keep their meaning. The existing writable Range construction path remains available for converted data.

- A frame that waits for a place in the display queue is always refused when its route ends. Before, it could rarely be accepted under the LatestOnly policy and take the place of a newer frame of the same source.

- Pack organized Range point clouds for the Viewer directly from the retained original grid, without allocating and filling a second cloud's XYZ, RGB and measurement fields. Keep the original sample identities and calibrated coordinates for picking.

- Organized Range surfaces now prepare topology and pack vertices directly from the retained original grid, without materializing compact XYZ, duplicate Height, Intensity, Confidence and RGB arrays before the RHI draw payload. Original sample IDs, calibrated coordinates, masks, colors and normals retain their meaning.

- High-depth packed RGB/BGR tiles decode their accepted source rectangle directly from original rows rather than materializing a compact source crop before the required display raster. Existing packing, channel masks, alpha and source readout remain unchanged.

- ROI context menu analysis and Delete stay bound to the originally selected region when another ROI is removed while the menu is open. A removed target is no longer replaced by a different ROI.

- An already-typed Float32 Confidence image now reports its explicit Confidence role with the original precise numeric hover value. Compact zoom labels and independent coverage are unchanged.
- Native scalar image hover preserves an explicitly reported Intensity role.

- Organized Range picks in Surface3D and PointCloud3D now include the selected original Confidence sample when valid. Full Range2D Intensity and Confidence hover preserve Float32 values; compact zoom labels remain unchanged.

- Direct Surface3D vertex picks now report the measured named scalar used for the submitted Rainbow color. An independent primary S remains visible, and recoloring updates the picked value only after that draw submits.

- PLY exports retain supported named point measurement values and surface Height instead of silently discarding them. Use GFD for full measurement metadata and fields whose names cannot be represented in PLY.

- Saving a supplied surface as VTP points keeps its original measured Height as well as named fields; both Surface3D and mesh-as-points VTP exports recommend GFD for conflicting Height names instead of discarding a measurement.

- PLY and VTP Surface3D exports of a physical Range retain its independent Intensity and Confidence observations alongside calibrated Height, geometry and RGB. A missing auxiliary observation does not remove valid geometry.

- Images with two samples of 10 or 12 bits in three bytes (GigE Vision `Mono12Packed`) can be shown.
- Bayer and RGB samples of 10, 12 and 14 bits in 16-bit words keep their values. Previously the size of a row was always that of packed samples: copied rows lost their end, and in a fixed device buffer the right quarter or more of each row became black. A stride that is too small for the packing is refused instead of being read as packed.
- Bayer images of 10, 12 and 14 bits are converted for display two to four times faster. Images without gaps between the samples now take as long as images in 16-bit words, so a camera image needs no unpacking before it is shown.
- A BiColor pixel now has two components, as GenICam counts it: green, and red or blue in turn along each row. Previously each of the two samples counted as a pixel, so the image was twice as wide as the camera said, and every second row was taken to start with the other color, so the colors were wrong. Analysis shows the two stored codes as `G` and `R/B`; native hover and zoom labels show the exact original green and actual red or blue code without presenting the interpolated missing color as a measurement.
- A frame that crosses a process border is now a record of numbered fields (`GraphicsEngine::FrameRecord`, which replaces `GraphicsEngine::FrameWire`). A reader skips fields that it does not know, so later versions can add information to frames without breaking earlier readers. The frame plane protocol generation is 9, carrying original source components and class retirement. See [frame record](docs/architecture/frame-record.md).
- Writer classes can be retired after deactivation, returning their class and writer-slot metadata so more than 256 shapes and more than 4096 slots can be used over one epoch. A frame, grant, demand, credit or captured admission token keeps its class; a retained frame stays readable until released. Deactivation still preserves the class until retirement. The frame plane protocol generation is 9, adding `ClassRetire` and `ClassRetired`; older peers are refused as before.
- A surface that a peer publishes in one transaction together with a frame that it received no longer crashes the host. The host checked the triangles before their memory was mapped.
- Files of different C++ language modes can use the frame types in one program, for example an SDK built as C++17 and its user as C++20. Such a program could crash when a frame was released.
- The reason of a refused frame names the resource whose source grid is wrong in a readable sentence.
- The Contracts SDK defines neutral source-format identities and ordered sample-part layout descriptors, with the official GenICam format-ID inventory. An absent reported identity remains distinct from a reported zero; a separately documented standard physical layout can qualify a vendor format without changing its reported identity. The registry recognizes 288 published identifiers, not 288 decoded formats. Frames can retain ordered original source parts, with 84 compatible PFNC raster layouts (including Mono, Bayer, RGB, BiColor and generic full-scale YCbCr 4:2:2), 10 distinct GigE Vision grouped layouts, standard GenTL JPEG payloads/parts and dense native Coord3D_C32f Range aliases reconstructed from the original backing without duplicate samples. GFD uses the new pre-release `GFR2` discriminator and shares the original layout/alias descriptor codec with transported frame records; no prior pre-release GFD reader is kept. Converted typed resources retain explicit source provenance without claiming a shared sample array. The coordinated pre-release FramePlane protocol generation is 9.
- Warm canonical source construction reuses cleared identity metadata capacity from its frame pool. Reported vendor identities no longer allocate their strings on every frame, and missing reports remain distinct from a reported zero.
- The frame types have one header, `GraphicsEngine/GraphicsFrame.h`, and one installed CMake package, `GraphicsEngine`, with the target `GraphicsEngine::Contracts`. The paths `engine/...` and `graphics/data/...` of these headers are gone. `GraphicsImageWriter.h` is internal; `GraphicsFrameBuilder` does its work and that of the removed `GraphicsRangeFrameWriter.h`.
- All other parts are delivered as source only. The packages `GraphicsEngineContracts`, `GraphicsEngineCpu`, `GraphicsEngineEngine`, `GraphicsEngineRenderInput`, `GraphicsEngineFrameWire`, `GraphicsEngineRangeGeometry`, `GraphicsEngineMeshProjection`, `GraphicsEngineNativeIpc` and `GraphicsEngineFrameBridge` and their install components are removed, together with the `WIRE` profile and the options `GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK` and `GRAPHICSENGINE_BUILD_MESH_PROJECTION`. `HEADLESS` always builds the mesh projection.
- A frame can be created without knowing how its memory works. `GraphicsFrame::fromImage()`, `fromRange()`, `fromPointCloud()` and `fromSurface()` create one in a single call. `GraphicsFrameBuilder` takes shapes with `addImage()`, `addRange()`, `addPointCloud()` and `addSurface()`, returns each resource for filling, calculates the memory of the frame itself and reports the first error from `publish()`. `metadata()` returns the metadata of the frame, which can be filled in several steps; it replaces `setMetadata()`. It can be created directly on the frame source of a host.
- Only names that a consumer needs are public. The functions of `GraphicsFrameBuilder` that place samples (`reserve<T>()`, `seal()`, `copy()`, `adopt()`, `borrow()`, `slice()`, `content()`, `revise()` and `add*()` with a finished payload) are now in the internal `GraphicsFrameAssembler`. Allocations, contexts, content pools, write regions and layout planning moved to the namespace `graphics_frame_detail`. Only the builder calls `GraphicsFrameContextSource::beginFrame()`; a host still implements it.
- `GraphicsFrameBuilder::addImage()` takes a width, height and pixel format for an image that the producer fills. An image source without a data pointer is an error now.
- `GraphicsResult::reason()` says as text what is wrong with a frame, such as `image resource=image: the stride is smaller than one row`. `value()` throws after an error instead of having undefined behavior.
- Publishing refuses a frame that a GFD file could not store: scales, offsets or initial views that are not finite, uniform X/Y scales of zero, explicit X/Y without coordinates and unknown enumerators. Previously such a frame was shown, but saving it failed. A resource or the metadata of a builder can be used after `publish()` without harm; previously it could crash.
- `GraphicsFrameRequest`, `GraphicsFrameAdapter`, `GraphicsFrameCallbackGate` and `GraphicsFrameMetadata::loadedFromFile` and `primaryFileComponent` are removed from the frame types, because no consumer needs them. `GraphicsLengthDisplayUnit` and `sameMeasurementNumericIdentity()` are internal, and `GraphicsFrameComponent` and `GraphicsImagePixelFormatTable` moved to the `detail` namespaces.
- Range analysis, line profiles, projections, hover and pixel readouts now calculate sample values, physical coordinates and unit conversion in double precision, so a 1 nm pitch stays readable and measurable far from the origin. VTI and VTS files store the `Z` array as Float64. A rectangle ROI reads only its own bounding box, with the same results.
- A histogram of a signed 32-bit mono image that declares fewer source bits now covers the declared range instead of the full 32-bit range. The Measure table shows integer statistics without rounding.
- Histogram bins stay distinct at wide integer offsets, and finite Range samples are not lost when the observed span exceeds the double range.
- A Range Line Profile now keeps the producer-defined measurement name in its series legend and statistics, matching its Y axis and other analysis modes.
- Plots stay readable at a 1 nm step. A narrow Y range far from zero is no longer widened to 1, its ticks have distinct labels, and the two X axis ends stay distinct. Inspect, comparison and mean values of a length show 1 nm. The Manual Y and Histogram bin width fields offer enough decimals. Changing the length unit during Live keeps the zoom and the manual Y range.
- A frame submitted from a frame callback on the GUI thread stays visible. An older queued frame of the same source reports `Superseded` instead of replacing it. A long session that adds and removes pages and results no longer keeps their bookkeeping, and destroying the Viewer from a callback during a hidden reset or a viewport-only change is safe. A freed shared backing is reported also when the allocation that evicted it fails.
- A click in a 3D wireframe selects a value only near a drawn vertex. Previously a click inside a face, where nothing is drawn, also selected one.
- With `Lock range to first frame`, a frame without the selected channel no longer changes the colors of the following frames, in the 3D views. In the 2D Range view such a frame now shows Height with the range of Height instead of the range of the missing channel.
- The first 3D view of a file and Reset View fit a turned Range grid into a narrow viewport. Its ends could lie outside.
- Ctrl+left-drag in the 3D Viewer spins the view around the view axis. The content follows the pointer, also in a mirrored view.
- The 3D Viewer now shows the right colors for a narrow Rainbow range far from zero, such as 1000.00001 to 1001.00001. It could show the color of a neighboring value.
- The Viewer now draws 3D views with the RHI renderer only (Metal, Direct3D 11 or Vulkan) and needs Qt 6.12. The notes below on the 3D Viewer describe this renderer. The VTK/OpenGL 3D renderer, its build options and startup selector, and `PointCloudRenderOptions::recenterCoordinates` are removed together with `GraphicsViewer::requiresOpenGLWidgetComposition()`, `installDefaultSurfaceFormat()` and `configureDefaultSurfaceFormat()`; VTK remains only for the optional file I/O add-on (`GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS`), and the diagnostics key `vtkRenderCpuWall` is now `renderCpuWall`.
- The 3D Viewer now applies the color source, the scalar range modes, surface opacity, edges, wireframe, Flat and Gouraud shading, point lighting and spherical points. It previously ignored these settings. Changing one redraws without uploading the positions again.
- The 3D Viewer draws the valid samples of a direct cloud or mesh that also holds non-finite positions, instead of showing nothing.
- Every image, Range, point cloud and surface can carry capture information: capture time, kind of content, sensor region, pose, camera identity and calibration, and capture conditions such as the exposure time (`GraphicsCaptureInfo`). A frame can carry attributes of its own. GFD files and process transfers keep all of it.
- A frame plane host no longer reads a freed session list when a producer or reader connects while another session delivers a frame or a memory budget change is handled. This could crash the host.
- When a hung producer process is replaced and later disconnects, the replacement keeps its frames. Previously the disconnect could withdraw a backing that the replacement was already writing. A backing that the disconnected process may still write to is neither reused nor freed until that process is known to have exited.
- A producer class that is lowered more than once now returns all of its excess memory, also when a credit was published between the changes. A grant refused while a class was being deactivated no longer keeps its backing pinned.
- A synchronous IPC receive now refuses a payload above 16 MiB, as the sender and the duplex receiver already did.
- A fixed buffer set request whose buffer count does not fit the 32-bit wire field and slot index is now refused as invalid input before the broker allocates its backing list, instead of reaching that allocation first. Counts within that range pass a separate management-memory feasibility check against the budget reclaim target, independent of payload size, before any allocation, so even a mistaken huge count of tiny buffers is refused at once; the check does not consume payload budget, so a payload that exactly fits keeps fitting. That refusal alone now carries `MetadataExhaustion` evidence at the broker and reaches a peer producer as the new `GraphicsFrameError::BufferListCapacity`. Ordinary payload and platform refusals keep `Capacity`, so a management-memory excess is distinguishable from them. If registering an admitted set then fails, every partially registered buffer and lease is rolled back and the admitted backings are released, so the failed request leaves no set, lease or charge behind.
- Damaged and malformed files are refused with a message instead of crashing the application or using very much memory.
- PLY now also loads binary big-endian files, double-precision coordinates, normals and scalar fields, and keeps the coordinate unit that GraphicsEngine writes.
- Saving a Range as PLY, VTP or VTS now writes its Float64 coordinates, so a 1 nm sample pitch survives far from the origin. PLY declares `double` properties for such data. Previously the coordinates were rounded to Float32 millimetres.
- Saving a mesh as points in a VTP file keeps its coordinate unit. Previously a mesh in micrometres or nanometres was written as millimetres.
- Running out of memory while opening a file or converting a 2D view no longer ends the application. The current scene stays, the reason is logged, and a waiting Open or view update still runs.
- Images whose decoded size exceeds 256 MiB, such as a 6000x6000 16-bit RGBA PNG, now open. Previously only some pixel formats did.
- Loading a VTI or VTS file with a not-a-number sample in an integer channel stores zero, and an unknown coordinate mode falls back to uniform spacing.
- The status text now says when a 3D view has too many points or not enough memory, instead of `No 3D frame`.
- Per-source presentation statistics keep the registered sources and the 64 most recently removed ones, so a long session that adds and removes sources no longer grows without limit.
- The 3D Viewer now shades, fits, rotates and zooms data with a sample pitch down to 1 nm. Surfaces with a pitch of 10 nm or less previously lost their shading, and a view closer than about 10 nm did not turn.
- The coordinates of a 3D pick now use the configured length unit, as the 2D readout does: `Automatic` shows the unit of the source instead of always millimetres. Millimetres show up to six decimals, so 1 nm is readable. The readout names the unit.
- Renaming a source while one of its tabs is being dragged no longer cancels the drag or restores the old tab order.
- An initial view hint with an extremely large or non-finite distance scale now keeps the fitted distance instead of producing an unusable camera.
- Loading a damaged GFD file no longer allocates color or scalar arrays larger than its geometry.
- A Range shown as a 3D surface or point cloud now keeps updating when frames arrive faster than its geometry is built. Previously the view stayed on the old image until the stream slowed down. The shown geometry can be one build behind the newest frame.
- The 3D Viewer shows the original RGB values of a selected Range sample when the displayed frame carries RGB.
- GFD files now store the GraphicsEngine version that wrote them, and keep point-cloud and surface coordinate units, which previously loaded as millimetres. A GFD file has no format number of its own.
- GFD files no longer have fixed size limits, so any data that fits in memory can be saved and loaded again. Previously images above 1 GiB, Ranges above 50 megapixels, point clouds and surfaces above about 16.7 million points, vertices or triangles, more than 64 scalar fields and more than 1,024 sources were refused.
- The 3D Viewer now prepares directly supplied meshes, point clouds and scalar image surfaces on its existing worker instead of the GUI thread. The previous geometry stays until the new one is ready. The camera state of the first frame is available once it is shown, not when `setFrame()` returns.
- The 3D Viewer uploads geometry above 32 MiB over several frames instead of in one step, so the window keeps responding. The previous geometry stays visible until the new one is complete.
- Resetting the view or changing the length unit while a 3D view was still being built no longer discards that build. The newest frame previously stayed off screen until another frame arrived, also when a hidden Viewer was reset and then shown. The reset now also fits the finished geometry.
- Clearing a Viewer right after another display change no longer leaves the previous 3D image on screen.
- On macOS, dragging a tab that is not selected to a new place in the tab strip now keeps the new order; before, the strip returned to its old order on release.
- Unsigned 8, 16 and 32-bit TIFF pages stored as MINISWHITE now load min-is-black instead of appearing inverted. Signed and float pages are unchanged.
- The 3D Viewer keeps depth precision when a perspective camera is inside the content bounds, fits content smaller than 1 mm, and replaces an unusable view hint instead of drawing nothing.
- The 3D Viewer now completes pending presentation work when a frame cannot be drawn or its window is hidden, minimized or fully covered, and draws the latest content when the window is visible again.
- The 3D Viewer marks the original point selected by a click.
  The marker moves with the submitted view and follows the selected Range row
  and column across live frames, hiding when that sample is unavailable.

- The 3D Viewer can report signed deviation from a caller-supplied reference plane for a picked calibrated Range sample. The plane is evaluated against the original coordinates of each submitted frame.
  The native viewport can also define and orient a plane by picking three calibrated Range samples from one displayed frame.

- The optional native FrameBridge SDK now supports routed writer publication and atomic mixed-frame transactions with typed enqueue outcomes. The existing publish API and wire format are unchanged.

- Frame IPC now always uses native transport in DEFAULT and HEADLESS. This removes the old Qt LocalIpc SDK and the Qt FramePlane C++ ABI. Qt/VTK rendering and the frame wire protocol are unchanged. An Engine-only consumer may still omit FramePlane.

- The settings panel close button now uses the host's 12px `close-window-48` glyph, like the host's title bars, so the host theme colors it like every other icon button. It no longer swaps to a boxed icon on hover.

- Shared host icons now load from the `:/DesignSystem/icon/...` resource prefix, matching the host's renamed `Playground::UI` DesignSystem. The themed settings tests and live harness install the host theme with `Playground::UI::installDesignSystem`, and their opt-in definitions are now `GRAPHICSENGINE_LIVE_HARNESS_HAS_DESIGNSYSTEM` and `GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM`. A standalone build without the host theme keeps plain Qt styling and empty icon fallbacks as before.
- `GraphicsViewer` shows engine long tasks in the viewport overlay bubble with an inline spinner, painted before the synchronous VTK upload starts. `setLongTaskOverlaySuppressed()` / `isLongTaskOverlaySuppressed()` let a consumer hide that badge (for example during live acquisition) without changing the `longTaskStarted`/`longTaskFinished` pairing; detached views inherit the setting.
- Changing the plot length display unit now converts an active zoom into the new unit, as it already did for a manual Y-axis range; previously the zoom kept its old numbers and showed the wrong part of the data. Inspect points and A/B intervals are still cleared on a unit change.
- Range projection profiles now reuse the calibrated rectangle axes across all samples and read each sample's XY once. Missing coordinates still switch both axes to pixels without dropping valid measurements.
- PointCloud and Mesh projection return `InvalidInput` if cancellation is observed before sealing, without transferring either output buffer.
- `GraphicsViewer` gains a dynamic source lifecycle: `addSource()` registers a source with a fresh never-reused incarnation and no reserved empty tab (its first committed frame materializes its tabs), `removeSource()` cancels only that source's pending work, releases its retained ledger accounting, retires its attached and detached tabs and repairs selection, `setSourceTitle()` updates attached and detached tab titles without invalidating bindings or dropping frames, `sourceViewsClosed()` reports a user Close that leaves a source with no live attached or detached view, and `detachedTabTitleChanged()` reports a detached tab title update. Source-scoped `hostViewerForSource()`, `viewStateForSource()` and `activateSource()` expose a source's view and host without switching the active visible tab; `pageIdsForSource()`, `analysisResultsForSource()` and `liveAnalysisBindingsForSource()` return a source's live tab/page IDs, retained analysis results and live-binding state across attached and detached hosts, and `AnalysisSourceIdentity::sourceBinding` records the owning source binding on live-source results; single-file Open preserves live dynamic sources, and closing the active single-page source tab falls back to a remaining tab instead of clearing the viewer.

- `sameMeasurementNumericIdentity()` exposes the field comparison used by analysis and plot refresh. A change in bit depth alone preserves identity for calibrated fields or fields with a declared unit; otherwise it changes identity.

- A Detach whose placement the host refuses, or an Attach Back whose owner attach fails, now restores the tab at its previous position in the source tab strip instead of moving it to the end. An explicit Attach Back still appends the tab.

- `GraphicsViewer` gains an opt-in detached-view seam for acquisition tabs: `setDetachedViewPlacement()` installs the host placement callback that enables per-tab Detach/Close buttons on the source tab strip (GE creates the detached viewer itself and restores the exact tab when placement refuses), `isDetachedView()` / `attachBack()` / `closeDetachedView()` drive a detached view, and `detachedViewEmptied()` reports exactly once when a detached view stops hosting a tab so the host can dispose its shell. Closing an attached or detached view records an admission-sequence fence: only data newly accepted after the close recreates the view (with a fresh page ID); pre-close queued frames, idle repaint and cached-data paths never resurrect it. Viewers without a placement are unchanged. `setSources()` now returns `false` when a callback run by the old topology's teardown re-enters with a newer clear, replacement or frame commit; the newer state stands and nothing of the overtaken replacement is registered, and cancelled submissions are still delivered exactly once. A host may delete the viewer synchronously only on the GUI thread, while it is not already being destroyed, from a GUI-thread frame terminal callback, `primaryFrameCommitted`, `detachedViewEmptied` or the placement callback (a worker-thread terminal requests disposal on the GUI thread); claimed frames then still report one terminal outcome. Other notifications such as `longTaskStarted` or `displayModeChanged` require `deleteLater()`.

- Line Profile coordinate editors (P1/P2 X/Y) now live in the Live/channel/tool toolbar band instead of the row below the plot, so the canvas gains that height. The band stays a single row at narrow widths: Live, channel and the tool actions keep their full geometry, editors keep their size and semantics, and the coordinate group is clipped when space runs short.
- Rework the Graphics Settings "Frame resources" section onto one aligned grid: single-line labels (Frame capacity, Effective capacity, Allocated buffers, Available buffers, Memory budget, Memory allocated) carry their full meaning in tooltips, the capacity input and its compact Apply share a row, read-only values sit in the same value column as secondary text, and validation appears under the value column. A single caption replaces the readback rows only when every value is missing; a partial snapshot keeps the rows with a muted "—" for missing values. Memory values show abbreviated units (for example "4.0 GiB") with the exact byte count in the tooltip. Enablement rules are unchanged.
- Fix image-view overlay scrollbars keeping the previous viewport geometry after a resize that ran while an ancestor was transiently hidden (for example during an MDI maximize transition), where they were drawn mid-image: `ImageOverlayScrollBarController::updateGeometry()` now derives bar placement and the corner reserve from the source scrollbar ranges instead of widget visibility, so a logically needed bar is repositioned even while hidden.
- Point-cloud presentation caches the uploaded finite xyz bounds and Z range, scans bounds, the Z range and optional Height scalars in one bounded OpenMP pass, and colors Height in the vertex shader through the same Rainbow bins as the lookup table, so large live clouds no longer rescan or convert every point per frame. Height scalars are rebuilt only when the bound cloud changes.
- Pointer readouts, save progress and short-lived engine messages now share one viewport overlay bubble at the bottom-right corner instead of the status bar. The bubble uses a fixed inset on both axes, elides long text in the middle with the full text in its tooltip, and shows an inline spinner while saving; a message takes precedence over the pointer readout. `GraphicsViewer::showViewportMessage()` and `clearViewportMessage()` expose the same surface to consumers, with info, warning and error emphasis. The status bar no longer carries the coordinate chip or the save bubble, and `GraphicsEngineChrome::setStatusTexts()` no longer takes pointer text; `setSaveInProgress()` now takes a bool and only gates the Save action.
- The 2D zoom percentage moved from the status bar to the toolbar, where it sits as a read-only label between the zoom-out and zoom-in actions (zoom-out, percentage, zoom-in, original size, Fit). Its reserved width covers three-digit percentages so neighbouring actions stay still in normal use (longer readouts widen the slot), and the slot is hidden when no 2D image is displayable. 3D toolbars keep their existing actions with no zoom slot, and the status bar no longer sacrifices space for a zoom chip.
- The default surface format now explicitly requests the sRGB color space (`GraphicsViewer::configureDefaultSurfaceFormat()`, also used by `installDefaultSurfaceFormat()`). Surfaces created from the default on either side of a monitor migration previously carried unspecified, potentially inconsistent color-space metadata and could present with intermittent whole-window gamma-shifted brightness flashes; they now share one explicit sRGB tagging.
- Frame-plane class snapshots report the Adaptive effective budget (the floor while no valid sample applies) instead of omitting it while the sampled budget is unavailable; managed bytes stay reported.
- An installed frame-plane backing that a peer cannot map no longer ends the peer session. That one backing becomes a typed per-class provisioning failure (`ClassDemandOutcome::PlatformAllocation` with `Peer`/`PlatformAllocation` evidence in `GraphicsClassDemandObservation`, a `GraphicsResourceTransition::InstallFailed` observation through the new `GraphicsPeerOptions::onResourceObservation`, and the peer-only `GraphicsFramePlaneStats::installFailures` counter): grants and frames naming it are dropped, it is counted neither as mapped nor as an available credit, its host lease stays outstanding and charged so the class target stays bounded with no retry of the same backing, and every other class and route keeps working. `provisioningFailedBackings` counts such backings until they retire, including after a fence clears the class's provisioning-failure claim. No wire change.
- `Ipc::SharedRegion::open()` no longer retains the received descriptor: once the mapping exists (which pins the shared object) an owned descriptor is closed immediately, so a writable opened region holds no file descriptor (POSIX) or handle (Windows) per backing and `descriptor()` / writable export on it report none. `openReadOnly()` keeps exactly the received descriptor as its read-only descriptor (moved, never duplicated, instead of retaining two). Regions created with `create()` / `createCommitted()` still retain their export descriptors. This raises the producer peer install ceiling from the process descriptor limit to mapping capacity.
- `GraphicsEngine::adaptiveSupport()` reports whether Adaptive budget mode may be activated on the current platform: `Supported` on Windows, `Unsupported` on macOS (shared-backing provisioning is not implemented) and `Unvalidated` elsewhere. It is a static query that does not change how an engine behaves.
- Frame-plane demand can grow an exact writer class when retained published backings occupy all its slots. Released backings are reusable within the existing target. The growth now clears the slots retained published backings still occupy—including after the idle shrink lowered the target to the baseline—instead of adding one to the shrunk target, which granted nothing and rolled back as no-growth, so a producer that keeps publishing is re-supplied on its next demand.
- Bound GraphicsViewer settings expose an explicit frame-capacity Apply action and ordered, scoped resource readback.
- Frame-plane resource observations carry exact demand/control identities and copied decision evidence. Deactivation fences include the last received demand sequence and preserve declaration capacity for unused shapes.
- `GraphicsFramePlanePeerSession::waitForCredit()` can report the exact demand a wait based its outcome on (`GraphicsCreditWaitDemand` out-parameter: peer, epoch, exact class, sequence and outcome when resolved), including a demand the wait coalesced onto or a still-current no-growth result, and sequence zero when it relied on no demand. Until a wait queues a demand of its own it relies on the class's current pending or queued demand or current no-growth result, re-evaluated each time it wakes; once it queues its own demand only that demand counts, and a superseded ticket is never adopted. Consumers can join that reference to the host resource observation with the same identity to prove which decision a failed wait relied on, instead of reading the latest class state after the wait. No wire change; the warm-miss path is unchanged.

- Frame-plane writer classes report ordered, per-class control completions and scoped allocation snapshots. Classes can deactivate and reactivate in one epoch, preserving live leases and fencing stale demands. Warm misses coalesce on the peer I/O thread with a per-class cadence.

- Frame plane wire v5 reports a terminal result for each sequenced class demand and keeps allocation failures transient. Recoverable shortages retry after capacity returns, and allocation and backing-store failures also retry on a bounded backoff. Budget pressure reclaims idle grants and frees the returned backings. Class demand can grow supply beyond its requested baseline; the Host allocates at most four new backings between two channel pumps across all classes, reusing only idle backings once that bound is spent, and demand growth shrinks back to the baseline after an idle window, while a consumer lowering its baseline still shrinks the baseline excess at once. A no-growth result applies only to the attempt that observed it, so a later attempt on the same shape asks again. Each peer epoch is limited to 256 class shapes and 4096 writer slots: invitations beyond them are refused, consumer class raises are clamped or refused per class, and demand growth reports a metadata limit. Host grant metadata grows with admitted work, and class declarations no longer reserve peer pools, wallet credit storage or broker lease nodes: they grow with the backings actually installed and granted. On macOS a descriptor send that finds no receive room is retried instead of ending the session.
- Adaptive budgeting takes a positive floor (the Fixed-mode byte budget) instead of an optional hard ceiling: commitments at/below the floor are always admitted and reclaim targets only the charge above the floor, native constraints bound only growth above the floor, and the reported budget is the effective `max(floor, sampled ceiling)` (the floor when no valid sample applies). Frame-plane pressure reclaim is bounded by the excess above the arena reclaim target: only grants and idle backings above the target are returned or freed, and automatic refill resumes at the target without waiting for a recovery sample. Warning pressure alone no longer reclaims while the sampled state still admits the current charge (it only freezes ceiling and room growth); a Warning whose frozen ceiling falls below the charge reclaims only down to the effective budget. The reclaim target is never below the floor, but reclaim frees whole blocks and backings, so the charge can end up to one backing below the target, or further when several peer sessions retire the same excess concurrently, until refill restores it.

- Add opt-in native adaptive memory admission to the headless engine. The arena keeps explicit reserves and retained frames while accounting for backing commitment, rejects growth above the floor without a fresh sample, and reports capacity recovery and pressure to the shared backing broker. Adaptive shared allocation requires fallible platform provisioning.

- Adaptive idle regrants preserve producer reservations when the budget shrinks. Linux shared backing-store exhaustion is reported separately from memory-budget pressure.

- Managed producers may omit their independent byte cap. Explicit reservations account for existing live charges and reclaimable idle backing. The arena notifies the broker when a reservation evicts an idle shared backing. Shared writer class feasibility uses the mapping bounds and producer cap, with arena capacity checked during the grant.

- A hidden `GraphicsViewer` (never shown, or hidden through a parent such as an inactive tab) now commits every accepted frame exactly like a visible one and renders its latest committed state once when it is shown, without a new submission (breaking change). Its source snapshots, revisions, selection and `Applied` receipts stay current while hidden; 2D conversion, the 3D build (including a derived range build that was running or queued when the viewer hid), automatic Live analysis and a document view reset wait for the reveal, and explicit view-state, color, zoom, 3D camera, view reset, ROI and save requests materialize on demand what the reveal would render (the active 2D page, the deferred 3D payload and a pending document reset). `GraphicsFrameOutcome::SkippedHidden` and the global and per-source `skippedHidden` presentation counters are removed; exact paint observation still reports `GraphicsRenderResult::SkippedHidden` for a hidden target.
- A 2D image view that is hidden before it paints now completes its pending presentation waiters at once, as a waiter that arrives while it is hidden already did, instead of keeping them until its next paint.
- Display high-bit Mono images faster and use less memory by applying the display window directly to the source samples.
- Hovering over a native image now reads the original source pixel under the pointer in every presentation. Fit-sampled views no longer report a neighboring preview sample, and whole-image views of formats without an adaptive profile show the same native readout as zoomed tiles; for example, Bayer reports its raw CFA code with the demosaiced RGB.
- Native RGB/BGR and RGBA/BGRA images with 10-, 12- or 14-bit components now report the original color codes in hover and zoomed pixel labels rather than the converted 8-bit display values.
- Bayer tiles and the Bayer hover color read the rows of the frame. They no longer copy the raw samples of the tile first. The colors are unchanged.
- 16-bit Mono sources that declare 8 or fewer significant bits now display at their real brightness instead of appearing almost black.

- Fix the `.gfd` image payload alignment at 8 bytes on every platform through `GraphicsSceneFileIO::kPayloadAlignment`. The writer used `alignof(std::max_align_t)`, which is 16 on Linux, so a file saved there carried padding that Windows readers reject and differed from the Windows bytes. The format version is unchanged and Windows files are byte-identical. A reader now rejects an image blob whose padding is 8 or more, so files written by a 16-byte-aligned build must be saved again.

- Select between whole-image conversion and native tiles for 8-bit Bayer and packed Mono12 views on every platform with one fixed cost profile per format, a 1 ms GUI submit budget and a 24 MiB conversion-storage budget. The GUI submit terms take the larger fit of the measured Apple M5 Pro and Windows machines, so 8-bit Bayer uses whole-image conversion up to about 3.9 MP and packed Mono12, with the faster grouped unpack, up to about 2.3 MP. The viewer keeps native sample readouts when it switches between whole-image conversion and tiles.

- Speed up the whole-frame packed Mono conversion: 10-, 12- and 14-bit rows are decoded in whole little-endian pixel groups instead of the generic per-pixel bit loop, and the 16-bit gray output reuses released buffers within the 24 MiB adaptive conversion budget, so a live Mono stream no longer pays a fresh allocation and page faults per frame while a one-off full-resolution conversion still frees its raster. Output pixels are unchanged.

- Fix native tiles at 1:1 zoom dropping source columns and rows: the tile request widened its source rect to the format alignment but kept the presentation size of the visible rect, so the tile was resampled slightly below 1:1 and its pixels drifted from the source by up to one sample. The presentation size now scales with the alignment margin.

- Display aligned, all-channel RGBA32 in manual zoom through a read-only view of the original pixels. Match the 2D performance indicator to the installed Fit or native tile raster.

- Keep the status bar layout stable as pointer coordinates and sample values change. The readout keeps the full current sample in its tooltip and accessible name when the displayed text is shortened.

- Place Live analysis controls and wrapping legends above the plot canvas and center the Measure Live header over its switches.

- Update `StatisticsTableWidget` to polish `AnalysisStatisticsTable` before measuring column widths and consult `sizeHintForIndex()` during Live grow-only width updates across sample-count, statistics, and time columns so emphasized or delegate-padded values do not elide when values widen without a structure change.

- Bind `GraphicsSharedBroker::createLocalReaderView()` views with the owning `GraphicsEngine` admission domain ID so Managed `GraphicsViewer` instances and same-engine `GraphicsProducer::importFrame()` calls recognize host frame-plane local reader views as admitted without copying while foreign engines treat them as foreign-domain storage.
- Fix reader-only dead-epoch recovery and POSIX static teardown ordering (S4a-4 follow-up): restore `Published` or `Shared` state cleanly when a reader-only quarantine clears with live local or writer holders remaining so retained backings stay shareable to recovery peers instead of staying poisoned as `Retiring`, and keep `IpcChannel` host-child fd registry synchronization immortal across POSIX `__cxa_finalize` teardown.
- Harden S4a frame-plane sessions and offer materialization (S4a-4): enforce unique per-session domain IDs and release-owner verification on reader/writer backings, refuse foreign-broker materializers without touching either broker, roll back provisional offer materializations on encode/enqueue failure, re-check session end under `offerLock`/`materializeLock` before materializing on concurrent kill, and enforce `GraphicsBorrowAuthority` while refusing external admission on `GraphicsFramePlanePeerSession::frameSource()`.
- Add publication transactions to the frame plane (S4a-3) and bump `kProtocolVersion` to `4` once for the S4a wire changes (`Install` and `Retire` access right, Hello role `3`, and the role-tagged `Publish` storage table); a peer on any other version is rejected at Hello with `VersionMismatch` and there is no legacy path. `GraphicsFramePlanePeerSession::publishTransaction()` publishes an atomic batch of any mix of new writer backings, authorized immutable reader references (storage the host offered, checked against the live Reader lease and its offered extents) and already published writer backings, with the frames sharing aliases through one storage table, the same common FrameWire codec, a bounded reusable outbox record of its own (`GraphicsPeerOptions::maxTransactionRecords`, proposed default `kProposedMaxTransactionRecords`) instead of the first writer lease, an all-or-nothing submit-once seal (`takeSubmittedLeasesExact()`) after full classification, authorization and encoding, and typed `GraphicsPublishResult` refusals. The host validates the table, decodes every body against probe storage and secures its own references before sealing or showing anything, with the new named `GraphicsProtocolError` values `StorageRoleMismatch`, `ReaderReferenceRejected`, `ReferenceOutsideOffer` and `PublishedReferenceRejected`; `GraphicsFramePlaneStats` counts transactions and their references. Also new: `creditProgress()` and `waitForCredit(..., provisionalHeld)` with `GraphicsCreditWaitStatus::SelfDependent`, `GraphicsBorrowAuthority` so a frame built on a peer's wallet context reuses only live-lease-authorized storage (domain equality alone no longer admits it), a wallet that reclaims credits whose frames were built but never submitted, `GraphicsAllocation::life()` and a weak materialization cache source (a heap source is freed when its owner releases it), and the fault-injection points of the probe test build. The producer-only publish path and its zero-allocation probes are unchanged.
- Add targeted frame offers with Host materialization (S4a-2), replacing the S4a-1 batch seam (`onPublishedBatch` and `offerBatch()` are removed): `GraphicsFramePlaneHostSession::offerFrames()` / `offerFrame()` offer retained, Published frames to exactly one Read-capable session with opaque correlation bytes and a typed `GraphicsOfferStatus`; a broker-visible Shared backing is offered with no copy, and any other backing is copied once per unique extent by the new `GraphicsHostMaterializer`, a host producer registered with the common broker through the new `GraphicsSharedBroker::grantWriterExact()`, charged to that producer and the global budget, reused for a repeated offer of the same source identity, generation, extent and layout, released when its source is unused and evicted by the arena like any idle backing. The per-backing reader slot becomes pooled per-offer records, so offers of one backing and generation overlap, release in any order and repeat, `onOfferReleased` reports a fully released offer, and `GraphicsFramePlaneStats::offers` and `offersReleased` count them. A read-only allocation a peer binds now carries the peer's admission domain and a `GraphicsSharedProvenance` (it was domain 0), reader frames decode in a context with no Local payload path, and `GraphicsFramePlanePeerSession::checkBorrowedSpan()` authorizes a span only for a live Reader lease of this peer and epoch and only inside the offered extents; importing such a frame into another Managed context therefore copies it as `ForeignDomain` instead of re-binding it. Also new: `GraphicsSharedBroker::identifyLocalView()`, `GraphicsAllocation::referenceCount()` and the test hook `ScopedWriteStageFailure`. No wire change beyond S4a-1.
- Add a bidirectional frame-plane peer proof (S4a-1): `GraphicsPeerRole` is now an immutable capability bit set (`Producer` Write, `Reader` Read, `ReadWrite` both) negotiated at the invitation and Hello, so one authenticated peer id, epoch and pinned process can hold writer grants and reader leases together (`GraphicsFramePlaneHost::createReadWriteInvitation()`); `Install` and `Retire` carry a `GraphicsBackingAccess` right and the peer keeps one mapping per backing and access right, so a Reader view, including a replay of the peer's own output, is mapped read-only beside a writable mapping of the same backing and a store through it faults at the OS; the host gains `createOfferedReaderInvitation()`, and `ReadWrite` and offered-only readers are excluded from the automatic broadcast. Wire change (`Install` +4 bytes, `Retire` +4 bytes, Hello role `3`) without a protocol version bump yet; the Producer-only device path is unchanged.
- Make `GraphicsViewer::setFrame(GraphicsFrame, GraphicsSubmitOptions)` the only external frame-data ingress (breaking API change). A call names its source with a `GraphicsSourceBinding` from `sourceBinding(id)` (empty ID: the implicit source), may fence the route (`routeToken`) and the committed `GraphicsSourceRevision` (`expectedRevision`; a conditional request never coalesces), and observes exactly one terminal `GraphicsFrameEvent` per admitted ticket through `onOutcome` (`Applied` with the committed revision and root, `Superseded`, `SkippedHidden`, `Cancelled`, `StaleBinding`, `StaleRoute`, `RevisionConflict`). `GraphicsSubmitResult` carries a typed `GraphicsSubmitStatus` and a `GraphicsFrameTicket`. Migration: replace `submitPresentation(GraphicsPresentationFrame, policy)` and `setSourceFrame(id, title, frame)` with `setFrame(frame, {sourceBinding(id)})`, replace a producer `Strict` wait with the ticket's terminal event and, for an exact paint or render, `presentationTarget()` plus `observePresentation()`, replace `enqueuePresentationClear()` with a generation-fenced `clearData()` posted to the GUI thread, and read data with `activeSourceSnapshot()`, `sourceSnapshot(binding)` and `sceneSnapshot()` instead of `currentFrame()`.
- Remove `GraphicsPresentationPolicy` (and Strict), `GraphicsPresentationFrame`, `submitPresentation()`, `setSourceFrame()`, `setPreviewSourceFrame()`, `currentFrame()`, `currentFrameSnapshot()`, `sourceFrameSnapshot()`, `displayedSourceFrameSnapshot()`, `enqueuePresentationClear()`, the public `whenPresentationFinished()` and `primaryFrameChanging`; add `activeSourceSnapshot()`, `sourceSnapshot()`, `sceneSnapshot()`, `setActiveFrameResource(GraphicsResourceKey)` and `activeFrameResource()`, `setSteppedRoute()`, `presentationTarget()`, `observePresentation()` and the post-transaction `primaryFrameCommitted(GraphicsPrimaryCommit)`. The configured policy selects LatestOnly or Ordered; a conditional request, a file or projection document transaction and a request on an active stepped route always take the non-coalescing Ordered lane, and a clear is a barrier that cancels queued, pending and claimed work of the old epoch.
- Give each registered source one GUI slot with its own immutable root: a commit replaces only the changed source, keeps the qualified selection when its resource is still present, and mixed scenes no longer build a combined frame or rewrite resource IDs. The scheduler keys sources by slot and incarnation, so re-registering an identical ID retires every older binding and wakes its blocked producers with `StaleBinding`.
- Deliver target receipts through `PresentationTargetDispatcher` at the next event-loop pass in every pumping mode (`exec()`, nested loops, `processEvents()`, `QTest::qWait`): enqueueing a completed observer arms one coalesced posted wake that lives in static storage, observer nodes are intrusive and recycled, and arming, taking and enqueueing allocate nothing, so a paint or render callback stays allocation-free and a receipt no longer waits for the loop to block. Live pacing observes the exact committed target and tolerates a destroyed viewer.
- Open files through the same scheduler as one document transaction: a failed, unsupported, corrupt, previous-schema, refused or obsolete Open keeps the previous topology, roots, revisions, selection and camera unchanged, at most one decode runs with one replaceable pending Open, a clear discards a running decode, and `fileFrameDisplayed(GraphicsSceneSnapshot)` follows the committed scene only.
- Break the GFD file format (schema version 7, magic `GFRM` plus a zero byte): a file stores a whole scene, an ordered source count (1 to 1024) with a descriptor and a length-checked frame record per source. Files written by an earlier schema version are refused with `DecodeFailed` and a reason that names the version, and no older-version reader is kept. Migration: re-export such files from the application that produced them or from a build that still reads them; the single-frame `writeGraphicsFrame` and `saveGraphicsFrame` write a one-source scene and `loadGraphicsFrame` refuses a multi-source file with `UnsupportedScope`.
- Save the whole scene to GFD from the snapshot captured at the click, and keep Save from capturing the rendered viewport: Surface3D, PointCloud3D and 3D-only scenes capture no image and offer no image format, and a selection or content change while the dialog is open does not change the saved data.
- Add `graphicsSaveScratchTotals()` and `resetGraphicsSaveScratchTotals()` (`engine/io/GraphicsSaveScratchAccounting.h`), process-wide counters of the Local scratch that save, export and geometry preview allocate (calls, new allocations and their backing bytes per site), so a test can report the copy cost of each format. Counting is allocation-free and runs only after a successful materialize or derivation, and product code does not read the counters. Export uses Local scratch and no producer budget.
- Make 2D page IDs opaque: every image or range page of every source, including the implicit source, is identified by its numeric source slot and a never-reused serial (`page.<slot>.<serial>`) created once when the page appears. `setActive2DSource()`, `roiRecords()`, ROI commands, `GraphicsViewState::pages` and the analysis `sourceId` take these IDs from the view state; a resource or source name is no longer a page ID, and resource IDs are never rewritten. Migration: take page IDs from `viewState().pages` or `viewState().active2DSourceId`.
- Name the page's source in Measure rows: a row's region carries an opaque page ID, so the table label and tooltip showed `page.<slot>.<serial>` instead of the source name. `AnalysisPanelManager::setSourceLabelResolver()` lets the viewer supply the page title when a row is presented, `AnalysisDataset::sourceLabel` carries it, and a row keeps the name its page had when it was presented; a manager without a resolver still shows the region's source ID.
- Make the status bar mode widgets deterministic: `GraphicsEngineChrome::updateStatusVisibility()` is the only writer of the mode label and mode button visibility, so a bar too narrow for the mode, view and summary hides the mode widget whether the mode availability or the status texts changed last (previously a later availability update could re-show a widget the width sacrifice had removed).
- Fix four viewer defects found by the acceptance and perf runs: `presentationTarget()` of the active image or range in Surface3D or PointCloud3D now names the VTK render instead of the hidden 2D page, so a producer or Live pairing that paces on it waits for the derived geometry and its render; removing a non-default page from the multi-source backend now clears it first, so installed-but-unpainted content is counted as cancelled for its source; the first frame of a viewer takes the same primary path as every later frame when the backend's first-page activation already selected the slot; and a tab retitle updates the tab text.
- Stop building the unused libtiff C++ stream wrapper (`tiff-cxx`) when GraphicsEngine fetches libtiff itself, because its Windows resource compile fails without the `TIFFLIB_*_VERSION` macros; GraphicsEngine links only `TIFF::TIFF`.

- Make frame import follow the builder's single span-only borrow rule: a span-only owner borrow (`GraphicsFrameBuilder::borrow(owner, data, count, Immutable)` on a Local context, `GraphicsAllocation::attributesWholeBlock()` false) is no longer re-bound by `GraphicsProducer::importFrame()` because it attributes only the borrowed span, so two spans of one owner were charged twice and the rest of the owner's buffer never; it is copied into Managed storage with the new `GraphicsMaterializeReason::UnattributedBorrow` (counted in `GraphicsImportCounters::materializedByReason`), while a canonical `GraphicsExternalBacking` keeps re-binding. Clarify that `GraphicsImportReport::sameFrame` means no backing was materialized, and report the evicted shared backing of a refused `brokerAllocateShared()` grant to the broker as `Freed`.

- Fix a leak in `ManagedArena` grants: `allocateWithKind()`, both `admitExternal()` overloads and `brokerAllocateShared()` returned `Capacity` straight after `ensureCapacityLocked()` failed, dropping idle blocks it had already evicted without destroying them; every refusal now queues the broker frees and destroys the evicted blocks outside the arena mutex, like a successful grant. Add the test-only `graphics_backend_testing::ScopedCapacityRefusalAfterEviction` hook and a regression test.

- Add `GraphicsProducer::importFrame(frame, options, report)` and `importGraphicsFrame(context, frame, options, report)` (`engine/GraphicsFrameImport.h`) as the single frame-level import boundary: a frame whose backings are all admitted returns as the same handle, a Published `LocalHeap`, `Adopted` or `Borrowed` backing is re-bound into the engine domain in place and charged once per block, and a backing is copied into Managed storage only for a recorded `GraphicsMaterializeReason` (`ForeignDomain`, `NotShareable`, `DetachRequested`), one copy per unique extent with aliasing preserved, all or nothing and without an arena lock across a copy; failures are typed `InvalidInput`, `Capacity`, `Allocation` and `Disconnected`; `GraphicsProducerStats::imports` and `GraphicsEngineStats::imports` count re-bound and copied backings and bytes; `GraphicsFrameAllocator` gains `classifyImport()`, `rebindExternal()` and `isConnected()`.

- Fix an intermittent `EncodeFailed` on frame-plane publish: `GraphicsSharedCreditWallet` stopped its reserved-table backward-shift deletion at the first entry that could not move, so a colliding reserved credit became unreachable, `takeSubmittedLeases()` silently skipped its lease and the publish failed with `EncodeFailed`. The deletion now scans the whole probe cluster (`graphics_backend_detail::eraseOpenAddressedSlot`).

- Let a producer session lower a credit class target with `GraphicsFramePlaneHostSession::setClassTargets()` (broker `setClassTargets()` and `retireExcessBackings()`, `GraphicsFramePlaneStats::retiredCredits`, `retiredBytes` and `retirePending`): idle credits return through `Reclaim`, their backing is freed on the session I/O thread and leaves the budget accounting, and a credit in use is retired after its last release instead of being re-granted, never revoking a live allocation; `prepareClasses()` stays growth-only.

- Remove the fixed 1 GiB shared-region cap from `GraphicsSharedAllocation` and `SharedRegion` (a frame class is now bounded by the arena budget, the platform mapping type and the OS mapping), refuse a class that can never be backed or whose backing fails with a prompt per-class `ClassRefused` (new `GraphicsSharedBroker::canEverGrantClass()`), and keep reserve records beyond the four inline ones in the pooled frame content so a steady frame with any number of reserves allocates nothing.

- Make steady `GraphicsFrameBuilder` frames allocation-free: move `GraphicsFrameContentPool` into Core as a bounded, thread-safe slot pool carried by `GraphicsFrameContext` (Local contexts, `GraphicsLocalFrameContextSource`, Managed `GraphicsProducer::context()`, and frame-plane producer, host and reader sessions own one; an exhausted or missing pool takes a heap fallback counted in pool stats and `GraphicsFramePlaneStats::contentPoolFallbacks`), recycle content resources by count through `GraphicsResourceList`, return `GraphicsResourceView` from `GraphicsFrame::images()`, `ranges()`, `pointClouds()` and `surfaces()`, take `std::string_view` names and const or rvalue payloads in `add*()`, copy-assign `setMetadata()`, and remove the `decodeGraphicsFrameBody()` pool argument in favor of the context's pool.

- Extend FramePlane to protocol v3 (`kProtocolVersion = 3`) with bounded opaque `routeBytes` (`<= 4096`) and atomic multi-frame batches (`GraphicsFrameBatchView`, `publishBatch()`, `RouteTooLarge`, `InvalidBatch`), live non-shrinking class negotiation (`prepareClasses()`, `refuseClass()`, `demandClass()`, `ClassUpdate`, `ClassDemand`, `ClassRefused`, `GraphicsClassState`), bounded `waitForCredit()` + `notifyCreditWaiters()`, typed allocator errors (`ClassNotPrepared`, `NoReadyCredit`, `ClassRefused`, `Disconnected`), `GraphicsSessionEndReason::MappingFailed`, and zero-allocation pooled `GraphicsFramePlanePeerSession::frameSource()` whole-frame context suballocation.

- Add the ten-credit profile C and optional diagnostic B host CPU input to the P0 benchmark comparison.

- Add a P0 Windows benchmark comparison and a diagnostic page-verification switch.

- Add a renderer-free frame-plane benchmark with process metrics, windowed credit counters, fan-out and a smoke test.

- Eliminate steady-state heap allocations on the frame-plane publish path across producer peer and host: reuse session-owned `Publish` wire buffers and `LeaseStorageResolver` ranges, replace `GraphicsSharedCreditWallet` heap slots/maps with preallocated `CreditSlot` pools and a fixed open-addressed `reservedTable` plus a zero-alloc `takeSubmittedLeases()` overload, pool `GraphicsSharedAllocation` wrappers via `GraphicsSharedAllocationPool` and replace `LocalViewPinGuard` with post-region `FinalReleaseAction`, decode `Publish` via `decodePublishView()` into `GraphicsFrameContentPool` (`std::allocate_shared` lease control blocks and recycled slot storage), publish the host session roster before starting session threads, and add `noAllocPeerPublish`, `noAllocHostPublishDecode`, and `noAllocLocalReaderView` probes.

- Replace one-shot frame-plane pre-grant plus throttled grant-one recovery with demand-driven per-class credit top-up (`preGrant`, `Publish`, `CreditRequest`, and `BecameIdle` wakes for starved sessions), publish-yield when another session is starved, `Reclaim` recovery of unreserved wallet credits under shared-budget pressure, `Goodbye{grantsReceived}` reconciliation of in-flight grants, protocol v2 (`kProtocolVersion = 2`), preallocated `GrantRecord` pools + broker `freeLeaseNodes` node reuse for zero-allocation steady publish/release/top-up host I/O cycles, and `GraphicsFramePlaneStats::reclaims`.
- Factor aligned GFD frame-record encoding and decoding from container header handling while retaining the current single-frame format.

- Track exact image-page and VTK conversion targets through paint, render, replacement and cancellation; dispatch completed observers outside widget paint events.

- Remove the per-frame presentation ceiling and its settings control; raise the default pending queue to four frames and 4 GiB. Above-cap frames retain exclusive queue admission.

- Add a headless process test for a killed producer and host-retained frame.
- Queue frame-plane session sends through per-session intrusive duplex outboxes, preserving message order while avoiding socket waits on backing and final-holder release paths. Reuse Publish scratch, immutable session rosters and reader lease index nodes after setup.
- Keep range projection busy through result application, release admission before future completion so continuations can start a new projection, queue fast worker completion on the GUI thread, and balance the long-task notification.
- Eliminate heap allocations on `GraphicsEngineBackend` `noexcept`, per-frame, notification, and shutdown paths: replace `GraphicsSharedBroker` `pendingFreed`, `pendingCreditAdjustments`, and per-pin sync vectors with operation-local `FreedBatch` freed lists, immutable `{context, noexcept notify}` `BackingFreedCallback` + owner-only `BackingFreedRegistration` yielding fixed `GraphicsFreedBacking{allocationId, peerId, epoch}` notifications, per-producer `ProducerCreditCell` intrusive dirty deltas, and stack `PendingPinSync` / pre-reserved `PinSyncBatch` plus intrusive detached-list `shutdown()`; replace `ManagedArena` notification vectors with `BrokerArenaEventBatch` (inline stack events plus intrusive `m_eventNext` ownership of detached freed blocks) and drop `noexcept` on cold provisioning factories (`brokerAllocateShared` and `GraphicsSharedAllocation` creation/mapping/binding factories); recycle `GraphicsSharedCreditWallet` slots and pre-allocated map node handles with zero-alloc `shutdown()` and immutable `requestCallback`; and replace `std::function<void()>` in `GraphicsSharedAllocation` `bindReadOnly()`/`bindWritable()` with allocation-free `FinalReleaseAction`.
- Add nonblocking duplex transport support to `IpcChannel` (`beginDuplex()`, `wakeDuplex()`, `pumpDuplex()` with multi-slice `TxCursor`, single-owner `RxFrameView`, Windows persistent `OVERLAPPED` read/write pump with cancellation reaping, POSIX `poll()`/nonblocking `sendmsg`/`recvmsg` pump with self-pipe wake and `SCM_RIGHTS` partial-write tracking, and a 30-second write no-progress deadline).
- Erase released and dead `GraphicsSharedBroker` lease records instead of keeping tombstones (preserving `AlreadyReleased` via monotonic `GraphicsLeaseId` comparison), replace per-host epoch counters with `GraphicsSharedBroker::allocateEpoch()`, count only `Retiring` backings with active `quarantineEpochs` in `quarantinedBackingCount()`, refuse a second non-empty `setBackingFreedCallback()` registration with `CallbackAlreadySet`, and surface that refusal from `GraphicsFramePlaneHost::create()`.
- Add `GraphicsEngine::FramePlane` (`GraphicsEngineFramePlane` under `src/frameplane/`), a renderer-free target over `GraphicsEngine::Engine`, `GraphicsEngine::LocalIpc` and `GraphicsEngine::FrameWire` that binds peer processes to `GraphicsSharedBroker`: authenticated single-use-nonce handshakes with host-wide never-reused `GraphicsConnectionEpoch` values, process pinning (`GraphicsPeerProcess`: `OpenProcess`, `pidfd_open`, `kqueue` `EVFILT_PROC`) that builds truthful `GraphicsDeadEpochProof` values, checked little-endian session messages (`Install` once per backing and peer, asynchronous credit pre-grants, `Publish`, `Frame`, `Release`, `Retire`, `Goodbye`), per-session I/O threads with callbacks on them, and uncertain-disconnect quarantine that only a verified process exit retires. Make `IpcChannel` full-duplex (serialized sends from any thread, `close()` from any thread wakes a blocked `receive()`). In `GraphicsSharedBroker`, keep a published writer lease alive as a retaining holder until `releaseLease()` so a writer's own frame is never overwritten by a regrant, add `exportWritableDescriptor()`, `closeEpoch()` and `setBackingFreedCallback()`, cache one read-only mapping per backing for local views, and add `GraphicsSharedAllocation::mapBacking()`, `bindReadOnly()` and `bindWritable()` with a final-release hook.
- Hide inactive zero-count observation slots from the per-source statistics table.
- Characterize viewer reparenting and file-load ingress accounting, and document the same-machine presentation baseline manifest.
- Add stable per-source paint observation slots for future render-target attribution.
- Count per-source painted, rendered, superseded, skipped-hidden, cancelled and stale-discarded presentation outcomes, and record unpainted contributions of removed image pages as cancelled on clear.
- Add backend-private `GraphicsSharedBroker` and `GraphicsSharedCreditWallet` (`src/backend/GraphicsSharedBroker.{h,cpp}`) over `GraphicsEngine::Engine`'s `ManagedArena` for transport-agnostic shared-backing grant authority (`grantWriter`, `writableView`, `publish`, `share`/`createLocalReaderView`/`exportReadOnlyDescriptor`, `releaseLease`), size/alignment writer credit classes without synchronous producer round-trips or copy fallbacks, wallet-owned writable aliases that return credits dropped before publication, per-backing `Granted -> Published -> Shared -> Idle | Retiring -> Freed` lease tracking with real `GraphicsAllocationRef` ownership, non-reentrant arena event returns, mandatory `(lease, generation, peer, epoch)` release/publish proof, uncertain-disconnect quarantine that `ManagedArena` keeps mapped and charged, even with no references left, until a caller-asserted `GraphicsDeadEpochProof` or shutdown clears it, `weak_ptr`-fenced post-teardown reader validity, and exact `quarantinedBytes` and `grantedCredits` accounting in `GraphicsProducerStats` and `GraphicsEngineStats`.
- Require an explicit `GraphicsFrameContext&` or `GraphicsFrameBuilder&` in `GraphicsViewer(GraphicsFrameContext&, QWidget*)`, `RangeFrameGeometryBuilder::{buildPointCloud,buildSurfaceMesh}`, and `GeometryRangeBuilder::{restoreGrid,project,projectIntoFrame}` with typed `GraphicsResult` errors, reserving and publishing derived point-cloud, surface-mesh, and restored/projected range allocations directly in the caller's context before writing samples, dropping temporary vector adoption and `admitExternal` in `tryAddOrganizedRange`, and keeping `GraphicsSaveSnapshot` sample retention zero-copy across viewer and backend teardown.
- Add `GraphicsSharedAllocation` (`src/backend/GraphicsSharedAllocation.{h,cpp}`) as a backend-private mapping-backed realization inside `GraphicsEngine::Engine`'s `ManagedArena` over `GraphicsEngine::LocalIpc` `SharedRegion` mappings (`GraphicsEngine::LocalIpc` linked `PRIVATE` on `GraphicsEngineBackend`, keeping `Qt6::Core` out of the public Engine SDK headers and interface). Ordinary `Managed` contexts from `GraphicsProducer::context()` continue to use heap `ManagedAllocation` without `shm_open`/`mmap` overhead or file descriptors, while `GraphicsSharedAllocation` shares the same arena lock, budget limits, and segregated idle reuse rules via the backend-private `SharedArenaAccess` seam. Place a lock-free release/acquire generation word at the start of each `SharedRegion` before the aligned sample payload (`0` while `Writable` or regranted, sealed to `generation()` in `onPublish()` without per-frame page-protection toggles), add OS read-only reader view seams (`createReadOnlyView()`, `openReadOnly()`, `exportReadOnlyDescriptor()`, `importReadOnlyBytes()` via narrow `GraphicsFrameBuilder` import access) that retain the source backing until the reader view unmaps, and report `mappedBytes`, `mappedIdleBytes`, and `mappedRegions` in `GraphicsProducerStats` and `GraphicsEngineStats` for shared mappings only.
- Add `GraphicsEngine::LocalIpc` (`GraphicsEngineLocalIpc` under `src/ipc/`, exported as `GraphicsEngineLocalIpc`) providing `IpcChannel`, `MessageFramer`, `RegionDescriptor`, and `SharedRegion` with Qt Core-only linkage (`GRAPHICSENGINE_BUILD_RENDERER=OFF` compatible), OS-enforced read-only mappings (`SharedRegion::openReadOnly()`, `SharedRegion::mapReadOnly()`), and restricted reader capability exports (`SharedRegion::readOnlyDescriptor()`, `SharedRegion::exportReadOnlyDescriptor()`, `IpcChannel::sendReadOnlyDescriptor()`).
- Rename the widget to `GraphicsViewer` and its CMake target to `GraphicsEngine::Viewer`.
- Require an explicit `GraphicsFrameContext&` or `GraphicsFrameBuilder&` across file loaders, GFD/VTI/VTS readers, VTK polydata/Qt image adapters, and the third-party range CSV adapter (`GraphicsSceneFileLoader::load`, `GraphicsInputFileLoader::loadFrame`, `GraphicsSceneFileIO::{readGraphicsFrame,loadGraphicsFrame,loadVti,loadVts}`, `VtkPolyDataGeometry::{pointCloudFrom,surfaceMeshFrom}`, `graphicsImageFromQImage`, `GraphicsThirdPartyRangeCsvAdapter::load`), reserving and decoding directly into destination storage without implicit `Local` fallbacks, propagating typed `Capacity`/`Allocation`/`Disconnected` admission failures, and distinguishing absent optional channels from admission refusal.
- Add `GraphicsExternalBacking` and `makeGraphicsExternalBacking()` with `GraphicsFrameBuilder::borrow(backing, byteOffset, elementCount)` so immutable external blocks are admitted and charged once per backing block on Managed contexts, reject span-only `GraphicsBorrow::Immutable` ownership claims on Managed contexts (`InvalidInput`), and enforce Managed publication-domain validation in `publish()` so foreign or Local spans brought in via `revise()` or `content()` are rejected with `InvalidInput`.
- Allow frame allocators to return checked slices of shared writable backing allocations.
- Expose image and range write plans with checked sizes and encoded-stream-aligned channel layouts before storage allocation.
- Add `GraphicsEngine::FrameWire` (`src/frameplane/GraphicsFrameWire.{h,cpp}`) as a renderer-free static target linking only `GraphicsEngine::Contracts`, providing `encodeGraphicsFrameBody()` and `decodeGraphicsFrameBody()` over `GraphicsWireStorageResolver` and `GraphicsWireSpanImporter` with checked wire limits, UTF-8/enum/layout/triangle validation, and zero-sample-copy `GraphicsFrameBuilder::slice()`/`publish()` construction.
- Add `GraphicsEngine::Engine` (`GraphicsEngineBackend` under `src/backend/`) as a headless, Qt/VTK-free backend service with explicit `GraphicsEngine(Config)` RAII lifetime, move-only `GraphicsProducer` contexts, `GraphicsViewerRegistration` technical viewer identity, mutex-guarded admission with typed errors (`InvalidInput`, `Capacity`, `Allocation`, `Disconnected`), per-producer capacity-keyed idle block reuse (`<= 1.25x`) with generation increments and reservation-aware trimming, allocation-level accounting (`writableBytes`, `publishedBytes`, `idleBytes`, `adoptedBytes`, `borrowedBytes`, `managedBytes`), and `weak_ptr`-fenced shutdown allowing retained frames to remain readable and release safely after backend destruction.
- Populate `rowPointStarts` before moving it into `VtkViewWidget::setPointCloud()` in `VtkViewWidgetTests::surfaceAndPointCloudShareProjectionAndCamera()`, avoiding unspecified right-to-left argument evaluation order on MSVC.
- Replace `GraphicsSampleBuffer.h` and `GraphicsFrameStorage.h` with `GraphicsAllocation`, typed `GraphicsSpan<T>`, `GraphicsWriteRegion<T>`, `GraphicsFrameContent`, immutable `GraphicsFrame` handle, `GraphicsFrameBuilder`, and allocation-deduplicating `GraphicsFrameAccounting.h`. Published payloads expose `GraphicsSpan<T>` (`GraphicsImage::pixels`, `RangeFrame`, `PointCloudData`, `SurfaceMeshData`) built once through `GraphicsFrameBuilder` (`reserve`/`seal`, `copy`, `adopt`, `borrow`, `revise`, `publish()`), and `GraphicsImageWriter` plans writes over `GraphicsFrameBuilder&`; remove `GraphicsSampleBuffer.h`, `GraphicsFrameStorage.h`, mutable frame accessors, and hidden frame deep copies.
- Add observation-only `painted` and `paintCalls` counters to `GraphicsPresentationStats` so callers can measure the sum over views of paints that drew content newly installed in that view (each Grid view counts on its own) alongside total image-view paints and VTK renders without changing scheduling or presentation behavior.
- Return the previous GraphicsViewer message presenter when installing a replacement so temporary overrides can restore it.

- Replace the floating save card with a GraphicsViewer status-bar save bubble and local wait spinner, disable Save while writing, report success only through System Logs, and show a detailed critical message box after `saveFinished` on failure.

- Retain a separate verbose report for each QtTest suite in the CTest build tree.
- Add the stateless `GraphicsEngine::calculateSnapshotAnalysis()`, which calculates one analysis of a caller-captured native source and returns a result or a diagnostic without retaining, publishing or presenting anything; `requestAnalysis()` and `recalculateAnalysis()` share its validation and calculation path.
- Expose why range storage construction failed, including invalid dimensions, size limits, or a refused destination.
- Expose the native image rule that rejected a layout or write, including insufficient stride or bytes and destination storage refusal.
- Preserve file-origin notification for a successful local range projection of the same displayed file scene.
- Report successfully displayed file imports to consumers with their immutable decoded frame root, provide a GUI-thread primary-presentation success callback distinct from terminal hidden-view completion, notify consumers when a named-source preview or selection replaces the primary, and identify the source root of an unambiguous primary.
- Verify that the inspection grid leaves Range2D cell interiors unchanged across zoom levels, aspect ratios, and device pixel ratios.
- Open organized mesh and point-cloud imports in their original 3D mode while retaining their restored Range and honoring explicit viewer preferences. Log ordinary display fallback at debug level.
- Export bounded Z previews of retained organized ranges with whole-source Rainbow mapping and native invalid-cell semantics.
- Report the whole-source Rainbow Z range, its unit and the invalid-cell colour with range previews, and add `makeGraphicsGeometryPreview()` to render retained meshes and point clouds as orthographic height maps. An absent spacing keeps the longest projected side within 1024 cells, projection keeps the 2,000,000-sample limit with an explicit refusal, and the input is only read. Failures carry a `GraphicsGeometryPreviewError` kind, so callers map them without matching message text.

- Keep toolbar rotation aligned with the displayed projection and retain the initial camera distance scale on Reset.
- Link direct 3D geometry to its exact original XY grid explicitly, keeping separately projected ranges from changing the source view. GFD version 6 stores this relationship; earlier GFD versions are not read.
- Match the Surface3D and PointCloud3D screen orientation to the corresponding Range or scalar Image for file inputs with a shared grid, preserving world coordinates and picking. Both 3D views now carry one projection, survive Surface/PointCloud switches with the user's camera, and keep mouse orbit and spin following the pointer in a reflected or rotated image; front-face winding is corrected on the Surface actor only.

- Add `composeGraphicsEngineFrame()` and `setGraphicsEngineChromeVisible()` to `GraphicsEngine::Presentation` (`engine/chrome/GraphicsEngineFrame.h`). The engine builds its toolbar, backend stack, analysis/settings panes, source controls and status bar through it, so a renderer-free consumer composes the same view. The frame root and image source layouts declare `layoutRole="flush"` instead of fixed zero margins; with the host theme installed the view is unchanged, and without it Qt default layout metrics apply. The backend stack and `ImageViewWidget` remain zero-margin wrappers, so viewport geometry does not depend on a theme.
- Add `composeAnalysisPanel()` to `GraphicsEngine::Presentation` (`engine/analysis/AnalysisPanelComposition.h`). The runtime panel and a renderer-free consumer build the same named panel, flush root layout and movable non-expanding tabs; the panel keeps its minimum height and the builder does not change visibility.
- Add `GraphicsEngine::AnalysisPresentation` (`cmake/GraphicsEngineAnalysisPresentation.cmake`) so a renderer-free consumer can drive the production `AnalysisPanelManager` and `AnalysisCalculator` through their public commands; result records, tab titles, close buttons and the shared status size format come from the engine. Add `graphicsEngineImageSizeSummary()` to `GraphicsEngine::Presentation` and use it in the image backend status path.
- Declare `layoutRole` on the mono-shift row, the plot popups and their forms, and the settings pending-byte and per-source rows instead of fixed C++ metrics. With the host theme the mono-shift row (`header`) loses 2px, and the other sites keep their geometry; `compact-form` takes effect when the consumer theme supplies it. Without a theme Qt default metrics apply.
- Restore a 2D Range alongside organized mesh and point-cloud imports, including XYZ, when a complete uniform XY grid determines every original Z sample. Allow explicit orthographic projection of other geometry from the viewer without removing the source. Range scene export preserves the unspecified source unit.
- Keep an unspecified `RangeFrame` unit unitless on every presentation path: Range2D hover and pixel labels, analysis series and statistics, plot axis labels, endpoint tooltips and histogram bin summaries show bare numbers with no unit suffix and no conversion, including when Automatic is selected. A declared histogram bin unit applied to an unitless source is not rescaled. A declared source still converts into the selected display unit.
- Keep the full `WxH` / point-count image summary readable in a narrow GraphicsEngine status bar. A cramped bar drops other status widgets instead of covering the summary, and a shorter summary releases the space it reserved.
- Release the status image-size chip's width when the summary shortens with a consumer stylesheet installed. `GraphicsEngineChrome::setStatusTexts()` clears the summary label's minimum width before `setText()`, so Qt caches the styled hint at the current text's natural width instead of the longest reservation seen, and `updateStatusVisibility()` reserves that width. The other status chips, their drop order and the shared status-chip stylesheet are unchanged.
- Prove the narrow-bar drop order (the coordinate readout is sacrificed before the live mode and view controls, and the summary keeps its full text) at a bar width derived from the chips' real font and widget size hints instead of a fixed pixel width. Checked with the default and an enlarged status-bar font; a pointer chip narrower than the row's retained overhead fails the fixture precondition explicitly rather than passing vacuously. No product layout, order, or API changed.
- Mark the intensity and confidence fields of a range-derived point cloud as `MeasurementSampleKind::Point`; they describe per-point samples, not the source grid, so a derived cloud keeps the same field semantics as a producer's explicit cloud.
- Let `RangeFrameGeometryBuilder::buildPointCloud()` skip the derived Intensity/Confidence scalar fields while still copying RGB. A consumer without a scalar-field channel (the Script ABI point view) avoids building arrays it cannot expose.
- Add `GraphicsSampleBuffer.h` to `GraphicsEngine::Contracts` and use it for `RangeFrame`, `PointCloudData`, `SurfaceMeshData` and `ScalarField` samples. A buffer is owning or borrowed (a typed, read-only span retained by a shared owner); const reads observe the borrowed span in place through `data()`/`size()`/iterators, and a non-const mutation copies a borrowed span into private storage first. Call `toVector()` when a `std::vector` is required. `readGraphicsFrame()` with an owner now borrows aligned range, point-cloud and surface arrays from the encoded QBuffer instead of allocating them; an unaligned span fails the read.
- Move the `.gfd` format to version 5 and stop reading version 4. Arrays are stored little-endian in host order at `alignof(T)` alignment, with the writer padding each array and recording that padding. Image payloads start at `alignof(std::max_align_t)` from the stream start, so a frame stored at an aligned base (a zero-copy slot stores the pixels at its storage headroom) keeps every sample array borrowable. Scenes saved by earlier versions no longer open.
- Rename the `readGraphicsFrame()` image storage resolver to `StorageResolver` and let it replace encoded sample-array spans as well as image spans. A resolved array must be aligned to `alignof(T)`; a misaligned result fails the read, like an unaligned encoded span. A null result still leaves the encoded span in use.

- Line profiles of height images are calculated faster on Windows. The values are unchanged.

## v1.10.0 (2026-11-14)

- Add `GraphicsImageWriter.h` to `GraphicsEngine::Contracts`: a header-only writer that copies a device image buffer into a `GraphicsImage` with a plain copy, row-wise 16/32-bit byte-order swap, 16-bit mono shift, or 16-to-8-bit clamp. It writes caller-provided storage or ordinary memory exactly once; refused storage drops the frame.
- Emit `saveFinished` before the save result message instead of after it, so a modal presenter no longer delays the completion or reorders two completions.
- Stop using the engine after the Open or Save dialog when the viewer was closed inside the dialog's nested event loop.
- Route the numeric image save through the same coordinator worker as the toolbar Save. `GraphicsEngine::saveCurrentImage()` replaces the synchronous `ImageViewBackend`/`MultiSourceImageBackend::saveCurrentImage()`, which are removed; the wide native scalar TIFF and rendered image meanings are unchanged.
- Stop reporting a save as a long task. An accepted save emits `saveStarted` and one `saveFinished` instead of `longTaskStarted`/`longTaskFinished`, so a consumer's long-task presentation no longer covers the viewer during the write and cannot be ended by a save completion.
- Define the save lifetime: the file holds the data captured at the request across `clearData()` and frame replacement, and destroying the engine waits for the active save without presenting a completion.
- Run the engine Save request on a single `GraphicsSaveCoordinator` worker after the dialog. Rendered conversion, format encode and staged file publication no longer block the GUI event loop, while a second Save is rejected before the dialog as busy and completion returns to the GUI thread.
- Keep the accepted save request and its shared source owners on the submitting thread until completion; bound the worker's native conversion team.
- Open Save from immutable frame/selection owners without converting the full-resolution 2D image before the dialog. GFD saves of the current frame no longer pay that rendered conversion, and rendered image formats convert only after a destination is selected.
- Keep the save snapshot on shared frame/resource ownership; only active payload overrides and the chosen geometry format materialize data.
- Show save progress and results in a non-modal in-view card instead of a modal message box. A second Save is refused inline before the dialog, a success reports through `qInfo` and dismisses the card automatically, and a failure stays with `Dismiss` and states that the existing file was not changed. Format-validation failures name the destination chosen in the dialog even though no file was published, scene-format results omit image-only megapixels, and the saving bar animates instead of reading as a full bar.

## v1.9.0 (2026-11-13)

- Give the latest waiting source the next conversion after the running tile, even during continuous pan/zoom requests. Discard old-source pending viewport work and hold further viewport conversion until source selection, which uses the current viewport; preserve monitor pacing and stale-result rejection.

- Finish the selected source tile conversion before applying the latest queued source payload, so continuous input cannot starve native/Range display. Reuse the existing latest-payload slot and monitor pacing, preserve stale revision rejection and raster/label atomicity, and wait for deferred conversion/paint before completion.

- Remove the unused analysis QImage adapter and exercise full-resolution/FirstFrame export through the production rendered export API.

- Reject completed native/Range tiles whose source revision has been replaced, including same-size input; preserve the prior raster/labels and existing bounded scheduler and FirstFrame policy.
- Keep invalid manual image-scalar bounds as local editor drafts so refresh, queue, units, color and 3D changes apply immediately with the last accepted scalar window.
- Export ordinary 2D image saves at full source resolution with the current scalar window and color view. Keep explicitly native 32-bit TIFF saves and numeric analysis independent of display mapping.
- Share frame validity and rejection diagnostics through an allocation-free rule evaluator, preserving public validation and diagnostic text.

- Report `RangeFrame::rangeBits` as significant sample precision instead of the storage container width. Depth PNG uses a valid grayscale `sBIT` when present and otherwise the 8/16-bit container width; PGM uses the bits required by `maxval` (12 for 4095). Stored sample codes and source bit alignment are unchanged, so an `sBIT` left shift is not undone.

- Treat `MeasurementFieldDescriptor::bitsPerSample` as representation metadata only for calibrated or unit-bearing fields in analysis comparison and plot-refresh identity. Results with the same converted field but different declared precision remain comparable, and a bits-only metadata refresh preserves plot interaction state. Native/decoded code fields keep the precision in their identity because it defines their code scale.

- Show Bayer pixel-cell labels as raw CFA codes with explicit R/G/B channels, sharing the hover decoder for all supported phases, bit depths and packed/word-aligned storage. Keep labels tied to the accepted raster and the existing 40 logical-pixel minimum cell size.

- Report No 3D frame when scalar Surface construction leaves no triangle cells, including allocation failure, all-nonfinite input and isolated finite samples; restore the pixel/value dimension summary when normal geometry returns.

- Recover from scalar Image Surface allocation/geometry-size failures by discarding derived geometry without replacement allocations and logging a not-rendered diagnostic; preserve source storage and later normal rendering. Check VTK array allocation results before filling buffers.
- Keep the existing Range Surface OpenMP threshold in a lambda-local condition so MSVC can compile the shared-worker topology fill.

- Add a private continuous native ingress workload for 60 Hz Mono8 input mixed with an owned 2 GiB-plus frame, recording GUI dispatch/apply latency, exclusive pending bounds and terminal accounting without changing runtime policy.

- Remove the fixed 4,194,304-sample scalar Image Surface eligibility limit. Valid supported scalar images retain full-resolution double-precision geometry, finite-only triangles and original sample/picking identities; construction remains synchronous and storage scales with the source grid.

- Prepare organized range Surface geometry and color ranges off the GUI thread on the existing single derived worker shared with PointCloud. Keep the previous geometry visible, discard stale results and cancel invalidated work cooperatively. Bind exact prepared arrays to VTK on the GUI thread, reuse unchanged topology, and defer Strict completion until the derived render. Direct mesh and scalar-image Surface construction remain synchronous.

- Reduce exact Surface/PointCloud connectivity storage with 32-bit indices when representable and 64-bit indices otherwise, filling final VTK arrays without legacy mesh or duplicate cloud-index staging. Preserve all points, triangles, scalar values and picking identities. Cancel invalidated range-to-cloud CPU builds cooperatively on clear, mode/payload changes and shutdown; ordinary latest-pending admission is unchanged.

- Convert Range2D through viewport-sized tiles on the existing serialized worker, preserving whole-source color ranges, masks, raw labels and exact full-resolution export. Read height/raw channels without full-grid float copies; cache automatic ranges per immutable source revision and cancel invalidated scans cooperatively.

- Make the per-frame presentation ceiling opt-in: `hardFrameCeiling = 0` means unlimited by default. The Settings panel exposes Unlimited; an explicit nonzero ceiling must remain at or above the pending byte cap. Queue, epoch and completion policies are unchanged.
- Reduce Projection temporary storage from one record per source pixel to axis accumulators, preserving source traversal, sample counts and values. Analysis snapshots share immutable range sources; caller-owned mutable ranges still require an owned copy.

- File decoders no longer apply fixed size caps. PGM/PNM, PNG depth and TIFF inputs prove declared dimensions against file content before allocating: P5 payloads and TIFF uncompressed strips/tiles must be present in the file, P2 needs at least two bytes per sample, and compressed PNG/TIFF data cannot declare more than its codec's maximum expansion of the stored bytes. TIFF strips/tiles must lie inside the file and the stored bytes of all pages together cannot exceed it, so page count is bounded by file size. The former 512 MiB TIFF decode and 1024-page limits are removed. Headers declaring more samples than the stored bytes can produce fail with `DecodeFailed` instead of attempting the allocation; only codecs with a proven expansion bound are accepted: TIFF supports no compression, LZW, Deflate and PackBits and now rejects CCITT, JPEG, ZSTD, LZMA and other codecs, and depth PNG accepts 8/16-bit grayscale only (1/2/4-bit gray is rejected; 12-bit data in a 16-bit container is unchanged). Allocation remains proportional to the stored bytes within documented per-codec factors. TIFF pages decoded through the RGBA path (including 1-bit bilevel) now convert in place, halving their peak from 8 to 4 bytes per pixel; memory exhaustion on genuine large inputs is reported as `DecodeFailed` where the platform throws `std::bad_alloc`. 16-bit P5 indexing no longer narrows to `int`, and PGM decoding no longer keeps a `double` copy of every sample.
- `GraphicsPresentationConfig` exposes its accepted bounds as `kMinimumPendingFrames`/`kMaximumPendingFrames` (1..10) and `kMinimumPendingBytes`/`kMaximumPendingBytes` (64 MiB..16 GiB). `isValid()` and the Settings › General frame queue spin boxes use these constants; the bounds are unchanged.
- `setFrame()` reports `GraphicsSubmitStatus::UnregisteredSource` for a frame whose source is not registered; it returned `ShuttingDown`, so consumers could not tell an unregistered source from engine shutdown. The `unregisteredSource` counter is unchanged.
- A worker waiting for an Ordered FIFO credit now re-evaluates when the configured policy changes to LatestOnly: it returns its ticket and is admitted to its source slot under the new epoch instead of waiting for the GUI to drain the FIFO.
- A LatestOnly frame above the pending byte cap that cannot be admitted exclusively is reported `Oversize` (it was `RejectedCapacity`), matching Ordered.
- Explicit `submitPresentation(..., LatestOnly)` now counts its frames in the byte ledger and obeys the byte cap, exclusive above-cap admission and hard ceiling; it previously bypassed byte accounting.
- `GraphicsPresentationConfigState::effectiveDepthForLastFrame` reports 1 when the last frame exceeds the pending byte cap but not the hard ceiling (such a frame is admitted alone), and 0 only above the ceiling or before the first frame. It previously reported 0 for every frame above the pending cap. `worstCaseRetainedBytes` counts the exclusive frame itself as pending (`3 x lastFrameBytes` in that band instead of `cap + 2 x lastFrameBytes`). Both readbacks use the new public `graphicsFrameAdmissionBand()`, `graphicsEffectiveDepth()` and `graphicsWorstCaseRetainedBytes()` helpers.
- Lower the settings panel numeric-field floor from 112 px to 80 px so the Color page fits the 288 px minimum panel width without horizontal scrolling on native macOS plain-Qt styling; fields still grow at normal widths.
- Add a Display frame queue section to Settings › General for the presentation policy, max pending frames, max pending bytes and hard frame ceiling, with an effective depth / worst-case retained line and Pending/Effective status from `presentationConfigState()`. Typing a byte cap previews whether the last frame size is admitted normally, admitted alone (above the pending cap, up to the ceiling) or rejected as oversize (above the ceiling). Diagnostics adds rejection, byte, age and admission-wait counters plus a Per source table. Both diagnostics tables set `tableRole="diagnostics"` for consumer themes.
- Replace both `setFrame` overloads with the single `GraphicsSubmitResult setFrame(GraphicsFrame, GraphicsSubmitOptions = {})` ingress. It applies the configured `GraphicsDisplayOptions::presentation` policy and capacity, applies a GUI call before return unless the view is paused or a Strict frame is queued (the frame then waits behind that fence), returns after admission for workers, and exposes `presentationConfigState()` for any-thread readback. Add presentation policy/capacity/byte-limit fields to `GraphicsDisplayOptions`; an invalid config keeps the previous one and does not emit applied settings.
- Add a private W8 performance workload for 13376×9528 BayerRG8 (127,446,528 B/frame) at Fit and 100% native-tile stages, with a Mono8 control; this is synthetic CPU/presentation evidence, not physical acquisition or GPU-swap FPS.
- Raise the presentation ingress defaults to two pending FIFO frames and a 1 GiB soft pending-byte cap (no per-frame ceiling by default). Admission counts shared image storage once, keeps the previous pending frame when a replacement would exceed the cap, and drains older policy epochs before applying new ones.
- Add a full-frame Bayer8 to RGB888 Fit conversion fast path with the same bilinear result. It applies only to 8-bit Bayer, all-RGB channels, the full frame region and no presentation resize, checks stride and byte overflow before allocation, and falls back to the general path when the output allocation fails. Up to 384 MiB of free output buffers are retained for reuse.
- Add Debug-only bounded 2D image conversion and paint timing (`imageConversionCpuWall`) to the engine diagnostic snapshot; collection is disabled with Debug off.
- Preserve each Measure row's Live binding when other results or regions are closed; clear bindings on table close/clear and reject updates with stale row ownership.
- Add `compareAnalysisStatistics()` to AnalysisCore: compares two immutable analysis results and returns either typed mismatch reasons (mode, source kind, Range channel, source format, algorithm version, geometry, request, state, quantity/unit) or per-row after-minus-before statistics deltas with counts and units, read from the complete canonical statistics. Bin settings are compared only for Histogram results, as the bin planner reads them. Non-finite values report no delta.

- Open the Settings panel on the General tab every time. The active display mode no longer selects the Color, Surface, or Point Cloud tab when the panel opens or the first frame arrives.

- Keep toolbar, status bar, analysis panel, and multi-source controls hidden under viewport-only mode when the engine was still hidden at apply time (HMI tile detach), and restore source-control visibility when leaving viewport-only without a full layout rebuild.

- Invoke paired Live presentation callbacks exactly once after both the frame and analysis results are committed, preventing early or duplicate side outputs.

- Group Y titles and tick values into compact font-measured columns while retaining a balanced outer title inset of at least 18px, keep the common scale label 2px above the plot, and use four significant digits for axis-only values without changing inspection precision or live geometry stability.

- Keep plot geometry stable with a fixed Y tick gutter and scale row, show all six values for five grid divisions, and share a scientific multiplier across Y ticks and mean labels. Small ranges on a large baseline expose a shared offset; full inspection values retain precision.
- Add horizontal dashed Inspect guides at finite sample values alongside existing vertical guides, including A/B references and multiple series.

- Emphasize X/Y axis titles with bold text while keeping tick labels unchanged and measuring the rotated Y title with the same bold font.

- Use borderless X/Y axis editor titles with text-only hover/open feedback, and align the rotated Y title with its hit region.

- Reverse the 2D Fit icon mapping: manual zoom uses `fit-on` outward corners and active Fit uses `fit-off` inward corners.

- Give the 2D Fit and multi-source layout toggles state artwork (`fit-on`/`fit-off`, `layout-tabs`/`layout-grid`) through `QIcon` Off/On states, so plain Qt shows the current state and a host theme can preview the other one.

- Expose shared layout and status-control roles through Qt properties, preserving plain-Qt operation and consumer-owned theme installation.

- Route VTK diagnostics to Qt warnings from `installDefaultSurfaceFormat()`, so OpenGL context failures during 3D view initialization are logged instead of opening VTK's interactive output window.
- Keep magnified native tiles at source resolution or below instead of allocating zoom/DPR-expanded rasters; nearest enlargement preserves source pixel boundaries. Verify converted and direct native formats at maximum zoom, including Bayer and both YCbCr422 layouts against full-frame and rendered-cell colors.
- Report the rejected settings field through public validators and engine logs, and emit applied-settings notifications only for accepted settings.

- Share viewer input limits and validation across display settings, render appearance, source-qualified color controls, zoom, camera adjustments and the existing Live cap. Invalid engine settings preserve the last accepted values; supported ranges, reversed Rainbow ramps and camera numerical guards remain intact.

- Extend manual Image2D/Range2D zoom to 102,400% so long values and units fit within anisotropic Range cells; consumer commands share the same limit.

- Share the Qt presentation target between runtime and isolated consumers without configuring rendering backends.

- Restore readable Line Profile coordinate editors with standard spin controls and style-derived sizes; stack endpoint groups in narrow panes.
- Show the final source path component in Measure targets while preserving the complete source-qualified target in tooltips, Live-control accessible names and internal identities.

- Preserve native dimensions by default when exporting supported images; downscaling requires an explicit limit. Retain the conversion-memory bound with an explicit error rather than silently resizing oversized originals.

- Cover every partially visible source pixel at viewport edges when zooming or panning native image tiles.
- Keep displayed pixel labels and the previous image visible until a replacement tile is ready, including resolution changes and Fit exit. Avoid double compositing overlapping transparent tiles, and preserve RGBA/BGRA alpha during native conversion.
- Share the minimum pixel-label cell size between tile snapshot capture and painting so their visibility thresholds stay synchronized.

- Keep numeric Measure headers right-aligned before rows arrive and after clearing or toggling Live columns.

- Use consumer-supplied plot UI colors with plain Qt palette defaults, and align measurement numbers and headers for column comparison. Separate plot actions and legends in narrow panes.

- Align mono-window and plot range-editor margins and field spacing with the standard layout scale.

- Group graphics settings into General, Color, Surface, Point Cloud and Diagnostics categories while preserving direct application of existing options.

- Size Measure Live cells from the polished checkbox metrics so themed switches remain fully visible.
- Preserve the stored first-frame range preference when manual color mapping is round-tripped or renderer appearance is edited, so returning to automatic mapping retains the selected lock.
- Add a private native/offscreen presentation baseline harness with real GL validation, immediate GPU completion, Qt swap timing and deterministic geometry hashes. Runtime rendering and admission policies are unchanged.
- Publish one immutable analysis dataset for plots, Measure rows and queries; remove the duplicated compatibility/plot payload, legacy Statistics mode and migration adapters. Share source/mode dispatch, field identity, rectangle sampling and accepted row timestamps.
- Derive active scene state and renderer color snapshots from their single authorities. Direct renderer color edits now update global display color policy while preserving independent surface/point appearance.

- Derive imported file provenance consistently, including image frame IDs, while retaining TIFF page groups and stored range identities. Share checked TIFF field/scanline/finalization handling across decoded and native writers without changing source precision or compression choices.
- Share image and scene load-failure assembly while preserving decoder-specific error codes, diagnostics and format kinds.
- Share calibrated depth-frame construction between PGM/PNM and PNG import, preserving decoder row order, source bit width, raw values and invalid-sample behavior.
- Share load extensions, dialog patterns and decoder routing through one context-aware format definition. Keep general PNG input as images, explicit scene PNG/PGM/PNM input as depth, and TIFF input as native images; dialog groups now reflect general file routing.
- Resolve Save filters, format availability and writer dispatch from shared format definitions. Extensionless destinations honor the selected format, and explicit filename suffixes take precedence.
- Share image/scene save outcomes through GraphicsFileSaveResult, PLY serialization, default path handling and atomic staged-file publication. Decoded and native TIFF writers both preserve Unicode destination paths on Windows.
- Export sparse Surface3D ranges without triangles as VTP point clouds, matching the available Save option and preserving coordinates, RGB and auxiliary fields. Reject geometry exports without valid points.
- Keep range-only PLY exports as point clouds in 2D/default modes and retain point-cloud fallback for sparse Surface3D ranges without triangles. Explicit PointCloud3D selection still takes precedence over a mesh.
- Provide system fonts for Windows offscreen tests when no explicit font directory is set at CMake configure time, keeping layout metrics consistent with real fonts.
- Clarify that BT.601 Gray is an analysis field; image display keeps its source color model. Remove the unreachable Gray display branch and unused external-polydata render entrypoints while retaining exact scalar-image values and color-policy changes.
- Unify image analysis and export policies: BT.601 Gray across decoded 8/16/float and native sources, image-aware PNM capability, shared mono width resolution, finite range scans, and PLY/VTP geometry selection in 3D modes while retaining PLY range-export fallback.
- Share 3D scalar, height and pick helpers between Surface3D and PointCloud3D; remove unreachable standalone geometry loading and duplicated 2D conversion policy while preserving range and presentation behavior.
- Merge nested display updates, including resource-selection chrome, before applying backend inputs and publishing mode changes. Suspend hidden 2D conversion while preserving current export/source data and named-source Surface cadence.
- Apply settings as one snapshot, skip unchanged render policies, and preserve FirstFrame ranges across unrelated appearance changes.

- Share surface input resolution between mode availability and rendering; retain selected image surfaces across named-source frames, source switches, and temporary format fallbacks.

- Sample native Bayer interpolation test pixels in source coordinates so HiDPI tile raster scaling preserves CFA phase assertions.

- Expose the display-mode menu as EngineModeMenu so consumer themes can retain mode icons without radio indicators.
- Use the shared icon/ artwork for Inspect, Interval Compare, Clear, Range, PointCloud and Grid view.

- Use the Resources `icon/` glyphs for Open, Save, Analysis, Settings, zoom, 1:1, Fit, and 3D view reset.
- Use the Resources outline close glyph for graphics settings, and the rounded glyph while that button is hovered.
- Use the Resources chevrons for 3D rotate left, right, up, and down.
- Use the image-view glyph for Image mode and the orthogonal glyph for Surface mode.

- Make the Fit resize-burst regression independent of runner speed by delivering the burst in one event-loop turn, including cancellation before timer delivery.

- Coalesce Fit viewport growth for 50 ms and share preview conversion across resize, native-tile exit and scalar settings while preserving mono/color state.

- Rebuild a native image's Fit preview when its viewport grows, preserving source pixels and color settings after loading before layout completion.

- Move repeated color, range and delivery-counter explanations into settings tooltips while retaining controls, units and counters.

- Group graphics settings categories consistently using semantic section/form roles and expandable rendering controls.
- Present delivery diagnostics in a read-only Counter/Value table with right-aligned exact integer counters and a Reset counters action using the existing engine command.

- Consolidate PLY point-cloud detection, VTK scalar mapping and geometry setters, presentation-completion batches, and rendering/Measure UI construction while preserving source ownership, range policies and interaction behavior.
- Remove module compiler warnings caused by shadowed widget members, an unused channel flag and test conversions.

- Export an installable, renderer-independent GraphicsEngine::Contracts package with its explicit public header closure.

## v1.8.0 (2026-10-13)

- Add a private 2 MP/12 MP scene lifecycle workload using public diagnostic snapshots, independent source-byte checks, geometry readiness and replacement/Clear validation; report CPU payload checkpoints without private renderer access or GPU/transient-peak claims.

- Expose binary-device native frame encoding and owned decoding with the same format as scene files; validate readable device bounds before allocating payload storage.
- Avoid extra native-image staging copies during frame encoding/decoding; decoded image blobs retain independent owned storage.
- Support caller-owned binary image views that retain the backing storage lease; copy unaligned typed samples into aligned owned storage while preserving native frame contracts.
- Allow a consumer to resolve encoded image spans to separately owned aligned storage without copying pixels; retain native metadata and normal file decoding behavior.
- Keep LatestOnly replacement, a hidden presentation target, and a superseded derived point-cloud build in presentation counters instead of per-frame operational logs. Failure warnings still include the frame and validation reason.

- Expose stable source-qualified Live plot/Measure binding observations and an exact binding command shared by GUI controls; preserve immutable result identities and reject removed or unavailable bindings. Expose the existing detailed-capture switch alongside diagnostic snapshots.

- Show automatic pixel grids at 8 logical viewport pixels per cell and compact source values at 40 pixels when text fits. Read native Mono8/16/32/float and RGB/BGR(A) codes independently of display mapping, show Range fields in the selected unit, and suppress labels while a displayed native tile belongs to an older source revision.
- Keep pixel-value labels readable on transparent image cells by choosing contrast from the displayed alpha composite.
- Publish newly created Rectangle ROI geometry once after committing its requested dimensions and rotation; clear active resource identity with the scene; reject invalid public VTK geometry inputs without throwing or altering the scene; bound ROI drag-release indices.

- Build shared libraries on Linux with position-independent analysis/TIFF archives and preserve 64-bit scene metadata serialization across LP64 platforms. Verify Histogram reductions on GCC x86-64.

- Route image updates beside retained range/geometry sources through asynchronous Live analysis, preserving generations and pending analysis state for unaffected sources.

- Preserve a worker Strict frame through its own paint/render before applying a later GUI Ordered submission. Defer through the existing bounded FIFO, reject full-slot GUI admissions without blocking, and cancel deferred work safely on clear or shutdown.

- Pace streaming frame presentation with Live analysis cost: calculate on one bounded worker, commit image and results together, and leave measured UI slack before the next frame. Keep latest-source coalescing and Strict/Ordered backpressure; make the Hz cap optional (adaptive only by default). Expose separate calculation, GUI update and complete-cycle diagnostics.

- Expose the optional analysis-highlighted ROI as a copied lifetime-qualified record, separate from pointer hover. Clear previous source highlights when the analysis target changes or is cleared in Grid views.

- Keep immutable captured-frame and result APIs coherent with source-qualified Live analysis, optional diagnostics, and scalar Image Surface presentation.
- Provide bounded full-image/axis-aligned source-pixel previews for common unpacked images through the native conversion authority, preserving original measurement data and refusing unsupported formats explicitly.
- Share automatic/manual plot Y-range commands with consumer APIs and expose effective displayed bounds; Fit retains manual Y policy without altering measurements.
- Share linked request recalculation between consumers and Histogram controls, preserving original measurements and refusing changed input/resource generations.
- Present retained analysis results without recalculation, close their exact views/Measure rows, or remove one result; deduplicate presentation and suppress cancelled queued callbacks.
- Keep aggregate producer metadata unknown while preserving original source-root metadata.
- Expose copied plot Inspect/A/B/interval selections and Projection axes through the same picking, mode, axis and clear commands used by GUI controls; return typed point/interval readouts and keep measurements immutable.
- Analyze explicitly captured native frame resources without changing the active scene; retain opaque input/resource provenance and use captured Range units independently of view settings; leave ambiguous aggregate-image producer identities unknown.
- Expose accepted-source analysis requests, immutable result queries and explicit Results clearing independently of panel visibility; GUI requests share the same calculation path.
- Advance named image-source measurement generations on accepted replacement and carry unambiguous producer frame identity into image analysis results.
- Store 2D ROI geometry separately from scene items, with copied repository-lifetime identities and observed geometry/name revisions. Preserve source-local numeric analysis identities and interaction behavior; removed geometry leases cannot restore an old ROI.
- Qualify copied ROI command results with their explicit active 2D page, consistently with ROI inventory queries.

- Expose a GUI-thread shared immutable current-frame root that survives scene replacement and engine destruction without copying geometry payloads.
- Add Qt-free overflow-safe declared storage accounting for explicit consumer snapshot admission, including buffer capacities and readable image bytes.
- Expose registered source topology and shared immutable last-accepted source roots with source-local resource identity; inactive-source queries preserve existing presentation admission and hidden-view behavior.
- Reuse unshared source payload capacities on replacement while preserving captured snapshots and issuing fresh root identities.
- Expose copied view selection, scene-derived mode/channel availability and current 2D layout/zoom state without retaining payloads.
- Expose populated 2D page order and kind, with page selection and available Tabs/Grid commands through the existing backend paths.
- Include a copied shared display-options value in view state for coherent settings observation.
- Include copied surface and point-cloud render options in view state without retaining scene payloads.
- Expose the actual populated image page's copied color view and control availability, separately from Range and 3D settings.
- Synchronize color-menu channel checks and Mono sliders after external or wheel changes while preserving live menu widgets.
- Expose copied populated 2D viewport and 3D render-camera state, with bounded zoom/fit/rotation/dolly commands through existing widget paths.
- Add source-bounded manual 2D centering and validated complete render-camera assignment, preserving source geometry and Reset orientation.
- Reject camera expansion/contraction before overflow or loss of focal-point separation, including existing toolbar camera commands.
- Apply zoom to parallel projection scale while preserving camera position; perspective zoom retains its existing dolly behavior.
- Expose copied row-major 2D source/viewport transforms, viewport extent and DPI separately from source payloads; invalid transforms are explicitly unavailable.
- Ignore nonfinite pixel aspect ratios before changing the view transform.
- Add a private source-cache workload for image-only and mixed image/range replacement latency and allocation checks.
- Discard omitted Range and 3D scene data when replacing a mixed source with image-only preview or re-registering sources; old immutable snapshots remain valid.

## v1.7.0 (2026-10-08)

- Load every TIFF page atomically as a native image resource, preserving uint32,
  int32, float32, NaN/infinity, endian/layout/orientation and Unicode paths.
- Add generic Mono32Signed/Mono32Float formats. Keep wide scalar display windows
  separate from exact source hover, statistics, and histogram values; share
  automatic/fixed window controls with consumer APIs.
- Export selected wide scalar images to atomic native TIFF without quantization;
  reject unsupported output formats and preserve whole frames through `.gfd`.

- Display unpacked Mono8, Mono16, uint32, int32, and float32 images as pixel-grid
  surfaces with double-precision raw values. Omit non-finite points and touching
  triangles, retain image tabs and resource identity, and report pixel/value picks.
  This display mode creates no RangeFrame or calibrated Point Cloud. Geometry is
  limited to 4,194,304 samples; other formats remain available in Image2D.

- Replace the environment-only per-30-frame VTK profile log with consumer-controlled
  bounded diagnostics.
- Add consumer-controlled optional GUI-thread diagnostics for bounded frame-apply
  and VTK CPU-render timing and sampled retained CPU buffer spans. Union payload
  aliases, report vector capacity separately, and keep detailed probes disabled
  by default. Exclude GPU memory, staging, allocator metadata and transient peaks.

- Report settings-panel display-option applications through a GUI-thread signal
  so consumers can persist consumer-owned preferences without coupling the module
  to application settings storage.

- Add engine-owned source-qualified Static/Live analysis bindings. Put the
  opt-in plot switch in the existing graph action overlay and add an opt-in Live
  checkbox for each flattened Measure row. Refresh current accepted native
  payloads and ROI geometry in place without appending per-frame history; keep
  the default analysis layout and existing ingress policy. Keep Live Measure
  value columns readable as values grow and disconnect plot lifetime callbacks
  before engine child teardown.
- Render Projection X/Y selectors as native plot action buttons inside the shared
  graph-control overlay, and use an Arrow cursor over them and Static/Live controls.
- Preserve zoom, Projection axis, Inspect references, and interval selections
  on same-domain plot refreshes. Keep zoom and Manual Y through temporary
  all-invalid Histogram frames when field metadata confirms the same domain;
  reset selections when the Histogram field or domain changes.

- Make monitor-refresh pacing optional for 2D image/range presentation, enabled
  by default. Apply changes immediately without changing acquisition, ingress
  policy, or vsync; expose settings readback and live ingress diagnostics.
- Render a single supported display mode as a non-interactive status label and
  hide unavailable mode actions from construction through source changes.
- Give the Histogram X-axis bin editor the same hover panel as the Y-axis control.
- Add overload/shutdown, retained-result, preinitialized-3D-child, and 12 MP
  stable-topology storage regression coverage.
- Export/import Qt widget and controller metadata explicitly so Windows shared
  consumers can use typed connections, QSignalSpy and findChild safely.

- Add opt-in diagnostics for display settings and analysis tools, including request geometry, source provenance, calculation timing, Measure statistics, and explicit failure states.

- Retain per-image color and Mono bit-window settings across tab switches, frame updates, and layout changes.

- Refit Reset View to current 3D bounds while restoring the initial orientation after calibration or geometry changes.

- Add opt-in Surface diagnostics for actual mesh/actor bounds, actor scale and camera state without modifying geometry or display scaling.

- Separate image channel pages from range display modes and preserve explicit 3D mode choices during resource refresh.

- Log every rejected, skipped, coalesced, stale and cancelled presentation with its reason and frame/source identity, including derived point-cloud discards. Expose Qt-free GraphicsFrame validation reasons and preserve range-registration targets when qualifying multi-source resource IDs.

- Accept mixed image, range, point-cloud and surface frames through source-aware presentation. Retain each source's latest complete revision, isolate resource identities across sources, and preserve registration order through view transitions.

- Keep 2D ROI ids unique for the life of a view. `Clear ROIs` no longer restarts numbering at 1, so a new ROI cannot pick up the retained results or result tabs of an earlier ROI with the same number.
- Keep organized 3D picks on the same row and column when frame dimensions change. Cropped samples hide their marker and restore it when they return.
- Pin Range2D FirstFrame colors only after a valid scalar range arrives, so empty or invalid startup frames cannot freeze the fallback range.
- Honor independent Intensity and Confidence masks in range-derived point-cloud colors. Invalid auxiliary values use the NaN color and stay outside automatic ranges while valid geometry remains visible.
- Keep native tile completion pending through GUI acceptance and callbacks, so a tile requested from a completion callback is shown before the scheduler reports idle.
- Keep finite histogram boundaries and sample counts when a requested bin width overflows the alignment quotient; constant RangeFrame values retain a visible window when the width is smaller than their representable spacing.
- Compute plot series means, interval summaries, and the Y-clipped indicator once per data change instead of on every paint and pointer move. Plots look and read the same.
- Add `GraphicsImagePixelFormatInfo` and `graphicsImagePixelFormatInfo()` to `GraphicsImage.h`: one constexpr table with each pixel format's name, family, component bits and count, component order, alpha, CFA phase, and whether its rows are a direct QImage view. `GraphicsImageValidation::packedBitsPerPixel()` and `requiresEvenWidth()` read it; their results are unchanged.
- Build image and RangeFrame histograms with one bin planner. Bin edges, counts, and flags are unchanged.
- Split native image conversion, hover readouts, and native tile scheduling out of `ImageViewBackend` into internal units. Display, hover text, and tile behavior are unchanged.
- Add Point Cloud > Recenter coordinates (`PointCloudRenderOptions::recenterCoordinates`, off by default). When on, point coordinates are recentered and rescaled before GPU upload (VTK vertex-buffer shift/scale), so a cloud far from the origin no longer jitters when the camera moves. The switch applies at the next render, also to a cloud that is not updating, and switching it off restores the direct upload. Each uploaded frame then costs a bounds scan and a coordinate conversion on the GUI thread: on macOS arm64, a live 12 MP cloud takes about 40??0 ms longer per frame. Surface3D always recenters. `GraphicsEngineLiveHarness` adds an "Offset-origin point cloud" scenario to check it.
- Document the public engine, view-widget, backend, chrome, and scene-type headers in English Doxygen, including every `GraphicsImage` field. `GraphicsImage::bitsPerPixel` is informational metadata; it is neither validated nor used for decoding.
- With Apple Clang, keep `OpenMP_CXX_FLAGS`, `OpenMP_CXX_LIB_NAMES`, and `OpenMP_libomp_LIBRARY` values that the caller passed or a previous configure cached. The Homebrew libomp hints now fill in only entries that are unset or NOTFOUND instead of overwriting them on every configure.
- Analyze float QImage data from the stored components instead of through `QColor`, which rounded values inside [0, 1] to 16-bit steps and turned values above 65504 into infinity. Gray on a float image is the weighted component mean at component precision. A float histogram keeps the declared [0, 1] bins only when every finite sample lies inside them; otherwise it bins the observed finite range, and `AnalysisSeries::hasObservedDomain`/`PlotDatasetSeries::hasObservedDomain` mark such bins (range histograms always set it). The histogram settings summary shows the domain. NaN and infinite samples count as invalid observations (statistics `total` minus `count`, and the result's invalid sample count) instead of disappearing, and an ROI without a finite sample still reports its statistics row.

- Keep the VTK widget regression suite linkable with MSVC by preserving private-member access in test declarations.

- Stop copying the active range, point-cloud, and surface payloads on every frame. The engine now holds the current frame through shared ownership, and both the scene mirrors and the per-source 2D views alias that frame's resources, so each view keeps its payload alive until it is replaced. `GraphicsSceneState::rangeFrame` is now a `std::shared_ptr<const RangeFrame>`, and `MultiSourceImageBackend` accepts shared range frames.
- Demosaic Bayer images per CFA phase (bilinear) at a presentation scale of 0.5 or more, including native tiles, which read a margin so adjacent tiles meet without a seam; downsampled views keep the 2x2 cell demosaic. Odd-width and odd-height edges no longer borrow a color from another channel in either mode. Bayer hover now reports the raw CFA code and its color before the displayed RGB (`X Y | Raw R 1234 | RGB r g b`). On macOS arm64, 4K BayerRG12 tiles at 100% and 200% stay within noise of the 2x2 path (about 2.1 ms p95).
- Improve 3D camera continuity. A Surface3D/PointCloud3D switch keeps an orthographic view hint instead of forcing perspective. Live frames that move the geometry refit the near and far clipping planes at the next render without moving the camera. A range-derived point cloud uses its range resource's initial view.
- Build the range-derived point cloud off the GUI thread. One build runs at a time with one pending slot (latest wins); the previous cloud stays visible until the newest result is ready, and superseded or cleared builds are dropped. In PointCloud3D, a Strict producer and `whenPresentationFinished()` complete only after the derived cloud is rendered. "Building point cloud..." now appears only while no derived cloud is shown.
- Record platform metadata in `GraphicsEnginePerfTests` reports (compiler, OpenMP spec and loaded runtime, CPU model, core classes, thread QoS, OpenMP environment) and each run's worst iteration (`maxMs`). `compare_perf.py` warns when report platforms differ and can judge `--metric p99` or `--metric max`.
- Speed up Image2D color-layer and Mono-window views. RGB channel masks on RGB888, BGR888, and RGBA8888 sources, the 16-bit Mono window, and the other layer models run row-parallel into two alternating output buffers instead of allocating or detaching a full-frame image per frame, and the RGB, YUV, Grayscale, and Alpha layers use integer math instead of per-pixel `QColor`. Displayed colors are unchanged; a masked BGR888 view is now kept as BGR888 instead of ARGB32. On macOS arm64 at 3840 x 2160 and 100% zoom, p95 drops from about 6.2 ms to 0.6 ms for a Mono16 window, 6.2 ms to 1.1 ms for an RGB24 red-only view, and 36.8 ms to 1.1 ms for a BGR24 red-only view.
- Speed up Range2D color conversion. Rainbow colors come from a 4,096-entry lookup table, so a pixel may differ from `sampleRainbow()` by at most one 8-bit level per channel. The automatic range scan and Height conversion run row-parallel, and the converter alternates two output buffers so a retained result is no longer copied on the next frame. On macOS arm64, 12 MP conversion p95 drops from about 40.4 ms to about 6.7 ms.
- Derive point-cloud Height scalars once per frame and only while Height is the color source, removing up to two full-cloud passes per frame.
- Scan finite scalar ranges for Surface3D and PointCloud3D coloring with one shared branch-free loop. The previous branching scan changed speed by about 50% with unrelated code layout; the 12 MP `PointCloudRenderPath::setPointCloud` p95 on macOS arm64 is now about 6.9 ms under both layouts that measured 10.7 ms and 16.0 ms before.
- Keep a 3D pick on the picked data across live frames. On a surface or point cloud derived from a RangeFrame, the marker follows the same grid sample (row and column) and updates its Z; while that sample is invalid the pick stays and the marker is hidden. Other data re-resolves the nearest point to the original pick instead of the previous marker, so repeated updates no longer walk the marker along a moving surface. `RangeFrameGeometryBuilder::buildPointCloud()` can report per-row point starts, and `RangeFrame::physicalPointIsRenderable()` exposes the derived-cloud sample rule.
- Remove the doubled toolbar separator between Save and the 3D view controls in Surface3D and PointCloud3D.
- Show the input FPS in Range2D when the range resource has a non-empty ID. The status bar previously looked up Range2D samples under an empty key while frames were recorded under the resource ID.
- Rebuild organized surface topology when finite XYZ occupancy changes, including frames with an explicit validity mask. Reuse the occupancy buffer and remove unused height-range scans while retaining full-grid geometry and coloring.
- Build organized surface topology with row-parallel point and cell passes, scan occupancy in parallel, and fill Intensity/Confidence/RGB color buffers in parallel for grids of at least 65,536 samples. Point IDs and triangle order stay identical to the serial row-major build. On macOS arm64, a 12 MP topology change drops from about 300 ms to about 19 ms and a 12 MP stable-topology apply from about 34 ms to about 12 ms.
- Add the private Release-only `GraphicsEnginePerfTests` target (`GRAPHICSENGINE_BUILD_PERF_TESTS`, default off) with range, point-cloud, 4K image, concurrent, and ingress workloads, a JSON report, and `tests/perf/compare_perf.py` for baseline comparison.

## v1.6.0

- Fix a use-after-free after a multi-source view gained, removed, or retyped sources and range display settings changed or the pointer hovered a range source. Each source view now shares ownership of its displayed RangeFrame.
- Ignore a declared mono code width above 8 bits for Mono8, Mono32, and Binary images, which decode to 8-bit display data; this prevents an out-of-bounds read in the Mono window.
- Build float-image histograms on the declared `[0, 1]` domain instead of a doubled domain, and clamp out-of-domain values in floating point before selecting a bin.
- Exclude masked Intensity/Confidence samples from Surface3D coloring and automatic range, and draw masked or non-finite 3D scalars with the invalid-data color.
- Re-pin the point-cloud FirstFrame range after the view is cleared, and use only finite one-component external scalars for its range.
- Keep downsampled third-party range CSV samples on a uniform grid instead of appending an off-grid last row and column.
- Keep the current scene when an unsupported file is selected for loading.
- Write image and TIFF saves through a staged file and commit, so a failed save leaves an existing file unchanged.
- Reject truncated GraphicsFrame files before allocating buffers from their stored counts.
- Decide LatestOnly presentation re-posting under the ingress lock, removing a data race with producer threads.
- Present LatestOnly sources in the order they became pending, so a source that refills continuously can no longer starve other registered sources. A replaced frame keeps its source's position.
- Keep Ordered FIFO order for GUI-thread submissions: frames already queued by workers are applied first.
- Add `cancelled` and `skipped` to `GraphicsPresentationStats`. Pending frames dropped by clear, source re-registration, or shutdown count as `cancelled`; frames for a hidden view or a rejected payload count as `skipped` instead of `presented`; dropped frames are no longer miscounted as stale. Every admitted input now has exactly one recorded outcome.
- Route worker-thread `setFrame()` through Strict presentation ingress and worker-thread `clearData()` through `enqueuePresentationClear()`, replacing blocking queued calls that shutdown could not release. A worker `clearData()` now returns once the clear is scheduled.
- Remove the `enqueuePresentation()` and `submitPresentationAndWait()` wrappers; call `submitPresentation()` with `GraphicsPresentationPolicy::LatestOnly` or `Strict`.
- Make `GraphicsEngine` destruction wait for worker-thread presentation calls that already entered its ingress. Blocked Strict and Ordered producers are released and return `false` instead of locking a destroyed mutex; calls that start after destruction begins are rejected.
- Clear the 3D view instead of throwing when an invalid RangeFrame reaches the const 3D setter.
- Extend `GraphicsEngineLiveHarness` with review-verification scenarios for growing range sources, masked Surface3D fields, point-cloud restarts, declared mono widths, and LatestOnly source fairness.
- Add an explicit source registry and source-aware bounded presentation ingress; one source stays in the single view, multiple sources use Tabs, and an explicit Grid choice persists.
- Default multiple 2D resources to Tabs so only the selected source converts; preserve an explicit Grid choice across later frame revisions.
- Keep the pointer coordinate/value readout while a live source replaces frames: native tiled sources retain their hover provider instead of clearing it on every frame.
- Keep a stationary pointer readout across live frames. Unchanged source sets do not hide and reshow their pages, and a viewport Leave under a pointer that is still inside the view does not clear the readout.
- Add the manual `GraphicsEngineLiveHarness` window for selectable high-resolution direct, packed, wide, YCbCr, Bayer, and BiColor image streams plus a three-source 2D stream. A Playground checkout installs the shared Resources theme for that window only.
- Keep the last native tile visible while the next same-size live frame converts, preventing white-frame starvation and performance-status flicker under sequential high-resolution input.
- Report FPS for the active registered 2D source in single-source and tab layouts.
- Mark Fit downsampling of a native-tile source with an orange resolution border. Direct full-frame formats such as Mono8 keep the neutral border, because Fit only scales their view.
- Keep native tiles when a color view selects a channel subset. The tile conversion applies that view instead of converting the full frame.
- Zero a dropped RGB channel while the native tile is written, so a channel subset does not build a second image.
- Report native mono and binary source formats instead of the 8-bit QImage used for display conversion, while retaining an explicitly declared mono code depth for wider containers.
- Let the single native-tile conversion job use the available OpenMP worker pool instead of limiting it to two workers.
- Remove native-tile overscan and use one viewport-rectangle calculation for both tile requests and acceptance.
- Advance analysis revisions for every updated 2D resource, wait for every presented Grid backend before completing a frame, and emit canonical display-mode changes when source selection crosses image/range kinds.
- Preserve source backend instances across same-ID frame revisions, update only the active source in Tabs, and keep Grid conversion limited to visible source pages.
- Keep hover sampling at a bounded 10 Hz with a trailing update, classify QImage color models without scanning full RGB images, and decode native-tile hover values from one alignment-sized crop.
- Key native-tile reuse and pending replacement by generation, source, color view, mono window, crop, and presentation scale so a forced view change cannot strand an obsolete tile.
- Replace singular frame components with stable multi-resource image, range, point-cloud, and surface collections; keep active selection within the exact resource, its explicit registration edge, and its source group.
- Store complete resource collections in `.gfd` version 4 while leaf exports follow the active resource cohort.
- Align Line and Rectangle overlays with source pixel centers and boundaries, keep preview/final Rectangle geometry identical, and preserve screen-sized Line endpoint/body hit zones at high zoom.

## v1.5.0

- Treat PixelGrid RangeFrame X/Y as column/row indices: Surface3D uses that grid with physical Z, PointCloud/VTI/VTS stay on UniformPhysical or ExplicitXY, and `physicalXAt` ignores leftover `xScale`.
- Collapse RangeFrame XY/derive predicates, physical geometry conversion, and GraphicsFrame analysis admission into `RangeFrame`, `RangeFrameGeometryBuilder`, and `AnalysisSourceResolver`.
- Rename RangeFrame sample accessors to `physicalXAt`/`physicalYAt`/`physicalZAt` and move scene validity/derive queries onto `GraphicsSceneState`.
- Use physical Range2D hover, line-profile, and projection axes for ExplicitXY as well as UniformPhysical; pixel aspect still follows UniformPhysical `xScale`/`yScale` only.
- Record that GraphicsEngine is a GraphicsFrame viewer: display modes only choose presentation, and analysis tools measure the accepted frame.
- Admit Histogram/Measure/Profile from the accepted GraphicsFrame in Surface3D and PointCloud3D when a RangeFrame or GraphicsImage is present; keep explicit mesh/cloud analysis undefined.
- Remove the unused 2D `analysisSourceKind` wrappers after analysis admission moved to the accepted GraphicsFrame.
- Wait for one second of view-input samples before displaying FPS, including after an input pause longer than one second.

- Add a GUI-only named image-source preview path that exercises the existing Grid/Tab multi-source controls before live source-aware admission is implemented, with stable toolbar commands and pixel hover details from every visible Grid source or the active Tab source.
- Preserve the selected Save format when the filename extension is removed, including GraphicsFrame and image formats.
- Keep the Engine toolbar and status chrome stable during live frames so tool buttons are not rebuilt on every presented image.
- Order Engine Save by display mode: Image2D/Range2D default to PNG and other image writers with `.gfd` later; Surface3D/PointCloud3D default to `.gfd`, then PLY/VTP/VTI/VTS, then an optional screenshot.
- Rename the native GraphicsFrame container from PG3D/`.pg3d` to GraphicsFrame/`.gfd` (magic `GFRM`). The file is dimension-neutral and is not a Playground product format.
- Store `.gfd` version 3 as a native `GraphicsFrame` snapshot: exact `GraphicsImage` rows, no PNG companion, no saved display mode, and no Range-derived point-cloud or surface bake.
- Remove the unused `GraphicsFrameRequest::retainSurfaceMesh` keep flag.
- Add a shared callback lifetime gate and concurrent drain coverage for third-party GraphicsFrame adapters.
- Remove legacy direct image/range/point-cloud engine setters; complete GraphicsFrame is the sole live payload entry.
- Build the official libtiff v4.7.1 source automatically only when no usable `TIFF::TIFF` installation is available.
- Select the first available display mode in deterministic Image2D ??Range2D ??PointCloud3D ??Surface3D order when a replacement frame removes the current mode's source; do not derive PointCloud3D from a surface mesh.
- Add the Qt-free authoritative `GraphicsFrame` payload and frame-only live presentation contract; Range-derived 3D views remain renderer caches and are not written back into `GraphicsFrame`.
- Route file loads through `GraphicsFrameFileLoadResult` and isolate third-party range CSV compatibility under `engine/thirdparty`; `GraphicsEngine` no longer contains vendor-specific file branches.
- Add a Qt-owned `QImage` adapter that preserves supported native formats and padded row strides, plus explicit coordinate units for point clouds and surface meshes.
- Write and read `.gfd` version 3 only; older container versions and `.pg3d` files are rejected.
- Remove the legacy GraphicsScene3D snapshot/patch bridge; adapters, file loading, processing, and presentation now exchange GraphicsFrame only.
- Remove the unused named-source image API and QImage ingress; the GraphicsEngine public header is Qt-image-free and image input enters through GraphicsImage/GraphicsFrame.
- Validate adapter results centrally before they cross the GraphicsFrame publication boundary.
- Preserve stored surface topology when exporting PLY from mixed scenes.
- Add a PG3D (Playground 3D Format) scene save/load path with a format chooser and exact RangeFrame metadata and masks; add VTP geometry interchange plus VTI/VTS organized RangeFrame save/load, and export organized Surface3D RangeFrames as triangle PLY when requested. Engine Save of a loaded PLY/VTP/OBJ/STL copies RGB, Height, scalar fields, and a complete triangle list from the loaded source polydata without retaining duplicate point or cell arrays. VTI/VTS keep the source ValidMask (including an empty mask) and write invalid VTS samples as NaN; VTK XML writes commit through QSaveFile.
- Remove an unused image-state probe from the image presentation path without changing display-mode selection.
- Extend GraphicsFrame file tests across all 15 Image/Range/PointCloud/Surface component combinations.
- Exercise GraphicsEngine's Image, Range, PointCloud, Surface, and deterministic fallback display routes directly.
- Bind analysis requests and snapshots to the displayed payload kind, RangeFrame field, result field-descriptor IDs, and source generation so mixed image/RangeFrame scenes and frame patches cannot silently change the measured source during calculation or Histogram recalculation.
- Keep authoritative source valid/total counts for Projection results so axis summaries cannot replace or double-count the contributing observations.
- Label Projection Inspect and Delta values as `Y (Mean)` and center their annotations on the sampled marker while keeping them inside the plot.
- Keep all-zero native Mono8/16/32 and decoded float histograms Ready, and surface validity/null-rule diagnostics with exact `0 / N` accounting for invalid-only RangeFrame analyses.
- Preserve RGB component fields for gray-valued RGB and palette-backed Indexed8 images, and honor the selected Y/Cb/Cr mask when analyzing native YCbCr 4:2:2 payloads.
- Measure decoded alpha-only images through the `Alpha value` field instead of falling back to a red component.
- Keep unused decoded CMYK/HSL/HSV/YUV, Bayer/BiColor decoded fields, and Mono64 outside the approved measurement matrix until a producer contract defines their semantics and precision.
- Add mixed Image2D/Range2D integration coverage proving analysis snapshots follow the displayed payload, and reject Histogram recalculation after its source frame or measured field changes.
- Center exact integer Histogram bins on their source codes with `k - 0.5 <= X < k + 0.5` edges, use integral bin counts as the plot/query authority, and label source count, bin count, and mean bin count as distinct metrics.
- Retain Projection bins with zero valid support as explicit NaN gaps and carry per-bin valid/total source counts through analysis and typed plot datasets.
- Preserve independent Inspect and Interval Compare selections when switching Projection axes, and retain Histogram selections when a linked bin-setting recalculation refreshes the same view.
- Show exact integer Histogram bins as source-code values (`Bin: k`), reserve edge inequalities for aggregate bins, and route every linked bin-setting edit through the currently represented result ID so repeated edits refresh one tab.
- Align the comparison Readout with the shared right edge and panel treatment of the profiling action set for Histogram, Projection, and Line Profile, placing the Projection X/Y selector immediately to its left without an internal separator.
- Reject unsupported Polygon, Ellipse, and mismatched operation/ROI geometry instead of sampling them as rectangles; publish explicit errors for standalone PointCloud/SurfaceMesh analysis and provide an explicit Cancelled terminal-result factory.
- Add nanometer as an explicit measurement display unit alongside Automatic, millimeter, and micrometer.
- Propagate producer-defined measurement field names, domains, declared units, and source bit depth through image, RangeFrame, and adapter-backed analysis inputs without treating `native` as a unit.
- Analyze known native image payload layouts directly so packed, wide, Bayer, BiColor, YCbCr, and component samples retain their source values and metadata instead of using display-converted pixels; untyped Raw payloads remain decoder-gated.
- Attach one combined Inspect X/Y annotation to each data marker with A/B in a separate leading identity column and aligned X/Y rows, shorten plot labels to `X`, `Y`, and `Y (Mean)` with declared units such as `X (px)` and optional series qualifiers such as `Y [Red]`, keep a clicked A reference while B follows the pointer, restore comparison-only point `Delta (B - A)` output in the upper-right Readout, combine each Interval Compare X range and all series Y means into the same two-column A/B band layout, and reserve the Readout for comparison-only interval deltas.
- Anchor exact Histogram inspection guides and markers at the center of the containing bin instead of its first/left-edge sample coordinate.
- Standardize Histogram labels and exact accounting: `Pixel count` for exact image samples, `Sample count` for RangeFrame samples, plus explicit `Bin count` and `Mean bin count` interval metrics.
- Mark non-finite-only analysis output as visible `Empty` results and report invalid samples in the `Valid / Total samples` status accounting.
- Keep long axis endpoint values inside the plot by edge-aligning X minimum/maximum labels and Y maximum/minimum labels.
- Make interval boundaries explicit in annotations (`a ??x < b` for authoritative Histogram bins and `a ??x ??b` for inclusive sampled ranges), rename compact mean fields to `Y (Mean)`, and format comparison Readouts as one labeled metric per line instead of pipe-packed text.

- ROI creation is now selection-only: Measure no longer runs implicitly, `Clear ROIs` does not touch retained results, and `Clear Results` is an explicit separate command; deleting an ROI no longer removes prior measurement records.
- Added the user-facing `Measure` operation and shared Measure result tab; legacy Statistics requests remain accepted only at the compatibility boundary while the exact metrology result inventory is migrated.
- Histogram interval summaries now use `Sample count`, `Share`, `Bin count`, and `Mean bin count`; bin metrics remain distinct from the source-field mean and preserve zero-count and flat-field cases.
- Measure result rows now use one continuous single-line row surface with fixed height and elided text instead of separate rounded cell surfaces.
- Added an analysis-core result seam with request-time image/range snapshots, source-generation provenance, explicit Ready/Empty/Error/Cancelled states, immutable result storage, and visible status tabs for non-ready results; line-profile edits now publish a new result instead of mutating an existing plot.
- Range comparison now shows explicit interval endpoints, span, plotted sample/bin count, and offscreen state instead of presenting a hidden interval as a visible `distance`; Histogram comparisons report selected Samples, Share, and Bins.
- Histogram count axes and direct point annotations now render integral counts without misleading decimal padding, and manually bounded plots display a `Y clipped` warning whenever finite data lies outside the visible range.
- Histogram bin construction now distinguishes per-component bit depth from packed pixel width: bounded integer fields use source-code bins, wide integer fields preserve source values with observed-domain exact or explicitly aggregate bins, and decoded 16-bit color components remain measurable without narrowing to 8-bit values.
- Changing Histogram bin mode, width, or count from the X-axis editor now refreshes the visible linked plot in place; the immutable recalculated result remains retained without opening a duplicate tab.
- Statistics now use a stable Welford population-variance accumulator with 64-bit sample counts; table headers identify `Mean` and `Population StdDev` explicitly.
- Image analysis requests now capture the active color-layer model and channel mask at request time, including later Line Profile coordinate edits.
- Range comparison profile values now retain at least four decimal places of precision when needed, preserve higher precision for small magnitudes, and omit unnecessary trailing places.
- Each profile request now creates an independent result tab; titles use `<function> (<region>)` and duplicate requests use `- 2`, `- 3`, and later suffixes.
- Replaced native plot tooltips with direct data annotations and a comparison-only in-plot Readout.

## v1.4.0

- Made libtiff a required GraphicsEngine build dependency so 8/16-bit TIFF input and lossless TIFF output cannot be silently disabled.
- Statistics results are now retained in output order as new rows with their local result time; left-click and right-click target the full output row, right-clicking a row provides Delete for that row, and Clear removes all retained entries.
- Exposed completed native-tile presentation state to the status chrome so consumers can distinguish the active tiled path from Fit and full-image presentation without introducing a mode toggle.
- Added deterministic offscreen coverage for source-qualified analysis tabs and statistics entries with equal region IDs, plus complete GraphicsFrame replacement coverage that clears omitted resources atomically.
- Made Graphics Settings form controls expand into the available panel width when no camera data is present.
- Enabled the 2D Save action immediately when `setImage()` accepts a displayable QImage or native image, including deferred presentation paths.
- Routed 2D save result messages through a host presenter, retaining a plain Qt fallback for standalone module use.
- Added explicit titles to themed save success and failure messages.
- Implemented full-resolution 2D image saving with explicit PNG, TIFF, BMP, JPEG, portable-map, and runtime-available WebP/GIF writers; TIFF uses the required libtiff dependency and missing file extensions default to PNG.
- Removed repetitive ImageViewBackend informational logs from normal image presentation transitions.
- Restored Qt's default dirty-region padding for 2D cosmetic Line and Rectangle overlays while retaining minimal viewport updates, preventing prior edge pixels from remaining visible after movement.

## v1.3.0

- Replaced the Range comparison native tooltip with a fixed in-plot A/B summary panel; the panel shares the action group's right edge, separates A/B/Delta groups with readable spacing, preserves a decimal place for large Delta values, and hovering a selected range now emphasizes only that range and its matching summary rows while Range mode no longer shows point tooltips.
- Made the visible vertical Y-axis title clickable and opened a compact adjacent range editor with `Automatic` and `Manual` modes; Manual enables validated minimum and maximum values while Automatic restores data-derived bounds and X navigation/comparison state remain independent.
- Removed the native popup frame and shadow from the Y-axis range editor and simplified its shell to one light translucent rounded surface with a thin neutral border.
- Sized the Y-axis range editor from its form content and removed the redundant Apply action; valid Manual edits now update the plot as values change while invalid pairs keep the last valid range.
- Added light translucent rounded backgrounds inside the plot behind legends and action controls, with matched panel height, balanced legend edge padding, smaller icon glyphs, and an inset edge margin to separate overlay content from chart data while retaining context.
- Range comparison intervals now remain visible and available after switching back to Default navigation; Clear remains enabled while comparison state exists.
- Profiling mode controls now use the shared cursor, text-cursor, and clear icons; Range mode keeps the text cursor while selecting an interval.
- Profiling plots use a crosshair cursor by default, a closed-hand cursor only while panning, and the standard arrow cursor over action controls.
- Statistics table columns now keep the content columns compact while the `Standard Deviation` column expands across remaining width, keeping the header and body section boundaries aligned.
- The shared Statistics tab now shows only Statistics-tool results; Histogram and other analysis summaries remain in their own result tabs.
- Repeated Rectangle Statistics requests now update the existing default-source row instead of creating a duplicate row.
- Added compact upper-right `Default` and `Range` profiling actions with A/B interval labels, distinct range colors, and axis-labeled interval distance/average comparison using `Delta (A - B)`; the two most recent intervals remain active.
- Clear now resets the source-local `L`/`R` overlay label numbering after all line and rectangle regions are removed.
- Added a themed content inset around statistics table pages so their tables do not touch the surrounding widget boundary.
- Added a conditional context-menu `Delete` action for hovered Line and Rectangle regions; deleting a region also closes its analysis tabs.
- Added invisible outside-corner Rectangle rotation zones that preserve the existing resize points and use standard open/closed-hand dragging; holding `Shift` snaps interactive Line directions and Rectangle rotation to absolute 45-degree axes.
- Added screen-fixed `L<id>`/`R<id>` overlay labels and region-qualified result titles such as `Histogram (R2)`.
- New Line and Rectangle regions now open their Statistics result automatically when drawing completes.
- Moving or resizing a Line no longer creates a Line Profile implicitly; Profile remains an explicit context-menu or double-click action.
- Added a single rotatable Rectangle analysis geometry with center/width/height/angle state, outside-corner point-handle rotation, +/-45 and +/-90 degree keyboard snapping, local-axis Projection sampling, direct Line Histogram/Statistics sampling, and calibrated Range2D profile coordinates with pixel fallback.
- Clarified the Strict presentation contract: non-GUI callers wait for paint/render completion, while GUI-thread callers apply directly; documented `whenPresentationFinished()` for an explicit GUI-thread completion callback.
- Removed ROI-specific Histogram and Projection modes. Rectangle regions are created independently, and context actions apply the generic Histogram, Projection, or Statistics mode to the hovered Rectangle or the full image.
- Qualify analysis region lifecycle and edit routing with the owning image source so identical overlay IDs cannot close, activate, or update another source's plot.
- Track finite XYZ/Z occupancy when a range frame has no explicit valid mask, rebuilding cached surface topology when NaN samples become renderable or invalid.
- Added an offscreen regression test for finite occupancy topology changes.
- Centralized first-frame 3D presentation in `refreshVisibleBackend()` so a mode transition presents each Surface/Point Cloud payload once.
- Added an explicit `GRAPHICSENGINE_BUILD_RENDERER` option; the real project now configures `GraphicsEngine::Contracts` with Qt Gui alone before discovering Widgets, OpenMP, or VTK for the full renderer.
- Preserved full-resolution organized RangeFrame surface materialization in the renderer; added regression coverage that rejects implicit display downsampling while retaining the finite-occupancy topology checks.
- Added the renderer-free `GraphicsEngine::Contracts` CMake target for neutral image, scene, presentation, and option headers; the full visualization target retains Qt Widgets, VTK, and OpenGL presentation dependencies.
- Replaced corrupted, consumer-specific, and duplicated documentation with standalone architecture and validation contracts; removed the completed development-process history document.
- Combined each plotted axis value, reference (`ref`), and delta into one line to remove duplicate comparison labels.
- Reduced both comparison markers to a compact size while retaining their filled/hollow visual distinction.
- Aligned profile and comparison tooltip labels with the plotted Y-axis label, adding the series name only when multiple series need disambiguation.
- Standardized Histogram axis labels to `Value` and `Count`, including comparison tooltip labels.
- Added temporary plot-point comparison: a simple click pins a reference sample, while hover reports the current sample and X/Y deltas.
- Removed redundant 3D type labels from status summaries so Surface shows dimensions and Point Cloud shows its point count.
- Restored the complete captured 3D camera view on Reset View, including rotation, position, viewport center, and projection state.
- Removed the configurable fit-on-update control from Graphics Settings while preserving the existing display option contract.
- Reorganized the measurement unit control into a dedicated Display section consistent with the Color and Rainbow range sections.

## v1.2.0

- Simplified display color settings to Automatic/Original RGB/Rainbow choices and removed alternate color maps and user-selectable solid mapping.
- Added a global Rainbow range policy with automatic, first-frame, and manual minimum/maximum modes; explicit Rainbow now overrides available RGB data.
- Updated Range2D to emit RGB presentation images, keep the Mono MSB/LSB control disabled, and allow Rainbow to be selected independently from original RGB.
- Exposed the active Rainbow field and first-frame controls directly, stored manual ranges per field with explicit units, and made invalid or unavailable requested sources black without a fallback or custom invalid-color setting.
- Range2D Rainbow field selection is now independent from the displayed channel, with direct Height/Z, Intensity, and Confidence choices.
- Exposed Surface backface culling and Point Cloud sphere/lighting controls directly in Graphics Settings.
- Synchronized the Settings tab with the current display mode when the panel opens and when the active mode changes.
- Consolidated shared color and Rainbow controls into the Display tab; removed the redundant Range 2D settings tab while retaining Range channel selection in the View menu.
- Shortened Automatic and Rainbow range labels and made form combos shrink to the available panel width so Graphics Settings does not require horizontal scrolling for long labels.
- Unified Range2D Range coloring with Surface3D/PointCloud3D Height/Z coloring through one canonical physical-mm range; adapter calibration remains outside the renderer.
- Added unit-tagged organized range geometry, millimeter render normalization, and Automatic/micrometer/millimeter presentation for hover, plots, and statistics.
- Updated Range2D Line Profile to use calibrated physical X/Y coordinates as well as unit-tagged Range values, with explicit pixel fallback when calibration is unavailable.
- Applied the same native-unit and display-unit contract to Range2D Projection X/Y axes, including physical-coordinate fallback for uncalibrated pixel-grid previews and all RangeFrame channels.
- Updated calibrated Range2D hover coordinates and Line Profile endpoint tooltips to follow the selected unit and display the SI micrometer symbol (µm).

## v1.1.0

- Added bounded ordered FIFO presentation admission with backpressure.
- Added explicit `LatestOnly` and `Strict` presentation policies.
- Added producer-route generation validation so stale asynchronous output is rejected without clearing the current view.
- Updated the presentation contract and documentation for deterministic host-side frame delivery.

### Offline scene loading

- Added a VTK-independent public loader contract for owned point clouds, surface meshes, range CSV files, and single-plane scalar depth rasters.
- Depth raster import applies explicit XY pitch and Z scale/offset parameters, rejects multi-plane or multi-channel input, and preserves invalid samples through the neutral `RangeFrame` contract.
- Range CSV import now streams rows instead of retaining the complete text file, and caps offline range scenes at two million samples with a diagnostic when large input is sampled.
- VTK file-loader diagnostics are routed through the host logging channel instead of opening a native output window during geometry import.
- Display-mode routing preserves an explicit user-selected mode across offline GraphicsFrame loads and applies the fixed Image2D ??Range2D ??PointCloud3D ??Surface3D fallback when the selected source disappears.
