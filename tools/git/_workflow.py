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
SHA = re.compile(r"[0-9a-f]{40}")
TRUSTED_ASSOCIATIONS = {"OWNER", "MEMBER", "COLLABORATOR"}
WRITE_ACCESS = {"admin", "maintain", "write"}
REVIEW_VERDICTS = {
    "승인": "APPROVED",
    "판정: 승인": "APPROVED",
    "수정 요청": "CHANGES_REQUESTED",
    "판정: 수정 필요": "CHANGES_REQUESTED",
    "판정: 변경 요청": "CHANGES_REQUESTED",
    "판정: 수정 요청": "CHANGES_REQUESTED",
}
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
PREREQUISITES = re.compile(r"^\s*(?:Merges after|Depends on):([^\r\n]*)$", re.I | re.M)
DEPENDENCY_LIST = re.compile(r"\s*#([1-9][0-9]*)(?:[ ,]+#[1-9][0-9]*)*\s*")
PREVIEW_TOOL = "tools/git/docs_merge_preview.py"
WINDOWS_VALIDATION = re.compile(r"^(?:#{1,6}\s+)?Local Windows validation\s*\(([0-9a-f]{7,40})\)\s*$", re.I)
WINDOWS_RESULT = re.compile(r"^Result:\s*(passed|failed)\s*$", re.I)
WINDOWS_SCOPE = re.compile(r"^Scope:[ \t]*(\S.*)$", re.I)


class Refused(RuntimeError):
    """An input, precondition or remote check could not be verified."""


class SquashConflict(Refused):
    """Git could not combine the two revisions cleanly."""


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


def fetch_objects(*revisions: str) -> None:
    """Fetch commits from origin without writing refs or FETCH_HEAD."""
    git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "--recurse-submodules=no",
        "--no-auto-maintenance", "origin", *revisions)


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


def verify_pr(pr, number: int, *, ready: bool = False, stacked: bool = False) -> dict:
    """Verify an open same-repository PR. Only validation passes ``stacked``.

    Opening, updating and merging a PR stay limited to PRs that target main.
    """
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
    if pr["head"]["ref"] == MAIN or (pr["base"]["ref"] != MAIN and not stacked):
        raise Refused("PR must target main from a work branch")
    if ready and pr.get("draft") is not False:
        raise Refused("PR is a draft or its review readiness could not be verified")
    if ready and pr.get("mergeable") is not True:
        raise Refused("GitHub has not confirmed the PR is mergeable; resolve conflicts or retry")
    if pr.get("html_url") != f"https://github.com/{REPO}/pull/{number}":
        raise Refused("cannot verify the PR link")
    return pr


def pull(number: int, *, ready: bool = False, stacked: bool = False) -> dict:
    positive_id(number, "PR")
    return verify_pr(api(f"pulls/{number}"), number, ready=ready, stacked=stacked)


def branch_pull(branch: str, *, stacked: bool = False) -> dict | None:
    rows = pages("pulls", query=("state=open", f"head={REPO.split('/')[0]}:{branch}", "per_page=100"))
    if not rows:
        return None
    if len(rows) != 1:
        raise Refused("more than one open PR for the work branch; publication is ambiguous")
    pr = verify_pr(rows[0], positive_id(rows[0].get("number"), "branch PR"), stacked=stacked)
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


def declared_prerequisites(number: int, body: str) -> set[int]:
    declared = set()
    for line in PREREQUISITES.findall(body):
        if not DEPENDENCY_LIST.fullmatch(line):
            raise Refused("use 'Merges after: #123, #456' for same-repository prerequisites")
        declared.update(int(value) for value in re.findall(r"#([1-9][0-9]*)", line))
    if number in declared:
        raise Refused("the PR declares itself as a prerequisite")
    return declared


def verify_stack(pr: dict) -> None:
    """Require that the head of a stacked PR contains its whole current stack.

    The squash of main and such a head is main with every open prerequisite and
    this PR. A PR that targets main has no stack to verify.
    """
    seen = {pr["number"]}
    while pr["base"]["ref"] != MAIN:
        number, target = pr["number"], pr["base"]["ref"]
        below = branch_pull(target, stacked=True)
        if below is None:
            raise Refused(f"PR #{number} targets {target}, which is neither main nor the branch of an open PR")
        item = below["number"]
        if item in seen:
            raise Refused(f"the PR stack loops back to #{item}")
        seen.add(item)
        body = pr.get("body") or ""
        if not isinstance(body, str) or item not in declared_prerequisites(number, body):
            raise Refused(f"PR #{number} is stacked on #{item}; declare 'Merges after: #{item}' in its description")
        if remote_tip(target) != below["head"]["sha"]:
            raise Refused(f"PR #{item} and origin disagree about its current head")
        fetch_objects(pr["head"]["sha"], below["head"]["sha"])
        ancestor(below["head"]["sha"], pr["head"]["sha"],
                 f"PR #{number} does not contain the current head of its prerequisite #{item}")
        pr = below


@dataclass(frozen=True)
class LandedPrerequisite:
    number: int
    merged: str
    head: str


def check_dependencies(number: int, body: str, base: str) -> tuple[LandedPrerequisite, ...]:
    landed = []
    for item in sorted(declared_prerequisites(number, body)):
        prerequisite = object_value(api(f"pulls/{item}"), "prerequisite PR")
        target = object_value(prerequisite.get("base"), "prerequisite PR base")
        if (prerequisite.get("number") != item or prerequisite.get("state") != "closed" or
                not prerequisite.get("merged_at") or target.get("ref") != MAIN or
                repo_name(target.get("repo")) != REPO.casefold()):
            raise Refused(f"prerequisite PR #{item} is not merged into this repository's main")
        merged = sha(prerequisite.get("merge_commit_sha"), f"prerequisite PR #{item} merge commit")
        ancestor(merged, base, f"prerequisite PR #{item} merge commit is absent from validated main")
        final = object_value(prerequisite.get("head"), "prerequisite PR head")
        landed.append(LandedPrerequisite(item, merged, sha(final.get("sha"), f"prerequisite PR #{item} head")))
    return tuple(landed)


def contains(newer: str, older: str) -> bool:
    try:
        ancestor(older, newer, "not an ancestor")
    except Refused:
        return False  # Not an ancestor, or not verifiable; the caller refuses both.
    return True


def check_prerequisite_coverage(landed: tuple[LandedPrerequisite, ...], head: str, tested_base: str) -> None:
    """Require that CI ran with every prerequisite in the form that landed.

    A stacked run precedes the landing, so its prerequisite can still change afterwards.
    """
    for item in landed:
        if not contains(tested_base, item.merged) and not contains(head, item.head):
            raise Refused(f"official CI did not include prerequisite PR #{item.number} as it landed; "
                          "request a new validation run on current main")


def review_body_decision(body: str) -> str | None:
    """Read only the first non-empty plain control line of a COMMENTED review."""
    if not isinstance(body, str):
        raise Refused("invalid review body")
    for line in body.removeprefix("\ufeff").split("\n"):
        if control := line.rstrip():
            return REVIEW_VERDICTS.get(control)
    return None


def review_decision(reviews: list[dict], pr: dict) -> MergeReview:
    """Resolve exact submitted decisions, then authenticate the positive records used."""
    head, author = pr["head"]["sha"], login(pr.get("user"))
    if not author:
        raise Refused("cannot identify the PR author")
    native, textual, grants = {}, {}, {}
    authorized, textual_vetoes = {}, set()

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
        disposition = review_body_decision(body) if state == "COMMENTED" else None
        if state == "COMMENTED":
            if disposition is None:
                continue  # Discussion is not a verdict.
            if disposition == "APPROVED" and not (
                    item.get("author_association") == "OWNER" and is_repo_owner(item.get("user"))):
                continue  # Only the verified owner account can approve textually.
        if state == "APPROVED" and reviewer == author:
            continue  # Native self-approval neither grants nor clears a veto.
        if reviewer not in authorized:
            authorized[reviewer] = can_write(reviewer)
        if not authorized[reviewer]:
            continue
        order = review_order(item, "submitted_at")
        if state == "COMMENTED":
            # A textual decision cannot clear a native change request. Owner
            # account comments additionally need the verified-node route.
            record(textual, reviewer, order, disposition, item)
            if disposition == "CHANGES_REQUESTED":
                textual_vetoes.add(reviewer)
            continue
        if state == "APPROVED":
            record(textual, reviewer, order, "APPROVED", item)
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
    # granting approval (for instance, the verified owner-account route).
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
            "need independent native GitHub approval or the verified owner verdict on the exact current head")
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
    own = []
    for row in rows:
        state = row.get("state")
        if (row.get("commit_id") != head or login(row.get("user")) != OWNER_LOGIN
                or state not in {"COMMENTED", "APPROVED", "DISMISSED", "CHANGES_REQUESTED"}):
            continue
        disposition = (review_body_decision(row.get("body") or "") if state == "COMMENTED" else None)
        if state == "COMMENTED" and disposition is None:
            continue  # A follow-up discussion is not a new review decision.
        own.append((row, disposition))
    if not own:
        raise Refused("need independent GitHub approval or an exact-head clean owner COMMENTED review")
    latest, disposition = max(own, key=lambda pair: review_order(pair[0], "submitted_at"))
    if (latest.get("state") != "COMMENTED" or latest.get("author_association") != "OWNER" or
            not is_repo_owner(latest.get("user")) or disposition != "APPROVED"):
        raise Refused("merge requires the latest exact-head owner-account COMMENTED approval control line")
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


def validation_proof_title(pr: dict, tree: str, version: int = 3) -> str:
    return f"Verified GE validation v{version} for {dispatch_title(pr)} tree {tree}"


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
            fetch_objects(f"refs/heads/{MAIN}", f"refs/pull/{number}/head", f"refs/pull/{number}/merge")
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


def local_squash(base: str, head: str, *options: str) -> str:
    """Compute the clean current result without a GitHub preview ref or checkout."""
    if git("replace", "--list").strip():
        raise Refused("local Git replacement objects prevent an exact squash preview")
    try:
        output = git("merge-tree", "--write-tree", *options, base, head).splitlines()
    except Refused as exc:
        raise SquashConflict(f"cannot compute a clean prospective squash: {exc}") from exc
    if len(output) != 1:
        raise Refused("cannot identify one clean prospective squash tree")
    tree = sha(output[0], "prospective squash tree")
    if tree == git("rev-parse", f"{base}^{{tree}}").strip():
        raise Refused("the prospective squash has no changes")
    return tree


def landed_stack_part(base: str, head: str) -> str | None:
    """Return the newest commit of head whose changes main already holds as squashes.

    Git alone proves each landing: squashing the commit onto the parent of a main
    commit, from the part that landed before, gives exactly the tree of that main commit.
    """
    fork = git("merge-base", "--all", base, head).split()
    if len(fork) != 1:
        return None

    def paths(older: str, newer: str) -> set[str]:
        return set(git("diff", "--name-only", "-z", "--no-renames", "--no-ext-diff", older, newer, "--").split("\0"))

    own = [(commit, paths(fork[0], commit)) for commit in git("rev-list", f"{fork[0]}..{head}").split()]
    landed = None
    for landing in git("rev-list", "--first-parent", "--reverse", f"{fork[0]}..{base}").split():
        parent, tree = f"{landing}^", git("rev-parse", f"{landing}^{{tree}}").strip()
        changed = paths(parent, landing)
        for commit, touched in own:
            if not changed <= touched:
                continue
            try:
                if local_squash(parent, commit, f"--merge-base={landed or fork[0]}") == tree:
                    landed = commit
                    break
            except Refused:
                continue  # This commit is not what landed here.
    return landed


def stack_squash(base: str, head: str) -> str:
    """Combine main with a stacked head, also after a lower part of the stack landed.

    A landed prerequisite is a squash on main but still its original commits in
    the head. Git then sees both as separate edits and can report a conflict
    between identical changes. Only in that case, compare from the landed commit,
    so that the result is main plus the part of the stack that has not landed.
    """
    try:
        return local_squash(base, head)
    except SquashConflict:
        landed = landed_stack_part(base, head)
        if landed is None:
            raise
        return local_squash(base, head, f"--merge-base={landed}")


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
        raise Refused("legacy owner validation is not trusted GE v3/v4 CI evidence")
    marker = required_ci_job(rows, CHECK, tested_base, run_id, attempt)
    required_ci_job(rows, "Plan GE validation", tested_base, run_id, attempt)
    steps = list_value(marker.get("steps"), "CI verdict steps")
    proof_titles = {validation_proof_title(binding, tested_tree, v) for v in (3, 4)}
    for names in ({"Require all planned validation lanes"}, proof_titles):
        proof = [step for step in steps if step.get("name") in names]
        if len(proof) != 1 or proof[0].get("status") != "completed" or proof[0].get("conclusion") != "success":
            raise Refused("manual CI lacks successful v3 proof or v4 proof for its original PR head, base and squash tree")
    # The successful exact-tree lane step and concrete jobs establish the original
    # scope. A docs-only run must never stand in for newly material changes.
    wrappers = ("headless", "windows-qt-vtk")
    native = ("headless / headless (ubuntu-24.04)", "headless / headless (windows-2022)",
              "windows-qt-vtk / windows-framebuffer")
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
            installed = (ROOT / path).read_bytes()
            trusted = git_blob(f"{base}:{path}")
        except (Refused, OSError) as exc:
            raise Refused("cannot verify this tool against current main; use the trusted main checkout") from exc
        # Windows Git can expand LF to CRLF at checkout. Apart from that
        # exact file-wide transformation, compare without locale decoding.
        if installed != trusted and (b"\r\n" in trusted or installed != trusted.replace(b"\n", b"\r\n")):
            raise Refused("tool differs from current main; run it from an up-to-date trusted checkout")


def validation_admission(number: int, expected_head: str, expected_base: str | None = None, *,
                         allow_newer_main: bool = False) -> dict:
    """Bind current same-repository PR and refs without reading review records.

    The PR targets main or the branch of another open PR. Either way the validation base
    is main, so the returned base SHA is a commit of main even if the base ref is not main.
    A dispatched run keeps the base it was dispatched on. With ``allow_newer_main`` that
    base may be an earlier commit of main, as merge evidence accepts it too.
    """
    verify_origin()
    head = sha(expected_head, "expected head")
    pr = pull(number, stacked=True)
    if pr.get("draft") is not False or pr["head"]["sha"] != head:
        raise Refused("PR is a draft, or PR HEAD does not match --expect-head")
    branch = pr["head"]["ref"]
    refs = (f"refs/heads/{MAIN}", f"refs/heads/{branch}", f"refs/pull/{number}/head")
    found = {}
    for line in git("ls-remote", "--refs", "origin", *refs).splitlines():
        oid, sep, ref = line.partition("\t")
        if not sep or ref not in refs or ref in found:
            raise Refused("cannot verify the canonical validation refs")
        found[ref] = sha(oid, ref)
    if set(found) != set(refs) or any(found[ref] != head for ref in refs[1:]):
        raise Refused("PR and origin disagree about the current head")
    live = found[refs[0]]
    base = live if expected_base is None else sha(expected_base, "expected base")
    if base != live:
        if not allow_newer_main:
            raise Refused("origin/main does not match the recorded validation base")
        fetch_objects(f"refs/heads/{MAIN}")
        ancestor(base, live, "the recorded validation base is not part of origin/main")
    verify_stack(pr)
    latest = pull(number, stacked=True)
    if (latest.get("draft") is not False or latest["head"]["ref"] != branch or
            latest["head"]["sha"] != head or latest["base"]["ref"] != pr["base"]["ref"]):
        raise Refused("PR head or target changed during validation admission")
    # The PR API's base SHA is a lagging mirror. Only the live Git ref, or the
    # recorded commit of main, is the validation base, and only the actual local
    # graph settles conflicts.
    return {**latest, "base": {**latest["base"], "sha": base}}


def validation_tree(pr: dict) -> str:
    """Fetch canonical PR inputs as objects only, then compute the squash tree."""
    base, head = pr["base"]["sha"], pr["head"]["sha"]
    fetch_objects(f"refs/heads/{MAIN}", f"refs/pull/{pr['number']}/head")
    # A PR that targets main has to combine as GitHub will merge it.
    return local_squash(base, head) if pr["base"]["ref"] == MAIN else stack_squash(base, head)


def verify_actions_context(base: str) -> None:
    if (os.environ.get("GITHUB_ACTIONS") != "true" or os.environ.get("GITHUB_EVENT_NAME") != "workflow_dispatch" or
            os.environ.get("GITHUB_REF") != f"refs/heads/{MAIN}" or os.environ.get("GITHUB_SHA") != base or
            os.environ.get("GITHUB_REPOSITORY", "").casefold() != REPO.casefold()):
        raise Refused("admission requires a genuine workflow_dispatch on current repository main")


def materialize_validation_tree(base: str, head: str, expected_tree: str | None,
                                destination: Path) -> tuple[str, str]:
    """Check out the squash tree of base and head without public synthetic refs.

    The plan passes no expected tree: its checkout defines the tested one. Every
    lane passes the planned tree and must reproduce it.
    """
    base, head = (sha(value, "planned validation revision") for value in (base, head))
    if expected_tree is not None:
        sha(expected_tree, "planned squash tree")
    verify_actions_context(base)
    if os.environ.get("GITHUB_RUN_ATTEMPT") != "1":
        raise Refused("manual CI does not accept GitHub reruns; use a fresh manual dispatch")
    verify_origin()
    verify_dispatch_checkout(base)
    # A base/head advance after admission cannot change what this lane builds.
    # Fetch the already-admitted immutable inputs, never a new branch tip.
    fetch_objects(base, head)
    # Admission already refused a conflict of a PR that targets main.
    tree = stack_squash(base, head)
    if expected_tree is not None and tree != expected_tree:
        raise Refused("lane recomputation does not match the admitted validation tree")
    if destination.exists() or destination.is_symlink():
        raise Refused("validation checkout requires a fresh destination")
    local = sha(git("-c", "user.name=GE Validation", "-c", "user.email=validation@example.invalid",
                    "-c", "commit.gpgSign=false", "commit-tree", tree, "-p", base, "-p", head,
                    "-m", "Local GE validation checkout (not published)").strip(), "local validation commit")
    path = str(destination.resolve())
    git("worktree", "add", "--detach", "--", path, local)

    def checkout(*args: str) -> str:
        return git("-C", path, *args)

    if (checkout("rev-list", "--parents", "-n", "1", "HEAD").split() != [local, base, head] or
            checkout("rev-parse", "HEAD^{tree}").strip() != tree or
            checkout("write-tree").strip() != tree or
            checkout("status", "--porcelain", "--untracked-files=all").strip()):
        raise Refused("lane checkout does not match the exact verified squash tree")
    return local, tree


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
    try:
        git("show", f"{base}:{WORKFLOW}")
    except Refused as exc:
        raise Refused("manual CI workflow is not installed on main; owner-reviewed bootstrap is required") from exc
    verify_tools_at_base(base, ("tools/git/_workflow.py", "tools/git/validate_pr.py", WORKFLOW))


def validate_in_actions(number: int, expected_head: str, expected_base: str) -> tuple[dict, str]:
    base = sha(expected_base, "expected Actions base")
    verify_actions_context(base)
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
    pr = validation_admission(number, expected_head, base, allow_newer_main=True)
    verify_dispatch_checkout(base)
    if not run_is_exact(run, pr, official_workflow()):
        raise Refused("GitHub run metadata does not bind the official dispatch to this exact PR, head and base")
    tree = validation_tree(pr)
    latest = validation_admission(number, expected_head, base, allow_newer_main=True)
    if pr_binding(latest) != pr_binding(pr) or latest.get("body") != pr.get("body"):
        raise Refused("PR binding or policy marker changed before Actions admission completed")
    return pr, tree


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
                        ) -> tuple[dict, str, int | None]:
    actor = authenticated_actor()
    dispatcher = login(actor)
    if not dispatcher or not can_write(dispatcher):
        raise Refused("manual CI requires the authenticated dispatcher to have repository write authority")
    positive_id(actor.get("id"), "authenticated dispatcher identity")
    pr = validation_admission(number, expected_head)
    head, base = pr["head"]["sha"], pr["base"]["sha"]
    verify_dispatch_checkout(base)
    tree = validation_tree(pr)
    identity = official_workflow()
    latest = validation_admission(number, head, base)
    if pr_binding(pr) != pr_binding(latest) or pr.get("body") != latest.get("body"):
        raise Refused("PR binding or policy marker changed before dispatch")
    if not dry_run:
        data = {"ref": MAIN, "inputs": {"pr": str(number), "head": head}}
        try:
            receipt = command("gh", "api", "--hostname", "github.com", "-X", "POST",
                              f"repos/{REPO}/actions/workflows/{identity}/dispatches",
                              "-H", f"X-GitHub-Api-Version: {DISPATCH_API_VERSION}", "--input", "-",
                              input_text=json.dumps(data))
        except Refused as exc:
            raise Refused(f"GitHub did not confirm the dispatch response; check Actions before retrying ({exc})") from exc
        return pr, tree, confirmed_dispatch_run(receipt, pr, identity, actor)
    return pr, tree, None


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
    fetch_objects(f"refs/heads/{MAIN}", f"refs/heads/{branch}")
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
    prerequisites = check_dependencies(number, body, base)
    landed_scope = check_landed_policy(base, tree)
    if override is None:
        review = merge_review(pr)
        run, tested_base, tested_tree = exact_ci(pr, base, tree, landed_scope)
        check_prerequisite_coverage(prerequisites, head, tested_base)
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
