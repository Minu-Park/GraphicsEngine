# Development and change control

## Remote freshness

Begin from the selected remote revision and inspect affected checkouts. Fetch the actual remote refs needed for the decision; do not silently change a consumer pin. A detached GE checkout in a consumer is normal. Preserve unrelated work.

## Work loop

1. Apply the root guide and select the relevant [owner routes](../INDEX.md#source-of-truth). Read the assigned issue/PR and inspect the owning public contract, implementation and focused tests. Start with `git status --short`.
2. Before editing, identify the affected owner, scope, validation and approval boundaries. Preserve unrelated work. Obtain explicit owner approval for changes to ownership, admission, visibility, backpressure, performance policy, compatibility guarantees or releases.
3. Keep changes incremental, update the owning contract and add the smallest focused contract test. Follow [test design](test-design.md) and the applicable feature checklist.
4. Follow [validation](../operations/validation.md) and `git diff --check`; run the full configured suite for shared routing or ownership changes. Measure high-resolution live paths before claiming performance improvements. Report untested platform, renderer, SDK and consumer boundaries separately.
5. Follow [publication](publication.md#publication-preflight), [review](review.md#4-review-loop) and [PR validation](validation.md#ci-and-merge-evidence). Publish and merge only with authorization. Consumer integration acceptance and gitlinks are separate; do not claim an inaccessible consumer path was verified.

## Change-control principles

The smallest diff is not the goal for architecture or ownership work. Choose the structure that serves runtime safety, efficiency, maintainability and explicit ownership, then minimize incidental scope. Keep production API comments concise, English and Doxygen-compatible. Add concise module-local [release-note fragments](#release-notes) for user-visible changes, not consumer release context. Delegate only under the [delegation contract](delegation.md#delegation-contract).

## Release notes

Ordinary new PRs record user-visible changes in one independent Markdown fragment
under [release-notes](../../release-notes/README.md), not by editing the shared
[RELEASE_NOTE.md](../../RELEASE_NOTE.md) or a common manifest. A change without
user-visible behavior does not need a fragment. Use a stable change/issue slug
with a unique suffix; the tool generates a random 12-hex-character suffix before
a PR number is available. Use a different fragment for independent PRs, and
update the existing fragment when revising the same PR.

```sh
python3 -B tools/release_notes.py new 123-short-change "Describe the user-visible change."
python3 -B tools/release_notes.py check
python3 -B tools/release_notes.py preview
```

Run from the GE root. Each `<slug>-<12-hex-id>.md` file has one or more
nonempty single-line `- ` bullets, in the author's order, with a final
newline, UTF-8 without BOM, and no trailing whitespace or control characters.
Use self-contained text and inline code; use plain absolute URLs rather than
Markdown links so moving the note to the root cannot change link targets.
Keep files small and concise. Filenames sort lexically (not by merge time);
collection retains the author's bullet order inside each file. Duplicate bullet
text (including canonically equivalent Unicode) in pending fragments or the
existing Unreleased section is refused, not silently discarded. Previously
released text is not treated as a pending duplicate. The directory README is
not a fragment.

`check` (the default) checks the real pending inputs; `preview` prints the full
combined Markdown without modifying the checkout. The existing full candidate
Python test lane checks actual pending inputs and runs the release-preparation
regressions. Trusted Markdown checks still apply. Fragment paths are not added
to the trusted docs-only allowlist, so a fragment-only change conservatively
uses full validation; no CI or merge policy is weakened. Ordinary PR validation
never collects notes. Reviewers check the fragment, not an incidental change
to the shared Unreleased list. Previously open branches that already edit
`RELEASE_NOTE.md` may finish under the existing format; no forced migration or
rewriting of accepted history is required. If a previously open branch adds the
same text as a fragment, reconcile it before collection.

### Release preparation

GE has no checked-in automated distribution/tag/release workflow. Before the
existing owner-approved version/tag/release procedure, use the following local
release-preparation entry point. Do not run `collect` during ordinary feature
work or PR validation.

```sh
python3 -B tools/release_notes.py check
python3 -B tools/release_notes.py preview
python3 -B tools/release_notes.py collect
git diff --cached -- RELEASE_NOTE.md release-notes
```

`collect` requires the note and fragment inputs to be ordinary, tracked and
unchanged in the index/worktree. It validates the entire set, checks one Git
patch against the index and worktree, then stages the combined Unreleased note
and exact fragment deletions. It leaves unrelated files alone, retains existing
Unreleased text, released headings and history byte-for-byte, and changes no
version metadata. An empty set is a no-op, including a repeated run after
successful collection. If validation or Git's preflight refuses, it makes no
edits; resolve the refusal rather than dropping notes. If interrupted during
application, inspect `git status` and the staged diff, and finish or restore only
the affected release-note inputs using Git before retrying. Never rerun against
partial or conflicting note edits to force completion.

After reviewing the staged collection, the owner may separately prepare the
versioned section and authorize its commit/tag/distribution under the existing
release rules. The tool does not commit, create tags, publish releases or deploy.
The canonical file and its release-section format remain unchanged; no
installed SDK artifact or consumer release workflow changes.
