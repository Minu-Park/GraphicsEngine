# GraphicsEngine Release Note

## Playground v0.4.0-beta.1 integration

- Added bounded ordered FIFO presentation admission with backpressure and explicit `LatestOnly` and `Strict` policies.
- Added producer-route generation validation so stale asynchronous output is rejected without clearing the current view.
- Updated the presentation contract and documentation for deterministic host-side frame delivery.
