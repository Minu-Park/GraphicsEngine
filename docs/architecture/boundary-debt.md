# Architecture and compatibility debt

## Active High-Impact Debt

1. The RHI 3D widget is preinitialized intentionally to move native rendering-resource creation out of a visible 2D-to-3D switch and prevent flicker. Keep one child and verify reuse; this is not a lazy-creation optimization.
2. Surface conversion still materializes the full organized source grid to preserve exact geometry. CPU preparation now runs off the GUI thread, but old-visible/new-prepared overlap increases peak storage; representative 2 MP/12 MP RSS and render-time gates remain required before spatial chunking/LOD.
3. Conversion and rendering contain unbounded OpenMP regions without a library-wide concurrency budget. The save worker bounds only its own native conversion team.
4. Complete range frames can be analyzed synchronously on the GUI thread. Range-derived surface/point-cloud preparation and 3D payload packing share one worker per Viewer, while GPU upload, render completion and camera/widget state changes remain on the GUI thread.
5. Frame authority is divided between the accepted GraphicsFrame and backend-retained representations, increasing memory-retention risk.

Resolve these in that order only with representative 2 MP and 12 MP inputs, allocation/peak-memory evidence, queue statistics, and p95 presentation latency. Lazy representations must remain request-driven; a performance change must not discard calibration, invalid values, topology, or deterministic admission.

## Compatibility Debt

- `QImage` input cannot express all native packing and stride semantics.
- Named-source APIs preserve multi-view behavior outside the single-frame payload.
- Direct setters are not part of the live producer contract; producers submit complete GraphicsFrame values.
- The contracts target no longer exposes OpenMP; the full renderer keeps its runtime policy private, while adapter conversion targets declare any own OpenMP requirement explicitly.

Do not remove a compatibility API without a replacement, call-site inventory, and deprecation window. Do not extend it for new live producers.
