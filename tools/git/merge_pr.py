#!/usr/bin/env python3
"""Squash a reviewed, green GraphicsEngine PR whose exact head includes current main."""

from __future__ import annotations

import argparse
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, eligibility, remote_tip, squash


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Run from a trusted main checkout with the live base and PR commit fetched. "
        "GitHub's merge request atomically pins the PR head, not the main tip; "
        "server-side branch protection remains the enforcement boundary. "
        "CI/merge-policy, ownership and release changes need a delegator's separate review and merge."))
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    args = parser.parse_args(argv)
    try:
        if not args.dry_run and not args.expect_head:
            raise Refused("actual squash requires --expect-head with the approved full SHA")
        plan = eligibility(args.pr, args.expect_head)
        if args.dry_run:
            print(f"Would squash PR #{plan.number}: {plan.head} onto {plan.base}; "
                  f"reviewed by {plan.reviewers} ({plan.review_mode}); CI run {plan.run[0]} attempt {plan.run[1]}")
            return 0
        merged = squash(plan)
        print(f"Squash-merged PR #{plan.number}: {merged}")
        # Do not delete the remote work branch: an ordinary deletion API has
        # no atomic expected-head guard. Verify and report GitHub's cleanup.
        try:
            remaining = remote_tip(plan.branch, optional=True)
        except Refused as exc:
            print(f"Branch cleanup not verified: {exc}", file=sys.stderr)
            return 1
        if remaining is None:
            print(f"Verified origin/{plan.branch} no longer exists")
        else:
            print(f"Origin branch retained at {remaining}; no deletion attempted")
        return 0
    except Refused as exc:
        print(f"merge refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
