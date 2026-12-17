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
directly to `main`. Opening or updating a PR lets GitHub Actions run normally;
these commands do not dispatch CI or switch a draft to ready.

Review or merge from a trusted, clean checkout of the current `main`, after
fetching the PR head. For example:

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
[official PR workflow](../../.github/workflows/ge-validation.yml). This
workflow binds the PR number and exact base to the run name. It tests the
source head, not the synthetic merge SHA. Recognized Markdown-only changes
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
