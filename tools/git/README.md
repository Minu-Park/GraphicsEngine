# GraphicsEngine PR tools

Run from this repository with Python 3.10+, Git 2.38+ and an authenticated GitHub CLI
(`gh auth status`). The commands expect `origin` to be this repository and do
not configure accounts or change Git identity.

On a clean work branch based on current `origin/main`:

```sh
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --dry-run
python3 tools/git/open_pr.py --title "Short title" --body-file /path/to/pr.md --draft
python3 tools/git/push.py 42 --dry-run
python3 tools/git/push.py 42 --expect-head FULL_LOCAL_HEAD_SHA
```

Dry runs do not change remote state or local refs. Validation may fetch
GitHub test-merge objects; merge fetches only the live branch refs for its
local squash calculation. Open/push do not force-update branches or push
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
python3 tools/git/merge_pr.py 42 --expect-head FULL_APPROVED_HEAD_SHA --dry-run
# Only after explicit merge authorization:
python3 tools/git/merge_pr.py 42 --expect-head FULL_APPROVED_HEAD_SHA
```

The merge tool verifies the actual live refs, the conflict-free full local squash
and trusted repository policy. Qualifying exact-head review and the trusted
local Windows failure veto are retained. Hosted CI is reported separately by
`pr_status.py`, not required by this local command.
GitHub branch protections remain authoritative. Old, absent, failed or skipped
CI is not current proof, and missing or stale GitHub test-merge data does not
block local merge when recalculation and the other safeguards pass.

The [official manual workflow](../../.github/workflows/validation.yml) and
[review evidence rules](../../docs/workflow/validation.md#ci-and-merge-evidence)
are unchanged. Only exact qualifying official v3 results count as evidence for
the tested tree. A trusted `COMMENTED` review can report a clean exact-head
verdict; a shared owner account is not independent identity evidence.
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
