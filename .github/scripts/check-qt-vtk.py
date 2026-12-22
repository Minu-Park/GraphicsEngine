"""Build and run the full Qt/VTK composition, not the portable profile."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = (Path(__file__).with_name("qt-vtk-tests.txt")).read_text().splitlines()


def run(*args, capture=False):
    print("+", *args, flush=True)
    return subprocess.run(args, cwd=ROOT, check=True, text=True, capture_output=capture).stdout


def check_registration(names):
    """Require every listed test. A change may add tests, but never drop one."""
    duplicates = sorted({name for name in names if names.count(name) > 1})
    missing = sorted(set(EXPECTED) - set(names))
    if duplicates or missing:
        raise SystemExit(f"CTest registration: missing={missing}, duplicates={duplicates}")
    added = sorted(set(names) - set(EXPECTED))
    if added:
        print(f"Tests not in the required list yet; they must pass as well: {added}", flush=True)


def check_results(cases, registered):
    """Require exactly one unskipped pass for every registered test, listed or new."""
    names = [case.attrib["name"] for case in cases]
    if sorted(names) != sorted(registered):
        raise SystemExit(
            f"CTest results do not match the registration: missing={sorted(set(registered) - set(names))}, "
            f"unexpected={sorted(set(names) - set(registered))}, got {len(names)} of {len(registered)}"
        )
    for case in cases:
        if any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
            raise SystemExit(f"CTest did not pass: {case.attrib['name']}")


def windows_sdk_options(prefix):
    library = prefix.resolve() / "Library"
    plugins = library / "lib" / "qt6" / "plugins"
    os.environ["PATH"] = os.pathsep.join((str(library / "bin"), os.environ["PATH"]))
    os.environ["QT_PLUGIN_PATH"] = str(plugins)
    os.environ["QT_QPA_PLATFORM_PLUGIN_PATH"] = str(plugins / "platforms")
    return (
        f"-DCMAKE_PREFIX_PATH={library.as_posix()}",
        f"-DQt6_DIR={(library / 'lib' / 'cmake' / 'Qt6').as_posix()}",
        f"-DVTK_DIR={(library / 'lib' / 'cmake' / 'vtk-9.7').as_posix()}",
        "-DCMAKE_CXX_COMPILER=cl",
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL",
    )


def configure(build, *, workbench, tests, sdk_options):
    run(
        "cmake", "-S", ".", "-B", str(build), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT",
        f"-DGRAPHICSENGINE_BUILD_TESTS={'ON' if tests else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=OFF",
        f"-DGRAPHICSENGINE_BUILD_WORKBENCH={'ON' if workbench else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_PERF_TESTS=OFF",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DFETCHCONTENT_UPDATES_DISCONNECTED=ON",
        *sdk_options,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows-sdk-prefix", type=Path,
                        help="the locked SDK installation prefix containing Library/ (MSVC x64)")
    args = parser.parse_args()
    windows = os.name == "nt"
    if windows != (args.windows_sdk_prefix is not None):
        parser.error("Windows requires --windows-sdk-prefix; other hosts use their installed SDK")
    sdk_options = windows_sdk_options(args.windows_sdk_prefix) if windows else ()
    build = ROOT / "build" / "qt-vtk"
    configure(build, workbench=False, tests=True, sdk_options=sdk_options)
    registry = json.loads(run(
        "ctest", "--test-dir", str(build), "--show-only=json-v1", capture=True
    ))
    registered = [test["name"] for test in registry["tests"]]
    check_registration(registered)
    run("cmake", "--build", str(build))
    with tempfile.TemporaryDirectory(prefix="ge-qt-vtk-") as temp:
        report = str(Path(temp) / "ctest.xml")
        run(
            "ctest", "--test-dir", str(build), "--parallel", "1",
            "--no-tests=error", "--stop-on-failure", "--output-on-failure",
            "--output-junit", report,
        )
        cases = list(ET.parse(report).iter("testcase"))
        check_results(cases, registered)
        print(f"Passed all {len(cases)} registered Qt/VTK CTests", flush=True)

    reports = build / "Testing" / "QtTest"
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

    # Workbench uses the same native transport and separately exercises the renderer.
    # Do not replace the full registry with this separate rendering probe.
    workbench = ROOT / "build" / ("windows-qt-vtk" if windows else "qt-vtk-workbench")
    configure(workbench, workbench=True, tests=not windows, sdk_options=sdk_options)
    run("cmake", "--build", str(workbench), "--target", "GeWorkbench")


if __name__ == "__main__":
    main()
