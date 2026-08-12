# GraphicsEngine Release Note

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
- Display-mode routing now preserves an explicit user-selected mode across offline scene snapshots; an incompatible file uses a temporary fallback and restores the preference when a compatible payload returns.
