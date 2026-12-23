"""Build and test the full Windows RHI Viewer composition on explicit D3D11 WARP."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import urllib.request
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = (Path(__file__).with_name("qt-vtk-tests.txt")).read_text().splitlines()

QT_VERSION = "6.12.0"
QT_REPOSITORY = (
    "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/"
    "qt6_6120/qt6_6120_msvc2022_64"
)
QT_BUILD = "6.12.0-0-202609280346"
QT_TARGET = "Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64"
BASE_PACKAGE = "qt.qt6.6120.win64_msvc2022_64"
QT_ARCHIVES = (
    (BASE_PACKAGE, f"qtbase-{QT_TARGET}.7z",
     "219d1b86def3be418e31d704572bc4acc91b2ec373c65595c9fb12b42bf098dc"),
    ("qt.qt6.6120.addons.qtshadertools.win64_msvc2022_64", f"qtshadertools-{QT_TARGET}.7z",
     "dfceb86842d60a81ff75c1c2c98d49d186efc5c6cc49f0225b3b2ed699beca4b"),
    (BASE_PACKAGE, "d3dcompiler_47-x64.7z",
     "067506b5424849133fb4291737da010ff336be91195fd6299f47096fbf413a50"),
)

PROBE = "GeNativeViewerValueProbe"
DRAW_CORE = "GraphicsRhiDrawCoreTests"
PROBE_RUNTIME = (
    "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Xml.dll", "Qt6Concurrent.dll",
    "Qt6Test.dll", "d3dcompiler_47.dll",
)
# CTest name -> QtTest class, line that names the tested renderer, rows that must pass.
TESTS = {
    PROBE: ("ExperimentalNativeViewerValueProbe", "One actual Viewer backend for this process: RHI", (
        "startupSelectorPinsOneProductBackend()",
        "fileCapabilityControlsTheActualViewerOpenAndSave()",
        "scalarImageReadsTheActuallySubmittedFrame(parallel)",
        "scalarImageReadsTheActuallySubmittedFrame(perspective)",
        "derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole(parallel)",
        "derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole(perspective)",
        "detachedRangeDrawsAfterDetachNewFrameAndAttachBack()",
        "refitsClipDepthWithoutChangingTheCurrentPose()",
        "largeRangeOffsetsPreserveLocalGeometryAndExactSamples(surface)",
        "largeRangeOffsetsPreserveLocalGeometryAndExactSamples(point-cloud)",
        "orbitRefitsClipDepthForAFlatRange(first-frame)",
        "orbitRefitsClipDepthForAFlatRange(after-live-bounds-change)",
        "perspectiveDollyRefitsClipDepthAfterAnExplicitCamera()",
        "directGeometryPicksFrontOriginalVertex(point cloud)",
        "directGeometryPicksFrontOriginalVertex(triangle mesh)",
    )),
    DRAW_CORE: ("GraphicsRhiDrawCoreTests", "GraphicsRhiDrawCoreTests backend D3D11", (
        "meshVertexPickReturnsOriginalSample()",
        "pointCloudPickReturnsOriginalSample()",
        "calibratedRangeSurfacePickReturnsOriginalSample()",
        "scalarImagePickReturnsOriginalPixel()",
        "stagedFrameIsNotPickableUntilSubmitted()",
        "resetGraphicsOnNewDeviceRedrawsWithoutResubmitting()",
        "workerPackingObservesCancellation()",
        "surfaceAppearance()",
    )),
}
ADAPTER = re.compile(
    r"^.*qt\.rhi\.general: Adapter \d+: '([^'\r\n]+)' "
    r"\(vendor 0x([0-9a-f]+) device 0x[0-9a-f]+ flags 0x([0-9a-f]+)\)\r?\n"
    r"[^\r\n]*qt\.rhi\.general:\s+using this adapter\s*$",
    re.MULTILINE | re.IGNORECASE,
)
SELECTED = re.compile(r"^.*qt\.rhi\.general:\s+using this adapter\s*$", re.MULTILINE)


def run(*args, capture=False, env=None, timeout=None):
    command = tuple(map(str, args))
    print("+", subprocess.list2cmdline(command), flush=True)
    return subprocess.run(
        command, check=True, env=env, text=True, encoding="utf-8", errors="replace",
        stdout=subprocess.PIPE if capture else None, timeout=timeout,
    ).stdout


def check_registration(names):
    duplicates = sorted({name for name in names if names.count(name) > 1})
    missing = sorted(set(EXPECTED) - set(names))
    if duplicates or missing:
        raise ValueError(f"CTest registration: missing={missing}, duplicates={duplicates}")
    added = sorted(set(names) - set(EXPECTED))
    if added:
        print(f"Tests not in the required list yet; they must pass as well: {added}", flush=True)


def check_results(cases, registered):
    names = [case.attrib["name"] for case in cases]
    if sorted(names) != sorted(registered):
        raise ValueError(
            f"CTest results do not match the registration: missing={sorted(set(registered) - set(names))}, "
            f"unexpected={sorted(set(names) - set(registered))}, got {len(names)} of {len(registered)}"
        )
    for case in cases:
        if any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
            raise ValueError(f"CTest did not pass: {case.attrib['name']}")


def test_labels(test):
    for prop in test.get("properties", []):
        if prop.get("name") == "LABELS":
            return set(prop.get("value", []))
    return set()


def check_registry(registry):
    names = [test["name"] for test in registry["tests"]]
    check_registration(names)
    native = {
        test["name"] for test in registry["tests"]
        if "native-display" in test_labels(test)
    }
    if PROBE not in native:
        raise ValueError(f"{PROBE} must be registered with the native-display label")
    return [name for name in names if name not in native]


def verify_tree(source, base, head, tree):
    revisions = (base, head, tree)
    if not all(re.fullmatch("[0-9a-f]{40}", value) for value in revisions):
        raise ValueError("Expected admitted, complete lowercase base/head/tree SHAs")
    parents = run("git", "-C", source, "rev-list", "--parents", "-n", "1", "HEAD",
                  capture=True).split()
    current = run("git", "-C", source, "rev-parse", "HEAD^{tree}", capture=True).strip()
    index = run("git", "-C", source, "write-tree", capture=True).strip()
    status = run("git", "-C", source, "status", "--porcelain", "--untracked-files=all",
                 capture=True).strip()
    if len(parents) != 3 or parents[1:] != [base, head] or current != tree or index != tree or status:
        raise ValueError("Windows RHI must build the clean, exact materialized base/head squash tree")


def install_qt(work):
    seven_zip = Path(os.environ["ProgramFiles"]) / "7-Zip" / "7z.exe"
    qt = work / "qt"
    qt.mkdir()
    for package, filename, digest in QT_ARCHIVES:
        name = QT_BUILD + filename
        local = work / name
        url = f"{QT_REPOSITORY}/{package}/{name}"
        print(f"Downloading pinned Qt archive: {filename}", flush=True)
        with urllib.request.urlopen(url, timeout=60) as response, local.open("wb") as output:
            shutil.copyfileobj(response, output, 1024 * 1024)
        with local.open("rb") as archive:
            if hashlib.file_digest(archive, "sha256").hexdigest() != digest:
                raise ValueError(f"Unexpected SHA-256 for {filename}")
        run(seven_zip, "x", "-y", "-bb0", "-bd", "-mmt=2", f"-o{qt}", local)
    shutil.copyfile(qt / "d3dcompiler_47.dll", qt / "bin" / "d3dcompiler_47.dll")
    for entry in (
        "bin/Qt6Core.dll", "bin/Qt6Gui.dll", "bin/Qt6Widgets.dll", "bin/Qt6Xml.dll",
        "bin/Qt6Test.dll", "bin/qsb.exe", "plugins/platforms/qwindows.dll",
        "plugins/platforms/qoffscreen.dll",
        "lib/cmake/Qt6/Qt6Config.cmake", "lib/cmake/Qt6GuiPrivate/Qt6GuiPrivateConfig.cmake",
        "lib/cmake/Qt6ShaderTools/Qt6ShaderToolsConfig.cmake",
    ):
        if not (qt / entry).is_file():
            raise ValueError(f"Missing pinned Qt SDK file: {entry}")
    return qt


def build_environment(qt, legacy):
    env = dict(os.environ)
    env["PATH"] = os.pathsep.join((str(qt / "bin"), str(legacy / "bin"), env["PATH"]))
    env["QT_PLUGIN_PATH"] = str(qt / "plugins")
    env["QT_QPA_PLATFORM_PLUGIN_PATH"] = str(qt / "plugins" / "platforms")
    env["QT_LOGGING_RULES"] = "qt.rhi.general.debug=true"
    env["QSG_RHI_PREFER_SOFTWARE_RENDERER"] = "1"
    env["GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE"] = "1"
    env.pop("QT_D3D_ADAPTER_INDEX", None)
    return env


def stage_probe_runtime(build, qt, executables=None):
    # The legacy VTK file I/O prefix also contains an older Qt. Give the fresh
    # executables app-local copies from the pinned kit so Windows resolves those
    # first without changing other processes.
    names = list(TESTS) if executables is None else list(executables)
    for name in names:
        if not (build / f"{name}.exe").is_file():
            raise ValueError(f"Missing Windows RHI test executable in {build}: {name}")
    for name in PROBE_RUNTIME:
        if (build / name).exists() or (build / name).is_symlink():
            raise ValueError(f"Refusing to replace an existing RHI probe runtime: {name}")
        if not (qt / "bin" / name).is_file():
            raise ValueError(f"Missing pinned RHI probe runtime: {name}")
    for name in PROBE_RUNTIME:
        shutil.copyfile(qt / "bin" / name, build / name)


def configure(build, *, source, workbench, tests, qt, legacy, env):
    run(
        "cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_CXX_COMPILER=cl",
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL",
        f"-DQt6_DIR={qt / 'lib' / 'cmake' / 'Qt6'}",
        f"-DVTK_DIR={legacy / 'lib' / 'cmake' / 'vtk-9.7'}",
        f"-DGRAPHICSENGINE_TIFF_ROOT={legacy}",
        f"-DCMAKE_PREFIX_PATH={qt};{legacy}",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT",
        "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=OFF",
        f"-DGRAPHICSENGINE_BUILD_TESTS={'ON' if tests else 'OFF'}",
        f"-DGRAPHICSENGINE_BUILD_WORKBENCH={'ON' if workbench else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_PERF_TESTS=OFF",
        "-DGRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=ON",
        f"-DGRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY={'ON' if tests and not workbench else 'OFF'}",
        env=env,
    )


def selected_adapters(text):
    selected = ADAPTER.findall(text)
    count = len(SELECTED.findall(text))
    if not selected or len(selected) != count:
        raise ValueError("Expected one explicitly selected RHI adapter (WARP on Windows)")
    return selected


def verify_warp(text, context):
    selected = selected_adapters(text)
    if any(int(vendor, 16) != 0x1414 or not (int(flags, 16) & 0x2)
           for _, vendor, flags in selected):
        raise ValueError(f"Expected explicitly selected Microsoft D3D11 software adapter (WARP): {context}")
    return {adapter for adapter, _, _ in selected}


def verify_text(name, text):
    test_class, identity, witnesses = TESTS[name]
    qt = re.escape(QT_VERSION)
    config = rf"^Config: Using QtTest library {qt}, Qt {qt}(?:[ \t]|$)"
    if not re.search(config, text, re.MULTILINE) or identity not in text:
        raise ValueError(f"Missing pinned Qt or production RHI identity: {name}")
    totals = re.findall(r"^Totals: (\d+) passed, 0 failed, 0 skipped", text, re.MULTILINE)
    if len(totals) != 1 or int(totals[0]) < len(witnesses) + 2:
        raise ValueError(f"{name} failed, skipped or ran fewer rows than required")
    for witness in witnesses:
        if not re.search(rf"^PASS\s*: {test_class}::" + re.escape(witness) + r"\s*$", text, re.MULTILINE):
            raise ValueError(f"Missing passing Windows RHI witness: {witness}")
    return verify_warp(text, name)


def verify_named_report(xml, texts, names):
    tests = list(ET.fromstring(xml).iter("testcase"))
    if (sorted(case.get("name") for case in tests) != sorted(names)
            or any(case.find(tag) is not None for case in tests for tag in ("failure", "error", "skipped"))):
        raise ValueError("Missing or unsuccessful actual Windows RHI CTest")
    return ", ".join(sorted(set().union(*(verify_text(name, texts[name]) for name in names))))


def verify_report(xml, texts):
    return verify_named_report(xml, texts, list(TESTS))


def check_witnesses(reports, required):
    for executable, methods in required.items():
        path = reports / f"{executable}.txt"
        if not path.is_file():
            raise ValueError(f"Missing QtTest report: {executable}")
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        for method in methods:
            witness = f"{executable}::{method}("
            passed = [line for line in lines
                      if line.startswith("PASS") and witness in line]
            skipped = [line for line in lines
                       if line.startswith("SKIP") and witness in line]
            if len(passed) != 1 or skipped:
                raise ValueError(f"Missing passing QtTest witness: {executable}::{method}")
            print(passed[0], flush=True)


def print_skips(reports):
    skips = [line for file in sorted(reports.glob("*.txt"))
             for line in file.read_text(encoding="utf-8", errors="replace").splitlines()
             if line.startswith("SKIP ") or line.startswith("SKIP:")]
    print(f"QtTest row skips (not claimed as verification): {len(skips)}", flush=True)
    for skip in skips:
        print(skip, flush=True)


def run_workbench_probes(workbench, env):
    probes = (
        ("image", "offscreen", "2D viewport pixels verified for both revisions", 15000),
        ("surface", "windows", "Calibrated surface geometry and RHI framebuffer verified for both revisions", 25000),
    )
    adapter_names = set()
    for mode, platform, expected, timeout_ms in probes:
        probe_env = {**env, "QT_QPA_PLATFORM": platform}
        command = (str(workbench / "GeWorkbench.exe"), "--verify-pixels", mode,
                   "--quit-after-ms", str(timeout_ms))
        print("+", subprocess.list2cmdline(command), flush=True)
        result = subprocess.run(
            command, cwd=workbench, env=probe_env, text=True, encoding="utf-8", errors="replace",
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60000,
        )
        print(result.stdout, flush=True)
        if result.returncode != 0:
            raise ValueError(f"{mode} Workbench pixel probe failed: {result.returncode}")
        if expected not in result.stdout:
            raise ValueError(f"{mode} Workbench pixel probe did not report its strict verification")
        if mode == "surface":
            adapter_names |= verify_warp(result.stdout, "Workbench surface probe")
    return adapter_names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--legacy-sdk-prefix", required=True, type=Path)
    for name in ("base", "head", "tree"):
        parser.add_argument(f"--{name}", required=True)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("This proof requires native Windows")
    source = args.source.resolve(strict=True)
    verify_tree(source, args.base, args.head, args.tree)

    work = Path(tempfile.mkdtemp(prefix="ge-rhi-", dir=os.environ["RUNNER_TEMP"]))
    qt = install_qt(work)
    legacy = args.legacy_sdk_prefix.resolve(strict=True) / "Library"
    vtk = legacy / "lib" / "cmake" / "vtk-9.7"
    if not (vtk / "vtk-config.cmake").is_file() or not (legacy / "include" / "tiffio.h").is_file():
        raise ValueError("Missing locked legacy VTK/TIFF C++ file I/O dependencies")
    for entry in ("lib/vtkIOFFMPEG-9.7.lib", "bin/vtkIOFFMPEG-9.7.dll"):
        if not (legacy / entry).is_file():
            raise ValueError(f"Missing locked VTK file I/O dependency: {entry}")
    env = build_environment(qt, legacy)

    build = work / "b"
    configure(build, source=source, workbench=False, tests=True, qt=qt, legacy=legacy, env=env)
    run("cmake", "--build", build, "--parallel", "2", env=env)
    registry = json.loads(run(
        "ctest", "--test-dir", build, "--show-only=json-v1", capture=True, env=env))
    registered = check_registry(registry)
    stage_probe_runtime(build, qt)
    with tempfile.TemporaryDirectory(prefix="ge-windows-rhi-", dir=os.environ["RUNNER_TEMP"]) as temporary:
        report = Path(temporary) / "ctest.xml"
        run(
            "ctest", "--test-dir", build, "--parallel", "1", "--no-tests=error",
            "--stop-on-failure", "--output-on-failure", "--output-junit", report,
            "-LE", "native-display", env=env,
        )
        cases = list(ET.parse(report).iter("testcase"))
        check_results(cases, registered)
        print(f"Passed all {len(cases)} registered offscreen RHI CTests", flush=True)
    reports = build / "Testing" / "QtTest"
    check_witnesses(reports, {
        "GraphicsEngineGeometryPreviewTests": ("meshProjectsToAutomaticGridWithRainbowRange",),
        "GraphicsEngineImageViewBackendRoiTests": ("packedBayerKeepsFixedPixelsAtPreviewThreshold",),
        "GraphicsEngineSceneFileLoaderTests": ("scalarTiffTypesAndByteOrderAreExact",),
        DRAW_CORE: ("surfaceAppearance",),
    })
    draw_adapters = verify_text(
        DRAW_CORE, (reports / f"{DRAW_CORE}.txt").read_text(encoding="utf-8", errors="replace"))
    print_skips(reports)

    with tempfile.TemporaryDirectory(prefix="ge-windows-probe-", dir=os.environ["RUNNER_TEMP"]) as temporary:
        native_report = Path(temporary) / "native-display.xml"
        run(
            "ctest", "--test-dir", build, "-R", f"^{PROBE}$", "--no-tests=error",
            "--output-on-failure", "--output-junit", native_report, env=env,
        )
        probe_text = (reports / f"{PROBE}.txt").read_text(encoding="utf-8", errors="replace")
        probe_adapters = verify_named_report(
            native_report.read_text(encoding="utf-8"), {PROBE: probe_text}, [PROBE])
        print(f"Passed native-display probe {PROBE} on D3D11 WARP ({probe_adapters})", flush=True)

    workbench_build = work / "wb"
    configure(workbench_build, source=source, workbench=True, tests=False, qt=qt, legacy=legacy, env=env)
    run("cmake", "--build", workbench_build, "--target", "GeWorkbench", "--parallel", "2", env=env)
    workbench = workbench_build / "workbench"
    stage_probe_runtime(workbench, qt, ["GeWorkbench"])
    adapter_names = draw_adapters | set(filter(None, probe_adapters.split(", ")))
    adapter_names |= run_workbench_probes(workbench, env)
    adapter = ", ".join(sorted(adapter_names))
    result = (
        f"Windows RHI PASS: Qt {QT_VERSION}, D3D11 WARP ({adapter}), VTK file I/O codecs; "
        f"{len(cases)} offscreen CTest, native-display probe and Workbench pixels; "
        f"base {args.base}, head {args.head}, tree {args.tree}. "
        "Hosted software rasterizer; not hardware qualification."
    )
    print(result, flush=True)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as output:
            output.write(result + "\n")


if __name__ == "__main__":
    main()
