# GraphicsEngine PR tools

Run from this repository with Python 3.10+, Git 2.38+ and an authenticated GitHub CLI
(`gh auth status`). The commands expect `origin` to be this repository and do
not configure accounts or change Git identity.

Open a new PR from a clean work branch based on current `origin/main`. An
existing same-repository PR may use an older branch base if it has a clean,
nonempty prospective squash against live main and passes normal push checks:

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
an authenticated repository writer. The tool computes the exact squash tree
from the live canonical main and exact PR head, without requiring GitHub's
test-merge ref or requiring the PR to integrate main. It also accepts a PR
[stacked](../../docs/workflow/validation.md#stacked-prs) on another open PR and
then tests main with the whole stack. The other commands take only PRs that
target main.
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

The merge tool verifies live refs, a conflict-free full local squash, trusted
repository policy, qualifying exact-head review and successful official v3/v4 CI for
that same head. The trusted local Windows failure veto remains. An older CI base
is valid if its own tested tree and required plan jobs are authenticated and
the original scope covers the current landing. An old docs-only pass cannot
cover a full landing; advancing main alone does not require new CI. A run that
did not include a declared prerequisite as it landed does not count. `pr_status.py` reports the original tested
base/tree and the actual current prospective tree separately. A missing or
stale GitHub test-merge ref does not gate local merge. GitHub's branch protections
remain authoritative and are never bypassed.

The [official manual workflow](../../.github/workflows/validation.yml) and
[review evidence rules](../../docs/workflow/validation.md#ci-and-merge-evidence)
separate CI from review. A trusted `COMMENTED` review can report a clean exact-head
verdict; a shared owner account is not independent identity evidence.
Recognized Markdown-only changes
may skip platform builds after the offline docs policy passes; other changes
take all GE hosted lanes. The docs policy checks ordinary relative file links
and fragments using simple ATX/Setext heading slugs and explicit HTML anchors.
It inspects inbound links to changed Markdown, but does not render full GFM,
fetch external URLs, or check fragments on non-Markdown targets. The inbound
scan fails rather than silently skipping above 512 Markdown files or 16 MiB.

Changes to CI, these tools, ownership or the version use the same validation
and merge commands as other changes; see
[merge](../../docs/workflow/publication.md#merge). GitHub's merge API atomically
pins the head, not the base; repository branch protection is separate.
The tool verifies only GitHub-side branch cleanup and does not delete a
branch itself. It does not install a reviewer, change repository protections,
create a release, or add a tag.
