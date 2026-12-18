#!/usr/bin/env python3
"""Preview or explicitly dispatch approved exact-head GE validation on trusted main."""

from __future__ import annotations

import argparse
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, dispatch_title, dispatch_validation, validate_in_actions


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Run from the checked-out current main commit. The exact head needs "
        "a clean, verified repository-owner review or an independent GitHub approval. "
        "Owner-approved validation requires the authenticated owner to dispatch. Use --dispatch "
        "only when authorized to run CI. Use a fresh dispatch to retry; GitHub reruns "
        "are not valid validation evidence. Admission uses current review records "
        "and submitted timestamps, not an immutable review edit history. "
        "Installing or replacing the workflow "
        "on trusted main is a separate owner-reviewed bootstrap."))
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", required=True, metavar="SHA")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    action.add_argument("--dispatch", action="store_true", help="submit the manual GitHub workflow request")
    action.add_argument("--admit", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--expect-base", metavar="SHA", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    try:
        if args.admit:
            if not args.expect_base:
                raise Refused("Actions admission needs --expect-base")
            pr, reviewers = validate_in_actions(args.pr, args.expect_head, args.expect_base)
            prefix = "Admitted"
        else:
            if args.expect_base is not None:
                raise Refused("--expect-base is only for the trusted workflow admission")
            pr, reviewers = dispatch_validation(args.pr, args.expect_head, dry_run=args.dry_run)
            prefix = "Would dispatch" if args.dry_run else "Dispatch accepted"
        print(f"{prefix}: {dispatch_title(pr)}; {reviewers.mode}, reviewed by {reviewers.reviewers}")
        if args.admit:
            print(f"admission={reviewers.mode}")
            print(f"review_record={reviewers.record}")
        if reviewers.mode == "owner-approved":
            print("Same-account owner approval is not independent review. "
                  "Only the new trusted owner validation proof can support guarded merge.")
        return 0
    except Refused as exc:
        print(f"validation refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
