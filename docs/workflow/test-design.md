# Test design

Select the smallest production-path contract test that reproduces the failure or demonstrates the intended invariant. Use the owning public declarations, actual implementation and existing test targets. Cover malformed input, lifetime, stale completion and cancellation where the affected contract requires them. Do not create substitute production paths or alternate UI compositions for tests.

Select feature-specific checklists through the [index](../INDEX.md#source-of-truth). For execution use [validation](../operations/validation.md); native screenshots and live harness evidence are separate from offscreen checks. Use [performance evidence](../operations/performance.md#performance-evidence) only when the affected contract calls for it. Preserve independent expected values; test GUI/command parity where applicable.
