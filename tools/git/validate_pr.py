#!/usr/bin/env python3
"""Preview or explicitly dispatch validation of the exact GE squash tree on trusted main."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import (REPO, Refused, dispatch_title, dispatch_validation,
                       materialize_validation_tree, validate_in_actions)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Run from the checked-out current main commit with repository write authority. "
        "Use --dispatch only when authorized to run CI. The request names the PR and head; the run takes the "
        "main commit it was dispatched on as its base and computes the squash tree. "
        "Review approval is independently required for merge. Use a fresh dispatch to retry; "
        "GitHub reruns are not validation evidence. Installing or replacing the workflow on "
        "trusted main is a separate owner-reviewed bootstrap."))
    parser.add_argument("pr", type=int, nargs="?", metavar="PR")
    parser.add_argument("--expect-head", required=True, metavar="SHA")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    action.add_argument("--dispatch", action="store_true", help="submit the manual GitHub workflow request")
    action.add_argument("--admit", action="store_true", help=argparse.SUPPRESS)
    action.add_argument("--materialize", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--expect-base", metavar="SHA", help=argparse.SUPPRESS)
    parser.add_argument("--expect-tree", metavar="SHA", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    try:
        run_id = None
        if args.materialize is not None:
            if args.pr is not None or not args.expect_base:
                raise Refused("Actions checkout needs --expect-base, without a PR argument")
            commit, tree = materialize_validation_tree(args.expect_base, args.expect_head,
                                                       args.expect_tree, args.materialize)
            print(f"Verified local validation checkout {commit}, squash tree {tree}")
            return 0
        if args.pr is None:
            raise Refused("provide the pull request number")
        if args.admit:
            if not args.expect_base or args.expect_tree is not None:
                raise Refused("Actions admission needs --expect-base and computes the squash tree itself")
            pr, tree = validate_in_actions(args.pr, args.expect_head, args.expect_base)
            prefix = "Admitted"
        else:
            if args.expect_base is not None or args.expect_tree is not None:
                raise Refused("--expect-base and --expect-tree are only for the trusted workflow")
            pr, tree, run_id = dispatch_validation(args.pr, args.expect_head, dry_run=args.dry_run)
            prefix = "Would dispatch" if args.dry_run else "Dispatch accepted"
        print(f"{prefix}: {dispatch_title(pr)} squash tree {tree}")
        if args.dispatch:
            if run_id is None:
                print(f"The exact run is not confirmed yet. Check https://github.com/{REPO}/actions; "
                      "do not send another dispatch just because the run has not appeared.")
            else:
                print(f"Run: https://github.com/{REPO}/actions/runs/{run_id}")
        return 0
    except (Refused, OSError) as exc:
        print(f"validation refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
