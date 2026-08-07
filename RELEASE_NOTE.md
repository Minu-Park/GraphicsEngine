# GraphicsEngine Release Note

## v1.1.0

- Added bounded ordered FIFO presentation admission with backpressure.
- Added explicit `LatestOnly` and `Strict` presentation policies.
- Added producer-route generation validation so stale asynchronous output is rejected without clearing the current view.
- Updated the presentation contract and documentation for deterministic host-side frame delivery.
