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

- **Authenticated owner-account route:** The latest native GitHub
  `COMMENTED` review from the verified repository owner's account on the
  exact head may record a clean standalone `판정: 승인`, including when
  that account owns the PR. GitHub must confirm the same visible, unedited
  review. This verifies the account, not independent reviewer identities or
  authority to merge. The account need not be the CI dispatcher.
- **Independent route:** A currently authorized repository writer who is
  not the PR author may give native GitHub `APPROVED` or a clean native
  `COMMENTED` verdict on the exact head. Its exact native review node must be
  visible and unedited. A review that clears a prior veto must meet the same
  provenance checks. Results with unresolved vetoes or a reported local
  Windows failure still block merge.

For a `COMMENTED` approval, place one standalone `판정: 승인` on a visible
review line. No particular first line or separate empty Findings field is
required. A declared visible Findings field blocks approval unless it reports
none. Unsupported formatting elsewhere in the review cannot discard that field.
An explicitly self-declared review cannot grant approval or clear a veto, even
when submitted with native approval status. Explicit severity markers,
suggestions (including P3), or another verdict still block everywhere, including
under `Ref`, in quoted history, and in audit excerpts. Clarify prior resolutions
without repeating finding markers. Keep Markdown fences unambiguous and do not
hide review fields in code, quotes, indent or HTML. Ordinary issue comments or
display labels cannot grant approval. These checks apply only to merge eligibility.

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
