# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [GE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds or hardware tests are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. The merge gate requires CI evidence on the exact current head. Report functional, installed-SDK, offscreen, software framebuffer, native GPU, platform and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the GE review bot only when it is configured and verified. In manual mode, the implementer starts the independent reviewer and owns the review loop under the [review contract](review.md#4-review-loop). Automatic and manual refer to review, not CI. If a PR watch is unavailable, report it; do not claim it was registered.

On a new head, inspect the incremental diff and affected contracts. A new head invalidates the previous review approval and CI evidence; require a new approval before any new dispatch. Resolve prerequisite PRs and integrate their accepted changes before final evidence. Reproduce platform failures on the affected platform when possible. Cancel obsolete queued checks only when appropriate and preserve evidence of failed runs.

## CI and merge evidence

[GE Validation](../../.github/workflows/validation.yml) runs only by manual
dispatch from the trusted workflow on `main`. Opening, reopening, making ready,
or pushing to a PR or branch does not start hosted CI. The normal route requires
independent native GitHub approval on the exact current PR head, with all
blocking findings resolved, before an explicitly owner-authorized dispatch.
This order applies to either review mode.

An owner-authored PR can instead run an **owner-check**, for validation only.
The authenticated repository owner must dispatch; the latest exact-head review
from that same authenticated account must be an unedited, visible GitHub
`COMMENTED` review with an explicit approval verdict and no findings or
suggestions, including P3. An explicit empty findings section may be followed
by a terminal `Ref` section. Use one bullet per resolved historical item
(for example, `- Previously resolved: [P3] ...`) or labelled review metadata
(`Review depth:`, `Coverage:`, `Verification:` or their supported Korean
review-template labels). The owner-check rejects unlabelled bullets, wrapped
continuations and hidden markup; this format check cannot attest to the
meaning of the reviewer’s prose. Put any current finding in Findings, not
`Ref`. A separately run reviewer can post via the same account for validation. GitHub does not distinguish that reviewer from the
owner or attest their independence. Existing review vetoes still apply.
The resulting `GE Owner Check (not merge evidence)` verdict cannot approve
or satisfy squash merge. The same current head needs separate independent
native approval and a new merge-eligible validation run before merge.

The required review must precede run creation and remain valid at admission.
Equal-second timestamps fail closed. Record the PR number, exact head and base,
and run link. Approval alone does not authorize dispatch or merge. Actions'
rerun controls are not supported: retry only through a new authorized dispatch.

After admission and a successful plan, the PR's commit status links to the
official run and shows pending, then its validation result and tested base.
It appears in the PR's Conversation merge-status box, not as a native run in
its Checks tab. The status is attached to the admitted PR head even though the
run itself belongs to trusted `main`.
Owner-check appears separately, labeled **not merge evidence**. Statuses are
for display only; merge still verifies the official run and exact proof.
Rejected or stale plans do not publish a status. If `main` moves without a new
PR commit, an older green status can remain on that same head until the next
approved run; its tested base is shown and it is never current merge evidence.
A fully cancelled run may
never reach the final publisher, leaving a pending status until a fresh
approved run publishes. Pending never counts as a pass; follow its run link
for the final Actions state.

The validation workflow calls these platform lanes when required:

| Workflow | Required coverage when affected |
| --- | --- |
| [GE v2 headless checks](../../.github/workflows/ge-v2-headless.yml) | Linux and Windows headless tests, installed/relocated SDK |
| [GE v2 Qt and VTK checks](../../.github/workflows/ge-v2-qt-vtk.yml) | Linux full Qt/VTK and software OpenGL framebuffer |
| [GE v2 Windows Qt and VTK framebuffer](../../.github/workflows/ge-v2-qt-vtk-windows.yml) | Windows Workbench, software framebuffer and relocated MeshProjection SDK |

For docs-only changes the required gate is the exact-head documentation/policy
check. For source, test or build changes, retain the required hosted lanes and
all applicable owner acceptance. Shared build or package changes require the union
of affected profiles; when impact is uncertain, widen coverage. Before a
separately authorized merge, verify a successful required verdict for the current
PR head and base. An unstarted, queued, skipped, stale or failed required check
is not a pass. These workflows do not establish macOS, real GPU or device coverage.

The trusted target must already contain the dispatch workflow. A PR introducing
or changing the gate cannot supply its own workflow to satisfy that gate. If the
trusted workflow is unavailable, report the blocker. Any initial cutover requires
separate independent review and explicit owner authorization; do not dispatch a
candidate-branch workflow or substitute an old integration-branch run. Do not
push obsolete pilot branches: their historical workflow definitions can still
contain an automatic trigger.

If local Windows validation was run, record a PR comment starting with `Local Windows validation (<head SHA, 7+ chars>)` and containing a standalone `Result: passed` or `Result: failed`. Report scope and environment. A failure on the current head blocks merge; no local Windows run is implied by this reporting rule.
