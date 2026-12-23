"""Build and test the full Linux RHI-only composition with pinned Qt 6.12."""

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

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rhi_lane as lane

ROOT = lane.REPO_ROOT
EXPECTED = lane.expected_tests()

QT_VERSION = lane.QT_VERSION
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
APT_PACKAGES = (
    "g++", "ninja-build", "p7zip-full", "libvtk9-dev", "libvtk9.5", "libtiff-dev",
    "fonts-dejavu-core", "xvfb", "xauth", "mesa-vulkan-drivers", "vulkan-tools",
    "libvulkan1", "libxkbcommon-x11-0", "libxkbcommon0", "libxcb-cursor0",
    "libxcb-icccm4", "libxcb-image0", "libxcb-keysyms1", "libxcb-randr0",
    "libxcb-render-util0", "libxcb-shape0", "libxcb-xinerama0", "libxcb-xkb1",
    "libxcb-glx0", "libxcb-xfixes0", "libxcb-sync1", "libxcb-shm0",
    "libxcb-render0", "libxcb-xinput0", "libxcb-util1", "libx11-xcb1", "libx11-6",
    "libxext6", "libxrender1", "libxi6", "libgl1", "libegl1", "libopengl0",
    "libfontconfig1", "libfreetype6", "libdbus-1-3", "libglib2.0-0t64",
)
QUERY_PACKAGES = (
    "libvtk9-dev", "libvtk9.5", "libtiff-dev", "mesa-vulkan-drivers", "libvulkan1",
)
# The dependencies of libvtk9-dev install libvtk9.5-qt and the system Qt runtime, and the
# VTK CMake files need those libraries to exist. Only a second Qt SDK is refused here;
# check_loaded_qt() verifies that no built program loads the system Qt.
FORBIDDEN_QT_SDK_PACKAGES = ("libvtk9-qt-dev", "qt6-base-dev", "qt6-base-private-dev")
LOADED_LIBRARY = re.compile(r"^\s*(\S+) => (\S+)", re.MULTILINE)


def check_no_second_qt_sdk(status_lookup=None):
    if status_lookup is None:
        def status_lookup(package):
            result = subprocess.run(
                ("dpkg-query", "-W", "-f=${Status}", package),
                text=True, encoding="utf-8", errors="replace",
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False,
            )
            return result.stdout
    for package in FORBIDDEN_QT_SDK_PACKAGES:
        if status_lookup(package).strip().endswith(" installed"):
            raise ValueError(f"{package} must not be installed beside pinned Qt 6.12")


def verify_loaded_qt(name, text, library):
    """Check one ldd listing: Qt comes from the pinned kit and no VTK Qt module is loaded."""
    loaded = LOADED_LIBRARY.findall(text)
    if not loaded or any(path == "not" for _, path in loaded):
        raise ValueError(f"{name}: cannot resolve every shared library")
    qt = [(entry, path) for entry, path in loaded if entry.startswith("libQt6")]
    foreign = [path for _, path in qt if Path(path).resolve().parent != library.resolve()]
    vtk_qt = [entry for entry, _ in loaded if re.match(r"libvtk\w*Qt", entry)]
    if foreign or vtk_qt:
        raise ValueError(f"{name} loads a Qt outside the pinned kit: {foreign + vtk_qt}")
    return len(qt)


def check_loaded_qt(build, registry, qt, env):
    programs = {build / "workbench" / "GeWorkbench"}
    for test in registry["tests"]:
        program = Path(test.get("command", [""])[0])
        if program.is_file() and build in program.parents:
            programs.add(program)
    users = 0
    for program in sorted(programs):
        listing = subprocess.run(
            ("ldd", str(program)), check=True, env=env, text=True, encoding="utf-8",
            errors="replace", stdout=subprocess.PIPE,
        ).stdout
        users += verify_loaded_qt(program.name, listing, qt / "lib") > 0
    if not users:
        raise ValueError("No built program uses the pinned Qt kit")
    print(f"Pinned Qt is the only Qt of {users} Qt programs ({len(programs)} checked)", flush=True)


def install_packages():
    lane.run("sudo", "apt-get", "-o", "Acquire::Retries=3", "update")
    lane.run(
        "sudo", "apt-get", "-o", "Acquire::Retries=3", "install", "--no-install-recommends",
        *APT_PACKAGES,
    )
    lane.run("dpkg-query", "-W", *QUERY_PACKAGES)
    check_no_second_qt_sdk()
    lane.run("c++", "--version")
    lane.run("cmake", "--version")
    lane.run("df", "-h", ".")
    summary = subprocess.run(
        ("vulkaninfo", "--summary"), text=True, encoding="utf-8", errors="replace",
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
    )
    for line in summary.stdout.splitlines()[:40]:
        print(line, flush=True)


def install_qt(work):
    seven = shutil.which("7z")
    if not seven:
        raise ValueError("7z (p7zip-full) is required to extract the pinned Qt 6.12 kit")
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
                raise ValueError(f"Unexpected SHA-256 for {filename}")
        destination = qt / "lib" if filename.startswith("icu-") else qt
        destination.mkdir(parents=True, exist_ok=True)
        lane.run(seven, "x", "-y", "-bb0", "-bd", "-mmt=2", f"-o{destination}", local)
    for entry in QT_REQUIRED:
        if not (qt / entry).is_file():
            raise ValueError(f"Missing pinned Qt SDK file: {entry}")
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
        raise ValueError("Mesa lavapipe Vulkan ICD (mesa-vulkan-drivers) is not installed")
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
    lane.run(
        "cmake", "-S", ROOT, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DGRAPHICSENGINE_PROFILE=DEFAULT",
        f"-DGRAPHICSENGINE_BUILD_TESTS={'ON' if tests else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_RENDERER=ON",
        "-DGRAPHICSENGINE_BUILD_SHARED=OFF",
        f"-DGRAPHICSENGINE_BUILD_WORKBENCH={'ON' if workbench else 'OFF'}",
        "-DGRAPHICSENGINE_BUILD_PERF_TESTS=OFF",
        "-DGRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=ON",
        f"-DGRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY={'ON' if tests else 'OFF'}",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DFETCHCONTENT_UPDATES_DISCONNECTED=ON",
        f"-DCMAKE_PREFIX_PATH={qt.as_posix()}",
        f"-DQt6_DIR={(qt / 'lib' / 'cmake' / 'Qt6').as_posix()}",
        env=env,
    )


def run_workbench_probe(workbench, mode, env):
    return lane.run_workbench_probe(
        workbench, mode, env, adapter="lavapipe" if mode == "surface" else None,
        prefix=lane.XVFB_PREFIX, timeout=60,
    )


def main():
    if os.name == "nt":
        raise SystemExit("This script runs the Linux Qt 6.12 RHI lane")
    install_packages()
    with tempfile.TemporaryDirectory(prefix="ge-linux-qt-") as temporary:
        work = Path(temporary)
        qt = install_qt(work)
        env = rhi_test_environment(qt)
        build = ROOT / "build" / "linux-rhi"
        configure(build, workbench=True, tests=True, qt=qt, env=env)
        registry = json.loads(lane.run(
            "ctest", "--test-dir", build, "--show-only=json-v1", capture=True, env=env))
        registered = lane.check_registry(registry, EXPECTED)
        lane.run("cmake", "--build", build, "--parallel", "2", env=env)
        # Before the build the registry holds no program path that exists, so read it again.
        registry = json.loads(lane.run(
            "ctest", "--test-dir", build, "--show-only=json-v1", capture=True, env=env))
        check_loaded_qt(build, registry, qt, env)
        with tempfile.TemporaryDirectory(prefix="ge-linux-rhi-") as report_dir:
            report = Path(report_dir) / "ctest.xml"
            lane.run(
                "ctest", "--test-dir", build, "--parallel", "1",
                "--no-tests=error", "--stop-on-failure", "--output-on-failure",
                "--output-junit", report, "-E", "^GeWorkbench", "-LE", "native-display",
                env=env,
            )
            cases = list(ET.parse(report).iter("testcase"))
            lane.check_results(cases, registered)
            print(f"Passed all {len(cases)} registered offscreen RHI CTests", flush=True)
        reports = build / "Testing" / "QtTest"
        lane.check_witnesses(reports)
        rhi_tests = lane.tests("Vulkan")
        draw_text = (reports / f"{lane.DRAW_CORE}.txt").read_text(
            encoding="utf-8", errors="replace")
        test_class, identity, witnesses = rhi_tests[lane.DRAW_CORE]
        lane.verify_rhi_log(
            lane.DRAW_CORE, draw_text, test_class=test_class, identity=identity,
            witnesses=witnesses, adapter="lavapipe")
        lane.print_skips(reports)

        probe_env = {**env, "QT_QPA_PLATFORM": "xcb"}
        with tempfile.TemporaryDirectory(prefix="ge-linux-probe-") as report_dir:
            native_report = Path(report_dir) / "native-display.xml"
            lane.run(
                *lane.XVFB_PREFIX,
                "ctest", "--test-dir", build, "-R", f"^{lane.PROBE}$",
                "--no-tests=error", "--output-on-failure",
                "--output-junit", native_report,
                env=probe_env,
            )
            probe_text = (reports / f"{lane.PROBE}.txt").read_text(
                encoding="utf-8", errors="replace")
            lane.verify_named_report(
                native_report.read_text(encoding="utf-8"), {lane.PROBE: probe_text},
                [lane.PROBE], tests_map=rhi_tests, adapter="lavapipe",
                allowed_skips={lane.PROBE: lane.ALLOWED_PROBE_SKIPS},
            )
            print(f"Passed native-display probe {lane.PROBE} under Xvfb", flush=True)

        workbench = build / "workbench" / "GeWorkbench"
        for mode in ("image", "surface"):
            run_workbench_probe(workbench, mode, probe_env)
        print(
            "Linux RHI PASS: pinned Qt 6.12.0, Mesa lavapipe Vulkan, VTK file I/O codecs, "
            "full offscreen CTest, native-display probe and Workbench pixels in one build tree.",
            flush=True,
        )


if __name__ == "__main__":
    main()
