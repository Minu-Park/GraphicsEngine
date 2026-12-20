#!/usr/bin/env python3
"""Push exactly a preflighted GraphicsEngine work-branch commit, never with force."""

from __future__ import annotations

import argparse
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import (Refused, ancestor, branch_pull, check_commit_policy,
                       check_landed_policy, check_new_publication, git,
                       local_squash, pull, push_candidate, remote_tip, sha,
                       snapshot_candidate)


def push_binding(pr: dict, live_base: str) -> tuple:
    # pull()/branch_pull() have already validated the repository and refs.
    # The API's base SHA may lag behind the named remote branch. Accept only
    # an older snapshot on that branch's history, never a divergent base.
    api_base = pr["base"]["sha"]
    if api_base != live_base:
        ancestor(api_base, live_base, "the PR base snapshot is not on the current main history")
    return (pr["number"], pr["base"]["ref"], pr["head"]["ref"], pr["head"]["sha"])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pr", nargs="?", type=int, metavar="PR",
                        help="open PR to update (otherwise infer from the branch)")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    args = parser.parse_args(argv)
    try:
        candidate = snapshot_candidate(args.expect_head)
        pr = pull(args.pr) if args.pr is not None else branch_pull(candidate.branch)
        tip = remote_tip(candidate.branch, optional=True)
        if pr is not None:
            if pr["head"]["ref"] != candidate.branch:
                raise Refused("this is not the PR work branch")
            if pr["head"]["sha"] != tip:
                raise Refused("origin and GitHub disagree about the PR head")
            binding = push_binding(pr, candidate.base)
            try:
                ancestor(candidate.base, candidate.head, "the work branch does not include current main")
            except Refused:
                # Existing PR only: check the real combined result instead of
                # requiring a branch update merely because main advanced.
                tree = local_squash(candidate.base, candidate.head)
                fork = git("merge-base", "--all", candidate.base, candidate.head).split()
                if len(fork) != 1:
                    raise Refused("cannot identify a unique comparison base for the PR branch")
                check_commit_policy(sha(fork[0], "comparison base"), candidate.head)
                git("diff", "--no-ext-diff", "--check", candidate.base, tree)
                check_landed_policy(candidate.base, tree, use_base_copy=True)
            else:
                check_commit_policy(candidate.base, candidate.head)
            if push_binding(pull(pr["number"]), candidate.base) != binding:
                raise Refused("PR head or target changed during preflight")
        else:
            check_new_publication(candidate)
        push_candidate(candidate, tip, dry_run=args.dry_run)
        if args.dry_run:
            print(f"Would push {candidate.head} to origin/{candidate.branch}")
        elif pr is not None:
            print(f"Verified {candidate.head} on {pr['html_url']}")
        else:
            print(f"Verified {candidate.head} on origin/{candidate.branch}")
        return 0
    except Refused as exc:
        print(f"push refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
