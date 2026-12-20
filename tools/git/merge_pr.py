#!/usr/bin/env python3
"""Squash an authorized GraphicsEngine PR after checking its current local tree and GitHub bindings."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, eligibility, remote_tip, squash


def preview_docs(number: int, expected_head: str | None) -> None:
    import docs_merge_preview as preview
    from _workflow import REPO, ROOT, git, pull, verify_origin, verify_tools_at_base

    verify_origin()

    def policy(base, merge, entries):
        scripts = ".github/scripts"
        verify_tools_at_base(base, (f"{scripts}/ge_validation_plan.py",
                                    f"{scripts}/ge_documentation_policy.py"))
        sys.path.insert(0, str(ROOT / scripts))
        from ge_validation_plan import validate_changed_markdown

        rows = [(entry.path.encode("ascii"), b":" + entry.old_mode.encode("ascii"),
                 entry.new_mode.encode("ascii"), entry.kind.encode("ascii")) for entry in entries]
        # The trusted planner's Git calls use the process cwd. This synchronous
        # CLI can be invoked by path from another checkout; root the policy
        # read at this one without requiring Python 3.11's contextlib.chdir.
        previous = os.getcwd()
        try:
            os.chdir(ROOT)
            changed, inbound = validate_changed_markdown(rows, merge)
        finally:
            os.chdir(previous)
        if changed != len(entries):
            raise preview.PreviewRefused("trusted policy did not check every changed document")
        return f"trusted main Markdown policy passed ({changed} edited, {inbound} inbound sources)"

    preview.report(preview.inspect(git, lambda: pull(number, ready=True), policy,
                                   number, REPO, expected_head))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Run from a trusted main checkout with the live base and PR commit fetched. "
        "GitHub's merge request atomically pins the PR head, not the main tip; "
        "server-side branch protection remains the enforcement boundary. "
        "CI/merge-policy, ownership and release changes need a delegator's separate review and merge."))
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    parser.add_argument("--preview-docs", action="store_true",
                        help="inspect the current GitHub test merge for ordinary Markdown (requires --dry-run)")
    parser.add_argument("--owner-override", action="store_true",
                        help="skip hosted CI evidence and review verdict with explicit owner authorization")
    parser.add_argument("--reason", help="short audit reason printed locally; only for --owner-override")
    args = parser.parse_args(argv)
    if args.reason is not None and not args.owner_override:
        parser.error("--reason requires --owner-override")
    if args.owner_override and (args.preview_docs or not args.expect_head or args.reason is None):
        parser.error("--owner-override requires --expect-head and --reason and cannot preview docs")
    if args.preview_docs and not args.dry_run:
        parser.error("--preview-docs requires --dry-run")
    if args.preview_docs:
        try:
            preview_docs(args.pr, args.expect_head)
            return 0
        except (Refused, ValueError, OSError, subprocess.SubprocessError) as exc:
            print(f"documentation preview refused: {exc}", file=sys.stderr)
            return 1
    try:
        if not args.dry_run and not args.expect_head:
            raise Refused("actual squash requires --expect-head with the approved full SHA")
        if args.owner_override:
            from _workflow import REPO
            from owner_override import describe, request

            authorization = request(args.pr, args.expect_head, args.reason)
            plan = eligibility(args.pr, args.expect_head, override=authorization)
            describe(REPO, plan.number, authorization, dry_run=args.dry_run)
        else:
            plan = eligibility(args.pr, args.expect_head)
        if args.dry_run:
            review = (f"reviewed by {plan.reviewers} ({plan.review_mode})" if plan.override is None
                      else plan.reviewers)
            ci = (f"CI run {plan.run[0]} attempt {plan.run[1]} tested base {plan.tested_base} "
                  f"and tree {plan.tested_tree}" if plan.run is not None else
                  "hosted CI success evidence skipped by repository owner")
            print(f"Would squash PR #{plan.number}: {plan.head} onto {plan.base}; tree {plan.tree}; "
                  f"{review}; {ci}; local policy passed. GitHub protections still apply.")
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
    except (Refused, ValueError) as exc:
        print(f"merge refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
