# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [GE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds or hardware tests are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. The merge gate requires CI evidence on the exact current head. Report functional, installed-SDK, offscreen, software framebuffer, native GPU, platform and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the GE review bot only when it is configured and verified. In manual mode, the implementer coordinates the selected reviewer or owner review and owns the review loop under the [review contract](review.md#4-review-loop). Automatic and manual refer to review, not CI. If a PR watch is unavailable, report it; do not claim it was registered.

On a new head, inspect the incremental diff and affected contracts. A new head invalidates the previous review approval and CI evidence. Obtain current approval and authorized validation for the new head before merge. Resolve prerequisite PRs and integrate their accepted changes before final evidence. Reproduce platform failures on the affected platform when possible. Cancel obsolete queued checks only when appropriate and preserve evidence of failed runs.

## CI and merge evidence

[GE Validation](../../.github/workflows/validation.yml) runs only by manual
dispatch from the trusted workflow on `main`. Opening, reopening, making
ready or pushing a PR does not start hosted CI. An authorized coordinator
arranges validation; explicit authorization to dispatch is separate from code
review. A verified repository writer can dispatch for the exact current
head of a ready, mergeable same-repository PR based on current `main`.
The trusted planner verifies the dispatch actor and revision binding, not
review text, review status or a review record.

Merge requires **both** current exact-head approval and successful official
CI for the same PR, head and current trusted base. Review and validation may
finish in either order. A new review on the unchanged head does not invalidate
otherwise current CI. A changed head or base cannot reuse that CI.

- **Owner-approved route:** The authenticated GE repository owner can
  approve the exact head, including on their own PR, in a visible, unedited
  native GitHub `COMMENTED` review. It must say `판정: 승인` and explicitly
  report no findings or suggestions at any severity, including P3. This is
  **owner approval**, not independent review. The owner need not be the CI
  dispatcher.
- **Independent route:** A separate, authorized non-author may give native
  GitHub `APPROVED` on the exact head. Explicit marked findings and
  suggestions, including P3, block approval. Review vetoes and reported
  local Windows failures still block merge.

An owner approval body must begin with the standalone `판정: 승인` and
include a visible `지적 사항: 없음` (or a Findings heading immediately
followed by `- 없음`). Keep other text out of the Findings block, for example
by separating it with a blank line. Audit prose is optional; no heading or
wording is required for it. Explicit findings, suggestions or another verdict
anywhere in the review make owner approval ineligible, even if quoted as
resolved history. The parser does not infer findings from unlabelled prose.
Explain prior resolutions in ordinary words without repeating finding markers.
If you include a fenced audit snippet, place its markers at the start of the
line, optionally after left-aligned `> ` quote markers. Keep fences out of
lists and indented blocks; ambiguous Markdown cannot establish approval or hide
review fields. These review checks apply only when verifying merge eligibility.

The latest official validation for the exact PR, head and base must be
successful on its first attempt. The canonical `GE Validation` job must
verify every required lane and emit the `Verified GE validation v2` step
for the exact PR, head and base. Previous proof formats, including
`GE Owner Validation` and `GE Owner Check (not merge evidence)`, cannot
be promoted to v2. Jobs skipped outside the declared scope, older successful
runs, reruns, stale review and display-only commit status do not replace the
required evidence. Expected platform skips on a Markdown-only plan are
checked by the canonical job.

Record the exact PR, head, base, approval mode and official run link. Approval
alone does not authorize a CI dispatch or merge. Use a fresh authorized
dispatch to retry or replace old evidence, never the Actions rerun control.

After admission and a successful plan, the PR's commit status links to the
official run and shows pending, then its validation result and tested base.
It appears in the PR's Conversation merge-status box, not as a native run in
its Checks tab. The status is attached to the admitted PR head even though the
run itself belongs to trusted `main`.
The build status is not approval or merge evidence; merge verifies the
official v2 run and separately checks current authorized review.
A separate **GE validation plan (display only)** status links to a genuine
trusted Plan/setup failure after successful binding to the current PR head
and base. It does not represent a build failure or replace the build status.
Stale or invalid bindings, unauthorized dispatches, and initial checkout
failures are not published on the PR; see the Actions run for those details.
A later successful Plan clears its earlier diagnostic. If `main` moves
while validation is running, the final publisher can replace only that run's
latest pending status on the unchanged open PR head. A previous-base pass is
shown as **Finished on previous main; revalidate**, never as a pass. A failure
or cancellation is labeled as such. The status still links to the original run
and tested base, and never replaces a newer status or supplies merge evidence.
An already published result is not automatically refreshed after `main` moves.
A fully cancelled run may never reach the final publisher, leaving pending until
a fresh approved run publishes. Follow the pending status's run link for the
final Actions state.

The validation workflow calls these platform lanes when required:

| Workflow | Required coverage when affected |
| --- | --- |
| [GE v2 headless checks](../../.github/workflows/ge-v2-headless.yml) | Linux and Windows headless tests, installed/relocated SDK and native FramePlane process tests |
| [GE v2 Qt and VTK checks](../../.github/workflows/ge-v2-qt-vtk.yml) | Linux full Qt/VTK and software OpenGL framebuffer |
| [GE v2 Windows Qt and VTK checks](../../.github/workflows/ge-v2-qt-vtk-windows.yml) | Windows full Qt/VTK, Workbench 2D/3D framebuffer and relocated MeshProjection SDK |

Both existing headless jobs also opt into static native FramePlane with Qt/VTK
discovery disabled. The two required parent/worker tests cover retained pixels
after forced exit and a single ReadWrite peer that releases its targeted
read-only offer, recovers its sole writer credit and publishes again before
clean shutdown. On Windows the job also checks the test executable's ordinary
and delay-load imports for Qt/VTK. The regular portable preset and SDK checks
remain in place.

Both Qt/VTK lanes build the full DEFAULT renderer composition with tests enabled.
They require the same [CTest registry](../../.github/scripts/qt-vtk-tests.txt),
a non-skipped passing result for every registered test and the same named
QtTest witnesses. Any platform-specific or explicit opt-in QtTest row skips
are reported separately and are not verification. Workbench is built in a
separate composition for framebuffer evidence; the Windows lane also checks
the relocated VTK compute-only MeshProjection SDK.

For docs-only changes the required gate is the exact-head documentation/policy
check. For source, test or build changes, retain the required hosted lanes and
all applicable owner acceptance. Shared build or package changes require the union
of affected profiles; when impact is uncertain, widen coverage. Before a
separately authorized merge, verify a successful required verdict for the current
PR head and base. An unstarted, queued, skipped, stale or failed required check
is not a pass. These workflows do not establish macOS, real GPU or device coverage.

The trusted target must already contain the policy and dispatcher. A PR
changing them cannot authorize itself. The coordinator reviews the exact
change against the prior trusted rules, records local and independent
verification and its limitations, and obtains explicit owner approval for a
separate delegator-only cutover. Do not treat prior owner-checks as new
evidence or dispatch the candidate branch to bootstrap its own proofs.
Once installed on `main`, ordinary PRs need a fresh run against that
effective base. Do not push obsolete pilot branches: their historical workflow
definitions can still contain an automatic trigger.

If local Windows validation was run, record a PR comment starting with `Local Windows validation (<head SHA, 7+ chars>)` and containing a standalone `Result: passed` or `Result: failed`. Report scope and environment. A failure on the current head blocks merge; no local Windows run is implied by this reporting rule.
