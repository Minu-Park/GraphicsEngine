#!/usr/bin/env python3
"""Preview or explicitly dispatch exact-revision GE validation on trusted main."""

from __future__ import annotations

import argparse
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import REPO, Refused, dispatch_title, dispatch_validation, validate_in_actions


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Run from the checked-out current main commit with repository write authority. "
        "Use --dispatch only when authorized to run CI. Validation binds the PR, head and base; "
        "review approval is independently required for merge. Use a fresh dispatch to retry; "
        "GitHub reruns are not validation evidence. Installing or replacing the workflow on "
        "trusted main is a separate owner-reviewed bootstrap."))
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", required=True, metavar="SHA")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    action.add_argument("--dispatch", action="store_true", help="submit the manual GitHub workflow request")
    action.add_argument("--admit", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--expect-base", metavar="SHA", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    try:
        run_id = None
        if args.admit:
            if not args.expect_base:
                raise Refused("Actions admission needs --expect-base")
            pr = validate_in_actions(args.pr, args.expect_head, args.expect_base)
            prefix = "Admitted"
        else:
            if args.expect_base is not None:
                raise Refused("--expect-base is only for the trusted workflow admission")
            pr, run_id = dispatch_validation(args.pr, args.expect_head, dry_run=args.dry_run)
            prefix = "Would dispatch" if args.dry_run else "Dispatch accepted"
        print(f"{prefix}: {dispatch_title(pr)}")
        if args.dispatch:
            if run_id is None:
                print(f"The exact run is not confirmed yet. Check https://github.com/{REPO}/actions; "
                      "do not send another dispatch just because the run has not appeared.")
            else:
                print(f"Run: https://github.com/{REPO}/actions/runs/{run_id}")
        return 0
    except Refused as exc:
        print(f"validation refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
