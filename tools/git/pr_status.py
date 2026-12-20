#!/usr/bin/env python3
"""Report local merge preflight and separate GraphicsEngine hosted CI evidence."""

from __future__ import annotations

import argparse
from dataclasses import asdict
import json
import sys

# Running preflight, including --dry-run, must not dirty the worktree.
sys.dont_write_bytecode = True

from _workflow import Refused, eligibility, exact_ci, prospective_squash, pull


def observed_ci(plan) -> dict:
    """Never present failed, unbound or old CI as a current passing result."""
    try:
        pr = pull(plan.number, ready=True)
        if pr["head"]["sha"] != plan.head or pr["head"]["ref"] != plan.branch:
            raise Refused("PR head changed after local preflight")
        current = {**pr, "base": {**pr["base"], "sha": plan.base}}
        preview = prospective_squash(current)
        if preview.tree != plan.tree:
            raise Refused("GitHub test merge differs from the current local squash tree")
        run, base = exact_ci(current, preview)
        return dict(run=run, tested_base=base, ci_note=None)
    except (Refused, ValueError) as exc:
        return dict(run=None, tested_base=None, ci_note=str(exc))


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
    info = observed_ci(plan)
    if args.json:
        print(json.dumps({"eligible": True, **asdict(plan), **info}))
    else:
        print(f"PR #{args.pr} passed local preflight at {plan.head}; current squash tree {plan.tree}. "
              "GitHub protections still apply.")
        print(f"Review: {plan.reviewers} ({plan.review_mode})")
        print(f"CI evidence (informational): {info['ci_note'] or info['run']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
