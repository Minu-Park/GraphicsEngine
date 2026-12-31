#!/usr/bin/env python3
"""Check, preview and collect independent GE release notes without publishing."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import difflib
from pathlib import Path
import re
import secrets
import stat
import subprocess
import sys
import unicodedata


NOTE = "RELEASE_NOTE.md"
DIRECTORY = "release-notes"
SLUG = re.compile(r"[a-z0-9]+(?:-[a-z0-9]+)*")
FILENAME = re.compile(r"[a-z0-9]+(?:-[a-z0-9]+)*-[0-9a-f]{12}\.md")
HEADING = re.compile(r"^##[ \t]+")
LINK = re.compile(r"\]\s*[\[(]|<\s*/?a(?:\s|>)|<!--", re.IGNORECASE)
INLINE_CODE = re.compile(r"(`+).*?\1")


@dataclass(frozen=True)
class Fragment:
    path: str
    data: bytes
    bullets: tuple[str, ...]


@dataclass(frozen=True)
class Plan:
    original: bytes
    combined: bytes
    fragments: tuple[Fragment, ...]


def regular_bytes(path: Path) -> bytes:
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError(f"{path.name}: expected a regular file, not a link or directory")
    return path.read_bytes()


def text_of(data: bytes, name: str) -> str:
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{name}: expected UTF-8") from exc
    if text.startswith("\ufeff") or "\0" in text or not text.endswith("\n"):
        raise ValueError(f"{name}: expected UTF-8 without BOM/NUL and a final newline")
    # A CRLF checkout is legitimate. Mixed endings or lone CR are ambiguous.
    if "\r\n" in text and "\n" in text.replace("\r\n", ""):
        raise ValueError(f"{name}: mixed line endings")
    if "\r" in text.replace("\r\n", ""):
        raise ValueError(f"{name}: lone carriage return")
    return text.replace("\r\n", "\n")


def fragment_of(path: str, data: bytes) -> Fragment:
    name = Path(path).name
    if len(name) > 120 or FILENAME.fullmatch(name) is None:
        raise ValueError(f"{path}: expected <change-slug>-<12-hex-id>.md (at most 120 characters)")
    bullets = tuple(text_of(data, path).split("\n")[:-1])
    if not bullets:
        raise ValueError(f"{path}: empty fragment")
    for line in bullets:
        if (not line.startswith("- ") or not line[2:].strip()
                or line[2:] != line[2:].strip()
                or any(unicodedata.category(char).startswith("C") or char in "\u2028\u2029" for char in line)):
            raise ValueError(f"{path}: use nonempty, single-line '- ' bullets without trailing whitespace")
        # Moving a Markdown link to the repository root can change its target.
        # Notes are self-contained; plain absolute URLs remain portable.
        if LINK.search(INLINE_CODE.sub("", line)):
            raise ValueError(f"{path}: use self-contained text/inline code or a plain absolute URL, not Markdown links or HTML comments")
    return Fragment(path, data, bullets)


def plan_notes(note: bytes, fragments: list[Fragment]) -> Plan:
    text = text_of(note, NOTE)
    lines = [line + "\n" for line in text.split("\n")[:-1]]
    headings = [i for i, line in enumerate(lines) if HEADING.match(line)]
    unreleased = [i for i, line in enumerate(lines) if line.rstrip("\n") == "## Unreleased"]
    if len(unreleased) != 1 or not headings or headings[0] != unreleased[0]:
        raise ValueError(f"{NOTE}: expected one first '## Unreleased' section")
    start = unreleased[0]
    end = headings[1] if len(headings) > 1 else len(lines)
    if any(line.startswith(("<<<<<<<", "=======", ">>>>>>>")) for line in lines):
        raise ValueError(f"{NOTE}: unresolved conflict marker")
    legacy = {unicodedata.normalize("NFC", line.rstrip()) for line in lines[start + 1:end]
              if line.startswith("- ")}
    ordered = tuple(sorted(fragments, key=lambda item: item.path))
    seen_names: set[str] = set()
    seen_bullets = dict.fromkeys(legacy, NOTE + " Unreleased")
    added: list[str] = []
    for fragment in ordered:
        if fragment.path in seen_names:
            raise ValueError(f"{fragment.path}: duplicate fragment path")
        seen_names.add(fragment.path)
        for bullet in fragment.bullets:
            key = unicodedata.normalize("NFC", bullet)
            if key in seen_bullets:
                raise ValueError(f"{fragment.path}: duplicate bullet already in {seen_bullets[key]}")
            seen_bullets[key] = fragment.path
            added.append(bullet)
    if not ordered:
        return Plan(note, note, ordered)
    # Insert immediately after the heading, leaving every pre-existing byte
    # (including the entire legacy Unreleased and all release sections) intact.
    eol = b"\r\n" if b"\r\n" in note else b"\n"
    offset = len(eol.join(line.rstrip("\n").encode("utf-8") for line in lines[:start + 1])) + len(eol)
    insertion = eol + eol.join(line.encode("utf-8") for line in added) + eol
    if not note[offset:].startswith(eol):
        insertion += eol
    return Plan(note, note[:offset] + insertion + note[offset:], ordered)


def read_plan(root: Path) -> Plan:
    note = regular_bytes(root / NOTE)
    directory = root / DIRECTORY
    if not directory.exists() and not directory.is_symlink():
        return plan_notes(note, [])
    if not stat.S_ISDIR(directory.lstat().st_mode):
        raise ValueError(f"{DIRECTORY}: expected a regular directory")
    fragments = []
    for path in sorted(directory.iterdir(), key=lambda entry: entry.name):
        data = regular_bytes(path)
        if path.name != "README.md":
            fragments.append(fragment_of(f"{DIRECTORY}/{path.name}", data))
    return plan_notes(note, fragments)


def git(root: Path, *args: str, data: bytes | None = None) -> bytes:
    result = subprocess.run(["git", *args], cwd=root, input=data, capture_output=True, check=False)
    if result.returncode:
        detail = result.stderr.decode("utf-8", errors="replace").strip()
        raise ValueError(f"git {' '.join(args)} refused: {detail}")
    return result.stdout


def index_data(root: Path, path: str) -> bytes:
    row = git(root, "ls-files", "--stage", "-z", "--", path)
    match = re.fullmatch(rb"100644 [0-9a-f]+ 0\t" + re.escape(path.encode()) + rb"\0", row)
    if not match:
        raise ValueError(f"{path}: collection requires an ordinary tracked 100644 file")
    return git(root, "show", f":{path}")


def patch_for(path: str, original: bytes, updated: bytes | None) -> bytes:
    a, b = f"a/{path}".encode(), f"b/{path}".encode()
    patch = b"diff --git " + a + b" " + b + b"\n"
    if updated is None:
        patch += b"deleted file mode 100644\n"
    patch += b"".join(difflib.diff_bytes(difflib.unified_diff,
        original.splitlines(keepends=True), (updated or b"").splitlines(keepends=True),
        fromfile=a, tofile=b if updated is not None else b"/dev/null"))
    return patch


def fragment_paths(data: bytes) -> set[str]:
    return {path.decode("utf-8") for path in data.split(b"\0") if path
            and path != f"{DIRECTORY}/README.md".encode()}


def collect(root: Path) -> int:
    working = read_plan(root)
    if Path(git(root, "rev-parse", "--show-toplevel").decode().strip()).resolve() != root.resolve():
        raise ValueError("collection requires the repository root")
    tracked = fragment_paths(git(root, "ls-files", "-z", "--", DIRECTORY))
    if tracked != {fragment.path for fragment in working.fragments}:
        raise ValueError("commit or restore pending release-note edits before collection; checkout and index fragments differ")
    # Use canonical index bytes so the checked patch also works in CRLF checkouts.
    # Verify the current worktree has the same text (including any ignored files).
    canonical_note = index_data(root, NOTE)
    if text_of(canonical_note, NOTE) != text_of(working.original, NOTE):
        raise ValueError(f"{NOTE}: commit or restore pending release-note edits; checkout differs from tracked content")
    if not working.fragments:
        # An empty index/worktree is a no-op only if HEAD already had no
        # pending fragments, or a complete collection is staged. In particular,
        # manually staging deletions must not make missing notes look collected.
        previous = fragment_paths(git(root, "ls-tree", "-r", "--name-only", "-z", "HEAD", "--", DIRECTORY))
        if previous:
            original = git(root, "show", f"HEAD:{NOTE}")
            fragments = [fragment_of(path, git(root, "show", f"HEAD:{path}")) for path in previous]
            if plan_notes(original, fragments).combined != canonical_note:
                raise ValueError("pending fragments were removed without staging their complete collection; restore them before retrying")
        return 0
    if git(root, "status", "--porcelain=v1", "--untracked-files=all", "--", NOTE, DIRECTORY):
        raise ValueError("commit or restore pending release-note edits before collection")
    canonical_fragments = []
    for fragment in working.fragments:
        data = index_data(root, fragment.path)
        candidate = fragment_of(fragment.path, data)
        if candidate.bullets != fragment.bullets:
            raise ValueError(f"{fragment.path}: checkout differs from tracked content")
        canonical_fragments.append(candidate)
    plan = plan_notes(canonical_note, canonical_fragments)
    patch = patch_for(NOTE, plan.original, plan.combined) + b"".join(
        patch_for(fragment.path, fragment.data, None) for fragment in plan.fragments)
    # Git checks the complete patch against both index and worktree before
    # applying any file edits. The result is staged for the owner to inspect;
    # no commit, version, tag, release or push is made by this command.
    git(root, "apply", "--index", "--check", "--whitespace=nowarn", data=patch)
    git(root, "apply", "--index", "--whitespace=nowarn", data=patch)
    return len(plan.fragments)


def new_fragment(root: Path, slug: str, notes: list[str]) -> str:
    if not SLUG.fullmatch(slug) or len(slug) > 104:
        raise ValueError("use a lowercase ASCII slug of at most 104 characters, e.g. 379-short-change")
    if any("\n" in note or "\r" in note for note in notes):
        raise ValueError("each new-note argument must be a single line")
    current = read_plan(root)
    path = f"{DIRECTORY}/{slug}-{secrets.token_hex(6)}.md"
    data = "".join(f"- {note}\n" for note in notes).encode("utf-8")
    candidate = fragment_of(path, data)
    plan_notes(current.original, [*current.fragments, candidate])
    (root / DIRECTORY).mkdir(exist_ok=True)
    with (root / path).open("xb") as stream:
        stream.write(data)
    return path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent,
                        help="repository root (defaults to this tool's checkout)")
    commands = parser.add_subparsers(dest="command")
    commands.add_parser("check", help="validate notes without writing (default)")
    commands.add_parser("preview", help="write the combined Markdown to stdout; no edits")
    commands.add_parser("collect", help="stage the combined note and consumed fragment deletions")
    new = commands.add_parser("new", help="create one uniquely named, untracked fragment")
    new.add_argument("slug")
    new.add_argument("notes", nargs="+")
    args = parser.parse_args(argv)
    try:
        root = args.root.resolve()
        if args.command == "new":
            print(new_fragment(root, args.slug, args.notes))
        elif args.command == "collect":
            count = collect(root)
            print(f"Collected {count} release-note fragment(s); inspect git diff --cached" if count
                  else "No pending release-note fragments")
        else:
            plan = read_plan(root)
            if args.command == "preview":
                sys.stdout.buffer.write(plan.combined)
            else:
                print(f"Validated {len(plan.fragments)} release-note fragment(s)")
        return 0
    except (OSError, ValueError) as exc:
        print(f"release notes refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
