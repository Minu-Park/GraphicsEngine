"""Build and test the full Linux RHI Viewer composition with pinned Qt 6.12."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = (Path(__file__).with_name("qt-vtk-tests.txt")).read_text().splitlines()

QT_VERSION = "6.12.0"
QT_BUILD = "6.12.0-0-202609280346"
QT_REPOSITORY = (
    "https://download.qt.io/online/qtsdkrepository/linux_x64/desktop/qt6_6120/qt6_6120"
)
QT_TARGET = "Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64"
BASE_PACKAGE = "qt.qt6.6120.linux_gcc_64"
SHADER_PACKAGE = "qt.qt6.6120.addons.qtshadertools.linux_gcc_64"
QT_ARCHIVES = (
    (BASE_PACKAGE, f"qtbase-{QT_TARGET}.7z",
     "943023b929d0c08eafe7341700b5ed7601284410b7afd6093f950be291d1d7cd"),
    (SHADER_PACKAGE, f"qtshadertools-{QT_TARGET}.7z",
     "66892450a2baf559b230778f34f879db76d93fdc58b4241522a5d495643f00a5"),
    (BASE_PACKAGE, "icu-linux-Rhel8.6-x86_64.7z",
     "1fdbcd67b1760f3a3f031c64637a9f19992aed2f35aa615e12a468f8c655d4da"),
)
QT_REQUIRED = (
    "bin/qsb",
    "lib/libQt6Core.so.6.12.0",
    "lib/libQt6Gui.so.6.12.0",
    "lib/libQt6Widgets.so.6.12.0",
    "lib/libQt6Xml.so.6.12.0",
    "lib/libQt6Concurrent.so.6.12.0",
    "lib/libQt6Test.so.6.12.0",
    "lib/cmake/Qt6/Qt6Config.cmake",
    "lib/cmake/Qt6GuiPrivate/Qt6GuiPrivateConfig.cmake",
    "lib/cmake/Qt6ShaderTools/Qt6ShaderToolsConfig.cmake",
    "plugins/platforms/libqxcb.so",
    "plugins/platforms/libqoffscreen.so",
    "lib/libicudata.so.73",
)
PROBE = "GeNativeViewerValueProbe"
DRAW_CORE = "GraphicsRhiDrawCoreTests"
PROBE_WITNESSES = (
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
)
DRAW_CORE_WITNESSES = (
    "meshVertexPickReturnsOriginalSample()",
    "pointCloudPickReturnsOriginalSample()",
    "calibratedRangeSurfacePickReturnsOriginalSample()",
    "scalarImagePickReturnsOriginalPixel()",
    "stagedFrameIsNotPickableUntilSubmitted()",
    "resetGraphicsOnNewDeviceRedrawsWithoutResubmitting()",
    "workerPackingObservesCancellation()",
    "surfaceAppearance()",
)
ADAPTER = re.compile(
    r"^.*qt\.rhi\.general: Adapter \d+: '([^'\r\n]+)' "
    r"\(vendor 0x([0-9a-f]+) device 0x[0-9a-f]+ flags 0x([0-9a-f]+)\)\r?\n"
    r"[^\r\n]*qt\.rhi\.general:\s+using this adapter\s*$",
    re.MULTILINE | re.IGNORECASE,
)
SELECTED = re.compile(r"^.*qt\.rhi\.general:\s+using this adapter\s*$", re.MULTILINE)


def run(*args, capture=False, env=None, timeout=None):
    command = tuple(str(argument) for argument in args)
    print("+", " ".join(command), flush=True)
    return subprocess.run(
        command, cwd=ROOT, check=True, env=env, text=True, encoding="utf-8",
        errors="replace", stdout=subprocess.PIPE if capture else None, timeout=timeout,
    ).stdout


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


def test_labels(test):
    for prop in test.get("properties", []):
        if prop.get("name") == "LABELS":
            return set(prop.get("value", []))
    return set()


def registered_names(registry):
    return [test["name"] for test in registry["tests"]]


def native_display_names(registry):
    return {
        test["name"] for test in registry["tests"]
        if "native-display" in test_labels(test)
    }


def check_registry(registry):
    names = registered_names(registry)
    check_registration(names)
    native = native_display_names(registry)
    if PROBE not in native:
        raise SystemExit(f"{PROBE} must be registered with the native-display label")
    return [name for name in names if name not in native]


def install_qt(work):
    seven = shutil.which("7z")
    if not seven:
        raise SystemExit("7z (p7zip-full) is required to extract the pinned Qt 6.12 kit")
    qt = work / "qt"
    downloads = work / "downloads"
    qt.mkdir()
    downloads.mkdir()
    for package, filename, digest in QT_ARCHIVES:
        url = f"{QT_REPOSITORY}/{package}/{QT_BUILD}{filename}"
        local = downloads / filename
        print(f"Downloading pinned Qt archive: {filename}", flush=True)
        with urllib.request.urlopen(url, timeout=120) as response, local.open("wb") as output:
            shutil.copyfileobj(response, output, 1024 * 1024)
        with local.open("rb") as archive:
            if hashlib.file_digest(archive, "sha256").hexdigest() != digest:
                raise SystemExit(f"Unexpected SHA-256 for {filename}")
        destination = qt / "lib" if filename.startswith("icu-") else qt
        destination.mkdir(parents=True, exist_ok=True)
        run(seven, "x", "-y", "-bb0", "-bd", "-mmt=2", f"-o{destination}", local)
    for entry in QT_REQUIRED:
        if not (qt / entry).is_file():
            raise SystemExit(f"Missing pinned Qt SDK file: {entry}")
    return qt


def qt_environment(qt, base=None):
    env = dict(os.environ if base is None else base)
    env["PATH"] = os.pathsep.join((str(qt / "bin"), env.get("PATH", "")))
    library = str(qt / "lib")
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        value for value in (library, env.get("LD_LIBRARY_PATH", "")) if value)
    env["QT_PLUGIN_PATH"] = str(qt / "plugins")
    env["QT_QPA_PLATFORM_PLUGIN_PATH"] = str(qt / "plugins" / "platforms")
    return env


def lavapipe_icd():
    candidates = sorted(Path("/usr/share/vulkan/icd.d").glob("lvp_icd*.json"))
    if not candidates:
        raise SystemExit("Mesa lavapipe Vulkan ICD (mesa-vulkan-drivers) is not installed")
    return candidates[0]


def rhi_test_environment(qt):
    env = qt_environment(qt)
    icd = lavapipe_icd()
    env["VK_ICD_FILENAMES"] = str(icd)
    env["VK_DRIVER_FILES"] = str(icd)
    env["QSG_RHI_PREFER_SOFTWARE_RENDERER"] = "1"
    env["GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE"] = "1"
    env["QT_LOGGING_RULES"] = "qt.rhi.general.debug=true"
    return env


def configure(build, *, workbench, tests, qt, env):
    run(
        "cmake", "-S", ROOT, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT",
        f"-DGRAPHICSENGINE_BUILD_TESTS={'ON' if tests else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=OFF",
        f"-DGRAPHICSENGINE_BUILD_WORKBENCH={'ON' if workbench else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_PERF_TESTS=OFF",
        "-DGRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=ON",
        f"-DGRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY={'ON' if tests and not workbench else 'OFF'}",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DFETCHCONTENT_UPDATES_DISCONNECTED=ON",
        f"-DCMAKE_PREFIX_PATH={qt.as_posix()}",
        f"-DQt6_DIR={(qt / 'lib' / 'cmake' / 'Qt6').as_posix()}",
        env=env,
    )


def selected_adapters(text):
    selected = ADAPTER.findall(text)
    count = len(SELECTED.findall(text))
    if not selected or len(selected) != count:
        raise SystemExit("Expected one explicitly selected RHI adapter")
    return selected


def verify_rhi_log(name, text, *, test_class, identity, witnesses, adapter, allow_skips=False):
    qt = re.escape(QT_VERSION)
    config = rf"^Config: Using QtTest library {qt}, Qt {qt}(?:[ \t]|$)"
    if not re.search(config, text, re.MULTILINE) or identity not in text:
        raise SystemExit(f"Missing pinned Qt or production RHI identity: {name}")
    if allow_skips:
        totals = re.findall(r"^Totals: (\d+) passed, 0 failed, (\d+) skipped", text, re.MULTILINE)
        if len(totals) != 1 or int(totals[0]) < len(witnesses) + 2:
            raise SystemExit(f"{name} failed or ran fewer rows than required")
    else:
        totals = re.findall(r"^Totals: (\d+) passed, 0 failed, 0 skipped", text, re.MULTILINE)
        if len(totals) != 1 or int(totals[0]) < len(witnesses) + 2:
            raise SystemExit(f"{name} failed, skipped or ran fewer rows than required")
    for witness in witnesses:
        if not re.search(rf"^PASS\s*: {re.escape(test_class)}::" + re.escape(witness) + r"\s*$",
                         text, re.MULTILINE):
            raise SystemExit(f"Missing passing RHI witness: {witness}")
    adapters = selected_adapters(text)
    if adapter == "lavapipe":
        if any(not any(token in adapter_name.lower() for token in ("llvmpipe", "lavapipe"))
               for adapter_name, _, _ in adapters):
            raise SystemExit(f"Expected Mesa lavapipe Vulkan for {name}: {[a for a, _, _ in adapters]}")
    elif adapter == "warp":
        if any(int(vendor, 16) != 0x1414 or not (int(flags, 16) & 0x2)
               for _, vendor, flags in adapters):
            raise SystemExit(f"Expected explicitly selected Microsoft D3D11 software adapter (WARP): {name}")
    return {adapter_name for adapter_name, _, _ in adapters}


def verify_probe_report(xml, texts):
    cases = list(ET.fromstring(xml).iter("testcase"))
    if (sorted(case.get("name") for case in cases) != [PROBE]
            or any(case.find(tag) is not None for case in cases
                   for tag in ("failure", "error", "skipped"))):
        raise SystemExit(f"Missing or unsuccessful native-display probe CTest")
    result = verify_rhi_log(
        PROBE, texts[PROBE], test_class="ExperimentalNativeViewerValueProbe",
        identity="One actual Viewer backend for this process: RHI",
        witnesses=PROBE_WITNESSES, adapter="lavapipe", allow_skips=True)
    # Platform-dependent occlusion/minimise rows may skip under Xvfb; every
    # required witness row above still had to pass.
    skips = [line for line in texts[PROBE].splitlines()
             if line.startswith("SKIP ") or line.startswith("SKIP:")]
    for skip in skips:
        print(f"Probe row skip (not claimed as verification): {skip}", flush=True)
    return result


def check_witnesses(reports, required):
    for executable, methods in required.items():
        path = reports / f"{executable}.txt"
        if not path.is_file():
            raise SystemExit(f"Missing QtTest report: {executable}")
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        for method in methods:
            witness = f"{executable}::{method}("
            passed = [line for line in lines
                      if line.startswith("PASS") and witness in line]
            skipped = [line for line in lines
                       if line.startswith("SKIP") and witness in line]
            if len(passed) != 1 or skipped:
                raise SystemExit(f"Missing passing QtTest witness: {executable}::{method}")
            print(passed[0], flush=True)


def print_skips(reports):
    skips = [line for file in sorted(reports.glob("*.txt"))
             for line in file.read_text(encoding="utf-8", errors="replace").splitlines()
             if line.startswith("SKIP ") or line.startswith("SKIP:")]
    print(f"QtTest row skips (not claimed as verification): {len(skips)}", flush=True)
    for skip in skips:
        print(skip, flush=True)


def xvfb_wrap(arguments):
    return (
        "xvfb-run", "-a", "-s", "-screen 0 1280x1024x24 -nolisten tcp",
        *arguments,
    )


def run_workbench_probe(workbench, mode, env):
    command = xvfb_wrap((
        str(workbench), "--verify-pixels", mode,
        "--quit-after-ms", "25000" if mode == "surface" else "15000",
    ))
    print("+", " ".join(command), flush=True)
    result = subprocess.run(
        command, cwd=ROOT, env=env, text=True, encoding="utf-8", errors="replace",
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60000,
    )
    print(result.stdout, flush=True)
    if result.returncode != 0:
        raise SystemExit(f"{mode} Workbench pixel probe failed: {result.returncode}")
    expected = ("Calibrated surface geometry and RHI framebuffer verified for both revisions"
                if mode == "surface" else "2D viewport pixels verified for both revisions")
    if expected not in result.stdout:
        raise SystemExit(f"{mode} Workbench pixel probe did not report its strict verification")
    if mode == "surface":
        adapters = selected_adapters(result.stdout)
        if any(not any(token in name.lower() for token in ("llvmpipe", "lavapipe"))
               for name, _, _ in adapters):
            raise SystemExit("Workbench surface probe did not select Mesa lavapipe")
    return result.stdout


def main():
    if os.name == "nt":
        raise SystemExit("This script runs the Linux Qt 6.12 RHI lane")
    with tempfile.TemporaryDirectory(prefix="ge-linux-qt-") as temporary:
        work = Path(temporary)
        qt = install_qt(work)
        env = rhi_test_environment(qt)
        build = ROOT / "build" / "linux-rhi"
        configure(build, workbench=False, tests=True, qt=qt, env=env)
        registry = json.loads(run(
            "ctest", "--test-dir", build, "--show-only=json-v1", capture=True, env=env))
        registered = check_registry(registry)
        run("cmake", "--build", build, "--parallel", "2", env=env)
        with tempfile.TemporaryDirectory(prefix="ge-linux-rhi-") as report_dir:
            report = Path(report_dir) / "ctest.xml"
            run(
                "ctest", "--test-dir", build, "--parallel", "1",
                "--no-tests=error", "--stop-on-failure", "--output-on-failure",
                "--output-junit", report, "-LE", "native-display", env=env,
            )
            cases = list(ET.parse(report).iter("testcase"))
            check_results(cases, registered)
            print(f"Passed all {len(cases)} registered offscreen RHI CTests", flush=True)
        reports = build / "Testing" / "QtTest"
        check_witnesses(reports, {
            "GraphicsEngineGeometryPreviewTests": ("meshProjectsToAutomaticGridWithRainbowRange",),
            "GraphicsEngineImageViewBackendRoiTests": ("packedBayerKeepsFixedPixelsAtPreviewThreshold",),
            "GraphicsEngineSceneFileLoaderTests": ("scalarTiffTypesAndByteOrderAreExact",),
            "GraphicsRhiDrawCoreTests": ("surfaceAppearance",),
        })
        draw_text = (reports / f"{DRAW_CORE}.txt").read_text(encoding="utf-8", errors="replace")
        verify_rhi_log(
            DRAW_CORE, draw_text, test_class=DRAW_CORE,
            identity="GraphicsRhiDrawCoreTests backend Vulkan",
            witnesses=DRAW_CORE_WITNESSES, adapter="lavapipe")
        print_skips(reports)

        probe_env = {**env, "QT_QPA_PLATFORM": "xcb"}
        with tempfile.TemporaryDirectory(prefix="ge-linux-probe-") as report_dir:
            native_report = Path(report_dir) / "native-display.xml"
            run(
                *xvfb_wrap((
                    "ctest", "--test-dir", build, "-R", f"^{PROBE}$",
                    "--no-tests=error", "--output-on-failure",
                    "--output-junit", native_report,
                )), env=probe_env,
            )
            probe_text = (reports / f"{PROBE}.txt").read_text(encoding="utf-8", errors="replace")
            verify_probe_report(native_report.read_text(encoding="utf-8"), {PROBE: probe_text})
            print(f"Passed native-display probe {PROBE} under Xvfb", flush=True)

        workbench_build = ROOT / "build" / "linux-rhi-workbench"
        configure(workbench_build, workbench=True, tests=False, qt=qt, env=env)
        run("cmake", "--build", workbench_build, "--target", "GeWorkbench", "--parallel", "2", env=env)
        workbench = workbench_build / "workbench" / "GeWorkbench"
        for mode in ("image", "surface"):
            run_workbench_probe(workbench, mode, probe_env)
        print("Linux RHI PASS: pinned Qt 6.12.0, Mesa lavapipe Vulkan, VTK file I/O codecs, "
              "full offscreen CTest, native-display probe and Workbench pixels.", flush=True)


if __name__ == "__main__":
    main()
