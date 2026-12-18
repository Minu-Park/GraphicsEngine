"""Authenticate and describe an explicit exception to CI/review evidence."""

from __future__ import annotations

from dataclasses import dataclass
import re
import unicodedata

OWNER_LOGIN = "Minu-Park"
OWNER_ID = 139185865
SHA = re.compile(r"[0-9a-f]{40}")
SKIPPED = "hosted CI success evidence and review verdict"


class OverrideRefused(ValueError):
    pass


@dataclass(frozen=True)
class Request:
    head: str
    reason: str


def owner(account) -> bool:
    return (isinstance(account, dict) and type(account.get("id")) is int
            and account["id"] == OWNER_ID and account.get("type") == "User"
            and isinstance(account.get("login"), str)
            and account["login"].casefold() == OWNER_LOGIN.casefold())


def same_repo(metadata, repo: str) -> bool:
    return (isinstance(metadata, dict) and isinstance(metadata.get("full_name"), str)
            and metadata["full_name"].casefold() == repo.casefold())


def request(number: int, head: str | None, reason: str | None) -> Request:
    if number < 1 or not isinstance(head, str) or not SHA.fullmatch(head):
        raise OverrideRefused("owner override requires a positive PR number and full lowercase --expect-head SHA")
    if (not isinstance(reason, str) or not (1 <= len(reason.strip()) <= 140)
            or any(unicodedata.category(char).startswith("C") or char in "\u2028\u2029" for char in reason)):
        raise OverrideRefused("owner override requires a single-line --reason of 1–140 characters")
    return Request(head, reason.strip())


def verify(account, repository, repo: str, pr: dict, authorization: Request) -> None:
    if not owner(account):
        raise OverrideRefused("owner override requires the authenticated repository owner account")
    if (not same_repo(repository, repo) or not owner(repository.get("owner"))
            or repository.get("default_branch") != "main"):
        raise OverrideRefused("owner or canonical main repository could not be verified")
    base, head = pr.get("base"), pr.get("head")
    if (not isinstance(base, dict) or not isinstance(head, dict) or base.get("ref") != "main"
            or not same_repo(base.get("repo"), repo) or not same_repo(head.get("repo"), repo)
            or not isinstance(head.get("ref"), str) or head["ref"] in ("main", "")):
        raise OverrideRefused("owner override is only for a same-repository PR targeting canonical main")
    if head.get("sha") != authorization.head:
        raise OverrideRefused("PR head does not match --expect-head")


def audit(head: str) -> str:
    return f"Owner-authorized exception at {head}. Skipped: {SKIPPED}. All other merge gates apply."


def describe(repo: str, number: int, authorization: Request, *, dry_run: bool) -> None:
    print(f"{'DRY RUN: ' if dry_run else ''}OWNER OVERRIDE {repo} #{number}: {audit(authorization.head)}\n"
          f"Reason: {authorization.reason}", flush=True)
