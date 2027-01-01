# Validation evidence and PR watch

## Evidence selection

Select evidence before editing by the affected behavior, owning contract, platform and acceptance requirement. Follow [test design](test-design.md#purpose-and-selection) and [GE test execution](../operations/validation.md). Documentation-only changes use [documentation checks](documentation.md); native builds or hardware tests are not required unless a behavior or applicable acceptance contract changes. Run local focused checks when they shorten diagnosis or supply evidence CI cannot. Preserve the existing full configured-suite requirement for shared routing or ownership changes; do not silently weaken an existing required gate.

Do not repeat a full CI run locally merely by convention. Reuse evidence only for identical tested inputs, appropriate environment and scope. For a CI claim, bind the evidence to its exact tested head and tree. Report functional, installed-SDK, offscreen, software framebuffer, native GPU, platform and consumer acceptance separately; one does not imply another.

## PR watch

After authorized publication, link the PR to its task and register the orchestrator's PR watch when available. Keep the exact head, unresolved findings and required check links in that task; reuse an existing watch. In automatic mode, use the GE review bot only when it is configured and verified. In manual mode, the implementer coordinates the selected reviewer or owner review and owns the review loop under the [review contract](review.md#4-review-loop). Automatic and manual refer to review, not CI. If a PR watch is unavailable, report it; do not claim it was registered.

On a new head, inspect the incremental diff and affected contracts. A new head invalidates the previous review approval and CI evidence. Normal merge requires a qualifying review on the new head; do not describe earlier validation as current. Resolve prerequisite PRs and integrate their accepted changes before final evidence. Reproduce platform failures on the affected platform when possible. Cancel obsolete queued checks only when appropriate and preserve evidence of failed runs.

## CI and merge evidence

[GE Validation](../../.github/workflows/validation.yml) runs only by manual
dispatch from the trusted workflow on `main`. Opening, reopening, making
ready or pushing a PR does not start hosted CI. An authorized coordinator
arranges validation; explicit authorization to dispatch is separate from code
review. A verified repository writer can dispatch for a ready, mergeable
same-repository PR that targets current `main` or is [stacked](#stacked-prs) on
another open PR, without updating its branch to a newer `main`.
A dispatch names only the PR and its exact head, which must match both the
live branch and the PR head ref. The run takes the `main` commit it was
dispatched on as its base, not the PR API's potentially stale base SHA or
GitHub's auxiliary test-merge ref, and computes the squash tree itself with
`git merge-tree --write-tree`. The `base` and `tree` inputs are still accepted
but ignored. A conflicting or empty squash or a moved PR head stops admission.
The planner verifies the write-authorized dispatcher, not review text or review
status, and determines scope from the combined tree. If `main` moves between the
dispatch and the first step of the run, the run continues on its base, provided
that it is still in the history of `main`; the result then counts as a run on an
earlier base, as described below.

Each required native lane recomputes that same tree from the admitted
immutable base and head. It materializes a local detached Git worktree,
checks both parents, the checked-out tree and a clean index/worktree, then
tests that source. The local checkout commit is not a GitHub commit or a
published ref. A later branch advance does not change which inputs a lane
tests; failures to fetch the exact commits or reconstruct the recorded tree
fail the lane.

### Stacked PRs

A PR whose target is the branch of another open PR can be validated before its
prerequisite lands. Its base is still the `main` commit of the dispatch, so the
run tests the squash of `main` and the PR head: `main` with every prerequisite
below the PR and the PR itself. The scope comes from that whole difference.

Admission follows the targets down to `main` and stops unless every PR below is
open in this repository, each PR declares the one it targets with
`Merges after: #<number>`, and each head contains the current head of the PR
below it. When a prerequisite changes, integrate it into the dependent branch
before a new dispatch.

A landed prerequisite is one squash commit on `main` but still its original
commits in the heads above it, so Git can report a conflict between identical
changes. For a PR that is still stacked, the run then compares from the newest
commit of the stack that `main` provably holds: squashing it onto the parent of
a `main` commit gives exactly the tree of that commit. The tested tree is `main`
plus the part that has not landed. A conflict with any other change on `main`
still stops admission. This needs Git 2.40+ where it applies.

A pass shows that this stack works on that `main`. It does not say which PR of
the stack caused a failure, does not validate a prerequisite on its own, and is
no permission to merge: the merge tool only takes a PR that targets `main`.
After the prerequisites land, the run counts for the unchanged PR head under the
rules for an earlier base below, provided that it included each declared
prerequisite as it landed. The run did so when the PR head contains the final
head of the prerequisite, or when the tested base contains its merge commit.
Otherwise dispatch a new run on current `main`. A PR that targets `main` and
the merge tool always use the ordinary squash, as GitHub does. When that
conflicts after a landing, merge `main` into the branch of that PR; its new head
needs a new review and run.

### Merge evidence

The trusted merge tool checks GitHub bindings, a clean current local squash and
repository policy, qualifying exact-head review and successful official CI.
Trusted local Windows failures and GitHub protections still apply. A successful
GE run keeps its own tested base and tree; it need not cover a later main for
ordinary merge. A different PR head cannot reuse the run.

- **Authenticated owner-account route:** The latest substantive native GitHub
  `COMMENTED` review from the verified repository owner's account on the
  exact head may record a clean standalone `판정: 승인`, including when
  that account owns the PR. A neutral discussion does not change the verdict. GitHub must confirm the same visible, unedited
  review. This verifies the account, not independent reviewer identities or
  authority to merge. The account need not be the CI dispatcher.
- **Independent route:** A currently authorized repository writer who is
  not the PR author may give native GitHub `APPROVED` on the exact head.
  An affirmative `COMMENTED` review cannot grant or clear a veto on this route. Its exact native review node must be
  visible and unedited. A review that clears a prior veto must meet the same
  provenance checks. An effective negative verdict or a reported local Windows
  failure blocks ordinary merge. A local Windows failure also blocks the explicit owner override.

A `COMMENTED` review uses only the first non-empty plain control line, as
specified in [the review contract](review.md#4-review-loop). Everything below
is for people; it cannot override the control line. The reviewer must choose
a negative verdict when findings remain. Native `APPROVED` and
`CHANGES_REQUESTED` use GitHub's structured states, not their text. Review
authority, current-head provenance and native vetoes remain required.

Require completed, successful evidence from the first official attempt for the
same PR and exact head. The canonical `GE Validation` job must attest `Verified
GE validation v4` (or historical v3) for the PR, head, tested base and tested squash tree, and its
required lane step and original Plan/platform jobs must have the expected outcomes.
A native run needs all of its required platform jobs; a genuine docs-only run
has the platform wrappers skipped as confirmed by the trusted verdict. An older
v2 run proved PR-tip checkout, not this v3 combined result. Do not substitute
v1/v2 evidence, a missing job, a rerun, or a display-only status for a verified tree receipt.

A run on an earlier base is accepted when that base is an ancestor of current
main and the attested tree agrees with reconstructing the **original** squash
from that base and the exact PR head. The tested tree need not equal today's
tree, but the original scope must cover the current landing scope. Reclassify
the live base-to-squash delta with the trusted planner: an old docs-only run
may cover a docs-only landing, never a full one. Do not ask for new CI solely
because main advanced. A declared prerequisite that the run did not include as it
landed does need new CI, as [stacked PRs](#stacked-prs) describes. A new current-base run, if present,
must still pass rather than masking it with prior success. Current squash and
repository policy are checked separately. `pr_status.py` reports tested base
and tree alongside the current prospective tree; never imply that an older run
tested new main changes. Approval alone is not authorization to dispatch or
merge. Use an explicitly authorized fresh dispatch rather than an Actions rerun
when required.

After admission and a successful plan, the PR's commit status links to the
official run and shows pending, then its validation result and tested base.
It appears in the PR's Conversation merge-status box, not as a native run in
its Checks tab. The status is attached to the admitted PR head even though the
run itself belongs to trusted `main`.
The build status is not review approval or an independent proof; the merge
tool verifies authenticated official v3/v4 and separately checks review.
A separate **GE validation plan (display only)** status links to a genuine
trusted Plan/setup failure after successful binding to the current PR head
and base. It does not represent a build failure or replace the build status.
Stale or invalid bindings, unauthorized dispatches, and initial checkout
failures are not published on the PR; see the Actions run for those details.
A later successful Plan clears its earlier diagnostic. A run whose base was already
behind `main` before its pending status shows that status only when the PR has no build
status yet. If `main` moves
while validation is running, the final publisher can replace only that run's
latest pending status on the unchanged open PR head. A previous-base pass is
shown as a green **Passed on previous main; merge tool rechecks** status that
names the tested base. A previous-base failure stays failed and a cancellation
stays an error. This status is display only and is not merge evidence: it still
links to the original run and tested base, never replaces a newer status, and
does not show that current main was tested. The merge tool independently
verifies the prior v3/v4 run and decides whether it still covers the landing.
An already published result is not automatically refreshed after `main` moves.
A fully cancelled run may never reach the final publisher, leaving pending until
a fresh approved run publishes. Follow the pending status's run link for the
final Actions state.

The validation workflow calls these platform lanes when required:

| Workflow | Required coverage when affected |
| --- | --- |
| [GE v2 headless checks](../../.github/workflows/ge-v2-headless.yml) | Linux and Windows headless tests, the installed frame types with a separate consumer, and native FramePlane and FrameBridge process tests. Linux runs the headless and process tests again with [memory checks](../operations/validation.md#memory-checks) |
| [GE v2 Windows RHI checks](../../.github/workflows/ge-v2-qt-vtk-windows.yml) | Windows RHI-only tree: pinned Qt 6.12 on D3D11 WARP, full offscreen CTest, native-display probe, and Workbench pixels |

The Viewer, its renderer and the Workbench are validated on Windows only. The hosted Linux coverage
is the headless lane, so a green run says nothing about the Viewer on Linux. State this in a claim
about Linux.

The Windows lane uses the [required CTest list](../../.github/scripts/rhi-tests.txt) and the Python
helpers in `.github/scripts/rhi_lane.py`. `check-linux-rhi.py` is a manual script for an Ubuntu 26.04
machine that builds and tests the same tree with Mesa lavapipe. No workflow runs it, and it has not
completed a run yet.

The Windows workflow installs the locked VTK/TIFF codec prefix with the unchanged installer
stage, then runs trusted main's `check-windows-rhi.py` (and shared `rhi_lane.py`) against the
admitted candidate tree. That script uses pinned Qt 6.12 archives, keeps pinned Qt app-local
for test and Workbench executables, runs full CTest offscreen plus the native display probe
and Workbench pixels on explicitly selected D3D11 WARP, requires the DrawCore
`surfaceAppearance` witness without skips, and records the rechecked base, head, and tree.
The lane builds Workbench in the same tree as the tests; Workbench CTests are excluded from
the offscreen registry and its image/surface pixel probes run explicitly. WARP is
software rasterization, not hardware GPU qualification. Earlier successful v4 runs
verify their original scope, but only a run with this RHI configuration attests it.

When either Windows CTest invocation fails, the lane copies its existing JUnit and
CTest log text and the identified failed QtTest report into the downloadable job log
before temporary reports disappear. Each report is bounded to 256 KiB of content
(with explicit truncation or unavailable markers); only registered test report names
are selected. This is diagnostic evidence, not a retry or a new validation result.
The original CTest failure propagates unchanged, and the test set and success checks
remain unchanged. Separate downloadable report artifacts are not added by this path.

Hosted lanes build with `CMAKE_BUILD_PARALLEL_LEVEL=4` (4-way parallelism on the public hosted
runners). To keep Windows RHI build times bounded without exposing GitHub Actions cache writes to
pull requests, [GE main compiler cache warm](../../.github/workflows/main-cache-warm.yml) runs once a
day at about 03:00 Asia/Seoul and by manual `workflow_dispatch`, only on trusted `main` (no `push`
trigger) with `contents: read`. It skips the build when that commit already has a cache. Otherwise it
builds the exact trusted `main` commit using hash-pinned `sccache` (`.github/scripts/compiler_cache.py`)
in the same deterministic `candidate` and `RUNNER_TEMP/ge-rhi` paths, and saves the disk cache to
Actions cache. It never checks out PR code, never writes commit statuses, and is not validation
evidence. The Windows RHI validation lane restores that cache read-only (`actions/cache/restore`
only, never `actions/cache/save`) and provisions `sccache` best-effort so a cache or download
failure falls back to an uncached local compile rather than blocking or weakening validation.

Both existing headless jobs also opt into static native FramePlane with Qt/VTK
discovery disabled. The two required parent/worker tests cover retained pixels
after forced exit and a single ReadWrite peer that releases its targeted
read-only offer, recovers its sole writer credit and publishes again before
clean shutdown. On Windows the job also checks the test executable's ordinary
and delay-load imports for Qt/VTK. The FrameBridge tests use real parent/peer
processes as well, including named routing and an atomic transaction.

The Windows RHI lane builds the full DEFAULT RHI renderer composition with tests enabled.
It requires every test in the [required CTest list](../../.github/scripts/rhi-tests.txt),
a non-skipped passing result for every registered offscreen test and the named
QtTest witnesses. An ordinary PR may register new tests: the lane names them in
the log and they must pass as well. Add a new test to the list so that it
cannot be dropped later. Removing or renaming a listed test changes trusted
CI and needs [explicit owner approval](publication.md#merge). Every skipped
probe row is a failure; Workbench is built
in the same tree, its CTests are excluded from the offscreen registry, and its
image/surface pixel probes run explicitly. The Windows headless lane checks
MeshProjection without Qt or VTK.

For docs-only changes the official CI evidence is the exact-tree documentation/policy
check. For source, test or build changes, retain the required hosted lanes and
all applicable owner acceptance. Shared build or package changes require the union
of affected profiles; when impact is uncertain, widen coverage. For an official validation claim, verify a successful verdict for the tested squash
tree under the evidence rules above. An unstarted, queued, skipped, stale or
failed required check is not a pass. These workflows do not establish macOS, Linux Viewer, real GPU or device coverage.

A PR that changes CI or the PR tools is validated and merged by the versions
already on `main`, so it cannot authorize itself. Its run covers only part of
such a change:

- **Scripts in `.github/scripts` that a lane runs:** The Windows lane runs
  trusted main's `check-windows-rhi.py` and `rhi_lane.py` against the candidate
  source. A pass therefore shows that the scripts work, not that a changed
  check in the candidate still catches what the old one caught. Review any
  relaxed check directly.
- **`tools/git` and the offline script tests:** The headless lane runs the PR's
  tests, but admission and merge use the copy on `main`.
- **Workflow definitions, the planner, the status publisher and the Windows RHI
  driver:** GitHub and the lanes use the copy on `main`, so a pass is not evidence for the change.
  Record how it was checked and its limitations in the PR.

Do not dispatch a workflow from the candidate branch.
Once installed on `main`, v4 is the current exact-tree proof. Valid historical v3 runs retain their existing scope and eligibility. Do not push obsolete pilot branches: their historical workflow
definitions can still contain an automatic trigger.

If local Windows validation was run, record a PR comment starting with `Local Windows validation (<head SHA, 7+ chars>)` and containing a standalone `Result: passed` or `Result: failed`. Report scope and environment. A trusted failure on the current head blocks merge; no local Windows run is implied by this reporting rule.
