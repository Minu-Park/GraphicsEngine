"""Run the hosted headless proof in an already configured C++ environment."""

import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "portable"
EXPECTED_TESTS = {
    f"GraphicsEngine{name}Tests"
    for name in (
        "WorkbenchPortable",
        "WorkbenchPortableCli",
        "CpuProcessing",
        "CpuRangeProfile",
        "CpuImageProfile",
        "CpuHistogram",
        "CpuProjection",
        "NativeHistogram",
        "NativeSharedRegion",
        "Backend",
        "RangeGeometry",
        "RangeGeometryCancellation",
    )
}


def run(*command):
    print("+", *command, flush=True)
    subprocess.run(command, cwd=ROOT, check=True)


def check_configuration():
    required = {
        "GRAPHICSENGINE_PROFILE": "HEADLESS",
        "GRAPHICSENGINE_BUILD_RENDERER": "OFF",
        "GRAPHICSENGINE_BUILD_TESTS": "ON",
        **{f"CMAKE_DISABLE_FIND_PACKAGE_{package}": "ON" for package in ("Qt5", "Qt6", "VTK")},
    }
    cache = {}
    for line in (BUILD / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    for key, value in required.items():
        if cache.get(key) != value:
            raise SystemExit(f"Incorrect headless setting: {key}={cache.get(key)!r}, expected {value!r}")


def check_results(report):
    cases = list(ET.parse(report).iter("testcase"))
    names = {case.get("name") for case in cases}
    missing = EXPECTED_TESTS - names
    if missing:
        raise SystemExit(f"Missing portable test results: {sorted(missing)}")
    if len(cases) != len(names) or None in names:
        raise SystemExit("The portable test results contain duplicate or unnamed cases")
    for case in cases:
        if any(case.find(result) is not None for result in ("skipped", "failure", "error")):
            raise SystemExit(f"Portable test did not pass: {case.get('name')}")


def main():
    run("cmake", "--preset", "ge-portable")
    check_configuration()
    run("cmake", "--build", "--preset", "ge-portable")
    with tempfile.TemporaryDirectory(prefix="ge-headless-") as temp:
        # Windows TEMP can use an 8.3 alias while CMake reports the long path
        # of the same installed library. Start with its physical spelling.
        proof = Path(os.path.realpath(temp, strict=True))
        report = proof / "ctest.xml"
        run("ctest", "--preset", "ge-portable", "--no-tests=error", "--output-junit", str(report))
        check_results(report)
        run(
            "cmake",
            f"-Dproducer={BUILD.as_posix()}",
            f"-Dwork={(proof / 'sdk').as_posix()}",
            "-Dheadless=ON",
            "-P",
            "tests/InstalledHeadlessConsumer/run.cmake",
        )
        run(
            "cmake",
            f"-Dproducer={BUILD.as_posix()}",
            f"-Dwork={(proof / 'range-geometry').as_posix()}",
            "-P",
            "tests/InstalledRangeGeometryConsumer/run.cmake",
        )


if __name__ == "__main__":
    main()
