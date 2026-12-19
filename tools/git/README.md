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

Dry runs do not change remote state or local refs. Validation and merge may
fetch objects needed to verify GitHub’s current test merge. Open/push do not force-update branches or push
directly to `main`. Opening or updating a PR does not start GE validation;
these commands do not dispatch CI or switch a draft to ready.

From the trusted, current `main` checkout, preview or explicitly dispatch as
an authenticated repository writer. The tool verifies GitHub's current test
merge and shows the exact squash tree; the PR need not integrate main.
The local and Actions dispatch checks do not read review records.
After dispatch, the tool shows the run link only once GitHub confirms the
returned run ID and exact revision. If the run has not appeared, check
Actions; a delayed link is not a reason to dispatch again.

```sh
python3 tools/git/validate_pr.py 42 --expect-head FULL_PR_HEAD_SHA --dry-run
# Only after explicit CI authorization:
python3 tools/git/validate_pr.py 42 --expect-head FULL_PR_HEAD_SHA --dispatch
```

Review or merge from that trusted checkout:

```sh
python3 tools/git/pr_status.py 42 --json
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA --dry-run
# Only after explicit merge authorization:
python3 tools/git/merge_pr.py 42 --expect-head FULL_REVIEWED_HEAD_SHA
```

The merge policy requires both a qualifying current exact-head
[approval](../../docs/workflow/validation.md#ci-and-merge-evidence) and the
latest successful proof from the
[official manual workflow](../../.github/workflows/validation.yml) for the
exact current squash tree. Only the canonical `GE Validation` job's v3
proof counts. A moved base does not force a branch update: a previous-base
v3 result is accepted only when the tested tree and trusted policy are
identical, its tested base is in current history, and the prior lanes cover
the current plan with its Markdown policy rechecked. Otherwise dispatch for
the new squash tree; exact-head review remains independent. Legacy evidence
and display-only commit statuses never satisfy the merge gate. Retry with a
new authorized dispatch; GitHub reruns cannot replace first-attempt evidence.
A trusted `COMMENTED` review may supply the single visible verdict
`판정: 승인` without a separate owner-only template. A shared owner
account is reported as `trusted-owner-account`, never as proof of
independent identities. A reviewer label or ordinary comment is not evidence.
Recognized Markdown-only changes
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
