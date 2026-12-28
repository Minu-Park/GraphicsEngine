# PR publication, merge and branch cleanup

## Publication preflight

- Start from a committed candidate branch, not the integration branch. Check the tracked tree is clean, fetch the actual remote target and candidate refs, determine the comparison base and inspect the complete diff. Preserve unrelated work; never force-push or overwrite remote commits to publish a fix.
- Before the first push and each fix push, run `git diff --check <base>...HEAD`, applicable documentation checks, and focused contract checks selected through [test design](test-design.md#purpose-and-selection). Record the exact head and base, checks and exclusions. No unverified result is a pass. Native preflight is selected by acceptance risk, not required merely because a PR contains C++.
- When updating an existing PR, the live `origin/main` ref governs the checked base. An older API base snapshot is acceptable only if it belongs to that live base’s history. Recheck the open same-repository PR’s named target, head branch and exact head, and the live refs, before pushing. An existing PR does not need a branch update merely because main advanced: the tool checks the branch from its unique fork point and checks whitespace and trusted Markdown policy on its clean, nonempty prospective squash against live main. The policy is read from live main, not from the proposed branch. A retarget, divergent snapshot, moved ref, conflict, or non-fast-forward push still stops publication. The first publication still requires current main in the work branch. This does not change merge or CI evidence rules.
- Inspect candidate commit messages and author/committer identities; do not add AI-tool attribution. PR titles, descriptions and ordinary comments follow the same rule. The separate reviewer label in [review](review.md#4-review-loop) is not attribution.
- Publish exactly the checked commit and open/update the GE PR against its intended target. Opening or updating a PR does not dispatch hosted CI; follow the [manual validation and merge evidence rules](validation.md#ci-and-merge-evidence). A request to address review authorizes validated fixes within that scope, not a CI dispatch, merge, new version, tag or release.
- A consumer's gitlink and integration PR are separate. Publish an exact GE candidate before a consumer pins it and record the validated revision. Do not require a consumer checkout for GE-only publication.
- Use the [GE PR tools](../../tools/git/README.md) after they are installed on trusted main. For the owner-reviewed bootstrap or a remote API-only change, report equivalent checks performed and any checks not run; do not invoke a consumer's private scripts as GE policy.

## Stacked PRs

Declare each prerequisite as `Merges after: #<number>` in the PR body. Never merge a dependent candidate into the final integration branch before its dependencies are integrated. After a prerequisite squash/merge, retarget to the intended integration branch, reconcile the accepted prerequisite and any overlapping target changes, and collect a new qualifying exact-head review and reassess CI evidence without relabeling earlier results as current. A stacked PR is not permission to merge an active release or integration branch. Hosted CI can validate a stacked PR before its prerequisite lands; [validation](validation.md#stacked-prs) states what that run covers and when it still counts after the retarget.

## Merge

- Merge requires explicit authorization for the exact PR head. The coordinator (not an implementation delegate) checks an open, ready, mergeable same-repository PR to `main`, its actual live target and head, qualifying exact-head review and official CI, no trusted current-head local Windows failure, resolved dependencies and trusted repository policy. Compute the full prospective squash with local `git merge-tree --write-tree` (Git 2.38+); conflicts, empty results and unverifiable inputs stop. Check attribution, whitespace and the current trusted Markdown policy on the local result.
- Trusted successful GE CI is required for this exact head. An earlier base is valid when official v3 or v4 attests the original tested tree and its required jobs passed. The older run must cover at least the current landing scope: docs-only does not cover a full landing. It must also have included each declared prerequisite as it landed. Advancing main alone does not invalidate that run or require a new CI dispatch; it also does not mean current main was tested. A missing, wrong-head, pending or failed run does not count. When GitHub itself requires a check, review or other protection, a server refusal stops the merge. Do not pass administrative or bypass options or use another endpoint to evade it.
- The auxiliary GitHub test-merge ref can be stale or absent. It is required only by the narrower diagnostic preview, not by official CI or the ordinary merge's local calculation. The tool rechecks actual GitHub refs and local policy immediately before the normal expected-head squash, with a deterministic message identifying the PR/head or its issue references. Verify GitHub returns the expected sole parent and whole tree before reporting success.
- Changes to trusted CI or merge policy, ownership, version/tag/release metadata and release branch cutover need explicit owner approval. Name such a change when asking to merge it, because the tool does not stop on these paths. They use the ordinary review, CI and merge route; [validation](validation.md#ci-and-merge-evidence) states what that CI covers. GitHub mergeability is not evidence that CI or review passed.

### Explicit owner override

An authenticated repository owner may explicitly waive the hosted CI success
evidence and review verdict for one exact head on canonical `main`.
Supply the full SHA and a short locally displayed reason. The override does not
waive a trusted local Windows failure or any other ordinary merge safeguard.

```sh
python3 -B tools/git/merge_pr.py 123 --owner-override --expect-head FULL_HEAD_SHA \
  --reason 'Owner approved merging this exact head' --dry-run
```

Remove `--dry-run` only with explicit authorization. GitHub protections, live
bindings, the clean local tree and repository policy still apply. No CI is
started, no approval is manufactured, and GitHub refusals are not bypassed.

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
normal merge checks the actual local combined tree without relying on this
preview. Official validation independently computes and verifies the exact local squash tree. A conflict
or failed local policy stops ordinary merge.

### Merge race boundary

GitHub's [direct merge API](https://docs.github.com/en/rest/pulls/pulls#merge-a-pull-request)
atomically matches the PR head, not the base SHA or local squash tree.
The coordinator reads the bindings, qualifying review/CI and trusted policy again immediately before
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
