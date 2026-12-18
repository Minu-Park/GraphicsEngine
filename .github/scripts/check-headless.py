"""Run the hosted headless proof in an already configured C++ environment."""

import os
import re
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "portable"
NATIVE_FRAMEPLANE_TEST = "GraphicsEngineNativeFramePlaneProcessTests"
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


def check_configuration(*, windows):
    required = {
        "GRAPHICSENGINE_PROFILE": "HEADLESS",
        "GRAPHICSENGINE_BUILD_RENDERER": "OFF",
        "GRAPHICSENGINE_BUILD_SHARED": "OFF",
        "GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE": "ON" if windows else "OFF",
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


def check_results(report, expected=EXPECTED_TESTS):
    cases = list(ET.parse(report).iter("testcase"))
    names = {case.get("name") for case in cases}
    missing = expected - names
    if missing:
        raise SystemExit(f"Missing portable test results: {sorted(missing)}")
    if len(cases) != len(names) or None in names:
        raise SystemExit("The portable test results contain duplicate or unnamed cases")
    for case in cases:
        if any(case.find(result) is not None for result in ("skipped", "failure", "error")):
            raise SystemExit(f"Portable test did not pass: {case.get('name')}")


def windows_imports(output):
    # dumpbin /IMPORTS includes both ordinary and delay-load import tables.
    libraries = re.findall(r"^\s*([^\s]+\.dll)\s*$", output, flags=re.I | re.M)
    if not libraries:
        raise SystemExit("No DLL imports found in the native FramePlane test executable")
    forbidden = sorted({name for name in libraries if name.lower().startswith(("qt", "vtk"))})
    if forbidden:
        raise SystemExit(f"Native FramePlane process test imports Qt/VTK: {forbidden}")
    return sorted(set(libraries))


def check_windows_native_frameplane(proof):
    run("cmake", "--build", "--preset", "ge-portable", "--target", NATIVE_FRAMEPLANE_TEST)
    # In the static composition the test executable links all GE code in the
    # transport. That same executable is both the parent and the real child.
    executable = BUILD / f"{NATIVE_FRAMEPLANE_TEST}.exe"
    imports = subprocess.check_output(
        ["dumpbin", "/NOLOGO", "/IMPORTS", str(executable)], cwd=ROOT, text=True,
    )
    print(f"Native FramePlane process test DLL imports (no Qt/VTK): {windows_imports(imports)}", flush=True)
    report = proof / "native-frameplane.xml"
    run(
        "ctest", "--test-dir", str(BUILD), "-R", f"^{NATIVE_FRAMEPLANE_TEST}$",
        "--no-tests=error", "--verbose", "--output-junit", str(report),
    )
    check_results(report, {NATIVE_FRAMEPLANE_TEST})
    print(f"Passed required Win32 process test: {NATIVE_FRAMEPLANE_TEST}", flush=True)


def main():
    windows = os.name == "nt"
    native_flag = "ON" if windows else "OFF"
    run("cmake", "--preset", "ge-portable", f"-DGRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE={native_flag}")
    check_configuration(windows=windows)
    run("cmake", "--build", "--preset", "ge-portable")
    with tempfile.TemporaryDirectory(prefix="ge-headless-") as temp:
        # Windows TEMP can use an 8.3 alias while CMake reports the long path
        # of the same installed library. Start with its physical spelling.
        proof = Path(os.path.realpath(temp, strict=True))
        report = proof / "ctest.xml"
        run("ctest", "--preset", "ge-portable", "--no-tests=error", "--output-junit", str(report))
        check_results(report)
        if windows:
            check_windows_native_frameplane(proof)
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
