# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [GE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds or hardware tests are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. The merge gate requires CI evidence on the exact current head. Report functional, installed-SDK, offscreen, software framebuffer, native GPU, platform and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the GE review bot only when it is configured and verified. In manual mode, the implementer starts the independent reviewer and owns the review loop under the [review contract](review.md#4-review-loop). Coordinate required CI when eligible, using the actual GE workflow triggers. If the client cannot register a watch or dispatch a workflow, report it; do not claim it happened.

On a new head, inspect the incremental diff, affected contracts, review disposition and current-head checks; never use a stale approval or run to merge. Resolve prerequisite PRs and integrate their accepted changes before final evidence. Reproduce platform failures on the affected platform when possible. Cancel obsolete queued checks only when appropriate and preserve evidence of failed runs.

## CI and merge evidence

GE's standalone SDK candidate currently defines these Actions workflows:

| Workflow | Required coverage when affected |
| --- | --- |
| [GE v2 headless checks](../../.github/workflows/ge-v2-headless.yml) | Linux and Windows headless tests, installed/relocated SDK |
| [GE v2 Qt and VTK checks](../../.github/workflows/ge-v2-qt-vtk.yml) | Linux full Qt/VTK and software OpenGL framebuffer |
| [GE v2 Windows Qt and VTK framebuffer](../../.github/workflows/ge-v2-qt-vtk-windows.yml) | Windows Workbench, software framebuffer and relocated MeshProjection SDK |

These workflows currently run on pushes to the standalone integration branch, not arbitrary PR heads; that is an implementation gap for exact-head merge evidence. They are public-repository pilots, not a general private-runner policy. For docs-only changes the required gate is the exact-head documentation/policy check; for source, test or build changes the required gate includes the affected workflows and all applicable owner acceptance. Shared build or package changes require the union of affected profiles; when impact is uncertain, widen coverage. A workflow not dispatched, skipped by visibility, or still queued does not count as successful required evidence. Existing mandatory acceptance remains in force pending a reviewed selector. Do not claim these workflows provide macOS, real GPU or device coverage.

An automated review/policy/validation gate must be configured and verified for GE itself before relying on it. Until then, use actual exact-head evidence and report blockers; a successful integration-branch run on a different SHA is not a substitute.

If local Windows validation was run, record a PR comment starting with `Local Windows validation (<head SHA, 7+ chars>)` and containing a standalone `Result: passed` or `Result: failed`. Report scope and environment. A failure on the current head blocks merge; no local Windows run is implied by this reporting rule.
