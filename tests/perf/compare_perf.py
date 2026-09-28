#!/usr/bin/env python3
"""Compare GraphicsEnginePerfTests JSON reports.

Pass at least three reports per side, each from a separate process
invocation; process-to-process variance dominates on desktop CPUs, so a
single report per side cannot support a verdict.

    compare_perf.py --baseline b1.json b2.json b3.json --candidate c1.json c2.json c3.json

The per-stage metric pools every run from every report on one side.
- Center: the median of the pooled per-run p95 values.
- REGRESSION: the candidate center is more than 5% slower, and every
  candidate run is slower than every baseline run (the ranges do not overlap).
- IMPROVED: the candidate center is at least 10% faster, and every candidate
  run is faster than every baseline run.
- noise: the centers differ beyond the threshold, but the ranges overlap.
- HASH: output hashes differ. This fails unless --allow-hash-change is given.

Exit status: 1 for a REGRESSION or a disallowed HASH, 2 for usage errors, 0 otherwise.
"""

import argparse
import json
import statistics
import sys


def load(paths):
    pooled = {}
    rates = []
    metas = []
    for path in paths:
        with open(path, encoding="utf-8") as handle:
            report = json.load(handle)
        metas.append(report.get("meta", {}))
        for stage in report.get("stages", []):
            key = f"{stage['workload']}/{stage['stage']}"
            runs = stage.get("runs")
            if not runs:
                rates.append((path, key, {k: v for k, v in stage.items()
                                          if k not in ("workload", "stage", "note")}))
                continue
            entry = pooled.setdefault(key, {"p95": [], "allocs": [], "hashes": set()})
            entry["p95"].extend(run["p95Ms"] for run in runs)
            entry["allocs"].extend(run["allocationsPerIteration"] for run in runs)
            entry["hashes"].add(stage.get("outputHash", "0" * 16))
    return metas, pooled, rates


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline", nargs="+", required=True)
    parser.add_argument("--candidate", nargs="+", required=True)
    parser.add_argument("--allow-hash-change", action="store_true",
                        help="report output-hash changes without failing (intentional output changes)")
    args = parser.parse_args()
    if len(args.baseline) < 3 or len(args.candidate) < 3:
        print("warning: fewer than three reports per side; verdicts are not reliable")

    base_meta, base, base_rates = load(args.baseline)
    cand_meta, cand, cand_rates = load(args.candidate)
    for field in ("os", "cpuArchitecture", "buildType", "qpaPlatform"):
        values = {meta.get(field) for meta in base_meta + cand_meta}
        if len(values) > 1:
            print(f"warning: {field} differs across reports: {sorted(map(str, values))}")

    failed = False
    zero = "0" * 16
    print(f"{'stage':62} {'base p95':>9} {'cand p95':>9} {'delta':>8} {'allocs':>12}  verdict")
    for key in sorted(set(base) | set(cand)):
        if key not in base or key not in cand:
            print(f"{key:62} {'-':>9} {'-':>9} {'-':>8} {'-':>12}  {'NEW' if key in cand else 'MISSING'}")
            continue
        b, c = base[key], cand[key]
        b95, c95 = statistics.median(b["p95"]), statistics.median(c["p95"])
        delta = (c95 - b95) / b95 * 100.0 if b95 > 0 else 0.0
        verdicts = []
        if c95 > b95 * 1.05:
            if min(c["p95"]) > max(b["p95"]):
                verdicts.append("REGRESSION")
                failed = True
            else:
                verdicts.append("noise")
        elif c95 <= b95 * 0.90:
            verdicts.append("IMPROVED" if max(c["p95"]) < min(b["p95"]) else "noise")
        else:
            verdicts.append("same")
        hashes = (b["hashes"] | c["hashes"]) - {zero}
        if len(hashes) > 1:
            verdicts.append("HASH")
            failed = failed or not args.allow_hash_change
        allocs = f"{statistics.median(b['allocs']):.0f}->{statistics.median(c['allocs']):.0f}"
        print(f"{key:62} {b95:9.3f} {c95:9.3f} {delta:7.1f}% {allocs:>12}  {' '.join(verdicts)}")

    for label, rates in (("baseline", base_rates), ("candidate", cand_rates)):
        for path, key, fields in rates:
            print(f"{label} {key} ({path}): {json.dumps(fields)}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
