"""Select hosted GE lanes from a verified PR head and its event base."""

import os
import re
import subprocess
from pathlib import Path

from ge_documentation_policy import check_markdown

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


def validate_changed_markdown(changes: list[tuple[bytes, bytes, bytes, bytes]], head: str) -> int:
    def tracked(path: str) -> bool:
        try:
            return git("cat-file", "-t", f"{head}:{path}").strip() in {b"blob", b"tree"}
        except subprocess.CalledProcessError:
            return False

    count = 0
    for path, _, new_mode, status in changes:
        if status == b"D" or not (
            is_doc(path)
            or path == b"AGENTS.md"
            or path in {b"workbench/README.md", b"workbench/ARCHITECTURE.md"}
        ):
            continue
        doc = path.decode("ascii")
        if new_mode not in {b"100644", b"100755"}:
            raise ValueError(f"{doc}: documentation must be tracked as a regular file")
        check_markdown(doc, git("show", f"{head}:{doc}"), tracked)
        count += 1
    return count


def git(*args: str) -> bytes:
    return subprocess.run(
        ["git", *args], check=True, capture_output=True, timeout=30
    ).stdout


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
    checked = validate_changed_markdown(records(diff) or [], head)
    reason = "only recognized Markdown files changed" if scope == "docs" else "full build required"
    return scope, f"{reason}; validated {checked} changed Markdown files"


def main() -> None:
    base = os.environ["GE_VALIDATION_BASE"]
    head = os.environ["GE_VALIDATION_HEAD"]
    scope, reason = plan(base, head)
    print(f"GE validation scope: {scope} ({reason}); {base} -> {head}")
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        output.write(f"scope={scope}\nhead_sha={head}\nbase_sha={base}\n")


if __name__ == "__main__":
    main()
