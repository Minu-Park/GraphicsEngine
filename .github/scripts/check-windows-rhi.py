"""Build and test the full Windows RHI-only composition on explicit D3D11 WARP."""

import argparse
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
import compiler_cache as cache
import rhi_lane as lane

ROOT = lane.REPO_ROOT
EXPECTED = lane.expected_tests()

QT_VERSION = lane.QT_VERSION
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

PROBE = lane.PROBE
DRAW_CORE = lane.DRAW_CORE
PROBE_RUNTIME = (
    "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Xml.dll", "Qt6Concurrent.dll",
    "Qt6Test.dll", "d3dcompiler_47.dll",
)
TESTS = lane.tests("D3D11")


def run(*args, capture=False, env=None, timeout=None):
    return lane.run(*args, capture=capture, env=env, timeout=timeout)


# Keep failure diagnostics in the downloadable job log even if CTest returns
# before the normal QtTest witness-reading stage. This is not result evidence.
DIAGNOSTIC_BYTES = 256 * 1024


def read_diagnostic(path):
    try:
        with path.open("rb") as stream:
            data = stream.read(DIAGNOSTIC_BYTES + 1)
            if len(data) <= DIAGNOSTIC_BYTES:
                return data.decode("utf-8", errors="replace"), False
            # Keep both the start and end of a long report, including totals.
            stream.seek(-(DIAGNOSTIC_BYTES // 2), os.SEEK_END)
            tail = stream.read(DIAGNOSTIC_BYTES // 2)
            return (
                data[:DIAGNOSTIC_BYTES // 2].decode("utf-8", errors="replace")
                + "\n[report truncated]\n" + tail.decode("utf-8", errors="replace"),
                True,
            )
    except OSError:
        return None, False


def print_diagnostic(label, text):
    print(f"Failure diagnostic: {label}", flush=True)
    if text is None:
        print("  [report unavailable]", flush=True)
        return
    for line in text.splitlines():
        print("  | " + "".join(char if char.isprintable() else " " for char in line), flush=True)


def report_ctest_failure(build, report, registered):
    """Copy existing bounded CTest and failed QtTest reports, without rerunning tests."""
    junit, truncated = read_diagnostic(report)
    print_diagnostic("CTest JUnit", junit)
    temporary = build / "Testing" / "Temporary"
    last_test, _ = read_diagnostic(temporary / "LastTest.log")
    print_diagnostic("CTest LastTest.log", last_test)
    failed_list, _ = read_diagnostic(temporary / "LastTestsFailed.log")
    print_diagnostic("CTest LastTestsFailed.log", failed_list)

    failed = set()
    if junit is not None and not truncated:
        try:
            for case in ET.fromstring(junit).iter("testcase"):
                if case.find("failure") is not None or case.find("error") is not None:
                    failed.add(case.get("name"))
        except ET.ParseError:
            print("Failure diagnostic: JUnit XML unavailable for test-name lookup", flush=True)
    if not failed and failed_list is not None:
        failed.update(line.partition(":")[2] for line in failed_list.splitlines() if ":" in line)
    # Reports are named after registered executable names in this one directory.
    names = [name for name in registered if name in failed and re.fullmatch(r"[A-Za-z0-9_.-]+", name)]
    if not names:
        print("Failure diagnostic: no failed registered QtTest name was available", flush=True)
    for name in names:
        text, _ = read_diagnostic(build / "Testing" / "QtTest" / f"{name}.txt")
        print_diagnostic(f"QtTest {name}", text)


def run_ctest_with_diagnostics(build, report, registered, *args, env=None):
    try:
        run(*args, env=env)
    except subprocess.CalledProcessError:
        try:
            report_ctest_failure(build, report, registered)
        except Exception as error:
            # Reporting must not mask or replace the original CTest failure.
            print(f"Failure diagnostic collection unavailable: {type(error).__name__}", flush=True)
        raise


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


def verify_main_tree(source, main_sha):
    if not re.fullmatch("[0-9a-f]{40}", main_sha):
        raise ValueError("Expected complete lowercase main SHA for cache warm")
    head = run("git", "-C", source, "rev-parse", "HEAD", capture=True).strip()
    current = run("git", "-C", source, "rev-parse", "HEAD^{tree}", capture=True).strip()
    index = run("git", "-C", source, "write-tree", capture=True).strip()
    status = run("git", "-C", source, "status", "--porcelain", "--untracked-files=all",
                 capture=True).strip()
    if head != main_sha or index != current or status:
        raise ValueError("Windows RHI cache warm must build the clean, exact trusted main commit")


def prepare_work_dir(root):
    # Use a deterministic directory inside RUNNER_TEMP so MSVC #line and -I
    # paths match between main cache warming and PR validation runs.
    work = Path(root) / "ge-rhi"
    if work.is_symlink() or work.is_file():
        work.unlink()
    elif work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    return work


def install_qt(work, *, threads=cache.DEFAULT_BUILD_PARALLEL):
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
        run(seven_zip, "x", "-y", "-bb0", "-bd", f"-mmt={threads}", f"-o{qt}", local)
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


def configure(build, *, source, workbench, tests, qt, legacy, env, launcher_args=()):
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
        f"-DGRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY={'ON' if tests else 'OFF'}",
        *launcher_args,
        env=env,
    )


def verify_text(name, text):
    test_class, identity, witnesses = TESTS[name]
    return lane.verify_rhi_log(
        name, text, test_class=test_class, identity=identity,
        witnesses=witnesses, adapter="warp",
    )


def verify_report(xml, texts):
    return lane.verify_named_report(
        xml, texts, list(TESTS), tests_map=TESTS, adapter="warp",
        context="Windows RHI",
    )


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--legacy-sdk-prefix", required=True, type=Path)
    for name in ("base", "head", "tree"):
        parser.add_argument(f"--{name}")
    parser.add_argument("--warm-cache-only", action="store_true",
                        help="compile the trusted main tree to warm sccache without running tests")
    parser.add_argument("--main-sha",
                        help="exact trusted main commit SHA required with --warm-cache-only")
    parser.add_argument("--sccache-dir", type=Path,
                        help="local disk cache directory for hash-pinned sccache")
    args = parser.parse_args(argv)
    if args.warm_cache_only:
        if not args.main_sha:
            parser.error("--warm-cache-only requires --main-sha")
        if args.sccache_dir is None:
            parser.error("--warm-cache-only requires --sccache-dir")
        if any(getattr(args, name) is not None for name in ("base", "head", "tree")):
            parser.error("--warm-cache-only does not accept --base, --head or --tree")
    else:
        if args.main_sha is not None:
            parser.error("--main-sha is valid only with --warm-cache-only")
        if any(getattr(args, name) is None for name in ("base", "head", "tree")):
            parser.error("--base, --head and --tree are required for validation runs")
    return args


def main(argv=None):
    args = parse_args(argv)
    if os.name != "nt":
        raise SystemExit("This proof requires native Windows")
    source = args.source.resolve(strict=True)
    if args.warm_cache_only:
        verify_main_tree(source, args.main_sha)
    else:
        verify_tree(source, args.base, args.head, args.tree)

    runner_temp = Path(os.environ["RUNNER_TEMP"])
    parallel = cache.build_parallelism()
    work = prepare_work_dir(runner_temp)
    qt = install_qt(work, threads=parallel)
    legacy = args.legacy_sdk_prefix.resolve(strict=True) / "Library"
    vtk = legacy / "lib" / "cmake" / "vtk-9.7"
    if not (vtk / "vtk-config.cmake").is_file() or not (legacy / "include" / "tiffio.h").is_file():
        raise ValueError("Missing locked legacy VTK/TIFF C++ file I/O dependencies")
    for entry in ("lib/vtkIOFFMPEG-9.7.lib", "bin/vtkIOFFMPEG-9.7.dll"):
        if not (legacy / entry).is_file():
            raise ValueError(f"Missing locked VTK file I/O dependency: {entry}")
    env = build_environment(qt, legacy)
    sccache_bin = None
    if args.sccache_dir is not None:
        sccache_bin, env = cache.setup_best_effort(
            args.sccache_dir, env, bin_dir=runner_temp / "ge-sccache-bin",
        )
        if args.warm_cache_only and sccache_bin is None:
            raise RuntimeError("sccache is required for --warm-cache-only; refusing to save an empty cache")

    build = work / "b"
    try:
        configure(
            build, source=source, workbench=True, tests=True, qt=qt, legacy=legacy,
            env=env, launcher_args=cache.cmake_launcher_args(sccache_bin),
        )
        run("cmake", "--build", build, "--parallel", str(parallel), env=env)
        if args.warm_cache_only:
            print(
                f"Windows RHI cache warm complete for main {args.main_sha} "
                f"(parallel {parallel}).",
                flush=True,
            )
            return
        registry = json.loads(run(
            "ctest", "--test-dir", build, "--show-only=json-v1", capture=True, env=env))
        registered = lane.check_registry(registry, EXPECTED)
        stage_probe_runtime(build, qt)
        with tempfile.TemporaryDirectory(prefix="ge-windows-rhi-", dir=os.environ["RUNNER_TEMP"]) as temporary:
            report = Path(temporary) / "ctest.xml"
            run_ctest_with_diagnostics(
                build, report, registered,
                "ctest", "--test-dir", build, "--parallel", "1", "--no-tests=error",
                "--stop-on-failure", "--output-on-failure", "--output-junit", report,
                "-E", "^GeWorkbench", "-LE", "native-display", env=env,
            )
            cases = list(ET.parse(report).iter("testcase"))
            lane.check_results(cases, registered)
            print(f"Passed all {len(cases)} registered offscreen RHI CTests", flush=True)
        reports = build / "Testing" / "QtTest"
        lane.check_witnesses(reports)
        draw_adapters = verify_text(
            DRAW_CORE, (reports / f"{DRAW_CORE}.txt").read_text(encoding="utf-8", errors="replace"))
        lane.print_skips(reports)

        with tempfile.TemporaryDirectory(prefix="ge-windows-probe-", dir=os.environ["RUNNER_TEMP"]) as temporary:
            native_report = Path(temporary) / "native-display.xml"
            run_ctest_with_diagnostics(
                build, native_report, [PROBE],
                "ctest", "--test-dir", build, "-R", f"^{PROBE}$", "--no-tests=error",
                "--output-on-failure", "--output-junit", native_report, env=env,
            )
            probe_text = (reports / f"{PROBE}.txt").read_text(encoding="utf-8", errors="replace")
            probe_adapters = lane.verify_named_report(
                native_report.read_text(encoding="utf-8"), {PROBE: probe_text}, [PROBE],
                tests_map=TESTS, adapter="warp", context="Windows RHI",
            )
            print(
                f"Passed native-display probe {PROBE} on D3D11 WARP ({probe_adapters})",
                flush=True,
            )

        workbench = build / "workbench"
        stage_probe_runtime(workbench, qt, ["GeWorkbench"])
        image_env = {**env, "QT_QPA_PLATFORM": "offscreen"}
        lane.run_workbench_probe(workbench / "GeWorkbench.exe", "image", image_env,
                                 adapter=None, timeout=60)
        surface_env = {**env, "QT_QPA_PLATFORM": "windows"}
        surface_output = lane.run_workbench_probe(
            workbench / "GeWorkbench.exe", "surface", surface_env, adapter="warp", timeout=60)
        adapter_names = draw_adapters | set(filter(None, probe_adapters.split(", ")))
        adapter_names |= lane.verify_adapters(surface_output, "warp", "Workbench surface probe")
        adapter = ", ".join(sorted(adapter_names))
        result = (
            f"Windows RHI PASS: Qt {QT_VERSION}, D3D11 WARP ({adapter}), VTK file I/O codecs; "
            f"{len(cases)} offscreen CTest, native-display probe and Workbench pixels in one build tree; "
            f"base {args.base}, head {args.head}, tree {args.tree}. "
            "Hosted software rasterizer; not hardware qualification."
        )
        print(result, flush=True)
        if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
            with Path(summary).open("a", encoding="utf-8") as output:
                output.write(result + "\n")
    finally:
        cache.report_and_stop(
            sccache_bin, env,
            label="Windows RHI cache warm" if args.warm_cache_only else "Windows RHI",
        )


if __name__ == "__main__":
    main()
