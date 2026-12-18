# GraphicsEngine PR tools

Run from this repository with Python 3.10+, Git and an authenticated GitHub CLI
(`gh auth status`). The commands expect `origin` to be this repository and do
not configure accounts or change Git identity.

On a clean work branch based on current `origin/main`:

```sh
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --dry-run
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --draft
python3 tools/git/push.py 42 --dry-run
python3 tools/git/push.py 42 --expect-head FULL_LOCAL_HEAD_SHA
```

Dry runs only read state. If commit objects are missing, fetch the relevant
refs explicitly and retry. Open/push do not force-update branches or push
directly to `main`. Opening or updating a PR does not start GE validation;
these commands do not dispatch CI or switch a draft to ready.

From the trusted, current `main` checkout, first obtain an independent
GitHub approval on the exact PR head. The same-account owner may instead use
the [CI-only owner-check](../../docs/workflow/validation.md#ci-and-merge-evidence)
on an owner-authored PR; it is not independent approval or merge evidence.
Fetch that commit so preflight can verify it includes current main. Then
preview the manual validation:

```sh
git fetch origin refs/pull/42/head
python3 tools/git/validate_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA --dry-run
# Only after explicit CI authorization:
python3 tools/git/validate_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA --dispatch
```

Review or merge from that trusted checkout after fetching the PR head:

```sh
git fetch origin main
git fetch origin refs/pull/42/head
python3 tools/git/pr_status.py 42 --json
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA --dry-run
# Only after explicit merge authorization:
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA
```

The merge policy requires an independent exact-head review, current base in the
head, and the latest successful `GE Validation` check from the
[official manual workflow](../../.github/workflows/validation.yml).
Dispatch runs on trusted `main`, rechecks the applicable review, and validates
the supplied exact PR head rather than the synthetic merge SHA. A successful
run title alone is not proof: the gate checks the current main revision and
the successful verdict and admitted-head proof step for the first attempt.
An owner-check emits a different verdict and cannot satisfy the merge gate,
even after a native approval is added.
Use a fresh authorized dispatch to retry; GitHub reruns cannot reuse prior
admission evidence. The dispatch-time check reconstructs review decisions from
the current GitHub review records and submitted timestamps, not an immutable
history of review edits or dismissals. Recognized Markdown-only changes
may skip platform builds after the offline docs policy passes; other changes
take all GE hosted lanes. The docs policy checks ordinary relative file links
and fragments using simple ATX/Setext heading slugs and explicit HTML anchors.
It inspects inbound links to changed Markdown, but does not render full GFM,
fetch external URLs, or check fragments on non-Markdown targets. The inbound
scan fails rather than silently skipping above 512 Markdown files or 16 MiB.

The automatic merge tool refuses changes to its own policy/CI implementation
or other protected publication paths. Those changes (including the bootstrap)
require separate owner review and approval. GitHub's merge API atomically
pins the head, not the base; repository branch protection is separate.
The tool verifies only GitHub-side branch cleanup and does not delete a
branch itself. It does not install a reviewer, change repository protections,
create a release, or add a tag.
