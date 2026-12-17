#!/usr/bin/env python3
"""Preflight, push and open one GraphicsEngine pull request against main."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import (MAIN, REPO, Refused, api, branch_pull, check_attribution, object_value, positive_id,
                       prepare, push_candidate, remote_tip, verify_pr)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--title", required=True)
    parser.add_argument("--body-file", type=Path, required=True)
    parser.add_argument("--draft", action="store_true")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--dry-run", action="store_true", help="perform only read-only checks")
    args = parser.parse_args(argv)
    try:
        title = args.title.strip()
        if not title or "\n" in title or "\r" in title:
            raise Refused("provide a one-line PR title")
        body = args.body_file.read_text(encoding="utf-8")
        if not body.strip():
            raise Refused("provide a nonempty PR description")
        check_attribution(f"{title}\n{body}", "PR title or description")
        candidate = prepare(args.expect_head)
        if existing := branch_pull(candidate.branch):
            raise Refused(f"PR #{existing['number']} already exists; use push.py to update it")
        tip = remote_tip(candidate.branch, optional=True)
        push_candidate(candidate, tip, dry_run=args.dry_run)
        if args.dry_run:
            print(f"Would open {REPO} {candidate.branch}@{candidate.head} -> main@{candidate.base}")
            return 0
        if existing := branch_pull(candidate.branch):
            raise Refused(f"PR #{existing['number']} already exists; no duplicate PR opened")
        if remote_tip(MAIN) != candidate.base or remote_tip(candidate.branch) != candidate.head:
            raise Refused("base or pushed head changed before opening PR; inspect origin and retry")
        created = object_value(api("pulls", method="POST", fields={
            "title": title, "body": body, "head": candidate.branch, "base": MAIN, "draft": args.draft,
        }), "created PR")
        number = positive_id(created.get("number"), "created PR")
        pr = verify_pr(created, number)
        if (pr["head"]["sha"] != candidate.head or pr["base"]["sha"] != candidate.base or
                pr.get("draft") is not args.draft):
            raise Refused(f"PR #{number} was opened, but its head/base/draft state changed; verify the PR")
        print(pr["html_url"])
        return 0
    except (Refused, OSError, UnicodeError) as exc:
        print(f"open PR refused: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
