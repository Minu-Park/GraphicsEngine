#!/usr/bin/env python3
"""Compare JSON benchmark launches; missing gate inputs fail rather than pass silently."""
import argparse
import glob
import json
import statistics
import sys
from collections import defaultdict


def load(patterns):
    groups = defaultdict(list)
    for pattern in patterns:
        paths = glob.glob(pattern)
        if not paths:
            raise ValueError(f"no files match {pattern}")
        for path in paths:
            with open(path, encoding="utf-8-sig") as stream:
                document = json.load(stream)
            for run in document["runs"]:
                groups[run["profile"]].append(run)
    return groups


def value(row, path):
    for key in path.split("."):
        row = row[key]
    if not isinstance(row, (int, float)) or isinstance(row, bool):
        raise ValueError(f"{path} is not numeric")
    return row


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--baseline", nargs="+", required=True)
    parser.add_argument("--candidate", nargs="+", required=True)
    args = parser.parse_args()
    baseline, candidate = load(args.baseline), load(args.candidate)
    failures = []
    print(f"{'profile':8} {'metric':30} {'result':6} detail")

    def check(profile, metric, ok, detail):
        print(f"{profile:8} {metric:30} {'PASS' if ok else 'FAIL':6} {detail}")
        if not ok:
            failures.append((profile, metric))

    for profile, rows in sorted(candidate.items()):
        for path in ("immutability_violations", "copies_window.count", "copies_window.bytes", "totals.verifyFailures"):
            try:
                maximum = max(value(row, path) for row in rows)
                check(profile, path, maximum == 0, f"max={maximum:g}")
            except (KeyError, ValueError) as error:
                check(profile, path, False, f"missing: {error}")
        if profile in "ABCE":
            try:
                drops = max(value(row, "window.droppedNoGrant") for row in rows)
                check(profile, "drops", drops == 0, f"max={drops:g}")
            except (KeyError, ValueError) as error:
                check(profile, "drops", False, f"missing: {error}")
        if profile in ("A", "B"):
            try:
                path = "window.geAppliedFps" if profile == "A" else "window.hostReceivedFps"
                floor = 19.0 if profile == "A" else 79.0
                fps = min(value(row, path) for row in rows)
                check(profile, path, fps >= floor, f"min={fps:g} floor={floor:g}")
            except (KeyError, ValueError) as error:
                check(profile, "fps", False, f"missing: {error}")
        if profile in ("D", "F"):
            continue  # Trend only; still enforce integrity and copy gates.
        if profile not in baseline:
            check(profile, "baseline", False, "profile missing")
            continue
        paths = ("publishToReceiveNs.p95", "publishToReceiveNs.p99", "cpuTimeNs.host", "cpuTimeNs.producer", "workingSetBytes.host", "workingSetBytes.producer", "commitBytes.host", "commitBytes.producer")
        for path in paths:
            try:
                reference = [value(row, path) for row in baseline[profile]]
                measured = statistics.mean(value(row, path) for row in rows)
                if path.endswith("p95"):
                    limit = max(1.25 * max(reference), statistics.mean(reference) + 100000)
                elif path.endswith("p99"):
                    limit = max(reference) + 250000
                elif path.startswith("cpuTimeNs"):
                    limit = 1.2 * max(reference)
                else:
                    limit = 1.02 * statistics.mean(reference)
                check(profile, path, measured <= limit, f"mean={measured:.3f} limit={limit:.3f}")
            except (KeyError, ValueError) as error:
                check(profile, path, False, f"missing: {error}")
    for profile in sorted(set(baseline) - set(candidate)):
        check(profile, "candidate", False, "profile missing")
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as error:
        print(f"comparison error: {error}", file=sys.stderr)
        sys.exit(2)
