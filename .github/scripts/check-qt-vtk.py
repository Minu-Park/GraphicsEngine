"""Build and run the full Qt/VTK composition, not the portable profile."""

import json
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "qt-vtk"
EXPECTED = (Path(__file__).with_name("qt-vtk-tests.txt")).read_text().splitlines()


def run(*args, capture=False):
    print("+", *args, flush=True)
    return subprocess.run(args, cwd=ROOT, check=True, text=True, capture_output=capture).stdout


def check_names(names, context):
    if sorted(names) != EXPECTED:
        missing = set(EXPECTED) - set(names)
        extra = set(names) - set(EXPECTED)
        raise SystemExit(
            f"{context}: expected {len(EXPECTED)} unique tests, got {len(names)}; "
            f"missing={sorted(missing)}, extra={sorted(extra)}"
        )


def configure(build, *, workbench):
    run(
        "cmake", "-S", ".", "-B", str(build), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT",
        "-DGRAPHICSENGINE_BUILD_TESTS=ON",
        "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=OFF",
        f"-DGRAPHICSENGINE_BUILD_WORKBENCH={'ON' if workbench else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_PERF_TESTS=OFF",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
    )

def main():
    configure(BUILD, workbench=False)
    registry = json.loads(run(
        "ctest", "--test-dir", str(BUILD), "--show-only=json-v1", capture=True
    ))
    check_names([test["name"] for test in registry["tests"]], "CTest registration")
    run("cmake", "--build", str(BUILD))
    with tempfile.TemporaryDirectory(prefix="ge-qt-vtk-") as temp:
        report = str(Path(temp) / "ctest.xml")
        run(
            "ctest", "--test-dir", str(BUILD), "--parallel", "1",
            "--no-tests=error", "--stop-on-failure", "--output-on-failure",
            "--output-junit", report,
        )
        cases = list(ET.parse(report).iter("testcase"))
        check_names([case.attrib["name"] for case in cases], "CTest results")
        for case in cases:
            if any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
                raise SystemExit(f"CTest did not pass: {case.attrib['name']}")
        print(f"Passed all {len(cases)} registered Qt/VTK CTests", flush=True)

    reports = BUILD / "Testing" / "QtTest"
    required = {
        "GraphicsEngineGeometryPreviewTests": ("meshProjectsToAutomaticGridWithRainbowRange",),
        "GraphicsEngineImageViewBackendRoiTests": ("packedBayerKeepsFixedPixelsAtPreviewThreshold",),
        "GraphicsEngineSceneFileLoaderTests": ("scalarTiffTypesAndByteOrderAreExact",),
    }
    for executable, methods in required.items():
        lines = (reports / f"{executable}.txt").read_text().splitlines()
        for method in methods:
            passed = [line for line in lines if line.startswith("PASS ") and f"::{method}(" in line]
            if len(passed) != 1:
                raise SystemExit(f"Missing passing QtTest witness: {executable}::{method}")
            print(passed[0], flush=True)
    skips = [line for file in sorted(reports.glob("*.txt"))
             for line in file.read_text().splitlines() if line.startswith("SKIP ") or line.startswith("SKIP:")]
    print(f"QtTest row skips (not claimed as verification): {len(skips)}", flush=True)
    for skip in skips:
        print(skip, flush=True)

    # Workbench uses the native Engine, unlike the legacy Qt IPC build above.
    # Do not replace the full registry with this separate rendering probe.
    workbench = ROOT / "build" / "qt-vtk-workbench"
    configure(workbench, workbench=True)
    run("cmake", "--build", str(workbench), "--target", "GeWorkbench")


if __name__ == "__main__":
    main()
