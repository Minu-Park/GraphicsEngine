# Organized range and derived geometry

## Range2D

Range2D uses that same one-running/one-latest-pending tile scheduler in Fit and
manual zoom. The worker scans the complete immutable Range source for FrameAuto
or an unobserved FirstFrame range, then converts only the visible source extent
at no more than one raster sample per source sample. Height and raw auxiliary
values are read directly; no full-grid float plane is synthesized. Per-worker
min/max scratch is O(runtime OpenMP thread count); RGB storage is
O(output tile pixels), with two alternating converter buffers. FrameAuto ranges are cached by immutable
source revision and options so panning does not rescan the grid. Existing OpenMP
scan/output regions cover the same samples and keep their runtime thread budget
on the single active conversion; no new OpenMP region or frame queue is added. Invalidation
and destruction request cooperative cancellation of Range scans, including
very wide rows. Raster and raw-label snapshots commit together. Completion waits
for conversion and the current view's paint, so an exact-target observation cannot
complete on an unconverted tile. Explicit full-resolution image export still materializes the
whole Range2D image on request, using an observed FirstFrame range when one
exists. Source measurements, ROI/hover values and analysis never use that raster.


### RangeFrame

- Preserve native sample values, invalid markers, scale, offset, distance unit, and physical X/Y calibration.
- Set `UniformPhysical` or `ExplicitXY` where X/Y distances are known. The default `PixelGrid` claims none.
  A negative uniform X or Y scale is a reversed orientation: its magnitude sets the pixel aspect and the
  sign is kept in coordinates, 3D geometry and VTI export.
- Keep display-unit conversion out of the measurement representation.
- Verify Range, Intensity, Confidence and scalar field routing independently.
- `RangeFrameChannel` names the field that a view shows or a tool measures. A scalar field is chosen by its name, so the
  choice stays the same wherever the field is in the next frame. A frame without it has no values to show or measure;
  it does not change the choice, and the channel menu shows the chosen field as unavailable. `rangeFrameChannels()` lists
  what a frame has.
- Avoid an unconditional full-frame copy or scan on the GUI thread.
- Range-derived Surface and PointCloud share one worker. Cover exact topology,
  independent auxiliary masks, immutable shared topology, superseded results,
  cross-mode cancellation, clear/destruction and exact-target completion. Keep direct
  Surface setters on the same CPU builder and preserve stable backing storage.
  Native measurements must include changing occupancy as well as stable grids;
  report overlap memory from the old visible and new prepared geometry.
- For viewport conversion, compare full/cropped/downsampled outputs for Range,
  raw Intensity and Confidence, masks, RGB and canonical Height. Keep Auto and
  FirstFrame ranges independent of the viewport. Verify conversion/paint
  completion, clear/destruction, exact image export and pixel labels at both
  native scale factors; cached ranges require an immutable source revision.
