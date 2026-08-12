# GraphicsEngine Release Note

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
- Applied the same native-unit and display-unit contract to Range2D Projection Profile and ROI Projection X/Y axes, including physical-coordinate fallback for uncalibrated pixel-grid previews and all RangeFrame channels.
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
- Display-mode routing now preserves an explicit user-selected mode across offline scene snapshots; an incompatible file uses a temporary fallback and restores the preference when a compatible payload returns.
