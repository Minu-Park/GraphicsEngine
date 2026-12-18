"""Shared, fail-closed GitHub preflight for the GraphicsEngine Git commands."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime
import json
import os
from pathlib import Path
import re
import subprocess
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[2]
REPO = "Minu-Park/GraphicsEngine"
MAIN = "main"
WORKFLOW = ".github/workflows/validation.yml"
CHECK = "GE Validation"
LEGACY_OWNER_CHECK = "GE Owner Check (not merge evidence)"
OWNER_APPROVAL_CHECK = "GE Owner Validation"
REVIEW_NODE_ID = re.compile(r"[A-Za-z0-9_-]{1,160}")
OWNER_LOGIN = "minu-park"
OWNER_ID = 139185865
OWNER_FINDING = re.compile(r"\[\s*(?:severity[ \t]*[:：][ \t]*)?P[0-3](?=\s|[\]·/:;–-])", re.I)
OWNER_ADVISORY = re.compile(
    # A single colon labels a finding; C++ scope delimiters are not labels.
    r"(?<!\w)(?:P[0-3]`*[ \t]*(?:[:：](?![:：])|[·/–-]|제안\b|suggestions?\b)"
    r"|(?:suggestions?|제안|수정[ \t]*필요|변경[ \t]*요청|changes? requested)[ \t]*[:：])", re.I,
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
WINDOWS_VALIDATION = re.compile(r"^(?:#{1,6}\s+)?Local Windows validation\s*\(([0-9a-f]{7,40})\)\s*$", re.I)
WINDOWS_RESULT = re.compile(r"^Result:\s*(passed|failed)\s*$", re.I)
WINDOWS_SCOPE = re.compile(r"^Scope:[ \t]*(\S.*)$", re.I)


class Refused(RuntimeError):
    """An input, precondition or remote check could not be verified."""


class IndependentApprovalMissing(Refused):
    """A clean independent approval was absent, not vetoed."""


def command(*args: str, input_text: str | None = None) -> str:
    try:
        result = subprocess.run(args, cwd=ROOT, input=input_text, capture_output=True,
                                text=True, timeout=120, check=False,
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


def api(path: str, *, method: str = "GET", pages: bool = False,
        fields: dict | None = None, query: tuple[str, ...] = ()):
    args = ["gh", "api", "--hostname", "github.com", "-X", method]
    if pages:
        args += ["--paginate", "--slurp"]
    args += [f"repos/{REPO}/{path}"]
    for param in query:
        args += ["-f", param]
    if fields is not None:
        args += ["--input", "-"]
    try:
        return json.loads(command(*args, input_text=None if fields is None else json.dumps(fields)))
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


def prepare(expected: str | None = None) -> Candidate:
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
    ancestor(base, head, "the work branch does not include current main")
    check_commit_policy(base, head)
    return Candidate(branch, base, head)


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


def review_body_decision(body: str) -> str | None:
    if not isinstance(body, str):
        raise Refused("invalid review body")
    verdict_seen = False
    for line in body.lstrip("\ufeff").splitlines():
        line = line.strip().replace("*", "").replace("_", "")
        verdict = REVIEW_VERDICT.fullmatch(line)
        if REVIEW_FINDING.match(line) or (verdict and verdict.group(1) != "승인"):
            return "CHANGES_REQUESTED"
        verdict_seen |= bool(verdict)
    return "APPROVED" if verdict_seen else None


def review_decision(reviews: list[dict], head: str, author: str,
                    *, approval_before: datetime | None = None) -> str:
    """Use current GitHub records; mirror their submitted order, not an immutable edit history."""
    if not author:
        raise Refused("cannot identify the PR author")
    native, textual, revoked = {}, {}, {}
    dispatch_native, dispatch_textual, dispatch_revoked = {}, {}, {}
    authorized = {}

    def record(track, reviewer, order, state):
        if reviewer not in track or order > track[reviewer][0]:
            track[reviewer] = (order, state)

    for item in reviews:
        reviewer = login(item.get("user"))
        if (item.get("commit_id") != head or not reviewer or
                item.get("author_association") not in TRUSTED_ASSOCIATIONS):
            continue
        state = item.get("state")
        if state not in {"CHANGES_REQUESTED", "APPROVED", "DISMISSED", "COMMENTED"}:
            continue
        disposition = review_body_decision(item.get("body") or "") if state in {"APPROVED", "COMMENTED"} else None
        if state == "COMMENTED" and disposition is None:
            continue  # Discussion or suggestions alone do not reconcile findings.
        if reviewer not in authorized:
            authorized[reviewer] = can_write(reviewer)
        if not authorized[reviewer]:
            continue
        order = review_order(item, "submitted_at")
        tracks = [(native, textual, revoked)]
        if approval_before is not None and order[0] < approval_before:
            tracks.append((dispatch_native, dispatch_textual, dispatch_revoked))
        for formal, commentary, no_grant in tracks:
            if state == "COMMENTED":
                # Formal COMMENTED decisions track only this writer's textual
                # veto and cannot clear a native change request.
                record(commentary, reviewer, order, disposition)
                continue
            if disposition == "CHANGES_REQUESTED":
                # A nominal native approval with contradictory body does not
                # grant anything (including an older grant from this writer),
                # but its veto is textual, not a native changes request.
                record(commentary, reviewer, order, disposition)
                record(no_grant, reviewer, order, "NO_APPROVAL")
                continue
            if state == "APPROVED":
                # Formal clean approval also reconciles this writer's own
                # textual veto, but self-review never grants approval.
                record(commentary, reviewer, order, "APPROVED")
                if reviewer == author:
                    continue
            record(formal, reviewer, order, state)

    def blockers(*tracks):
        return sorted({reviewer for track in tracks for reviewer, (_, state) in track.items()
                       if state == "CHANGES_REQUESTED"})

    def granted(formal, no_grant):
        return {
            reviewer for reviewer, (order, state) in formal.items()
            if state == "APPROVED" and (reviewer not in no_grant or order > no_grant[reviewer][0])
        }

    if blocked := blockers(native, textual):
        raise Refused(f"current-head changes requested by {', '.join(blocked)}")
    approvals = granted(native, revoked)
    if approval_before is not None:
        if blocked := blockers(dispatch_native, dispatch_textual):
            raise Refused(f"current-head changes were requested at dispatch by {', '.join(blocked)}")
        before_dispatch = granted(dispatch_native, dispatch_revoked)
        if not before_dispatch:
            raise IndependentApprovalMissing("need an independent GitHub approval submitted before manual CI dispatch")
        # Match effective native reviewer identities. A later clean reaffirmation
        # by the same reviewer must not erase their valid pre-dispatch approval.
        approvals &= before_dispatch
    if not approvals:
        timing = " from a reviewer who also approved before manual CI dispatch" if approval_before is not None else ""
        raise IndependentApprovalMissing("need an independent OWNER, MEMBER or COLLABORATOR GitHub approval on the exact current head" + timing)
    return ", ".join(sorted(approvals))


@dataclass(frozen=True)
class ValidationReview:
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


def clean_owner_comment(body: str) -> bool:
    # Audit prose has no special field. Only the visible verdict and explicit
    # empty Findings block can grant approval; explicit veto markers are
    # scanned everywhere, including code excerpts and historical quotations.
    if not isinstance(body, str):
        return False
    lines = body.splitlines()
    first = next((line.strip() for line in lines if line.strip()), "")
    if first != "판정: 승인":
        return False
    approved = saw_findings = in_findings = empty = False
    fence: tuple[str, int] | None = None
    empty_findings = re.compile(r"(?:(?:[-+*]|\d+[.)])\s*)?(?:none|no findings|없음|없습니다|해당 없음|0)[.。]?$", re.I)
    finding_section = re.compile(r"(?:#{1,6}[ \t]+)?(?:findings|지적[ \t]*사항)(?:[ \t]*[:：][ \t]*(.*))?", re.I)
    other_findings = re.compile(
        r"^(?:(?:[-+>|]|#{1,6}|\d+[.)])\s*)*"
        r"(?:(?:current\s+)?findings|(?:현재\s*)?지적\s*사항)\s*(?:[:：]|$)", re.I,
    )
    heading = re.compile(r"#{1,6}[ \t]+\S.*|[^\s#>*+`~\-:：][^:：]*[:：]")
    quote_prefix = re.compile(r"^(?: {0,3}>[ \t]?)+")
    code_fence = re.compile(r"^ {0,3}(`{3,}|~{3,})(.*)$")
    hidden_markup = re.compile(r"<!--|-->|<\?|</?[A-Za-z][A-Za-z0-9-]*(?=[\s/>])")
    for raw in lines:
        visible = raw.rstrip()
        quote = quote_prefix.match(visible)
        depth = quote.group().count(">") if quote else 0
        if fence is not None and depth < fence[1]:
            # A fence cannot outlive its block quote, even across a blank line.
            fence = None
        if not visible.strip():
            if in_findings and empty:
                in_findings = False
            continue
        line = visible.replace("*", "").replace("_", "").strip()
        if OWNER_VERDICT_MARKER.search(line):
            if approved or line != "판정: 승인":
                return False
            approved = True
            continue
        if OWNER_BARE_FINDING.match(line) or OWNER_FINDING.search(line) or OWNER_ADVISORY.search(line):
            return False
        delimiter = code_fence.match(visible[quote.end():] if quote else visible)
        if fence is not None:
            if (depth == fence[1] and delimiter and delimiter.group(1).startswith(fence[0])
                    and not delimiter.group(2).strip()):
                fence = None
            continue
        if hidden_markup.search(raw):
            return False
        # Backticks in a backtick fence's info string make this an ordinary
        # Markdown line, not a fence opener. A tilde info string can use them.
        if delimiter and (delimiter.group(1).startswith("~") or "`" not in delimiter.group(2)):
            if in_findings and not empty:
                return False
            in_findings = False
            fence = (delimiter.group(1), depth)
            continue
        if section := finding_section.fullmatch(line):
            if saw_findings or visible.startswith((" ", "\t")):
                return False
            saw_findings = in_findings = True
            if section.group(1):
                empty = bool(empty_findings.fullmatch(section.group(1)))
                if not empty:
                    return False
        elif other_findings.match(line):
            return False
        elif in_findings:
            if empty and heading.fullmatch(visible):
                in_findings = False
            elif visible.startswith(("    ", "\t")) or not empty_findings.fullmatch(line):
                return False
            else:
                empty = True
    return approved and saw_findings and empty


OWNER_REVIEW_QUERY = """query($id: ID!) {
  node(id: $id) { ... on PullRequestReview {
    id state authorAssociation author { login ... on User { databaseId } }
    commit { oid } pullRequest { number repository { nameWithOwner } }
    body submittedAt lastEditedAt includesCreatedEdit isMinimized
  } }
}"""


def verify_owner_review_node(item: dict, pr: dict) -> str:
    # REST submitted_at does not change on edit. Independently check this
    # same GitHub review node has never been edited or hidden.
    node_id = item.get("node_id")
    if not isinstance(node_id, str) or not REVIEW_NODE_ID.fullmatch(node_id):
        raise Refused("owner approval requires a verifiable GitHub review node")
    payload = {"query": OWNER_REVIEW_QUERY, "variables": {"id": node_id}}
    try:
        response = object_value(json.loads(command("gh", "api", "--hostname", "github.com", "-X", "POST",
                                                  "graphql", "--input", "-", input_text=json.dumps(payload))),
                                "GitHub owner review response")
    except json.JSONDecodeError as exc:
        raise Refused("owner approval review provenance is unavailable") from exc
    if response.get("errors"):
        raise Refused("owner approval review provenance is unavailable")
    node = object_value(object_value(response.get("data"), "owner review data").get("node"), "owner review node")
    author = object_value(node.get("author"), "owner review author")
    pull_request = object_value(node.get("pullRequest"), "owner review PR")
    repository = object_value(pull_request.get("repository"), "owner review repository")
    commit = object_value(node.get("commit"), "owner review commit")
    if (node.get("id") != node_id or node.get("state") != "COMMENTED" or
            node.get("authorAssociation") != "OWNER" or login(author) != OWNER_LOGIN or
            author.get("databaseId") != OWNER_ID or pull_request.get("number") != pr["number"] or
            str(repository.get("nameWithOwner", "")).casefold() != REPO.casefold() or
            commit.get("oid") != pr["head"]["sha"] or node.get("body") != item.get("body") or
            node.get("submittedAt") != item.get("submitted_at") or
            "lastEditedAt" not in node or node["lastEditedAt"] is not None or
            node.get("includesCreatedEdit") is not False or node.get("isMinimized") is not False):
        raise Refused("owner approval requires the same unedited, visible, exact-head owner review")
    return node_id


def owner_validation_review(rows: list[dict], pr: dict, dispatchers: tuple[dict, ...],
                            approval_before: datetime | None) -> ValidationReview:
    if not dispatchers or not all(is_repo_owner(actor) for actor in dispatchers) or not can_write(OWNER_LOGIN):
        raise Refused("need independent GitHub approval or an authenticated repository-owner dispatch "
                      "after their qualifying review")
    head = pr["head"]["sha"]
    own = [row for row in rows if row.get("commit_id") == head and login(row.get("user")) == OWNER_LOGIN
           and row.get("state") in {"COMMENTED", "APPROVED", "DISMISSED", "CHANGES_REQUESTED"}]
    if not own:
        raise Refused("owner approval requires an exact-head clean owner COMMENTED review")
    latest = max(own, key=lambda row: review_order(row, "submitted_at"))
    if (latest.get("state") != "COMMENTED" or latest.get("author_association") != "OWNER" or
            not is_repo_owner(latest.get("user")) or not clean_owner_comment(latest.get("body"))):
        raise Refused("owner approval requires the latest exact-head owner COMMENTED approval with no findings or suggestions")
    if approval_before is not None and review_order(latest, "submitted_at")[0] >= approval_before:
        raise Refused("the still-current owner approval must be submitted before manual CI dispatch")
    body = pr.get("body") or ""
    if not isinstance(body, str):
        raise Refused("invalid PR body")
    check_dependencies(pr["number"], body, pr["base"]["sha"])
    return ValidationReview("owner-approved", OWNER_LOGIN, verify_owner_review_node(latest, pr))


def validation_review(pr: dict, *, approval_before: datetime | None,
                      dispatchers: tuple[dict, ...] = (), operator: bool = False,
                      owner_route: bool = False) -> ValidationReview:
    number, head = pr["number"], pr["head"]["sha"]
    rows = pages(f"pulls/{number}/reviews", query=("per_page=100",))
    independent = None
    try:
        independent = review_decision(rows, head, login(pr.get("user")), approval_before=approval_before)
    except IndependentApprovalMissing:
        if (not owner_route and not is_repo_owner(pr.get("user")) and not
                any(row.get("commit_id") == head and login(row.get("user")) == OWNER_LOGIN for row in rows)):
            raise
    # Never catch a substantive review veto. When verifying an already-recorded
    # owner run, a subsequent independent approval does not reclassify its mode.
    if independent and not owner_route:
        result = ValidationReview("independent", independent)
    else:
        if operator:
            dispatchers = (authenticated_actor(),)
        result = owner_validation_review(rows, pr, dispatchers, approval_before)
        # The node check catches edits to the selected body; reread the exact
        # head review list to detect a newer veto or withdrawal during admission.
        confirmed = pages(f"pulls/{number}/reviews", query=("per_page=100",))
        if ([row for row in confirmed if row.get("commit_id") == head] !=
                [row for row in rows if row.get("commit_id") == head]):
            raise Refused("GitHub review records changed during owner approval verification")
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


def owner_proof_title(pr: dict, record: str) -> str:
    return f"Verified owner approval v1 for {dispatch_title(pr)} review {record}"


def exact_ci(pr: dict, independent: str | None) -> tuple[tuple[int, int], ValidationReview]:
    identity = official_workflow()
    result = object_value(api(f"actions/workflows/{identity}/runs",
                               query=("event=workflow_dispatch", f"head_sha={pr['base']['sha']}",
                                      f"branch={MAIN}", "per_page=100")),
                          "CI runs")
    eligible = [run for run in list_value(result.get("workflow_runs"), "workflow runs")
                if run_is_exact(run, pr, identity)]
    if not eligible:
        raise Refused("no official manual CI run bound to this PR, exact head and current main")
    latest = max(eligible, key=run_order)
    _, attempt, run_id = run_order(latest)
    if attempt != 1:
        raise Refused(f"latest official manual CI run {run_id} is a rerun (attempt {attempt}); use a fresh manual dispatch")
    if latest.get("status") != "completed" or latest.get("conclusion") != "success":
        raise Refused(f"latest official manual CI run {run_id} attempt {attempt} is "
                      f"{latest.get('status')}/{latest.get('conclusion')}; need completed/success")
    job_list = object_value(api(f"actions/runs/{run_id}/attempts/{attempt}/jobs",
                                query=("per_page=100",)), "CI attempt jobs")
    attempt_jobs = list_value(job_list.get("jobs"), "CI jobs")
    if any(job.get("name") == LEGACY_OWNER_CHECK for job in attempt_jobs):
        raise Refused("legacy owner-check is not merge CI evidence; use fresh owner-approved or independent validation")
    jobs = [job for job in attempt_jobs if job.get("name") in {CHECK, OWNER_APPROVAL_CHECK}]
    if (len(jobs) != 1 or jobs[0].get("status") != "completed" or
            jobs[0].get("conclusion") != "success" or jobs[0].get("head_sha") != pr["base"]["sha"] or
            jobs[0].get("run_id") != run_id or jobs[0].get("run_attempt") != attempt):
        raise Refused("latest official CI run does not have one successful canonical validation job on trusted main")
    if jobs[0]["name"] == OWNER_APPROVAL_CHECK:
        created = checked_timestamp(latest.get("created_at"), "owner validation dispatch creation")
        review = validation_review(pr, approval_before=created,
                                   dispatchers=(latest.get("actor"), latest.get("triggering_actor")), owner_route=True)
        marker = owner_proof_title(pr, review.record)
    else:
        if independent is None:
            raise IndependentApprovalMissing("need independent GitHub approval for this independent validation result")
        review = ValidationReview("independent", independent)
        marker = f"Verified {dispatch_title(pr)}"
    # Successful job and proof from the trusted workflow itself, never a PR
    # comment, candidate job, or cosmetic commit status.
    steps = list_value(jobs[0].get("steps"), "CI verdict steps")
    proof = [step for step in steps if step.get("name") == marker]
    if len(proof) != 1 or proof[0].get("status") != "completed" or proof[0].get("conclusion") != "success":
        raise Refused("manual CI lacks successful proof of the reviewed PR, exact tested head and current main")
    opposite = (f"Verified {dispatch_title(pr)}" if review.mode == "owner-approved"
                else f"Verified owner approval v1 for {dispatch_title(pr)} review ")
    if any(isinstance(step.get("name"), str) and step["name"].startswith(opposite) and
           step.get("conclusion") == "success" for step in steps):
        raise Refused("manual CI contains contradictory review-mode proof")
    return (run_id, attempt), review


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
    run: tuple[int, int]
    title: str
    message: str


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


def checked_review(pr: dict, *, approval_before: datetime | None = None) -> str:
    number, head = pr["number"], pr["head"]["sha"]
    reviewers = review_decision(pages(f"pulls/{number}/reviews", query=("per_page=100",)),
                                head, login(pr.get("user")), approval_before=approval_before)
    check_windows_evidence(pages(f"issues/{number}/comments", query=("per_page=100",)), head)
    return reviewers


def validation_admission(number: int, expected_head: str, expected_base: str | None = None, *,
                         approval_before: datetime | None = None, dispatchers: tuple[dict, ...] = (),
                         operator: bool = False) -> tuple[dict, ValidationReview]:
    """Read-only; use this from both the trusted operator and workflow planner."""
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
    reviewers = validation_review(pr, approval_before=approval_before, dispatchers=dispatchers, operator=operator)
    confirmed = pull(number, ready=True)
    if pr_binding(confirmed) != pr_binding(pr):
        raise Refused("PR head or base changed during validation admission")
    if reviewers.mode == "owner-approved" and (confirmed.get("user") != pr.get("user") or
                                                confirmed.get("body") != pr.get("body")):
        raise Refused("PR author or prerequisite declarations changed during owner approval verification")
    return pr, reviewers


def verify_dispatch_checkout(base: str) -> None:
    if git("rev-parse", "HEAD").strip() != base:
        raise Refused("manual dispatch preflight must run from the checked-out current main commit")
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/validate_pr.py"))
    try:
        git("show", f"{base}:{WORKFLOW}")
    except Refused as exc:
        raise Refused("manual CI workflow is not installed on main; owner-reviewed bootstrap is required") from exc


def validate_in_actions(number: int, expected_head: str, expected_base: str) -> tuple[dict, ValidationReview]:
    base = sha(expected_base, "expected Actions base")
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
    dispatched = checked_timestamp(run.get("created_at"), "dispatch creation")
    actors = {os.environ.get("GITHUB_ACTOR", "").casefold(), os.environ.get("GITHUB_TRIGGERING_ACTOR", "").casefold()}
    dispatchers = (run.get("actor"), run.get("triggering_actor"))
    registered_actors = {login(actor) for actor in dispatchers}
    if "" in actors or actors != registered_actors or not all(can_write(actor) for actor in actors):
        raise Refused("manual CI dispatch and any rerun require verified repository write authority")
    pr, reviewers = validation_admission(number, expected_head, base, approval_before=dispatched,
                                         dispatchers=dispatchers)
    verify_dispatch_checkout(base)
    if not run_is_exact(run, pr, official_workflow()):
        raise Refused("GitHub run metadata does not bind the official dispatch to this reviewed head and current main")
    if remote_tip(MAIN) != base or remote_tip(pr["head"]["ref"]) != pr["head"]["sha"]:
        raise Refused("PR head or main changed before Actions admission completed")
    return pr, reviewers


def verify_dispatch_ancestry(number: int, base: str, head: str) -> None:
    try:
        kind = git("cat-file", "-t", head).strip()
    except Refused as exc:
        raise Refused(f"reviewed PR head is not present locally; run git fetch origin refs/pull/{number}/head "
                      "and verify the expected full SHA before retrying") from exc
    if kind != "commit":
        raise Refused("the local reviewed PR head object is not a commit")
    ancestor(base, head, "the reviewed PR head does not include current main; "
             "update the PR and obtain qualifying approval on the new head")


def dispatch_validation(number: int, expected_head: str, *, dry_run: bool) -> tuple[dict, ValidationReview]:
    pr, reviewers = validation_admission(number, expected_head, operator=True)
    head, base = pr["head"]["sha"], pr["base"]["sha"]
    verify_dispatch_checkout(base)
    verify_dispatch_ancestry(number, base, head)
    identity = official_workflow()
    if not dry_run:
        latest, latest_reviewers = validation_admission(number, head, base, operator=True)
        if (pr_binding(pr) != pr_binding(latest) or reviewers != latest_reviewers or remote_tip(MAIN) != base or
                (reviewers.mode == "owner-approved" and latest.get("body") != pr.get("body"))):
            raise Refused("approval or validation evidence changed before dispatch")
        verify_dispatch_ancestry(number, base, head)
        data = {"ref": MAIN, "inputs": {"pr": str(number), "head": head, "base": base}}
        # GitHub normally returns HTTP 204, so there is no JSON body to parse.
        command("gh", "api", "--hostname", "github.com", "-X", "POST",
                f"repos/{REPO}/actions/workflows/{identity}/dispatches", "--input", "-",
                input_text=json.dumps(data))
    return pr, reviewers


def eligibility(number: int, expected: str | None = None) -> MergePlan:
    verify_origin()
    pr = pull(number, ready=True)
    head, base, branch = pr["head"]["sha"], pr["base"]["sha"], pr["head"]["ref"]
    if expected is not None and sha(expected, "expected head") != head:
        raise Refused("PR HEAD does not match --expect-head")
    if remote_tip(MAIN) != base or remote_tip(branch) != head:
        raise Refused("PR and origin disagree about the current base or head")
    ancestor(base, head, "PR has not integrated current main")
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/merge_pr.py"))
    check_commit_policy(base, head)
    tree = sha(git("rev-parse", f"{head}^{{tree}}").strip(), "reviewed tree")
    title = pr.get("title")
    if not isinstance(title, str) or not title.strip() or "\n" in title or "\r" in title:
        raise Refused("invalid PR title")
    body = pr.get("body") or ""
    if not isinstance(body, str):
        raise Refused("invalid PR body")
    check_attribution(f"{title}\n{body}", "PR title or description")
    require_delegator_for_metadata(base, head, body)
    check_dependencies(number, body, base)
    independent = None
    try:
        independent = checked_review(pr)
    except IndependentApprovalMissing:
        pass
    run, review = exact_ci(pr, independent)
    confirmed = pull(number, ready=True)
    if (pr_binding(confirmed) != pr_binding(pr) or confirmed.get("body") != pr.get("body") or
            confirmed.get("user") != pr.get("user") or remote_tip(MAIN) != base or remote_tip(branch) != head):
        raise Refused("PR bindings or prerequisite declarations changed while verifying merge evidence")
    links = [line.strip() for line in body.splitlines() if ISSUE_REF.fullmatch(line)]
    message = "\n".join(links) or f"Squash-merged from #{number} at {head[:12]}."
    return MergePlan(number, branch, base, head, tree, review.reviewers, review.mode, review.record,
                     run, f"{title} (#{number})", message)


def squash(plan: MergePlan) -> str:
    # Recheck actionable bindings, including review and latest run, before issuing
    # the GitHub atomic expected-head request. GitHub owns branch protection.
    if eligibility(plan.number, plan.head) != plan or remote_tip(MAIN) != plan.base:
        raise Refused("merge evidence changed during preflight")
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
