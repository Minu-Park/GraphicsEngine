"""Read-only comparison of a PR branch and GitHub's current test merge."""

from __future__ import annotations

from dataclasses import dataclass
import re

SHA = re.compile(r"[0-9a-f]{40}")
ZERO = "0" * 40
DOC = re.compile(r"docs/(?:architecture|design|features)/(?:[A-Za-z0-9][A-Za-z0-9_.-]*/)*"
                 r"[A-Za-z0-9][A-Za-z0-9_.-]*\.md")
POLICY_NAME = re.compile(r"(?:agents|codeowners|index|memory|readme)(?:/|\.md$)|"
                         r"acceptance|contract|ownership|policy|(?:^|[./_-])"
                         r"(?:api|build|cmake|dependency|deploy|install|package|release|sdk|toolchain|validation|workflow)"
                         r"(?=$|[./_-])", re.I)
SOURCE = re.compile(r"(?:src|tests)/(?:[A-Za-z0-9][A-Za-z0-9_.-]*/)*"
                    r"[A-Za-z0-9][A-Za-z0-9_.-]*\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx)")
PROTECTED_SOURCE = re.compile(r"/(?:cmake|deploy|installer|package|sdk|update)(?:/|$)", re.I)


class PreviewRefused(ValueError):
    pass


def plain_prose(path: str) -> bool:
    # Keep workflow, release, integration, examples, SDK/API acceptance and
    # machine-readable files out even though some are themselves Markdown.
    return bool(DOC.fullmatch(path) and not POLICY_NAME.search(path[5:])
                and not path.casefold().startswith("docs/features/api/")
                and ".." not in path)


@dataclass(frozen=True)
class Change:
    path: str
    old: str
    new: str
    kind: str
    old_mode: str
    new_mode: str

    def plain_file(self) -> bool:
        return (self.new_mode == "100644" and self.new != ZERO
                and ((self.kind == "M" and self.old_mode == "100644" and self.old != ZERO)
                     or (self.kind == "A" and self.old_mode == "000000" and self.old == ZERO)))


def changes(git, before: str, after: str) -> tuple[Change, ...]:
    raw = git("--no-replace-objects", "diff", "--raw", "-z", "--no-abbrev", "--no-renames",
              "--no-ext-diff", "--no-textconv", "--ignore-submodules=none", before, after, "--")
    if not raw:
        return ()
    fields = raw.split("\0")
    if fields.pop() != "" or len(fields) % 2:
        raise PreviewRefused("unrecognized tree diff")
    result = []
    for header, path in zip(fields[::2], fields[1::2]):
        match = re.fullmatch(r":([0-7]{6}) ([0-7]{6}) ([0-9a-f]{40}) ([0-9a-f]{40}) ([A-Z])", header)
        if not match or not path:
            raise PreviewRefused("unrecognized tree diff entry")
        old_mode, new_mode, old, new, kind = match.groups()
        result.append(Change(path, old, new, kind, old_mode, new_mode))
    return tuple(result)


def read_refs(git, number: int) -> tuple[str, str, str]:
    names = ("refs/heads/main", f"refs/pull/{number}/head", f"refs/pull/{number}/merge")
    output = git("ls-remote", "--refs", "origin", *names)
    result = {}
    for row in output.splitlines():
        oid, separator, name = row.partition("\t")
        if not separator or not SHA.fullmatch(oid) or name not in names or name in result:
            raise PreviewRefused("unexpected GitHub ref advertisement")
        result[name] = oid
    if set(result) != set(names):
        raise PreviewRefused("main, PR head or GitHub test merge ref unavailable")
    return tuple(result[name] for name in names)


def metadata(pr: dict, number: int, repo: str, expected_head: str | None) -> tuple[str, str]:
    if not isinstance(pr, dict):
        raise PreviewRefused("cannot verify GitHub PR metadata")
    head, base = pr.get("head"), pr.get("base")
    if any(not isinstance(side, dict) or not isinstance(side.get("repo"), dict)
           for side in (head, base)):
        raise PreviewRefused("cannot verify GitHub PR ref/repository metadata")
    body = pr.get("body") or ""
    if (pr.get("number") != number or pr.get("state") != "open" or pr.get("draft") is not False
            or pr.get("mergeable") is not True or base.get("ref") != "main"
            or head.get("ref") in (None, "", "main")
            or head["repo"].get("full_name") != repo
            or base["repo"].get("full_name") != repo or pr.get("stack") is not None
            or not isinstance(body, str)
            or re.search(r"^\s*(?:merge:\s*delegator-only|merges after:|depends on:)", body, re.I | re.M)):
        raise PreviewRefused("requires one open, mergeable same-repository ordinary PR targeting main")
    candidate, merge = head.get("sha"), pr.get("merge_commit_sha")
    if (not isinstance(candidate, str) or not isinstance(merge, str)
            or not SHA.fullmatch(candidate) or not SHA.fullmatch(merge)
            or (expected_head is not None and candidate != expected_head)):
        raise PreviewRefused("PR head or GitHub test merge SHA could not be verified")
    return candidate, merge


def inspect(git, load_pr, validate_docs, number: int, repo: str, expected_head: str | None = None):
    if number < 1:
        raise PreviewRefused("expected a positive PR number")
    if git("replace", "--list").strip():
        raise PreviewRefused("local Git replacement objects prevent an exact preview")
    pr_before = metadata(load_pr(), number, repo, expected_head)
    base, head, merge = read_refs(git, number)
    if pr_before != (head, merge):
        raise PreviewRefused("PR metadata and GitHub refs disagree; retry the preview")

    # Object-only fetch: no remote writes, tracking refs, checkout or tags.
    git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "--recurse-submodules=no", "--no-auto-maintenance",
        "origin", "refs/heads/main",
        f"refs/pull/{number}/head", f"refs/pull/{number}/merge")
    if git("--no-replace-objects", "rev-list", "--parents", "-n", "1", merge).split() != [merge, base, head]:
        raise PreviewRefused("GitHub test merge does not have the exact live main and PR head as parents")
    fork_line = git("--no-replace-objects", "merge-base", "--all", base, head).split()
    if len(fork_line) != 1 or not SHA.fullmatch(fork_line[0]):
        raise PreviewRefused("cannot determine a single PR comparison base")
    fork, = fork_line
    reviewed = changes(git, fork, head)
    if not reviewed:
        raise PreviewRefused("PR has no changes against its comparison base")
    for entry in reviewed:
        if not entry.plain_file() or not plain_prose(entry.path):
            raise PreviewRefused(f"PR change is outside ordinary added/edited prose: {entry.path!r}")
    for entry in changes(git, fork, base):
        if (not entry.plain_file() or not (plain_prose(entry.path)
                or (SOURCE.fullmatch(entry.path) and not PROTECTED_SOURCE.search(entry.path)
                    and ".." not in entry.path))):
            raise PreviewRefused(f"main advanced through a protected or unclassified input: {entry.path!r}")
    if reviewed != changes(git, base, merge):
        raise PreviewRefused("GitHub test merge does not preserve the exact PR-branch documentation delta")

    tree = git("--no-replace-objects", "rev-parse", f"{merge}^{{tree}}").strip()
    if not SHA.fullmatch(tree):
        raise PreviewRefused("cannot identify the exact GitHub test merge tree")
    docs_result = validate_docs(base, merge, reviewed)
    if (metadata(load_pr(), number, repo, expected_head) != pr_before
            or read_refs(git, number) != (base, head, merge)):
        raise PreviewRefused("PR or main changed while checking the candidate; retry the preview")
    return base, head, merge, tree, docs_result


def report(result) -> None:
    base, head, merge, tree, docs = result
    print("Documentation preview only (not merge authorization or CI evidence).")
    print(f"Current main: {base}\nExact PR head: {head}\nGitHub test merge: {merge}\nChecked tree: {tree}")
    print(f"Exact PR-branch documentation delta was preserved; {docs}")
    print("No PR branch update or CI was started. Approval and normal merge gates are unchanged.")
