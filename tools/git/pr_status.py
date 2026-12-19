#!/usr/bin/env python3
"""Report whether the trusted GraphicsEngine merge gate sees a PR as eligible."""

from __future__ import annotations

import argparse
from dataclasses import asdict
import json
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, eligibility


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pr", type=int, metavar="PR")
    parser.add_argument("--expect-head", metavar="SHA")
    parser.add_argument("--json", action="store_true", help="print the decision as a JSON object")
    args = parser.parse_args(argv)
    try:
        plan = eligibility(args.pr, args.expect_head)
    except Refused as exc:
        if args.json:
            print(json.dumps({"eligible": False, "pr": args.pr, "reason": str(exc)}))
        else:
            print(f"PR #{args.pr} blocked: {exc}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps({"eligible": True, **asdict(plan)}))
    else:
        print(f"PR #{args.pr} ready at {plan.head}; reviewed by {plan.reviewers} ({plan.review_mode}); "
              f"CI run {plan.run[0]} attempt {plan.run[1]} on {plan.tested_base}; "
              f"current squash tree {plan.tree}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
