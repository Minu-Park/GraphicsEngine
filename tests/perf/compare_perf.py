#!/usr/bin/env python3
"""Compare GraphicsEnginePerfTests, GraphicsEnginePresentationPerfTests and GraphicsEngineIngressPerfTests JSON reports.

Pass at least three reports per side, each from a separate process
invocation; process-to-process variance dominates on desktop CPUs, so a
single report per side cannot support a verdict. Compare reports from the
same machine and platform only; the tool warns when their metadata differs.

    compare_perf.py --baseline b1.json b2.json b3.json --candidate c1.json c2.json c3.json
    compare_perf.py --metric p99 --baseline ... --candidate ...

The per-stage metric pools every run from every report on one side.
- Metric: per-run p95 by default; --metric p99 or max judges the tail, where
  scheduler stalls (for example a preempted worker chunk) show first.
- Center: the median of the pooled per-run metric values.
- REGRESSION: the candidate center is more than 5% slower, and every
  candidate run is slower than every baseline run (the ranges do not overlap).
- IMPROVED: the candidate center is at least 10% faster, and every candidate
  run is faster than every baseline run.
- noise: the centers differ beyond the threshold, but the ranges overlap.
- HASH: output hashes differ. This fails unless --allow-hash-change is given.

Report shapes: the perf and presentation tools write a "stages" array whose entries carry per-run
percentiles ("allocationsPerIteration", "maxMs" and "outputHash" are optional). The ingress tool writes
one record per process; each source's "submit" and "enqueueToApplied" distributions and the
"heartbeatInterval" distribution are compared as one run per report under "ingress.normal" or
"ingress.mixed" (from "meta.mixed"), and its counts, seed/recovery times and statistics are printed
unjudged. A report with a non-empty "errors" array only draws a warning.

Exit status: 1 for a REGRESSION or a disallowed HASH, 2 for usage errors, 0 otherwise.
"""

import argparse
import json
import statistics
import sys

METRIC_FIELDS = {"p95": "p95Ms", "p99": "p99Ms", "max": "maxMs"}
META_FIELDS = ("os", "cpuArchitecture", "buildType", "qpaPlatform")
THREAD_FIELDS = ("workerThreads", "ompMaxThreads", "openmpThreads")
PLATFORM_FIELDS = ("compiler", "cpuModel", "coreClasses", "threadQos", "acPower")


def thread_count(meta):
    """Returns the report's thread count from the current or a legacy field."""
    for field in THREAD_FIELDS:
        if field in meta:
            return meta[field]
    return None


def ingress_stages(report):
    """Maps one ingress report to comparable one-run stages; counts are returned separately."""
    label = "mixed" if report.get("meta", {}).get("mixed") else "normal"
    workload = f"ingress.{label}"
    stages = []
    counts = {}
    for source in report.get("sources", []):
        kind = source.get("kind", "source")
        for name in ("submit", "enqueueToApplied"):
            distribution = source.get(name)
            if distribution and distribution.get("samples"):
                stages.append({"workload": workload, "stage": f"{kind}.{name}", "runs": [distribution]})
        counts[kind] = {k: source[k] for k in ("admitted", "rejected", "applied") if k in source}
    heartbeat = report.get("heartbeatInterval")
    if heartbeat and heartbeat.get("samples"):
        stages.append({"workload": workload, "stage": "heartbeatInterval", "runs": [heartbeat]})
    unjudged = {k: report[k] for k in ("seedNormalPresentMs", "seedLargePresentMs", "normalRecoveryPresentMs", "stats")
                if k in report}
    unjudged["sources"] = counts
    return workload, stages, unjudged


def load(paths, field):
    pooled = {}
    rates = []
    metas = []
    for path in paths:
        with open(path, encoding="utf-8") as handle:
            report = json.load(handle)
        metas.append(report.get("meta", {}))
        if report.get("errors"):
            print(f"warning: {path} reports errors: {report['errors']}")
        stages = report.get("stages", [])
        if "stages" not in report and "sources" in report:
            workload, stages, unjudged = ingress_stages(report)
            rates.append((path, workload, unjudged))
        for stage in stages:
            key = f"{stage['workload']}/{stage['stage']}"
            runs = stage.get("runs")
            if not runs:
                rates.append((path, key, {k: v for k, v in stage.items()
                                          if k not in ("workload", "stage", "note")}))
                continue
            entry = pooled.setdefault(key, {"values": [], "missing": 0, "allocs": [], "hashes": set()})
            for run in runs:
                if field in run:
                    entry["values"].append(run[field])
                else:
                    entry["missing"] += 1
            entry["allocs"].extend(run["allocationsPerIteration"] for run in runs
                                   if "allocationsPerIteration" in run)
            entry["hashes"].add(stage.get("outputHash", "0" * 16))
    return metas, pooled, rates


def warn_on_metadata(metas):
    for field in META_FIELDS:
        values = {json.dumps(meta.get(field), sort_keys=True) for meta in metas}
        if len(values) > 1:
            print(f"warning: {field} differs across reports: {sorted(values)}")
    values = {json.dumps(thread_count(meta), sort_keys=True) for meta in metas}
    if len(values) > 1:
        print(f"warning: workerThreads differs across reports: {sorted(values)}")
    platforms = [meta.get("platform") for meta in metas]
    if any(platform is None for platform in platforms):
        if any(platform is not None for platform in platforms):
            print("warning: some reports predate platform metadata; platform cannot be compared")
        return
    for field in PLATFORM_FIELDS:
        values = {json.dumps(platform.get(field), sort_keys=True) for platform in platforms}
        if len(values) > 1:
            print(f"warning: platform.{field} differs across reports: {sorted(values)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline", nargs="+", required=True)
    parser.add_argument("--candidate", nargs="+", required=True)
    parser.add_argument("--metric", choices=sorted(METRIC_FIELDS), default="p95",
                        help="per-run latency used for the verdict (default p95)")
    parser.add_argument("--allow-hash-change", action="store_true",
                        help="report output-hash changes without failing (intentional output changes)")
    args = parser.parse_args()
    if len(args.baseline) < 3 or len(args.candidate) < 3:
        print("warning: fewer than three reports per side; verdicts are not reliable")

    field = METRIC_FIELDS[args.metric]
    base_meta, base, base_rates = load(args.baseline, field)
    cand_meta, cand, cand_rates = load(args.candidate, field)
    warn_on_metadata(base_meta + cand_meta)

    failed = False
    zero = "0" * 16
    base_label, cand_label = f"base {args.metric}", f"cand {args.metric}"
    print(f"{'stage':62} {base_label:>9} {cand_label:>9} {'delta':>8} {'allocs':>12}  verdict")
    for key in sorted(set(base) | set(cand)):
        if key not in base or key not in cand:
            print(f"{key:62} {'-':>9} {'-':>9} {'-':>8} {'-':>12}  {'NEW' if key in cand else 'MISSING'}")
            continue
        b, c = base[key], cand[key]
        if not b["values"] or not c["values"]:
            # Reports written before the metric existed cannot be judged on it.
            print(f"{key:62} {'-':>9} {'-':>9} {'-':>8} {'-':>12}  NO-{args.metric.upper()}")
            continue
        bc, cc = statistics.median(b["values"]), statistics.median(c["values"])
        delta = (cc - bc) / bc * 100.0 if bc > 0 else 0.0
        verdicts = []
        if cc > bc * 1.05:
            if min(c["values"]) > max(b["values"]):
                verdicts.append("REGRESSION")
                failed = True
            else:
                verdicts.append("noise")
        elif cc <= bc * 0.90:
            verdicts.append("IMPROVED" if max(c["values"]) < min(b["values"]) else "noise")
        else:
            verdicts.append("same")
        if b["missing"] or c["missing"]:
            verdicts.append("PARTIAL")
        hashes = (b["hashes"] | c["hashes"]) - {zero}
        if len(hashes) > 1:
            verdicts.append("HASH")
            failed = failed or not args.allow_hash_change
        allocs = (f"{statistics.median(b['allocs']):.0f}->{statistics.median(c['allocs']):.0f}"
                  if b["allocs"] and c["allocs"] else "-")
        print(f"{key:62} {bc:9.3f} {cc:9.3f} {delta:7.1f}% {allocs:>12}  {' '.join(verdicts)}")

    for label, rates in (("baseline", base_rates), ("candidate", cand_rates)):
        for path, key, fields in rates:
            print(f"{label} {key} ({path}): {json.dumps(fields)}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
