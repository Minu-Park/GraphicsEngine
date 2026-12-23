"""Run the admitted Windows RHI Viewer and draw core with explicit D3D11 WARP."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import urllib.request
import xml.etree.ElementTree as ET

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
    "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Concurrent.dll", "Qt6Test.dll",
    "d3dcompiler_47.dll",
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
    )),
}
ADAPTER = re.compile(
    r"^.*qt\.rhi\.general: Adapter \d+: '([^'\r\n]+)' "
    r"\(vendor 0x([0-9a-f]+) device 0x[0-9a-f]+ flags 0x([0-9a-f]+)\)\r?\n"
    r"[^\r\n]*qt\.rhi\.general:\s+using this adapter\s*$",
    re.MULTILINE | re.IGNORECASE,
)


def run(*args, capture=False, env=None):
    command = tuple(map(str, args))
    print("+", subprocess.list2cmdline(command), flush=True)
    return subprocess.run(command, check=True, env=env, text=True,
                          encoding="utf-8", errors="replace",
                          stdout=subprocess.PIPE if capture else None).stdout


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
    # The compiler archive has a one-file root. Keep it beside the
    # pinned Qt tools/process, not in Windows or the legacy Qt/VTK prefix.
    shutil.copyfile(qt / "d3dcompiler_47.dll", qt / "bin" / "d3dcompiler_47.dll")
    for entry in (
        "bin/Qt6Core.dll", "bin/qsb.exe", "plugins/platforms/qwindows.dll",
        "lib/cmake/Qt6/Qt6Config.cmake", "lib/cmake/Qt6GuiPrivate/Qt6GuiPrivateConfig.cmake",
        "lib/cmake/Qt6ShaderTools/Qt6ShaderToolsConfig.cmake",
    ):
        if not (qt / entry).is_file():
            raise ValueError(f"Missing pinned Qt SDK file: {entry}")
    return qt


def stage_probe_runtime(build, qt):
    # CTest prepends the VTK runtime directory, which also contains a different
    # Qt. Give the fresh executables app-local copies from the pinned kit;
    # Windows resolves those before PATH without changing other CTest launches.
    for name in TESTS:
        if not (build / f"{name}.exe").is_file():
            raise ValueError(f"Missing Windows RHI test executable in {build}: {name}")
    for name in PROBE_RUNTIME:
        if (build / name).exists() or (build / name).is_symlink():
            raise ValueError(f"Refusing to replace an existing RHI probe runtime: {name}")
        if not (qt / "bin" / name).is_file():
            raise ValueError(f"Missing pinned RHI probe runtime: {name}")
    for name in PROBE_RUNTIME:
        shutil.copyfile(qt / "bin" / name, build / name)


def verify_report(xml, texts):
    tests = list(ET.fromstring(xml).iter("testcase"))
    if (sorted(case.get("name") for case in tests) != sorted(TESTS)
            or any(case.find(tag) is not None for case in tests for tag in ("failure", "error", "skipped"))):
        raise ValueError("Missing or unsuccessful actual Windows RHI CTest")
    return ", ".join(sorted(set().union(*(verify_text(name, texts[name]) for name in TESTS))))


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
    selected = ADAPTER.findall(text)
    selected_count = len(re.findall(r"^.*qt\.rhi\.general:\s+using this adapter\s*$",
                                    text, re.MULTILINE))
    if (not selected or len(selected) != selected_count or
            any(int(vendor, 16) != 0x1414 or not (int(flags, 16) & 0x2)
                for _, vendor, flags in selected)):
        raise ValueError(f"Expected explicitly selected Microsoft D3D11 software adapter (WARP): {name}")
    return {adapter for adapter, _, _ in selected}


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
    build = work / "b"
    env = dict(os.environ)
    # Qt GUI/plugins/qsb all come from the same kit. Only native VTK file I/O
    # dependencies use the older lock. Do not select its Qt/OpenGL provider.
    env["PATH"] = os.pathsep.join((str(qt / "bin"), str(legacy / "bin"), env["PATH"]))
    env["QT_PLUGIN_PATH"] = str(qt / "plugins")
    env["QT_QPA_PLATFORM_PLUGIN_PATH"] = str(qt / "plugins" / "platforms")
    env["QT_LOGGING_RULES"] = "qt.rhi.general.debug=true"
    env["QSG_RHI_PREFER_SOFTWARE_RENDERER"] = "1"
    env["GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE"] = "1"
    env.pop("QT_D3D_ADAPTER_INDEX", None)
    run("cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_CXX_COMPILER=cl",
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL", f"-DQt6_DIR={qt / 'lib/cmake/Qt6'}",
        f"-DVTK_DIR={vtk}", f"-DGRAPHICSENGINE_TIFF_ROOT={legacy}",
        f"-DCMAKE_PREFIX_PATH={qt};{legacy}",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT", "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=ON", "-DGRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE=OFF",
        "-DGRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=ON", "-DGRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER=ON",
        "-DGRAPHICSENGINE_BUILD_TESTS=ON", "-DGRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY=ON", env=env)
    run("cmake", "--build", build, "--target", *TESTS, "--parallel", "2", env=env)
    stage_probe_runtime(build, qt)
    report = work / "native-display.xml"
    run("ctest", "--test-dir", build, "-R", f"^({'|'.join(TESTS)})$", "--no-tests=error",
        "--output-on-failure", "--output-junit", report, env=env)
    # QtTest writes these in the local 8-bit encoding; the checked lines are ASCII.
    texts = {name: (build / "Testing" / "QtTest" / f"{name}.txt").read_text(encoding="utf-8", errors="replace")
             for name in TESTS}
    adapter = verify_report(report.read_text(encoding="utf-8"), texts)
    result = (
        f"Windows RHI PASS: Qt {QT_VERSION}, D3D11 WARP ({adapter}), VTK file I/O bundled; "
        f"base {args.base}, head {args.head}, tree {args.tree}. "
        "Hosted software rasterizer; not hardware qualification."
    )
    print(result, flush=True)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as output:
            output.write(result + "\n")


if __name__ == "__main__":
    main()
