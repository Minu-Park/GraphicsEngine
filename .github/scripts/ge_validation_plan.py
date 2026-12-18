"""Select hosted GE lanes from a verified prospective squash and its event base."""

import os
import re
import subprocess
import sys
from pathlib import Path

from ge_documentation_policy import check_markdown, is_markdown, markdown_anchors

SHA = re.compile(r"[0-9a-f]{40}")
GUIDE = re.compile(rb"docs/(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+\.md")


def is_doc(path: bytes) -> bool:
    return path in {b"README.md", b"RELEASE_NOTE.md"} or (
        path.rsplit(b"/", 1)[-1] != b"AGENTS.md" and GUIDE.fullmatch(path) is not None
    )


def records(diff: bytes) -> list[tuple[bytes, bytes, bytes, bytes]] | None:
    if not diff or not diff.endswith(b"\0"):
        return None
    fields = diff[:-1].split(b"\0")
    if len(fields) % 2:
        return None
    changes = []
    for header, path in zip(fields[::2], fields[1::2]):
        data = header.split()
        if len(data) != 5 or not path:
            return None
        old_mode, new_mode, _, _, status = data
        changes.append((path, old_mode, new_mode, status))
    return changes


def classify(diff: bytes) -> str:
    """Only additions/modifications of named regular Markdown files can skip builds."""
    changes = records(diff)
    if changes and all(
        is_doc(path)
        and new_mode == b"100644"
        and (status, old_mode) in {(b"A", b":000000"), (b"M", b":100644")}
        for path, old_mode, new_mode, status in changes
    ):
        return "docs"
    return "full"


def validate_changed_markdown(changes: list[tuple[bytes, bytes, bytes, bytes]], head: str) -> tuple[int, int]:
    modified = {
        path.decode("utf-8", "surrogateescape"): status
        for path, _, _, status in changes
        if is_markdown(path.decode("utf-8", "surrogateescape"))
    }
    if not modified:
        return 0, 0
    targets = set(modified)
    entries = {}
    for record in git("ls-tree", "-r", "-t", "-l", "--full-tree", "-z", head).split(b"\0"):
        if record:
            metadata, path = record.split(b"\t", 1)
            mode, kind, oid, size = metadata.split()
            entries[path.decode("utf-8", "surrogateescape")] = (mode, kind, oid, size)
    documents = {
        path for path, (mode, kind, _, _) in entries.items()
        if mode in {b"100644", b"100755"} and kind == b"blob" and is_markdown(path)
    }
    if len(documents) > 512 or sum(int(entries[path][3]) for path in documents) > 16 * 1024 * 1024:
        raise ValueError("Changed Markdown requires an inbound link scan beyond the documented 512-file/16 MiB bound")
    blobs = {}
    anchor_cache = {}

    def read_doc(path: str) -> bytes:
        if path not in documents:
            raise ValueError(f"{path!r}: documentation must be tracked as a regular file")
        if path not in blobs:
            blobs[path] = git("cat-file", "blob", entries[path][2].decode("ascii"))
        return blobs[path]

    def tracked(path: str) -> bool:
        return path in entries

    def anchors_for(path: str) -> set[str]:
        if path not in anchor_cache:
            anchor_cache[path] = markdown_anchors(read_doc(path))
        return anchor_cache[path]

    changed_docs = {path for path, status in modified.items() if status != b"D"}
    for path in sorted(changed_docs):
        check_markdown(path, read_doc(path), tracked, anchors_for)
    inbound_sources = documents - changed_docs
    for path in sorted(inbound_sources):
        check_markdown(path, read_doc(path), tracked, anchors_for, only_targets=targets)
    return len(changed_docs), len(inbound_sources)


def git(*args: str) -> bytes:
    return subprocess.run(
        ["git", *args], check=True, capture_output=True, timeout=30
    ).stdout


def compare_squash_scope(old_base: str, base: str, result: str) -> None:
    """Re-check current documentation and refuse a previous docs-only binary proof."""
    if any(SHA.fullmatch(value) is None for value in (old_base, base, result)):
        raise ValueError("expected three full commits for squash scope comparison")
    older, current = [
        git("diff", "--raw", "-z", "--no-renames", "--no-ext-diff", "--no-textconv", start, result, "--")
        for start in (old_base, base)
    ]
    old_rows, rows = records(older), records(current)
    if not old_rows or not rows:
        raise ValueError("cannot classify both nonempty exact squash deltas")
    if classify(older) == "docs" and classify(current) == "full":
        raise ValueError("previous CI validated only documentation; current squash needs full validation")
    validate_changed_markdown(rows, result)
    print("compatible")


def plan(base: str, head: str) -> tuple[str, str]:
    if not SHA.fullmatch(base) or not SHA.fullmatch(head):
        raise ValueError("Expected full pull request base and head commit IDs")
    if git("rev-parse", "HEAD").strip().decode("ascii") != head:
        raise ValueError("Checkout does not match the pull request source head")
    try:
        diff = git("diff", "--raw", "-z", "--no-renames", "--no-ext-diff",
                   "--no-textconv", base, head, "--")
    except (subprocess.SubprocessError, OSError):
        return "full", "could not compare both exact revisions"
    scope = classify(diff)
    checked, inbound = validate_changed_markdown(records(diff) or [], head)
    reason = "only recognized Markdown files changed" if scope == "docs" else "full build required"
    return scope, f"{reason}; validated {checked} changed Markdown files and {inbound} inbound-link sources"


def main() -> None:
    base = os.environ["GE_VALIDATION_BASE"]
    head = os.environ["GE_VALIDATION_HEAD"]
    scope, reason = plan(base, head)
    print(f"GE validation scope: {scope} ({reason}); {base} -> {head}")
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        output.write(f"scope={scope}\nhead_sha={head}\nbase_sha={base}\n")


if __name__ == "__main__":
    if len(sys.argv) == 5 and sys.argv[1] == "--compare-squash-scope":
        try:
            compare_squash_scope(*sys.argv[2:])
        except (ValueError, OSError, subprocess.SubprocessError) as exc:
            raise SystemExit(str(exc)) from exc
    elif len(sys.argv) == 1:
        main()
    else:
        raise SystemExit("unrecognized validation planner arguments")
