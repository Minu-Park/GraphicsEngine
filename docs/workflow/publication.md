# PR publication, merge and branch cleanup

## Publication preflight

- Start from a committed candidate branch, not the integration branch. Check the tracked tree is clean, fetch the actual remote target and candidate refs, determine the comparison base and inspect the complete diff. Preserve unrelated work; never force-push or overwrite remote commits to publish a fix.
- Before the first push and each fix push, run `git diff --check <base>...HEAD`, applicable documentation checks, and focused contract checks selected through [test design](test-design.md#purpose-and-selection). Record the exact head and base, checks and exclusions. No unverified result is a pass. Native preflight is selected by acceptance risk, not required merely because a PR contains C++.
- Inspect candidate commit messages and author/committer identities; do not add AI-tool attribution. PR titles, descriptions and ordinary comments follow the same rule. The separate reviewer label in [review](review.md#4-review-loop) is not attribution.
- Publish exactly the checked commit and open/update the GE PR against its intended target. Opening or updating a PR does not dispatch hosted CI; follow the [manual validation and merge evidence rules](validation.md#ci-and-merge-evidence). A request to address review authorizes validated fixes within that scope, not a CI dispatch, merge, new version, tag or release.
- A consumer's gitlink and integration PR are separate. Publish an exact GE candidate before a consumer pins it and record the validated revision. Do not require a consumer checkout for GE-only publication.
- Use the [GE PR tools](../../tools/git/README.md) after they are installed on trusted main. For the owner-reviewed bootstrap or a remote API-only change, report equivalent checks performed and any checks not run; do not invoke a consumer's private scripts as GE policy.

## Stacked PRs

Declare each prerequisite as `Merges after: #<number>` in the PR body. Never merge a dependent candidate into the final integration branch before its dependencies are integrated. After a prerequisite squash/merge, retarget to the intended integration branch, reconcile the accepted prerequisite and any overlapping target changes, and collect a new exact-head review and CI when the candidate changes. A stacked PR is not permission to merge an active release or integration branch.

## Merge

- Merge requires explicit authorization. The coordinator (not an implementation delegate) verifies qualifying exact-head owner or independent approval under [review](review.md#4-review-loop), required [CI evidence for the exact prospective squash tree](validation.md#ci-and-merge-evidence), resolved dependencies, no conflicts, and repository policy. A reported local Windows validation failure on the current head blocks merge.
- Check the actual remote PR head and target immediately before merging. Refuse stale approvals, missing required checks, skipped required jobs, unresolved P0–P3 findings, failed local Windows evidence or a moved/unverified head. Never accept the candidate's own weakened policy as authorization.
- Use squash merge with a deterministic message identifying the GE PR and its head (or its issue references); never construct the message from AI-attributed branch commits. Verify GitHub’s current test-merge ref, its exact main/head parents and its tree. Submit the expected head SHA and verify the returned squash has the expected single parent and tree before reporting success.
- Changes to the trusted CI or merge policy, ownership changes, version/tag/release metadata and release branch cutover are coordinator-only and require explicit owner approval. Mark them `Merge: delegator-only`; do not use unattended merging for them.
- Use the trusted GE squash tool for ordinary eligible changes. Its gate does not configure or replace GitHub branch protection. For trusted tooling cutover, use the separately approved coordinator procedure described in [validation](validation.md#ci-and-merge-evidence). Do not treat GitHub's mergeable flag as evidence of review, CI or policy acceptance. A missing required check blocks merge; an owner-approved change to the required acceptance contract must be recorded explicitly, never silently waived.

### Explicit owner override

An authenticated repository owner may explicitly waive hosted CI success evidence
and the review verdict for the exact head of one same-repository PR to `main`.
Supply the full current SHA and a short reason. The reason is printed locally;
the squash audit records which evidence was skipped, never that it passed.

```sh
python3 -B tools/git/merge_pr.py 123 --owner-override --expect-head FULL_HEAD_SHA \
  --reason 'Owner approved proceeding without hosted CI and review' --dry-run
```

Remove `--dry-run` only with explicit authorization for that exact PR and head.
The ordinary merge preflight remains in force: open/ready and mergeable status,
current head and target checks, prerequisites, attribution, delegator-only
restrictions, any reported local Windows failure and the exact prospective squash tree, including committed changes and trusted merge tools, attribution, protected paths and version policy. This does not require current main to be a PR ancestor.

The override uses the ordinary expected-head GitHub squash and its normal
verification. GitHub's repository and branch protections still apply.
No CI is started, no review approval is manufactured, and no failed
GitHub merge is retried through a force or administrative bypass.

### Current-target documentation preview

With no merge or CI authorization needed, preview a clean, same-repository PR
against current `main`:

```sh
python3 -B tools/git/merge_pr.py 123 --dry-run --preview-docs
```

This prints the exact current main, PR head, GitHub test-merge commit and
checked tree. It only recognizes regular additions or content edits in the
ordinary Markdown guide allowlist. Workflow, release, SDK/API acceptance,
build/package inputs, submodule pins, rename/delete/type/mode changes, and
unclassified main changes are not eligible for this preview. Ordinary source
content changes on main can be disjoint; the exact PR-branch doc delta still
has to match the GitHub test merge, and the current target's documentation
policy has to pass on that result. The check reads the refs again before
reporting. It may fetch Git objects locally; it never updates a branch or
creates a review, validation run, or merge. Missing or moved GitHub preview
refs are not a positive result.

This is a narrower diagnosis, not merge approval or reusable CI evidence. The
normal validation/merge path checks the actual combined tree and tests changes
from current main without rewriting an already-reviewed PR branch. An overlap
that GitHub can merge cleanly still needs qualifying evidence for the exact
result; a conflict, unavailable or moved test merge, and protected policy or
release changes do not become ordinary merges.

### Merge race boundary

GitHub's [direct merge API](https://docs.github.com/en/rest/pulls/pulls#merge-a-pull-request)
atomically matches the PR head, not the base SHA or the verified test-merge
tree. The coordinator reads the bindings and evidence again immediately before
the request, then verifies the result's sole parent and tree. If either differs,
the command reports that GitHub already merged an unexpected revision; stop
and inspect main before publishing anything. It does not retry or revert it.
The post-check detects, but cannot prevent, a concurrent base change after the
last client check. GitHub branch protections still apply. A client lock or
display status is not server enforcement; this change installs no ruleset or
[merge queue](https://docs.github.com/en/repositories/configuring-branches-and-merges-in-your-repository/configuring-pull-request-merges/managing-a-merge-queue).

## Post-merge branch cleanup

An authorized merge includes cleanup of the finished task's branches, not unrelated branches.

1. Verify the exact reviewed head and merged PR, record the merge commit, and fetch the integration target. Confirm the candidate contains no subsequent unintegrated work.
2. Check whether another open PR, worktree, task or release still needs the branch. Preserve unrelated dirty work. Never force a checkout, reset, clean, stash or remove a worktree to enable deletion.
3. When safe, fast-forward the local integration branch, delete the finished candidate remotely and locally, and prune stale tracking refs. After squash, forced local deletion is allowed only for the exact verified merged candidate with no remaining purpose.
4. Verify the integration checkout matches its upstream and report the merge commit, cleanup, synchronization and any retained branches or unavailable local environment. A failed or unavailable cleanup is unfinished work.
