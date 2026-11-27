#!/usr/bin/env python3
"""Compare JSON benchmark launches; missing gate inputs fail rather than pass silently."""
import argparse
import glob
import json
import statistics
import subprocess
import tempfile
import sys
from collections import defaultdict
from pathlib import Path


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


def raw_value(row, path):
    for key in path.split("."):
        row = row[key]
    return row


def value(row, path):
    row = raw_value(row, path)
    if not isinstance(row, (int, float)) or isinstance(row, bool):
        raise ValueError(f"{path} is not numeric")
    return row


def compare_p0(candidate, host_cpu_rows=None):
    reference_file = Path(__file__).resolve().parents[1] / "tests" / "bench" / "p0_windows_reference.json"
    with reference_file.open(encoding="utf-8-sig") as stream:
        reference = json.load(stream)
    print("P0 Windows reference: latency/CPU maxima were not published; using the published mean as max. Commit baseline unavailable.")
    print(f"{'profile':8} {'metric':30} {'result':6} detail")
    failures = []
    def check(profile, metric, ok, detail):
        print(f"{profile:8} {metric:30} {'PASS' if ok else 'FAIL':6} {detail}")
        if not ok:
            failures.append((profile, metric))
    for profile in ("A", "B", "C", "E"):
        if profile not in candidate:
            if profile in ("A", "B"):
                check(profile, "candidate", False, "required gate profile missing")
            else:
                print(f"{profile:8} {'candidate':30} {'N/A':6} " + ("GUI stall deferred to P6 Run 4 matched parent" if profile == "E" else "profile not measured"))
            continue
        rows, ref = candidate[profile], reference["profiles"][profile]
        for path in ("immutability_violations", "copies_window.count", "copies_window.bytes", "totals.verifyFailures", "totals.sequenceGaps", "window.droppedNoGrant"):
            try:
                maximum = max(value(row, path) for row in rows)
                check(profile, path, maximum == 0, f"max={maximum:g}")
            except (KeyError, ValueError) as error:
                check(profile, path, False, f"missing: {error}")
        if profile in ("A", "B", "C"):
            path = "window.hostReceivedFps" if profile == "B" else "window.geAppliedFps"
            try:
                actual = min(value(row, path) for row in rows)
                floor = 79.0 if profile == "B" else 19.0
                check(profile, path, actual >= floor, f"min={actual:g} floor={floor:g}")
            except (KeyError, ValueError) as error:
                check(profile, path, False, f"missing: {error}")
        metrics = (
            ("publishToReceiveNs.p95", "latency_p95_ms", 1e6, "p95"),
            ("publishToReceiveNs.p99", "latency_p99_ms", 1e6, "p99"),
            ("producerCopyNs.p95", "producer_copy_p95_ms", 1e6, "cpu"),
            ("cpuTimeNs.host", "host_cpu_s", 1e9, "cpu"),
            ("cpuTimeNs.producer", "producer_cpu_s", 1e9, "cpu"),
            ("workingSetBytes.host", "host_working_set_mib", 1048576, "memory"),
            ("workingSetBytes.producer", "producer_working_set_mib", 1048576, "memory"),
        )
        for path, key, divisor, rule in metrics:
            try:
                selected = host_cpu_rows if profile == "B" and path == "cpuTimeNs.host" and host_cpu_rows is not None else rows
                actual = statistics.mean(value(row, path) / divisor for row in selected)
                base = ref[key]
                limit = max(1.25 * base, base + 0.10) if rule == "p95" else base + 0.25 if rule == "p99" else base * (1.02 if rule == "memory" else 1.20)
                note = " [no-page-verify diagnostic; page check overhead excluded]" if profile == "B" and path == "cpuTimeNs.host" and host_cpu_rows is not None else ""
                check(profile, path, actual <= limit, f"mean={actual:.3f} limit={limit:.3f} baseline_mean={base:g}{note}")
            except (KeyError, ValueError) as error:
                check(profile, path, False, f"missing: {error}")
        for path in ("commitBytes.host", "commitBytes.producer"):
            print(f"{profile:8} {path:30} {'N/A':6} P0 commit baseline not published")
    return 1 if failures else 0


def self_test():
    row = {"profile": "C", "immutability_violations": 0, "copies_window": {"count": 0, "bytes": 0},
           "totals": {"verifyFailures": 0}, "window": {"droppedNoGrant": 0},
           "publishToReceiveNs": {"p95": 1, "p99": 1}, "cpuTimeNs": {"host": 1, "producer": 1},
           "workingSetBytes": {"host": None, "producer": None}, "commitBytes": {"host": None, "producer": None}}
    with tempfile.TemporaryDirectory() as directory:
        baseline = Path(directory) / "baseline.json"
        candidate = Path(directory) / "candidate.json"
        baseline.write_text(json.dumps({"runs": [row]}), encoding="utf8")
        candidate.write_text(json.dumps({"runs": [row]}), encoding="utf8")
        command = [sys.executable, __file__, "--baseline", str(baseline), "--candidate", str(candidate)]
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        if result.returncode != 0 or "N/A" not in result.stdout:
            raise ValueError("both-null self-test failed: " + result.stdout + result.stderr)
        row["commitBytes"]["host"] = 1
        candidate.write_text(json.dumps({"runs": [row]}), encoding="utf8")
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        if result.returncode != 1 or "commitBytes.host" not in result.stdout or "FAIL" not in result.stdout:
            raise ValueError("one-null self-test failed: " + result.stdout + result.stderr)
    print("self-test passed: paired null is N/A; asymmetric null fails")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--baseline", nargs="+")
    parser.add_argument("--reference", choices=("p0-windows",))
    parser.add_argument("--candidate", nargs="+")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--host-cpu-from", help="directory of B no-page diagnostic JSON files")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.candidate:
        parser.error("--candidate is required")
    if bool(args.baseline) == bool(args.reference):
        parser.error("specify exactly one of --baseline or --reference")
    candidate = load(args.candidate)
    if args.host_cpu_from and not args.reference:
        parser.error("--host-cpu-from requires --reference")
    if args.reference:
        host_cpu_rows = None
        if args.host_cpu_from:
            host_cpu_rows = load([str(Path(args.host_cpu_from) / "B-*.json")]).get("B", [])
            if not host_cpu_rows or any(row.get("pageVerification") is not False for row in host_cpu_rows):
                raise ValueError("host CPU input must contain B runs with pageVerification=false")
        return compare_p0(candidate, host_cpu_rows)
    baseline = load(args.baseline)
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
                reference_raw = [raw_value(row, path) for row in baseline[profile]]
                measured_raw = [raw_value(row, path) for row in rows]
                if all(v is None for v in reference_raw + measured_raw):
                    print(f"{profile:8} {path:30} {'N/A':6} unavailable on both sides")
                    continue
                if any(v is None for v in reference_raw + measured_raw):
                    check(profile, path, False, "null availability differs or is mixed")
                    continue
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
