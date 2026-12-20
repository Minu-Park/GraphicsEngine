"""Shared, fail-closed GitHub preflight for the GraphicsEngine Git commands."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
from time import sleep
from urllib.parse import quote

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from owner_override import Request as OwnerOverrideRequest

ROOT = Path(__file__).resolve().parents[2]
REPO = "Minu-Park/GraphicsEngine"
MAIN = "main"
WORKFLOW = ".github/workflows/validation.yml"
DISPATCH_API_VERSION = "2026-03-10"
READ_BACKOFF = (0, 0.5, 1, 2)
CHECK = "GE Validation"
LEGACY_OWNER_CHECK = "GE Owner Check (not merge evidence)"
LEGACY_OWNER_APPROVAL_CHECK = "GE Owner Validation"
REVIEW_NODE_ID = re.compile(r"[A-Za-z0-9_-]{1,160}")
OWNER_LOGIN = "minu-park"
OWNER_ID = 139185865
REVIEW_MARKED_FINDING = re.compile(r"\[\s*(?:severity[ \t]*[:：][ \t]*)?P[0-3](?=\s|[\]·/:;–-])", re.I)
REVIEW_ADVISORY = re.compile(
    # A single colon labels a finding; C++ scope delimiters are not labels.
    r"(?<!\w)(?:P[0-3]`*[ \t]*(?:[:：](?![:：])|[·/–-]|제안\b|suggestions?\b)"
    r"|(?:suggestions?|제안|수정[ \t]*필요|변경[ \t]*요청|changes? requested)[ \t]*[:：])", re.I,
)
# Native review prose can discuss a range like "P0–P3", which is not an
# explicit finding. Only bare labels, marked labels, or named suggestions veto it.
REVIEW_INLINE_LABEL = re.compile(
    r"(?<!\w)(?:P[0-3]`*[ \t]*(?:[:：](?![:：])|(?:[·/–-][ \t]*)?(?:제안|suggestions?)\b)"
    r"|(?:suggestions?|제안)[ \t]*[:：])", re.I,
)
OWNER_BARE_FINDING = re.compile(
    r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*(?:Severity\s*[:：]\s*)?P[0-3](?=\s|\||$)", re.I,
)
OWNER_VERDICT_MARKER = re.compile(
    r"(?<!\w)(?:판정|verdict)`*[ \t]*[:：](?![:：])"
    # Korean compound labels have no word boundary before 판정. Require a
    # recognizable review decision there, not unrelated classifiers such as
    # 품질판정: nominal range.
    r"|판정`*[ \t]*[:：](?![:：])[ \t]*`*"
    r"(?:승인|수정[ \t]*필요|변경[ \t]*요청|반려|거부)(?!\w)",
    re.I,
)
SHA = re.compile(r"[0-9a-f]{40}")
TRUSTED_ASSOCIATIONS = {"OWNER", "MEMBER", "COLLABORATOR"}
WRITE_ACCESS = {"admin", "maintain", "write"}
REVIEW_FINDING = re.compile(
    r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*(?:Severity\s*:\s*)?"
    r"(?:\[P[0-3]\]|P[0-3])(?=\s|[:：](?![:：])|\||$)", re.I,
)
REVIEW_VERDICT = re.compile(
    r"^(?:(?:#{1,6}|[-+]|\d+[.)])\s+)?판정\s*:\s*(승인|변경 요청|수정 필요)\s*$"
)
SELF_REVIEW_MARKER = re.compile(
    r"^(?:(?:#{1,6}|[-+]|\d+[.)])\s+)?(?:자체[ \t]*리뷰|self[ -]review)(?=\s*[:：]|$)", re.I,
)
ORIGIN = {
    f"https://github.com/{REPO}",
    f"git@github.com:{REPO}",
    f"ssh://git@github.com/{REPO}",
}
ORIGIN = {entry.casefold() for entry in ORIGIN}

AI_TOOLS = r"(?:dot|codex|chatgpt|copilot|claude|cursor|gemini|qwen|deepseek|opencode|aider)"
AI_NAME = re.compile(rf"^{AI_TOOLS}(?: (?:ai|bot|cli|code|agent))?(?:\[bot\])?$", re.I)
GENERATED_BY = re.compile(rf"\bgenerated\s+(?:with|by)\s+\[?{AI_TOOLS}\b", re.I)
CO_AUTHOR = re.compile(r"^[ \t]*Co-authored-by:[ \t]*(.*?)\s*<([^>]+)>\s*$", re.I | re.M)
DELEGATOR_ONLY = re.compile(r"^\s*Merge:\s*delegator-only\s*$", re.I | re.M)
PREREQUISITES = re.compile(r"^\s*(?:Merges after|Depends on):([^\r\n]*)$", re.I | re.M)
DEPENDENCY_LIST = re.compile(r"\s*#([1-9][0-9]*)(?:[ ,]+#[1-9][0-9]*)*\s*")
PROJECT_VERSION = re.compile(r"(?im)^[ \t]*project\s*\(\s*GraphicsEngine\s+VERSION\s+([0-9]+(?:\.[0-9]+){1,3})\b")
OWNER_PATHS = ("CODEOWNERS", ".github/CODEOWNERS", "docs/CODEOWNERS")
TRUSTED_POLICY_PATHS = (".github/workflows", ".github/scripts", "tools/git")
PREVIEW_TOOL = "tools/git/docs_merge_preview.py"
WINDOWS_VALIDATION = re.compile(r"^(?:#{1,6}\s+)?Local Windows validation\s*\(([0-9a-f]{7,40})\)\s*$", re.I)
WINDOWS_RESULT = re.compile(r"^Result:\s*(passed|failed)\s*$", re.I)
WINDOWS_SCOPE = re.compile(r"^Scope:[ \t]*(\S.*)$", re.I)


class Refused(RuntimeError):
    """An input, precondition or remote check could not be verified."""


class IndependentApprovalMissing(Refused):
    """A clean independent approval was absent, not vetoed."""


def command(*args: str, input_text: str | None = None, timeout: float = 120) -> str:
    try:
        result = subprocess.run(args, cwd=ROOT, input=input_text, capture_output=True,
                                text=True, errors="surrogateescape", timeout=timeout, check=False,
                                env={**os.environ, 'GIT_OPTIONAL_LOCKS': '0',
                                     'GIT_NO_REPLACE_OBJECTS': '1'})
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise Refused(f"{args[0]} could not complete: {exc}") from exc
    if result.returncode:
        detail = result.stderr.strip() or f"exit {result.returncode}"
        raise Refused(f"{args[0]} {args[1]} failed: {detail}")
    return result.stdout


def git(*args: str) -> str:
    return command("git", *args)


def git_blob(revision_path: str) -> bytes:
    """Read an exact blob without locale decoding or newline conversion."""
    try:
        result = subprocess.run(
            ("git", "cat-file", "blob", revision_path), cwd=ROOT,
            capture_output=True, timeout=120, check=False,
            env={**os.environ, "GIT_OPTIONAL_LOCKS": "0", "GIT_NO_REPLACE_OBJECTS": "1"},
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise Refused(f"cannot read trusted policy blob {revision_path}: {exc}") from exc
    if result.returncode:
        raise Refused(f"cannot read trusted policy blob {revision_path}")
    return result.stdout


def api(path: str, *, method: str = "GET", pages: bool = False,
        fields: dict | None = None, query: tuple[str, ...] = (), timeout: float = 120):
    args = ["gh", "api", "--hostname", "github.com", "-X", method]
    if pages:
        args += ["--paginate", "--slurp"]
    args += [f"repos/{REPO}/{path}" if path else f"repos/{REPO}"]
    for param in query:
        args += ["-f", param]
    if fields is not None:
        args += ["--input", "-"]
    try:
        return json.loads(command(*args, input_text=None if fields is None else json.dumps(fields), timeout=timeout))
    except json.JSONDecodeError as exc:
        raise Refused(f"GitHub did not return JSON for {path}") from exc


def pages(path: str, *, query: tuple[str, ...] = ()) -> list[dict]:
    result = api(path, pages=True, query=query)
    if not isinstance(result, list) or not result or any(not isinstance(page, list) for page in result):
        raise Refused(f"GitHub did not return complete paged data for {path}")
    rows = [row for page in result for row in page]
    if any(not isinstance(row, dict) for row in rows):
        raise Refused(f"GitHub returned malformed entries for {path}")
    return rows


def object_value(value, context: str) -> dict:
    if not isinstance(value, dict):
        raise Refused(f"invalid GitHub response: {context}")
    return value


def list_value(value, context: str) -> list[dict]:
    if not isinstance(value, list) or any(not isinstance(row, dict) for row in value):
        raise Refused(f"invalid GitHub response: {context}")
    return value


def positive_id(value, context: str) -> int:
    if type(value) is not int or value <= 0:
        raise Refused(f"invalid positive ID: {context}")
    return value


def sha(value, context: str) -> str:
    if not isinstance(value, str) or not SHA.fullmatch(value):
        raise Refused(f"cannot verify {context}: expected a full Git SHA")
    return value


def branch_name(value: str) -> str:
    if not value or value.startswith("-") or value == "HEAD":
        raise Refused("switch to a named work branch")
    git("check-ref-format", f"refs/heads/{value}")
    return value


def verify_origin() -> None:
    # Read and write must point to the same known repository. get-url expands URL rewrites.
    for flags in ((), ("--push",)):
        urls = git("remote", "get-url", *flags, "--all", "origin").splitlines()
        if len(urls) != 1 or urls[0].casefold().removesuffix(".git") not in ORIGIN:
            raise Refused(f"origin must have exactly one {'push' if flags else 'fetch'} URL: github.com/{REPO}")


def remote_tip(branch: str, *, optional: bool = False) -> str | None:
    ref = f"refs/heads/{branch_name(branch)}"
    output = git("ls-remote", "--refs", "origin", ref).splitlines()
    if not output and optional:
        return None
    fields = output[0].split("\t") if len(output) == 1 else []
    if len(fields) != 2 or fields[1] != ref:
        raise Refused(f"cannot verify origin/{branch}")
    return sha(fields[0], f"origin/{branch}")


def ancestor(older: str, newer: str, message: str) -> None:
    try:
        git("merge-base", "--is-ancestor", older, newer)
    except Refused as exc:
        # Dry-runs never fetch/write the checkout; explicit fetch may be needed first.
        raise Refused(f"{message}; fetch or integrate the latest remote commits, then retry") from exc


def current_branch() -> str:
    branch = branch_name(git("symbolic-ref", "--quiet", "--short", "HEAD").strip())
    if branch == MAIN:
        raise Refused("direct pushes to main are not allowed")
    return branch


def ai_identity(name: str, email: str) -> bool:
    address = email.strip().casefold()
    local, _, domain = address.partition("@")
    login_part = re.sub(r"^[0-9]+\+", "", local)
    return bool(AI_NAME.fullmatch(name.strip()) or
                (domain == "users.noreply.github.com" and AI_NAME.fullmatch(login_part)) or
                address in {"noreply@anthropic.com", "cursoragent@cursor.com", "noreply@aider.chat"})


def check_attribution(value: str, context: str) -> None:
    if GENERATED_BY.search(value) or any(ai_identity(name, email) for name, email in CO_AUTHOR.findall(value)):
        raise Refused(f"{context} carries AI-tool attribution; keep publication metadata clean")


def check_commit_policy(base: str, head: str) -> None:
    git("diff", "--no-ext-diff", "--check", f"{base}..{head}")
    rows = git("log", "--no-show-signature", "--format=%H%x1f%an%x1f%ae%x1f%cn%x1f%ce%x1f%B%x00",
               f"{base}..{head}").split("\0")
    for row in rows:
        if not row.strip():
            continue
        fields = row.lstrip("\r\n").split("\x1f", 5)
        if len(fields) != 6:
            raise Refused("cannot verify commit attribution metadata")
        oid, author, author_email, committer, committer_email, message = fields
        sha(oid, "saved commit")
        if ai_identity(author, author_email) or ai_identity(committer, committer_email):
            raise Refused(f"commit {oid[:12]} carries AI-tool Git identity; use an authorized repository identity")
        check_attribution(message, f"commit {oid[:12]}")


def require_delegator_for_metadata(base: str, head: str, body: str) -> None:
    if DELEGATOR_ONLY.search(body):
        raise Refused("the PR is marked delegator-only")
    paths = git("diff", "--name-only", "-z", f"{base}..{head}", "--", *OWNER_PATHS)
    if paths:
        raise Refused("ownership changes need the delegator to merge")
    if git("diff", "--name-only", "-z", f"{base}..{head}", "--", *TRUSTED_POLICY_PATHS):
        raise Refused("CI or merge-policy changes need the delegator to review and merge")
    versions = [PROJECT_VERSION.findall(git("show", f"{oid}:CMakeLists.txt")) for oid in (base, head)]
    if len(versions[0]) != 1 or versions[0] != versions[1]:
        raise Refused("a release/version change or unverifiable version needs the delegator to merge")


@dataclass(frozen=True)
class Candidate:
    branch: str
    base: str
    head: str


def snapshot_candidate(expected: str | None = None) -> Candidate:
    verify_origin()
    branch = current_branch()
    if git("status", "--porcelain", "--untracked-files=normal").strip():
        raise Refused("worktree has uncommitted changes; commit or set them aside first")
    head = sha(git("rev-parse", "HEAD").strip(), "local HEAD")
    if expected is not None and head != sha(expected, "expected head"):
        raise Refused("local HEAD does not match --expect-head")
    base = sha(remote_tip(MAIN), "main")
    if head == base:
        raise Refused("there are no commits to publish")
    return Candidate(branch, base, head)


def check_new_publication(candidate: Candidate) -> None:
    ancestor(candidate.base, candidate.head, "the work branch does not include current main")
    check_commit_policy(candidate.base, candidate.head)


def prepare(expected: str | None = None) -> Candidate:
    candidate = snapshot_candidate(expected)
    check_new_publication(candidate)
    return candidate


def push_candidate(candidate: Candidate, expected_remote: str | None, *, dry_run: bool) -> None:
    verify_origin()
    if (candidate.branch == MAIN or
        (current_branch(), git("rev-parse", "HEAD").strip()) != (candidate.branch, candidate.head)):
        raise Refused("the local branch or HEAD changed during preflight")
    if git("status", "--porcelain", "--untracked-files=normal").strip():
        raise Refused("the worktree changed during preflight")
    if remote_tip(MAIN) != candidate.base:
        raise Refused("main advanced during preflight; integrate it and retry")
    if remote_tip(candidate.branch, optional=True) != expected_remote:
        raise Refused("the remote work branch changed during preflight")
    if expected_remote:
        ancestor(expected_remote, candidate.head, "the push would overwrite remote work")
    if dry_run or expected_remote == candidate.head:
        return
    git("push", "--no-follow-tags", "--recurse-submodules=no", "origin",
        f"{candidate.head}:refs/heads/{candidate.branch}")
    if remote_tip(candidate.branch) != candidate.head:
        raise Refused("push completed but remote HEAD changed; inspect origin before retrying")


def repo_name(value) -> str:
    if not isinstance(value, dict):
        return ""
    name = value.get("full_name")
    return name.casefold() if isinstance(name, str) else ""


def login(value) -> str:
    if not isinstance(value, dict):
        return ""
    name = value.get("login")
    return name.casefold() if isinstance(name, str) else ""


def verify_pr(pr, number: int, *, ready: bool = False) -> dict:
    pr = object_value(pr, "pull request")
    if pr.get("number") != number or pr.get("state") != "open":
        raise Refused(f"PR #{number} is not open")
    for side in ("head", "base"):
        ref = object_value(pr.get(side), f"PR {side}")
        if repo_name(ref.get("repo")) != REPO.casefold():
            raise Refused("the PR must use branches in this GraphicsEngine repository (no fork)")
        sha(ref.get("sha"), f"PR {side}")
        if not isinstance(ref.get("ref"), str):
            raise Refused(f"PR {side} has no valid branch")
        branch_name(ref["ref"])
    if pr["base"]["ref"] != MAIN or pr["head"]["ref"] == MAIN:
        raise Refused("PR must target main from a work branch")
    if ready and pr.get("draft") is not False:
        raise Refused("PR is a draft or its review readiness could not be verified")
    if ready and pr.get("mergeable") is not True:
        raise Refused("GitHub has not confirmed the PR is mergeable; resolve conflicts or retry")
    if pr.get("html_url") != f"https://github.com/{REPO}/pull/{number}":
        raise Refused("cannot verify the PR link")
    return pr


def pull(number: int, *, ready: bool = False) -> dict:
    positive_id(number, "PR")
    return verify_pr(api(f"pulls/{number}"), number, ready=ready)


def branch_pull(branch: str) -> dict | None:
    rows = pages("pulls", query=("state=open", f"head={REPO.split('/')[0]}:{branch}", "per_page=100"))
    if not rows:
        return None
    if len(rows) != 1:
        raise Refused("more than one open PR for the work branch; publication is ambiguous")
    pr = verify_pr(rows[0], positive_id(rows[0].get("number"), "branch PR"))
    if pr["head"]["ref"] != branch:
        raise Refused("GitHub returned an open PR for a different work branch")
    return pr


def pr_binding(pr: dict) -> tuple:
    return (pr["number"], pr["base"]["ref"], pr["base"]["sha"], pr["head"]["ref"], pr["head"]["sha"])


def checked_timestamp(value, context: str) -> datetime:
    try:
        parsed = datetime.fromisoformat((value or "").replace("Z", "+00:00"))
        if parsed.utcoffset() is None:
            raise ValueError("timestamp lacks timezone")
    except (AttributeError, ValueError) as exc:
        raise Refused(f"cannot verify GitHub {context} timestamp") from exc
    return parsed


def review_order(item: dict, time_key: str) -> tuple[datetime, int]:
    return checked_timestamp(item.get(time_key), time_key), positive_id(item.get("id"), "GitHub evidence record ID")


def can_write(actor: str) -> bool:
    permission = object_value(api(f"collaborators/{quote(actor, safe='')}/permission"), "actor permission")
    if login(permission.get("user")) != actor:
        raise Refused("cannot verify the GitHub actor's permission")
    return permission.get("permission") in WRITE_ACCESS or permission.get("role_name") in WRITE_ACCESS


def verify_windows_sha(prefix: str, head: str) -> None:
    if prefix == head:
        return
    # The prefix is relevant to this head but may also identify another object.
    # Require both GitHub and the local Git database to resolve it unambiguously.
    local = git("rev-parse", f"--disambiguate={prefix}").splitlines()
    if local != [head]:
        raise Refused("local Windows validation SHA prefix is ambiguous or unavailable; provide the full SHA")
    result = object_value(api(f"commits/{prefix}"), "local Windows validation SHA prefix")
    if sha(result.get("sha"), "GitHub commit") != head:
        raise Refused("GitHub Windows validation SHA prefix does not resolve to the current head")


def check_windows_evidence(comments: list[dict], head: str) -> None:
    """Use only exact-head records from writers; passes never replace official CI.

    A later pass may supersede a failed record only with the identical explicit
    `Scope: ...`. An unscoped failure cannot silently disappear by posting an
    unscoped or unrelated pass.
    """
    failures = []
    scoped = {}
    allowed = {}
    verified_prefixes = set()
    for item in comments:
        author = login(item.get("user"))
        if not author or item.get("author_association") not in TRUSTED_ASSOCIATIONS:
            continue
        body = item.get("body") or ""
        if not isinstance(body, str):
            raise Refused("invalid GitHub issue comment body")
        lines = body.lstrip("\ufeff").strip().splitlines()
        heading = WINDOWS_VALIDATION.fullmatch(lines[0].strip()) if lines else None
        if not heading or not head.startswith(prefix := heading.group(1).casefold()):
            continue
        if author not in allowed:
            allowed[author] = can_write(author)
        if not allowed[author]:
            continue
        if prefix not in verified_prefixes:
            verify_windows_sha(prefix, head)
            verified_prefixes.add(prefix)
        statuses = [match.group(1).casefold() for line in lines[1:]
                    if (match := WINDOWS_RESULT.fullmatch(line.strip()))]
        scopes = [" ".join(match.group(1).split()).casefold() for line in lines[1:]
                  if (match := WINDOWS_SCOPE.fullmatch(line.strip()))]
        outcome = statuses[0] if len(statuses) == 1 else "failed"
        order = review_order(item, "created_at")
        if len(scopes) != 1:
            if outcome == "failed":
                failures.append(order)
            continue
        scope = scopes[0]
        if scope not in scoped or order > scoped[scope][0]:
            scoped[scope] = (order, outcome)
    failures.extend(order for order, outcome in scoped.values() if outcome == "failed")
    if failures:
        _, identifier = max(failures)
        raise Refused(f"trusted local Windows validation on this exact head failed (comment {identifier}); "
                      "an unrelated pass cannot clear it")


def check_dependencies(number: int, body: str, base: str) -> None:
    declared = set()
    for line in PREREQUISITES.findall(body):
        if not DEPENDENCY_LIST.fullmatch(line):
            raise Refused("use 'Merges after: #123, #456' for same-repository prerequisites")
        declared.update(int(value) for value in re.findall(r"#([1-9][0-9]*)", line))
    if number in declared:
        raise Refused("the PR declares itself as a prerequisite")
    for item in sorted(declared):
        prerequisite = object_value(api(f"pulls/{item}"), "prerequisite PR")
        target = object_value(prerequisite.get("base"), "prerequisite PR base")
        if (prerequisite.get("number") != item or prerequisite.get("state") != "closed" or
                not prerequisite.get("merged_at") or target.get("ref") != MAIN or
                repo_name(target.get("repo")) != REPO.casefold()):
            raise Refused(f"prerequisite PR #{item} is not merged into this repository's main")
        merged = sha(prerequisite.get("merge_commit_sha"), f"prerequisite PR #{item} merge commit")
        ancestor(merged, base, f"prerequisite PR #{item} merge commit is absent from validated main")


def known_review_heads(reviews: list[dict]) -> set[str]:
    """Commit IDs recorded by native reviews from known repository participants."""
    return {oid for row in reviews if row.get("author_association") in TRUSTED_ASSOCIATIONS
            and row.get("state") in {"COMMENTED", "APPROVED", "CHANGES_REQUESTED"}
            and isinstance(oid := row.get("commit_id"), str) and SHA.fullmatch(oid)}


HISTORY_REF = re.compile(r"(?:#{1,6}[ \t]+)?Ref[ \t]*:?", re.I)
EMPTY_FINDINGS_BEFORE_REF = re.compile(
    r"(?:^|\n)(?:#{1,6}[ \t]+)?(?:Findings|지적[ \t]*사항)[ \t]*[:：][ \t]*"
    r"(?:\n[-+*][ \t]+)?(?:none|no findings|없음|없습니다|해당 없음|0)[.。]?(?:[ \t]*\n)+[ \t]*$",
    re.I,
)
RESOLVED_REF_ITEM = re.compile(
    r"^- 이전 지적\(`([0-9a-f]{7,40})` (?P<marker>\[P[0-3]\])\):[ \t]*(.+)$"
)
# A compact follow-up can cite one resolved finding and a separate range.
# Do not admit free-form prose on the line whose severity token is masked.
COMPACT_RESOLVED_REF_ITEM = re.compile(
    r"^- 이전 지적 해소:[ \t]*`(?P<marker>\[P[0-3]\])` "
    r"`(?P<symbol>[A-Za-z_][A-Za-z0-9_:.-]*)`(?:이|가) `(?P<path>[A-Za-z0-9_./-]+)`에 "
    r"(?:알파벳 정렬 위치로 )?(?:추가됨|수정됨|반영됨) 확인[.。]?$"
)
FOLLOWUP_REF_RANGE = re.compile(
    r"^- 깊이 등급:[ \t]*\([A-Z]\) 후속 push 리뷰 "
    r"\(`([0-9a-f]{7,40})\.\.([0-9a-f]{7,40})`\)$"
)
RESOLVED_CLAUSE = re.compile(r"(?:^|[ \t])(?:수정됨|해결됨|반영됨)[.。]$")
UNRESOLVED_CLAUSE = re.compile(
    r"미해결|미수정|재수정|보류|아직|(?:추가[ \t]*)?수정[ \t]*필요|수정[ \t]*요청|"
    r"(?:고쳐야|수정해야|해결해야|보완해야)|(?:still[ \t]+(?:open|unresolved)|"
    r"not[ \t]+(?:fixed|resolved)|needs?[ \t]+(?:a[ \t]+)?fix)", re.I
)


def prior_finding_matches(reviews: list[dict], commit: str, item: re.Match[str]) -> bool:
    marker = item["marker"]
    token, path = f"`{item['symbol']}`", f"`{item['path']}`"
    return any(
        line.lstrip().startswith(f"- {marker} ") and token in line and path in line
        for row in reviews
        if row.get("commit_id") == commit and row.get("author_association") in TRUSTED_ASSOCIATIONS
        and row.get("state") in {"COMMENTED", "APPROVED", "CHANGES_REQUESTED"}
        and isinstance(old_body := row.get("body"), str)
        and not re.search(r"(?:`{3,}|~{3,}|<!--|-->)", old_body)
        for line in old_body.splitlines()
    )


def mask_resolved_ref_markers(body: str, head: str, history: set[str],
                              prior_reviews: list[dict]) -> str:
    """Remove only the historical severity token, never its surrounding finding prose."""
    if not head or not history or "이전 지적" not in body:
        return body
    lines = body.lstrip("\ufeff").splitlines()
    refs = [index for index, line in enumerate(lines) if HISTORY_REF.fullmatch(line)]
    if len(refs) != 1:
        return body
    ref = refs[0]
    prior = "\n".join(lines[:ref])
    if (not EMPTY_FINDINGS_BEFORE_REF.search(prior) or
            re.search(r"(?:`{3,}|~{3,}|<!--|-->|</?[A-Za-z][^>]*>)", prior) or
            any(raw.strip() and not raw.startswith("- ") for raw in lines[ref + 1:])):
        return body  # Only a terminal, unambiguous top-level Ref list qualifies.
    clean, findings, self_review = inspect_review_comment(prior)
    if not clean or findings or self_review:
        return body
    bullets = lines[ref + 1:]
    ranges = [match.groups() for line in bullets if (match := FOLLOWUP_REF_RANGE.fullmatch(line))]
    compact = [(index, match) for index, line in enumerate(bullets, ref + 1)
               if (match := COMPACT_RESOLVED_REF_ITEM.fullmatch(line))]
    if (len(compact) == len(ranges) == 1 and
            sum(line.startswith("- 이전 지적 해소:") for line in bullets) == 1 and
            sum(line.startswith("- 깊이 등급:") for line in bullets) == 1):
        old, current = ranges[0]
        previous = [oid for oid in history if oid.startswith(old)]
        index, item = compact[0]
        if (head.startswith(current) and not head.startswith(old) and len(previous) == 1 and
                not any(oid != head and oid.startswith(current) for oid in history) and
                prior_finding_matches(prior_reviews, previous[0], item)):
            start, end = item.span("marker")
            lines[index] = lines[index][:start] + lines[index][end:]
    for index in range(ref + 1, len(lines)):
        if item := RESOLVED_REF_ITEM.fullmatch(lines[index]):
            prefix, _, detail = item.groups()
            first_sentence = re.split(r"(?<=[.。])[ \t]+", detail, maxsplit=1)[0]
            if (head.startswith(prefix) or sum(oid.startswith(prefix) for oid in history) != 1 or
                    not RESOLVED_CLAUSE.search(first_sentence) or UNRESOLVED_CLAUSE.search(detail)):
                continue
            start, end = item.span("marker")
            lines[index] = lines[index][:start] + lines[index][end:]
    return "\n".join(lines)


def review_body_decision(body: str, *, head: str = "", history: set[str] | None = None,
                         prior_reviews: list[dict] | None = None) -> str | None:
    if not isinstance(body, str):
        raise Refused("invalid review body")
    body = mask_resolved_ref_markers(body, head, history or set(), prior_reviews or [])
    for line in body.lstrip("\ufeff").splitlines():
        line = line.strip().replace("*", "").replace("_", "")
        verdict = REVIEW_VERDICT.fullmatch(line)
        if (REVIEW_FINDING.match(line) or REVIEW_MARKED_FINDING.search(line) or REVIEW_INLINE_LABEL.search(line)
                or (verdict and verdict.group(1) != "승인")):
            return "CHANGES_REQUESTED"
    clean, findings, self_review = inspect_review_comment(body)
    if findings:
        return "CHANGES_REQUESTED"
    if self_review:
        return "SELF_REVIEW"
    return "APPROVED" if clean else None


def review_decision(reviews: list[dict], pr: dict) -> MergeReview:
    """Resolve exact submitted decisions, then authenticate the positive records used."""
    head, author = pr["head"]["sha"], login(pr.get("user"))
    if not author:
        raise Refused("cannot identify the PR author")
    native, textual, grants = {}, {}, {}
    authorized, textual_vetoes = {}, set()
    history = known_review_heads(reviews)

    def record(track, reviewer, order, state, item):
        if reviewer not in track or order > track[reviewer][0]:
            track[reviewer] = (order, state, item)

    for item in reviews:
        reviewer = login(item.get("user"))
        if (item.get("commit_id") != head or not reviewer or
                item.get("author_association") not in TRUSTED_ASSOCIATIONS):
            continue
        state = item.get("state")
        if state not in {"CHANGES_REQUESTED", "APPROVED", "DISMISSED", "COMMENTED"}:
            continue
        body = item.get("body") or ""
        disposition = (review_body_decision(body, head=head, history=history, prior_reviews=reviews)
                       if state in {"APPROVED", "COMMENTED"} else None)
        if state == "COMMENTED" and disposition is None:
            continue  # Discussion is not a verdict.
        if reviewer not in authorized:
            authorized[reviewer] = can_write(reviewer)
        if not authorized[reviewer]:
            continue
        order = review_order(item, "submitted_at")
        if disposition == "SELF_REVIEW":
            # An implementer's explicit disclosure is not positive evidence,
            # even when GitHub records the submission as a native approval.
            if state == "APPROVED":
                record(grants, reviewer, order, "NO_APPROVAL", item)
            continue
        if state == "COMMENTED":
            # A textual decision cannot clear a native change request. Owner
            # account comments additionally need the verified-node route.
            record(textual, reviewer, order, disposition, item)
            if disposition == "CHANGES_REQUESTED":
                textual_vetoes.add(reviewer)
            elif reviewer not in {author, OWNER_LOGIN}:
                record(grants, reviewer, order, "APPROVED", item)
            continue
        if disposition == "CHANGES_REQUESTED":
            # A contradictory native approval revokes the writer's older grant,
            # but its veto remains textual, not a native change request.
            textual_vetoes.add(reviewer)
            record(textual, reviewer, order, disposition, item)
            record(grants, reviewer, order, "NO_APPROVAL", item)
            continue
        if state == "APPROVED":
            record(textual, reviewer, order, "APPROVED", item)
            if reviewer == author:
                continue
        record(native, reviewer, order, state, item)
        record(grants, reviewer, order, state, item)

    blocked = sorted({reviewer for track in (native, textual) for reviewer, (_, state, _) in track.items()
                      if state == "CHANGES_REQUESTED"})
    if blocked:
        raise Refused(f"current-head changes requested by {', '.join(blocked)}")

    confirmed = {}

    def confirm(item):
        identifier = item["id"]
        if identifier not in confirmed:
            confirmed[identifier] = verify_native_review_node(item, pr)
        return confirmed[identifier]

    # A positive that clears a prior veto matters even when it is not itself
    # granting approval (for instance, a response from the PR author).
    for reviewer in sorted(textual_vetoes):
        _, state, item = textual[reviewer]
        if state == "APPROVED":
            confirm(item)

    approved = {}
    unverifiable = []
    for reviewer, (_, state, item) in sorted(grants.items()):
        if state == "APPROVED":
            try:
                approved[reviewer] = confirm(item)
            except Refused as exc:
                # Never count the unverified record or restore an older grant
                # from this writer. A separate proved approval can still count.
                unverifiable.append(exc)
    if not approved:
        if unverifiable:
            raise unverifiable[0]
        raise IndependentApprovalMissing(
            "need an independent trusted GitHub approval or conclusive review on the exact current head")
    return MergeReview("independent", ", ".join(approved), ", ".join(approved.values()))


@dataclass(frozen=True)
class MergeReview:
    mode: str
    reviewers: str
    record: str = ""


def is_repo_owner(account) -> bool:
    return login(account) == OWNER_LOGIN and account.get("id") == OWNER_ID


def authenticated_actor() -> dict:
    try:
        return object_value(json.loads(command("gh", "api", "--hostname", "github.com", "-X", "GET", "user")),
                            "authenticated GitHub account")
    except json.JSONDecodeError as exc:
        raise Refused("cannot verify which GitHub account will dispatch") from exc


def inspect_review_comment(body: str) -> tuple[bool, bool, bool]:
    """Classify visible approval, unresolved declared Findings and self-review separately."""
    # A native COMMENTED review needs one visible standalone verdict, not an
    # owner-specific heading or a redundant empty Findings block. A declared
    # Findings block must be empty; explicit vetoes still count everywhere.
    if not isinstance(body, str):
        return False, False, False
    lines = body.lstrip("\ufeff").splitlines()
    approved = malformed = saw_findings = in_findings = empty = False
    self_review = unresolved_findings = in_html_comment = False
    fence: tuple[str, int, bool] | None = None
    empty_findings = re.compile(r"(?:(?:[-+*]|\d+[.)])\s*)?(?:none|no findings|없음|없습니다|해당 없음|0)[.。]?$", re.I)
    finding_section = re.compile(r"(?:#{1,6}[ \t]+)?(?:(?:current[ \t]+)?findings|(?:현재[ \t]*)?지적[ \t]*사항)(?:[ \t]*[:：][ \t]*(.*))?", re.I)
    other_findings = re.compile(
        r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*"
        r"(?:(?:current\s+)?findings|(?:현재\s*)?지적\s*사항)\s*(?:[:：]|$)", re.I,
    )
    heading = re.compile(r"#{1,6}[ \t]+\S.*|[^\s#>*+`~\-:：][^:：]*[:：]")
    quote_prefix = re.compile(r"^(?:> ?)+")
    # Only column-zero fences, optionally with an exact left-aligned quote
    # prefix, are tracked. Detect broader fence-like prefixes so we can decline
    # ambiguous Markdown containers instead of trusting their field boundaries.
    code_fence = re.compile(r"^((?:[ \t>]|[-+*][ \t]|\d{1,9}[.)][ \t])*)(`{3,}|~{3,})(.*)$")
    html_element = re.compile(r"</?[A-Za-z][A-Za-z0-9-]*(?=[\s/>])[^>]*>")
    ambiguous_markup = re.compile(r"<!--|-->|<\?|</?[A-Za-z][A-Za-z0-9-]*(?=[\s/>])")
    for raw in lines:
        visible = raw.rstrip()
        quote = quote_prefix.match(visible)
        depth = quote.group().count(">") if quote else 0
        if fence is not None and depth < fence[1]:
            # A fence cannot outlive its block quote, even across a blank line.
            fence = None
        # HTML comments are known nonvisible. Other unsupported markup makes
        # textual approval unsafe, but must not stop later visible Findings.
        if (fence is None or not fence[2]) and (in_html_comment or "<!--" in visible):
            malformed = True
            if in_html_comment:
                _, closer, visible = visible.partition("-->")
                if not closer:
                    continue
                in_html_comment = False
            while "<!--" in visible:
                before, _, raw_comment = visible.partition("<!--")
                _, closer, after = raw_comment.partition("-->")
                visible = before + after
                if not closer:
                    in_html_comment = True
                    break
        if not visible.strip():
            if in_findings and empty:
                in_findings = False
            continue
        line = visible.replace("*", "").replace("_", "").strip()
        if OWNER_VERDICT_MARKER.search(line):
            verdict = REVIEW_VERDICT.fullmatch(line)
            if (approved or fence is not None or visible.startswith((" ", "\t")) or
                    not verdict or verdict.group(1) != "승인"):
                malformed = True
            else:
                approved = True
            continue
        if (OWNER_BARE_FINDING.match(line) or REVIEW_MARKED_FINDING.search(line) or
                REVIEW_ADVISORY.search(line)):
            malformed = True
        delimiter = code_fence.match(visible)
        if delimiter:
            prefix, marker, info = delimiter.groups()
            aligned = prefix == (quote.group() if quote else "")
        if fence is not None:
            if delimiter and depth == fence[1] and marker.startswith(fence[0]) and not info.strip():
                # Do not trust positive fields in an ambiguous container, but
                # do not discard separately declared fields after its boundary.
                malformed |= not aligned
                fence = None
                continue
            # Only a recognized fence can establish that a declaration is
            # an example. Unsupported containers cannot hide later fields.
            if fence[2]:
                continue
        if ambiguous_markup.search(visible):
            malformed = True
            line = html_element.sub("", line).strip()
            if not line:
                continue
        if SELF_REVIEW_MARKER.match(line):
            self_review = True
        # Backticks in a backtick fence's info string make this an ordinary
        # Markdown line, not a fence opener. A tilde info string can use them.
        if delimiter and (marker.startswith("~") or "`" not in info):
            malformed |= not aligned or (in_findings and not empty)
            unresolved_findings |= in_findings and not empty
            in_findings = False
            fence = (marker, depth, aligned and fence is None)
            continue
        if section := finding_section.fullmatch(line):
            if visible.startswith((" ", "\t")):
                malformed = True
                continue
            malformed |= saw_findings
            unresolved_findings |= saw_findings and not empty
            saw_findings = in_findings = True
            empty = False
            if section.group(1):
                empty = bool(empty_findings.fullmatch(section.group(1)))
                unresolved_findings |= not empty
        elif other_findings.match(line):
            malformed = True
        elif in_findings:
            if heading.fullmatch(visible):
                malformed |= not empty
                unresolved_findings |= not empty
                in_findings = False
            elif visible.startswith(("    ", "\t")):
                malformed = True
            elif not empty_findings.fullmatch(line):
                unresolved_findings = True
            else:
                empty = True
    unresolved_findings |= saw_findings and not empty
    return approved and not malformed, unresolved_findings, self_review


def clean_commented_approval(body: str, *, head: str = "", history: set[str] | None = None,
                             prior_reviews: list[dict] | None = None) -> bool:
    return review_body_decision(body or "", head=head, history=history, prior_reviews=prior_reviews) == "APPROVED"


NATIVE_REVIEW_QUERY = """query($id: ID!) {
  node(id: $id) { ... on PullRequestReview {
    id state authorAssociation author { login ... on User { databaseId } ... on Bot { databaseId } }
    commit { oid } pullRequest { number repository { nameWithOwner } }
    body submittedAt lastEditedAt includesCreatedEdit isMinimized
  } }
}"""


def verify_native_review_node(item: dict, pr: dict) -> str:
    # A REST record alone does not prove the review is visible and unedited.
    # Compare the same exact native review node and actor against GitHub.
    node_id = item.get("node_id")
    if not isinstance(node_id, str) or not REVIEW_NODE_ID.fullmatch(node_id):
        raise Refused("approval requires a verifiable GitHub review node")
    rest_author = object_value(item.get("user"), "REST review author")
    actor_id = positive_id(rest_author.get("id"), "REST review author ID")
    payload = {"query": NATIVE_REVIEW_QUERY, "variables": {"id": node_id}}
    try:
        response = object_value(json.loads(command("gh", "api", "--hostname", "github.com", "-X", "POST",
                                                  "graphql", "--input", "-", input_text=json.dumps(payload))),
                                "GitHub review response")
    except json.JSONDecodeError as exc:
        raise Refused("GitHub review provenance is unavailable") from exc
    if response.get("errors"):
        raise Refused("GitHub review provenance is unavailable")
    node = object_value(object_value(response.get("data"), "GitHub review data").get("node"), "GitHub review node")
    author = object_value(node.get("author"), "GitHub review author")
    pull_request = object_value(node.get("pullRequest"), "GitHub review PR")
    repository = object_value(pull_request.get("repository"), "GitHub review repository")
    commit = object_value(node.get("commit"), "GitHub review commit")
    if (node.get("id") != node_id or node.get("state") != item.get("state") or
            node.get("state") not in {"COMMENTED", "APPROVED"} or
            node.get("authorAssociation") != item.get("author_association") or
            node.get("authorAssociation") not in TRUSTED_ASSOCIATIONS or
            login(author) != login(rest_author) or positive_id(author.get("databaseId"), "GitHub review author ID") != actor_id or
            pull_request.get("number") != pr["number"] or
            str(repository.get("nameWithOwner", "")).casefold() != REPO.casefold() or
            commit.get("oid") != pr["head"]["sha"] or commit.get("oid") != item.get("commit_id") or
            not isinstance(node.get("body"), str) or node["body"] != (item.get("body") or "") or
            node.get("submittedAt") != item.get("submitted_at") or
            "lastEditedAt" not in node or node["lastEditedAt"] is not None or
            node.get("includesCreatedEdit") is not False or node.get("isMinimized") is not False):
        raise Refused("approval requires the same unedited, visible, exact-head GitHub review")
    return node_id


def owner_merge_review(rows: list[dict], pr: dict) -> MergeReview:
    if not can_write(OWNER_LOGIN):
        raise Refused("need independent GitHub approval or an authenticated repository-owner review")
    head = pr["head"]["sha"]
    own = [row for row in rows if row.get("commit_id") == head and login(row.get("user")) == OWNER_LOGIN
           and row.get("state") in {"COMMENTED", "APPROVED", "DISMISSED", "CHANGES_REQUESTED"}]
    if not own:
        raise Refused("need independent GitHub approval or an exact-head clean owner COMMENTED review")
    latest = max(own, key=lambda row: review_order(row, "submitted_at"))
    if (latest.get("state") != "COMMENTED" or latest.get("author_association") != "OWNER" or
            not is_repo_owner(latest.get("user")) or not clean_commented_approval(
                latest.get("body"), head=head, history=known_review_heads(rows), prior_reviews=rows)):
        raise Refused("merge requires the latest exact-head owner-account COMMENTED verdict with no findings or suggestions")
    return MergeReview("trusted-owner-account", OWNER_LOGIN, verify_native_review_node(latest, pr))


def merge_review(pr: dict) -> MergeReview:
    number, head = pr["number"], pr["head"]["sha"]
    path, query = f"pulls/{number}/reviews", ("per_page=100",)
    rows = pages(path, query=query)
    try:
        result = review_decision(rows, pr)
    except IndependentApprovalMissing:
        # Only an absent approval can fall back. Never bypass a real veto.
        result = owner_merge_review(rows, pr)
    confirmed = pages(path, query=query)
    if ([row for row in confirmed if row.get("commit_id") == head] !=
            [row for row in rows if row.get("commit_id") == head]):
        raise Refused("GitHub review records changed during merge review verification")
    check_windows_evidence(pages(f"issues/{number}/comments", query=("per_page=100",)), head)
    return result


def dispatch_title(pr: dict) -> str:
    return f"GE PR #{pr['number']} head {pr['head']['sha']} base {pr['base']['sha']}"


def run_is_exact(run: dict, pr: dict, workflow_id: int) -> bool:
    # A dispatch is created on the trusted default branch. Actions reports
    # that commit as head_sha, not the candidate checked out by the build.
    return (run.get("workflow_id") == workflow_id and run.get("event") == "workflow_dispatch" and
            run.get("path") == WORKFLOW and run.get("head_sha") == pr["base"]["sha"] and
            run.get("head_branch") == MAIN and run.get("display_title") == dispatch_title(pr) and
            repo_name(run.get("repository")) == REPO.casefold() and
            repo_name(run.get("head_repository")) == REPO.casefold())


def run_order(run: dict) -> tuple[int, int, int]:
    return (positive_id(run.get("run_number"), "run number"),
            positive_id(run.get("run_attempt"), "run attempt"),
            positive_id(run.get("id"), "run ID"))


def official_workflow() -> int:
    filename = WORKFLOW.rsplit("/", 1)[-1]
    workflow = object_value(api(f"actions/workflows/{filename}"), "official CI workflow")
    identity = positive_id(workflow.get("id"), "workflow ID")
    if workflow.get("path") != WORKFLOW or workflow.get("state") != "active":
        raise Refused("official GE CI workflow is missing or inactive")
    return identity


def validation_proof_title(pr: dict, tree: str) -> str:
    return f"Verified GE validation v3 for {dispatch_title(pr)} tree {tree}"


@dataclass(frozen=True)
class SquashPreview:
    commit: str
    tree: str


def prospective_squash(pr: dict, *, fetch: bool = True) -> SquashPreview:
    """Bind the actual GitHub test merge, not a guessed diff or a local merge strategy."""
    from docs_merge_preview import PreviewRefused, read_refs

    number = pr["number"]
    base, head = pr["base"]["sha"], pr["head"]["sha"]
    merge = sha(pr.get("merge_commit_sha"), "GitHub test merge commit")
    if git("replace", "--list").strip():
        raise Refused("local Git replacement objects prevent an exact squash preview")
    try:
        refs = read_refs(git, number)
        if refs != (base, head, merge):
            raise Refused("live GitHub test-merge refs disagree with PR head/base; retry preflight")
        if fetch:
            git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "--recurse-submodules=no",
                "--no-auto-maintenance", "origin", "refs/heads/main",
                f"refs/pull/{number}/head", f"refs/pull/{number}/merge")
        if git("rev-list", "--parents", "-n", "1", merge).split() != [merge, base, head]:
            raise Refused("GitHub test merge does not have exact live main and PR head as parents")
        tree = sha(git("rev-parse", f"{merge}^{{tree}}").strip(), "prospective squash tree")
        if tree == git("rev-parse", f"{base}^{{tree}}").strip():
            raise Refused("the prospective squash has no changes")
        if read_refs(git, number) != refs:
            raise Refused("GitHub squash preview changed during verification; retry preflight")
    except PreviewRefused as exc:
        raise Refused(str(exc)) from exc
    return SquashPreview(merge, tree)


def local_squash(base: str, head: str) -> str:
    """Compute the clean current result without a GitHub preview ref or checkout."""
    if git("replace", "--list").strip():
        raise Refused("local Git replacement objects prevent an exact squash preview")
    try:
        output = git("merge-tree", "--write-tree", base, head).splitlines()
    except Refused as exc:
        raise Refused(f"cannot compute a clean prospective squash: {exc}") from exc
    if len(output) != 1:
        raise Refused("cannot identify one clean prospective squash tree")
    tree = sha(output[0], "prospective squash tree")
    if tree == git("rev-parse", f"{base}^{{tree}}").strip():
        raise Refused("the prospective squash has no changes")
    return tree


def check_landed_policy(base: str, tree: str, *, use_base_copy: bool = False) -> str:
    """Check trusted Markdown policy and classify the complete current landing delta."""
    scripts = ".github/scripts"
    paths = (f"{scripts}/ge_validation_plan.py", f"{scripts}/ge_documentation_policy.py")
    code = """
import sys
sys.path.insert(0, sys.argv[1])
import ge_validation_plan as policy
base, tree = sys.argv[2:]
delta = policy.git('diff', '--raw', '-z', '--no-renames', '--no-ext-diff',
                   '--no-textconv', base, tree, '--')
rows = policy.records(delta)
if not rows:
    raise ValueError('cannot read the effective repository policy delta')
policy.validate_changed_markdown(rows, tree)
print(policy.classify(delta))
"""
    if use_base_copy:
        # Push runs on the work branch. Run only these two policy modules
        # from the verified live target, never the candidate's Python files.
        with TemporaryDirectory(prefix="ge-landed-policy-") as folder:
            for path in paths:
                (Path(folder) / Path(path).name).write_bytes(git_blob(f"{base}:{path}"))
            scope = command(sys.executable, "-I", "-B", "-c", code, folder, base, tree).strip()
    else:
        verify_tools_at_base(base, paths)
        scope = command(sys.executable, "-B", "-c", code, str(ROOT / scripts), base, tree).strip()
    if scope not in ("docs", "full"):
        raise Refused("cannot classify the current prospective squash validation scope")
    return scope


def official_runs(identity: int, **filters: str) -> list[dict]:
    query = ("event=workflow_dispatch", f"branch={MAIN}", "per_page=100",
             *(f"{key}={value}" for key, value in filters.items()))
    payload = api(f"actions/workflows/{identity}/runs", pages=True, query=query)
    if not isinstance(payload, list) or not payload:
        raise Refused("GitHub did not confirm the official validation history")
    runs, counts = {}, set()
    for page in payload:
        page = object_value(page, "official validation history page")
        count = page.get("total_count")
        if type(count) is not int or count < 0:
            raise Refused("GitHub did not confirm the official validation history count")
        counts.add(count)
        for row in list_value(page.get("workflow_runs"), "official validation runs"):
            run_id = positive_id(row.get("id"), "official validation run ID")
            if run_id in runs:
                raise Refused("official validation history moved while being read")
            runs[run_id] = row
    if counts != {len(runs)}:
        raise Refused("GitHub returned incomplete or changing official validation history")
    return list(runs.values())


def required_ci_job(rows: list[dict], name: str, base: str, run: int, attempt: int,
                    conclusion: str = "success") -> dict:
    jobs = [job for job in rows if job.get("name") == name]
    if (len(jobs) != 1 or jobs[0].get("status") != "completed" or
            jobs[0].get("conclusion") != conclusion or jobs[0].get("head_sha") != base or
            jobs[0].get("run_id") != run or jobs[0].get("run_attempt") != attempt):
        raise Refused(f"official CI lacks one {conclusion} required job: {name}")
    return jobs[0]


def exact_ci(pr: dict, live_base: str, live_tree: str, landed_scope: str) -> tuple[tuple[int, int], str, str]:
    """Verify original same-head CI and require coverage at least as broad as today's landing."""
    if landed_scope not in ("docs", "full"):
        raise Refused("cannot verify the current prospective squash validation scope")
    identity = official_workflow()
    current = {**pr, "base": {**pr["base"], "sha": live_base}}
    choices = [(row, current) for row in official_runs(identity, head_sha=live_base)
               if run_is_exact(row, current, identity)]
    if not choices:
        # Preserve the newest official result for this exact head; do not
        # substitute a passing earlier run for a failed/replaced latest one.
        created = checked_timestamp(pr.get("created_at"), "PR creation")
        for row in official_runs(identity, created=f">={created.isoformat()}"):
            old_base = row.get("head_sha")
            if not isinstance(old_base, str) or not SHA.fullmatch(old_base):
                continue
            prior = {**pr, "base": {**pr["base"], "sha": old_base}}
            if run_is_exact(row, prior, identity):
                choices.append((row, prior))
    if not choices:
        raise Refused("no official manual CI run for this PR and exact head")
    latest, binding = max(choices, key=lambda choice: run_order(choice[0]))
    tested_base = binding["base"]["sha"]
    _, attempt, run_id = run_order(latest)
    if attempt != 1:
        raise Refused(f"latest official manual CI run {run_id} is a rerun (attempt {attempt}); use a fresh manual dispatch")
    if latest.get("status") != "completed" or latest.get("conclusion") != "success":
        raise Refused(f"latest official manual CI run {run_id} attempt {attempt} is "
                      f"{latest.get('status')}/{latest.get('conclusion')}; need completed/success")
    verify_run_dispatcher(latest)
    if tested_base != live_base:
        ancestor(tested_base, live_base, "the previous CI base is not an ancestor of current main")
        tested_tree = local_squash(tested_base, binding["head"]["sha"])
    else:
        tested_tree = live_tree
    job_list = object_value(api(f"actions/runs/{run_id}/attempts/{attempt}/jobs",
                                query=("per_page=100",)), "CI attempt jobs")
    rows = list_value(job_list.get("jobs"), "CI jobs")
    if type(job_list.get("total_count")) is not int or job_list["total_count"] != len(rows):
        raise Refused("GitHub returned incomplete official validation jobs")
    if any(job.get("name") in {LEGACY_OWNER_CHECK, LEGACY_OWNER_APPROVAL_CHECK} for job in rows):
        raise Refused("legacy owner validation is not trusted GE v3 CI evidence")
    marker = required_ci_job(rows, CHECK, tested_base, run_id, attempt)
    required_ci_job(rows, "Plan GE validation", tested_base, run_id, attempt)
    steps = list_value(marker.get("steps"), "CI verdict steps")
    for expected in ("Require all planned validation lanes", validation_proof_title(binding, tested_tree)):
        proof = [step for step in steps if step.get("name") == expected]
        if len(proof) != 1 or proof[0].get("status") != "completed" or proof[0].get("conclusion") != "success":
            raise Refused("manual CI lacks successful v3 proof for its original PR head, base and squash tree")
    # The successful v3 lane step and its concrete jobs establish the original
    # scope. A docs-only run must never stand in for newly material changes.
    wrappers = ("headless", "linux-qt-vtk", "windows-qt-vtk")
    native = ("headless / headless (ubuntu-24.04)", "headless / headless (windows-2022)",
              "linux-qt-vtk / qt-vtk", "windows-qt-vtk / windows-framebuffer")
    names = {row.get("name") for row in rows}
    if names.intersection(native) and names.intersection(wrappers):
        raise Refused("official CI contains contradictory native and docs-only lane evidence")
    if names.intersection(native) or not names.intersection(wrappers):
        for name in native:
            required_ci_job(rows, name, tested_base, run_id, attempt)
    else:
        for name in wrappers:
            required_ci_job(rows, name, tested_base, run_id, attempt, "skipped")
        if landed_scope != "docs":
            raise Refused("docs-only CI does not cover the current full squash; full GE validation is required")
    if tested_base != live_base and any(run_is_exact(row, current, identity)
                                        for row in official_runs(identity, head_sha=live_base)):
        raise Refused("current-base validation appeared during merge preflight; retry")
    return (run_id, attempt), tested_base, tested_tree


@dataclass(frozen=True)
class MergePlan:
    number: int
    branch: str
    base: str
    head: str
    tree: str
    reviewers: str
    review_mode: str
    review_record: str
    run: tuple[int, int] | None
    tested_base: str | None
    tested_tree: str | None
    title: str
    message: str
    override: OwnerOverrideRequest | None = None


ISSUE_REF = re.compile(r"^(?:Closes|Fixes|Resolves|Refs)\s+#\d+(?:\s*,\s*#\d+)*\s*$", re.I)


def verify_tools_at_base(base: str, paths: tuple[str, ...]) -> None:
    for path in paths:
        try:
            installed = (ROOT / path).read_text(encoding="utf-8")
            trusted = git("show", f"{base}:{path}")
        except (Refused, OSError, UnicodeError) as exc:
            raise Refused("cannot verify this tool against current main; use the trusted main checkout") from exc
        if installed != trusted:
            raise Refused("tool differs from current main; run it from an up-to-date trusted checkout")


def validation_admission(number: int, expected_head: str, expected_base: str | None = None) -> dict:
    """Bind current same-repository PR and refs without reading review records."""
    verify_origin()
    head = sha(expected_head, "expected head")
    pr = pull(number, ready=True)
    base = pr["base"]["sha"]
    if pr["head"]["sha"] != head:
        raise Refused("PR HEAD does not match --expect-head")
    if expected_base is not None and sha(expected_base, "expected base") != base:
        raise Refused("PR base does not match the recorded validation base")
    if remote_tip(MAIN) != base or remote_tip(pr["head"]["ref"]) != head:
        raise Refused("PR and origin disagree about the current base or head")
    if pr_binding(pull(number, ready=True)) != pr_binding(pr):
        raise Refused("PR head or base changed during validation admission")
    return pr


def verify_run_dispatcher(run: dict, *, expected: tuple[str, str] | None = None) -> None:
    # Only first attempts are eligible, so the registered triggering actor is
    # the original dispatcher. A matching display name is not a user identity.
    actor, trigger = run.get("actor"), run.get("triggering_actor")
    dispatcher = login(actor)
    if (not dispatcher or dispatcher != login(trigger) or
            positive_id(actor.get("id"), "dispatcher identity") !=
            positive_id(trigger.get("id"), "triggering actor identity") or
            (expected is not None and expected != (dispatcher, dispatcher)) or
            not can_write(dispatcher)):
        raise Refused("manual CI requires the verified original dispatcher with repository write authority")


def verify_dispatch_checkout(base: str) -> None:
    if git("rev-parse", "HEAD").strip() != base:
        raise Refused("manual dispatch preflight must run from the checked-out current main commit")
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/validate_pr.py", PREVIEW_TOOL))
    try:
        git("show", f"{base}:{WORKFLOW}")
    except Refused as exc:
        raise Refused("manual CI workflow is not installed on main; owner-reviewed bootstrap is required") from exc


def validate_in_actions(number: int, expected_head: str, expected_base: str,
                        expected_tree: str) -> tuple[dict, SquashPreview]:
    base = sha(expected_base, "expected Actions base")
    tree = sha(expected_tree, "expected Actions squash tree")
    if (os.environ.get("GITHUB_ACTIONS") != "true" or os.environ.get("GITHUB_EVENT_NAME") != "workflow_dispatch" or
            os.environ.get("GITHUB_REF") != f"refs/heads/{MAIN}" or os.environ.get("GITHUB_SHA") != base or
            os.environ.get("GITHUB_REPOSITORY", "").casefold() != REPO.casefold()):
        raise Refused("admission requires a genuine workflow_dispatch on current repository main")
    try:
        run_id = positive_id(int(os.environ.get("GITHUB_RUN_ID", "")), "Actions run")
        attempt = positive_id(int(os.environ.get("GITHUB_RUN_ATTEMPT", "")), "Actions attempt")
    except ValueError as exc:
        raise Refused("cannot identify the registered GitHub Actions run and attempt") from exc
    if attempt != 1:
        raise Refused("manual CI does not accept GitHub reruns; use a fresh manual dispatch")
    run = object_value(api(f"actions/runs/{run_id}"), "manual validation run")
    if run.get("id") != run_id or run.get("run_attempt") != attempt:
        raise Refused("GitHub did not confirm the same running attempt from Actions")
    verify_run_dispatcher(run, expected=(os.environ.get("GITHUB_ACTOR", "").casefold(),
                                         os.environ.get("GITHUB_TRIGGERING_ACTOR", "").casefold()))
    pr = validation_admission(number, expected_head, base)
    verify_dispatch_checkout(base)
    if not run_is_exact(run, pr, official_workflow()):
        raise Refused("GitHub run metadata does not bind the official dispatch to this exact PR, head and current main")
    preview = prospective_squash(pr)
    if preview.tree != tree:
        raise Refused("the current squash tree does not match the approved dispatch input")
    latest = validation_admission(number, expected_head, base)
    if pr_binding(latest) != pr_binding(pr) or latest.get("merge_commit_sha") != preview.commit:
        raise Refused("PR or test merge changed before Actions admission completed")
    return pr, preview


def confirmed_dispatch_run(raw: str, pr: dict, workflow_id: int, actor: dict) -> int | None:
    # GitHub's versioned dispatch reply identifies our own run; do not infer
    # ownership from a concurrent run with the same workflow inputs.
    try:
        receipt = object_value(json.loads(raw), "dispatch receipt")
        run_id = positive_id(receipt.get("workflow_run_id"), "dispatched run ID")
    except (json.JSONDecodeError, Refused):
        return None
    for delay in READ_BACKOFF:
        if delay:
            sleep(delay)
        try:
            run = object_value(api(f"actions/runs/{run_id}", timeout=5), "dispatched run")
        except Refused:
            continue
        if (run.get("id") == run_id and run.get("run_attempt") == 1 and run_is_exact(run, pr, workflow_id)
                and all(login(run.get(role)) == login(actor) and run[role].get("id") == actor["id"]
                        for role in ("actor", "triggering_actor"))):
            return run_id
    return None


def dispatch_validation(number: int, expected_head: str, *, dry_run: bool
                        ) -> tuple[dict, SquashPreview, int | None]:
    actor = authenticated_actor()
    dispatcher = login(actor)
    if not dispatcher or not can_write(dispatcher):
        raise Refused("manual CI requires the authenticated dispatcher to have repository write authority")
    positive_id(actor.get("id"), "authenticated dispatcher identity")
    pr = validation_admission(number, expected_head)
    head, base = pr["head"]["sha"], pr["base"]["sha"]
    verify_dispatch_checkout(base)
    preview = prospective_squash(pr)
    identity = official_workflow()
    if not dry_run:
        latest = validation_admission(number, head, base)
        if pr_binding(pr) != pr_binding(latest) or prospective_squash(latest, fetch=False) != preview:
            raise Refused("PR or test merge changed before dispatch")
        data = {"ref": MAIN, "inputs": {"pr": str(number), "head": head, "base": base, "tree": preview.tree}}
        try:
            receipt = command("gh", "api", "--hostname", "github.com", "-X", "POST",
                              f"repos/{REPO}/actions/workflows/{identity}/dispatches",
                              "-H", f"X-GitHub-Api-Version: {DISPATCH_API_VERSION}", "--input", "-",
                              input_text=json.dumps(data))
        except Refused as exc:
            raise Refused(f"GitHub did not confirm the dispatch response; check Actions before retrying ({exc})") from exc
        return pr, preview, confirmed_dispatch_run(receipt, pr, identity, actor)
    return pr, preview, None


def eligibility(number: int, expected: str | None = None, *, override: OwnerOverrideRequest | None = None) -> MergePlan:
    verify_origin()
    pr = pull(number, ready=True)
    head, branch = pr["head"]["sha"], pr["head"]["ref"]
    if override is not None:
        from owner_override import OverrideRefused, verify

        try:
            repository = object_value(api(""), "canonical repository")
            verify(authenticated_actor(), repository, REPO, pr, override)
        except OverrideRefused as exc:
            raise Refused(str(exc)) from exc
    if expected is not None and sha(expected, "expected head") != head:
        raise Refused("PR HEAD does not match --expect-head")
    # GitHub's PR base.sha can describe a previous calculation. The live target
    # ref is authoritative; hosted CI is verified against its own tested tree.
    base = sha(remote_tip(MAIN), "live main")
    if remote_tip(branch) != head:
        raise Refused("PR and origin disagree about the current head")
    git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "--recurse-submodules=no",
        "--no-auto-maintenance", "origin", f"refs/heads/{MAIN}", f"refs/heads/{branch}")
    tools = ("tools/git/_workflow.py", "tools/git/merge_pr.py")
    if override is not None:
        tools += ("tools/git/owner_override.py",)
    verify_tools_at_base(base, tools)
    tree = local_squash(base, head)
    fork = git("merge-base", "--all", base, head).split()
    if len(fork) != 1:
        raise Refused("cannot identify a unique comparison base for repository policy")
    comparison = sha(fork[0], "comparison base")
    check_commit_policy(comparison, head)
    git("diff", "--no-ext-diff", "--check", base, tree)
    title = pr.get("title")
    if not isinstance(title, str) or not title.strip() or "\n" in title or "\r" in title:
        raise Refused("invalid PR title")
    body = pr.get("body") or ""
    if not isinstance(body, str):
        raise Refused("invalid PR body")
    check_attribution(f"{title}\n{body}", "PR title or description")
    # Protected proposal inputs cannot disappear through convergence. Also check
    # the actual landed tree: it is the result GitHub must ultimately return.
    require_delegator_for_metadata(comparison, head, body)
    require_delegator_for_metadata(base, tree, body)
    check_dependencies(number, body, base)
    landed_scope = check_landed_policy(base, tree)
    if override is None:
        review = merge_review(pr)
        run, tested_base, tested_tree = exact_ci(pr, base, tree, landed_scope)
    else:
        run = tested_base = tested_tree = None
        check_windows_evidence(pages(f"issues/{number}/comments", query=("per_page=100",)), head)
        review = MergeReview("skipped", "review verdict skipped by repository owner")
    confirmed = pull(number, ready=True)
    if (confirmed["head"]["sha"] != head or confirmed["head"]["ref"] != branch or
            any(confirmed.get(key) != pr.get(key) for key in ("title", "body", "user")) or
            remote_tip(MAIN) != base or remote_tip(branch) != head):
        raise Refused("PR head, live target or repository policy inputs changed during preflight")
    links = [line.strip() for line in body.splitlines() if ISSUE_REF.fullmatch(line)]
    message = "\n".join(links) or f"Squash-merged from #{number} at {head[:12]}."
    if override is not None:
        from owner_override import audit

        message += f"\n\n{audit(head)}"
    return MergePlan(number, branch, base, head, tree, review.reviewers, review.mode, review.record,
                     run, tested_base, tested_tree, f"{title} (#{number})", message, override)


def squash(plan: MergePlan) -> str:
    # Recheck the exact local tree, qualifying review/CI and bindings before the
    # GitHub expected-head request. Server-side protections are never bypassed.
    current = (eligibility(plan.number, plan.head) if plan.override is None
               else eligibility(plan.number, plan.head, override=plan.override))
    if current != plan or remote_tip(MAIN) != plan.base:
        raise Refused("merge plan changed during preflight")
    result = object_value(api(f"pulls/{plan.number}/merge", method="PUT", fields={
        "sha": plan.head, "merge_method": "squash",
        "commit_title": plan.title, "commit_message": plan.message,
    }), "squash merge")
    if result.get("merged") is not True:
        raise Refused("GitHub did not confirm squash merge; check PR before retrying")
    merged = sha(result.get("sha"), "GitHub squash commit")
    row = object_value(api(f"git/commits/{merged}"), "merged commit tree")
    tree = row.get("tree")
    parents = row.get("parents")
    if (row.get("sha") != merged or not isinstance(tree, dict) or tree.get("sha") != plan.tree or
            not isinstance(parents, list) or len(parents) != 1 or
            not isinstance(parents[0], dict) or parents[0].get("sha") != plan.base):
        raise Refused(f"GitHub merged {merged}, but exact tree/base verification failed; do not tag, inspect main")
    return merged
