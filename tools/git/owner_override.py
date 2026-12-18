"""Explicit owner-only squash through GitHub, without bypassing GitHub rules."""

from __future__ import annotations

from dataclasses import dataclass
import re
import unicodedata

OWNER_LOGIN = "Minu-Park"
OWNER_ID = 139185865
SHA = re.compile(r"[0-9a-f]{40}")
SKIPPED = ("local review, CI, base-ancestry and branch policy checks "
           "(including dependencies, delegator-only, attribution and module gates)")
RISK = ("GitHub atomically pins the PR head only. The checked main can move during the "
        "request; post-merge verification detects this, rather than preventing it.")


class OverrideRefused(ValueError):
    pass


def owner(account) -> bool:
    return (isinstance(account, dict) and type(account.get("id")) is int
            and account["id"] == OWNER_ID and account.get("type") == "User"
            and isinstance(account.get("login"), str)
            and account["login"].casefold() == OWNER_LOGIN.casefold())


def same_repo(metadata, repo: str) -> bool:
    return (isinstance(metadata, dict) and isinstance(metadata.get("full_name"), str)
            and metadata["full_name"].casefold() == repo.casefold())


def sha(value) -> bool:
    return isinstance(value, str) and SHA.fullmatch(value) is not None


def validate_request(number: int, head: str | None, reason: str | None) -> str:
    if number < 1 or not sha(head):
        raise OverrideRefused("owner override requires a positive PR number and full lowercase --expect-head SHA")
    if (not isinstance(reason, str) or not (1 <= len(reason.strip()) <= 140)
            or any(unicodedata.category(char).startswith("C") or char in "\u2028\u2029" for char in reason)):
        raise OverrideRefused("owner override requires a single-line --reason of 1–140 characters")
    return reason.strip()


@dataclass(frozen=True)
class Binding:
    base: str
    head: str
    branch: str


def refs(git, names: tuple[str, ...]) -> dict[str, str]:
    result = {}
    for line in git("ls-remote", "--refs", "origin", *names).splitlines():
        oid, separator, name = line.partition("\t")
        if not separator or name not in names or name in result or not sha(oid):
            raise OverrideRefused("cannot verify canonical GitHub refs")
        result[name] = oid
    if set(result) != set(names):
        raise OverrideRefused("required canonical GitHub ref is unavailable")
    return result


def binding(api, git, repo: str, number: int, expected_head: str) -> Binding:
    if not owner(api("user")):
        raise OverrideRefused("owner override requires the authenticated repository owner account")
    repository = api(f"repos/{repo}")
    if (not same_repo(repository, repo) or not owner(repository.get("owner"))
            or repository.get("default_branch") != "main"):
        raise OverrideRefused("owner or canonical main repository could not be verified")
    pr = api(f"repos/{repo}/pulls/{number}")
    if (not isinstance(pr, dict) or pr.get("number") != number or pr.get("state") != "open"
            or pr.get("merged") is not False or pr.get("draft") is not False
            or pr.get("mergeable") is not True):
        raise OverrideRefused("requires an open, ready PR with GitHub-confirmed conflict-free mergeability")
    # GitHub's stacked merge API can merge lower PRs too. One explicit PR
    # authorization never covers that larger action.
    if pr.get("stack") is not None:
        raise OverrideRefused("owner override covers one PR, not a GitHub stack")
    base, head = pr.get("base"), pr.get("head")
    if (not isinstance(base, dict) or not isinstance(head, dict) or base.get("ref") != "main"
            or not same_repo(base.get("repo"), repo) or not same_repo(head.get("repo"), repo)
            or not isinstance(head.get("ref"), str) or head["ref"] in ("main", "")):
        raise OverrideRefused("owner override is only for a same-repository PR targeting canonical main")
    if head.get("sha") != expected_head:
        raise OverrideRefused("PR head does not match --expect-head")
    branch = f"refs/heads/{head['ref']}"
    git("check-ref-format", branch)
    main = "refs/heads/main"
    pr_head = f"refs/pull/{number}/head"
    live = refs(git, (main, branch, pr_head))
    if (live[branch], live[pr_head]) != (expected_head, expected_head):
        raise OverrideRefused("PR and canonical GitHub head refs disagree")
    # The REST PR base snapshot can lag. This route does not require H to
    # contain main; it records the live target ref separately.
    return Binding(live[main], expected_head, branch)


def verify_result(api, git, repo: str, number: int, plan: Binding, merged: str) -> str:
    prefix = f"GitHub confirmed merge {merged}, but"
    try:
        pr = api(f"repos/{repo}/pulls/{number}")
        row = api(f"repos/{repo}/git/commits/{merged}")
        parents = row.get("parents")
        tree = row.get("tree", {}).get("sha")
        if (pr.get("number") != number or pr.get("merged") is not True
                or pr.get("merge_commit_sha") != merged or pr.get("head", {}).get("sha") != plan.head
                or pr.get("base", {}).get("ref") != "main" or row.get("sha") != merged
                or not isinstance(parents, list) or len(parents) != 1 or not sha(tree)):
            raise OverrideRefused(f"{prefix} its PR/squash provenance could not be verified")
        actual_base = parents[0].get("sha")
        if actual_base != plan.base:
            raise OverrideRefused(f"{prefix} the actual squash parent {actual_base} differs from "
                                  f"checked main {plan.base}; recheck the merge")
        main = refs(git, ("refs/heads/main",))["refs/heads/main"]
        if main != merged:
            comparison = api(f"repos/{repo}/compare/{merged}...{main}")
            if (comparison.get("status") not in ("identical", "ahead")
                    or comparison.get("merge_base_commit", {}).get("sha") != merged):
                raise OverrideRefused(f"{prefix} it could not be verified in current main {main}")
        return tree
    except OverrideRefused as error:
        if str(error).startswith(prefix):
            raise
        raise OverrideRefused(f"{prefix} verification failed ({error}); inspect before retrying") from error
    except (AttributeError, KeyError, TypeError, ValueError, RuntimeError, OSError) as error:
        raise OverrideRefused(f"{prefix} post-merge verification failed; inspect before retrying") from error


def run(api, git, repo: str, number: int, expected_head: str | None, reason: str | None,
        *, dry_run: bool, check_message=lambda _message: None) -> str | None:
    reason = validate_request(number, expected_head, reason)
    title = f"Owner-authorized squash (#{number})"
    message = (f"Explicit repository-owner override for #{number} at {expected_head}.\n\n"
               f"Skipped: {SKIPPED}.")
    check_message(message)
    plan = binding(api, git, repo, number, expected_head)
    print(f"{'DRY RUN: ' if dry_run else ''}OWNER OVERRIDE {repo} #{number}; head {plan.head}; "
          f"checked main {plan.base}\nReason: {reason}\nSkipped: {SKIPPED}. "
          f"GitHub repository rules still apply.\n{RISK}\n"
          "This route does not publish module refs, start CI, post reviews or delete branches.", flush=True)
    if dry_run:
        return None
    if binding(api, git, repo, number, expected_head) != plan:
        raise OverrideRefused("live PR head or main changed before the owner override; review and retry explicitly")
    # One ordinary expected-head PUT: no admin/bypass option, direct Git push,
    # branch change, or retry after an ambiguous/failing response.
    try:
        result = api(f"repos/{repo}/pulls/{number}/merge", method="PUT",
                     fields={"sha": plan.head, "merge_method": "squash",
                             "commit_title": title, "commit_message": message})
    except Exception as error:
        raise OverrideRefused("GitHub did not confirm the owner-override squash. "
                              f"Inspect the PR before retrying: {error}") from error
    if not isinstance(result, dict) or result.get("merged") is not True or not sha(result.get("sha")):
        raise OverrideRefused("GitHub did not confirm the owner-override squash; inspect the PR before retrying")
    merged = result["sha"]
    print(f"GitHub confirmed owner-override squash {merged}; verifying main.", flush=True)
    tree = verify_result(api, git, repo, number, plan, merged)
    print(f"Verified owner-override squash {merged} in main; actual tree {tree}. "
          "Skipped checks were not passed.", flush=True)
    return merged
