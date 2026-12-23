"""Offline checks for the shared RHI lane helpers and lane scripts."""

import importlib.util
import io
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock
from unittest.mock import patch
import xml.etree.ElementTree as ET

import rhi_lane as lane

HERE = Path(__file__).resolve().parent


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


linux = load("check_linux_rhi", "check-linux-rhi.py")
windows = load("check_windows_rhi", "check-windows-rhi.py")


def cases(names, child=""):
    return [ET.fromstring(f'<testcase name="{name}">{child}</testcase>') for name in names]


def registry(names, *, native=True):
    tests = []
    for name in names:
        props = []
        if name == lane.PROBE and native:
            props = [{"name": "LABELS", "value": ["native-display"]}]
        tests.append({"name": name, "properties": props})
    tests.append({"name": "GeWorkbenchSurfacePixels", "properties": []})
    tests.append({"name": "NewFeatureTests", "properties": []})
    return {"tests": tests}


# As the Qt 6.12 backends print them (qrhid3d11.cpp, qrhivulkan.cpp).
DEVICE_LINES = {
    "warp": (
        "qt.rhi.general: Adapter 0: 'Microsoft Basic Render Driver' "
        "(vendor 0x1414 device 0x8C flags 0x2)",
        "qt.rhi.general:   using this adapter",
    ),
    "lavapipe": (
        "qt.rhi.general: Physical device 0: 'llvmpipe (LLVM 20.1.2, 256 bits)' 25.0.7 "
        "(api 1.4.305 vendor 0x10005 device 0x0 type 4)",
        "qt.rhi.general:     using this physical device",
    ),
}


def qtest_log(test_class, identity, witnesses, *, adapter="warp", witnessed=None,
              skips=()):
    lines = [
        "Config: Using QtTest library 6.12.0, Qt 6.12.0 (x86_64)",
        f"QINFO  : {test_class}::initTestCase() {identity}",
        *(f"QDEBUG : {test_class}::row() {line}" for line in DEVICE_LINES[adapter]),
    ]
    for witness in (witnesses if witnessed is None else witnessed):
        lines.append(f"PASS   : {test_class}::{witness}")
    for method in skips:
        lines.append(f"SKIP   : {test_class}::{method}() platform limitation")
    lines.append(
        f"Totals: {len(witnesses) + 2} passed, 0 failed, {len(skips)} skipped, "
        "0 blacklisted, 3000ms"
    )
    return "\n".join(lines)


class RosterAndRegistryTests(unittest.TestCase):
    def test_roster_mentions_rhi_tree_and_matches_scripts(self):
        text = lane.ROSTER.read_text(encoding="utf-8")
        self.assertIn("RHI-only", text)
        expected = lane.expected_tests()
        self.assertEqual(expected, linux.EXPECTED)
        self.assertIn(lane.PROBE, expected)
        self.assertIn(lane.DRAW_CORE, expected)
        self.assertNotIn("GraphicsEngineVtkViewWidgetTests", expected)
        self.assertNotIn("GraphicsEngineSurfaceRenderPathTests", expected)

    def test_registry_excludes_workbench_and_native_display_and_requires_label(self):
        expected = lane.expected_tests()
        registered = lane.check_registry(registry(expected), expected)
        self.assertNotIn(lane.PROBE, registered)
        self.assertNotIn("GeWorkbenchSurfacePixels", registered)
        self.assertIn("NewFeatureTests", registered)
        with self.assertRaisesRegex(ValueError, "native-display"):
            lane.check_registry(registry(expected, native=False), expected)
        label = [{"name": "LABELS", "value": ["native-display"]}]
        for name in (lane.DRAW_CORE, "NewFeatureTests"):
            mislabeled = registry(expected)
            for test in mislabeled["tests"]:
                if test["name"] == name:
                    test["properties"] = label
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, name):
                lane.check_registry(mislabeled, expected)
        workbench = registry(expected)
        workbench["tests"].append({"name": "GeWorkbenchRhiNative", "properties": label})
        self.assertNotIn("GeWorkbenchRhiNative", lane.check_registry(workbench, expected))

    def test_registration_and_results_cover_missing_duplicates_and_skips(self):
        expected = lane.expected_tests()
        with patch("builtins.print"):
            lane.check_registration(expected, expected)
            lane.check_registration(expected, [*expected, "NewFeatureTests"])
        with self.assertRaisesRegex(ValueError, "missing"):
            lane.check_registration(expected, expected[1:])
        with self.assertRaisesRegex(ValueError, "duplicates"):
            lane.check_registration(expected, [*expected, expected[0]])
        registered = [*expected, "NewFeatureTests"]
        lane.check_results(cases(registered), registered)
        with self.assertRaisesRegex(ValueError, "NewFeatureTests"):
            lane.check_results(cases(expected), registered)
        for result in ("<failure/>", "<error/>", "<skipped/>"):
            with self.subTest(result=result), self.assertRaisesRegex(ValueError, expected[0]):
                lane.check_results(
                    cases(expected[1:] + ["NewFeatureTests"]) + cases([expected[0]], result),
                    registered,
                )


class SharedLaneTests(unittest.TestCase):
    def test_one_witness_list_is_used_by_both_platforms(self):
        self.assertEqual(windows.TESTS, lane.tests("D3D11"))
        self.assertEqual(lane.tests("Vulkan")[lane.DRAW_CORE][1],
                         "GraphicsRhiDrawCoreTests backend Vulkan")
        for name in (lane.PROBE, lane.DRAW_CORE):
            self.assertIs(windows.TESTS[name][2], lane.WITNESSES[name])
        self.assertIn("surfaceAppearance()", lane.WITNESSES[lane.DRAW_CORE])

    def test_rhi_log_accepts_lavapipe_and_rejects_bad_reports(self):
        test_class, identity, witnesses = lane.tests("Vulkan")[lane.DRAW_CORE]
        text = qtest_log(test_class, identity, witnesses, adapter="lavapipe")
        self.assertEqual(
            lane.verify_rhi_log(lane.DRAW_CORE, text, test_class=test_class,
                                identity=identity, witnesses=witnesses, adapter="lavapipe"),
            {"llvmpipe (LLVM 20.1.2, 256 bits)"},
        )
        for bad, error in (
            (text.replace("Qt 6.12.0", "Qt 6.11.3"), "identity"),
            (text.replace("llvmpipe", "AMD Radeon"), "Mesa lavapipe Vulkan adapter"),
            (text.replace("type 4)", "type 2)"), "Mesa lavapipe Vulkan adapter"),
            (text.replace("using this physical device", "not selected"), "selected adapter"),
            (text + "\nqt.rhi.general:     using this physical device", "selected adapter"),
            (qtest_log(test_class, identity, witnesses), "selected adapter"),
            (text.replace("PASS   :", "SKIP   :", 1), "skipped"),
            (text.replace("PASS   :", "XPASS  :", 1), "witness"),
            (text.replace("0 skipped", "1 skipped"), "fewer rows"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                lane.verify_rhi_log(lane.DRAW_CORE, bad, test_class=test_class,
                                    identity=identity, witnesses=witnesses,
                                    adapter="lavapipe")

    def test_check_witnesses_uses_qt_class_and_rejects_skips(self):
        with tempfile.TemporaryDirectory() as directory:
            reports = Path(directory)
            for executable, rows in lane.REQUIRED_QT_ROWS.items():
                lines = [f"PASS   : {test_class}::{method}()"
                         for test_class, method in rows]
                (reports / f"{executable}.txt").write_text(
                    "\n".join(lines), encoding="utf-8")
            with patch("builtins.print"):
                lane.check_witnesses(reports)
            executable, rows = next(iter(lane.REQUIRED_QT_ROWS.items()))
            test_class, method = rows[0]
            report = reports / f"{executable}.txt"
            skipped = report.read_text(encoding="utf-8").replace(
                f"PASS   : {test_class}::{method}()",
                f"SKIP   : {test_class}::{method}() platform limitation")
            report.write_text(skipped, encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "witness"):
                lane.check_witnesses(reports)

    def test_probe_allows_only_the_explicit_linux_skip_rows(self):
        self.assertEqual(lane.ALLOWED_PROBE_SKIPS, frozenset((
            "rhiMinimizedWindowSettlesAndRestoreDrawsNewestContent",
            "liveStreamFinishesWhileMinimizedAndAfterRestore",
            "rhiEmbeddedWidgetSettlesWhileMinimized",
            "rhiEmbeddedWidgetSettlesWhileCovered",
            "rhiReparentedAncestorSettlesInSecondWindow",
            "liveStreamFinishesWhileCoveredAndAfterUncover",
        )))
        test_class, identity, witnesses = lane.tests("Vulkan")[lane.PROBE]
        allowed = qtest_log(
            test_class, identity, witnesses, adapter="lavapipe",
            skips=("rhiEmbeddedWidgetSettlesWhileCovered",),
        )
        with patch("builtins.print"):
            lane.verify_rhi_log(
                lane.PROBE, allowed, test_class=test_class, identity=identity,
                witnesses=witnesses, adapter="lavapipe",
                allowed_skips=lane.ALLOWED_PROBE_SKIPS,
            )
        unexpected = qtest_log(
            test_class, identity, witnesses, adapter="lavapipe",
            skips=("rhiSecondObserverAfterFailedDrawSettles",),
        )
        with self.assertRaisesRegex(ValueError, "Unexpected skipped RHI row"):
            lane.verify_rhi_log(
                lane.PROBE, unexpected, test_class=test_class, identity=identity,
                witnesses=witnesses, adapter="lavapipe",
                allowed_skips=lane.ALLOWED_PROBE_SKIPS,
            )
        draw_class, draw_identity, draw_witnesses = lane.tests("Vulkan")[lane.DRAW_CORE]
        surface_skip = qtest_log(
            draw_class, draw_identity, draw_witnesses, adapter="lavapipe",
            skips=("surfaceAppearance",),
        )
        with self.assertRaisesRegex(ValueError, "skipped|witness"):
            lane.verify_rhi_log(
                lane.DRAW_CORE, surface_skip, test_class=draw_class,
                identity=draw_identity, witnesses=draw_witnesses, adapter="lavapipe",
            )

    def test_named_report_requires_exact_ctest_names_and_no_skips(self):
        xml = "<testsuites><testsuite>" + "".join(
            f'<testcase name="{name}"/>' for name in windows.TESTS
        ) + "</testsuite></testsuites>"
        texts = {
            name: qtest_log(test_class, identity, witnesses)
            for name, (test_class, identity, witnesses) in windows.TESTS.items()
        }
        self.assertEqual(windows.verify_report(xml, texts), "Microsoft Basic Render Driver")
        for bad_xml in (
            xml.replace('<testcase name="GeNativeViewerValueProbe"/>', ""),
            xml.replace('<testcase name="GeNativeViewerValueProbe"/>',
                        '<testcase name="GeNativeViewerValueProbe"/><testcase name="GeNativeViewerValueProbe"/>'),
            xml.replace('<testcase name="GeNativeViewerValueProbe"/>',
                        '<testcase name="OtherProbe"/>'),
        ):
            with self.subTest(bad_xml=bad_xml), self.assertRaisesRegex(ValueError, "CTest"):
                windows.verify_report(bad_xml, texts)
        for result in ("failure", "error", "skipped"):
            failed = xml.replace('<testcase name="GraphicsRhiDrawCoreTests"/>',
                                 f'<testcase name="GraphicsRhiDrawCoreTests"><{result}/></testcase>')
            with self.subTest(result=result), self.assertRaisesRegex(ValueError, "CTest"):
                windows.verify_report(failed, texts)
        broken = {**texts, lane.PROBE: texts[lane.PROBE].replace("PASS   :", "XPASS  :", 1)}
        with self.assertRaisesRegex(ValueError, "witness"):
            windows.verify_report(xml, broken)
        bad_vendor = {**texts, lane.DRAW_CORE: texts[lane.DRAW_CORE].replace(
            "vendor 0x1414", "vendor 0x10DE")}
        with self.assertRaisesRegex(ValueError, "WARP"):
            windows.verify_report(xml, bad_vendor)
        bad_flags = {**texts, lane.DRAW_CORE: texts[lane.DRAW_CORE].replace(
            "flags 0x2", "flags 0x0")}
        with self.assertRaisesRegex(ValueError, "WARP"):
            windows.verify_report(xml, bad_flags)
        extra_adapter = {**texts, lane.PROBE: texts[lane.PROBE] + "\nQDEBUG: qt.rhi.general: using this adapter"}
        with self.assertRaisesRegex(ValueError, "WARP"):
            windows.verify_report(xml, extra_adapter)

    def test_workbench_probe_uses_60_second_timeout_and_checks_output(self):
        adapter = ("qt.rhi.general: Adapter 0: 'Microsoft Basic Render Driver' "
                   "(vendor 0x1414 device 0x8C flags 0x2)\n"
                   "qt.rhi.general:   using this adapter\n")
        for mode, platform, prefix, extra, adapter_name in (
            ("image", "offscreen", (), "", None),
            ("surface", "windows", (), adapter, "warp"),
            ("surface", "xcb", lane.XVFB_PREFIX,
             "\n".join(DEVICE_LINES["lavapipe"]) + "\n", "lavapipe"),
        ):
            output = lane.PROBE_MESSAGES[mode] + "\n" + extra
            completed = mock.Mock(returncode=0, stdout=output)
            with self.subTest(mode=mode, prefix=prefix), \
                    patch.object(lane.subprocess, "run", return_value=completed) as run_call:
                lane.run_workbench_probe(
                    Path("/tmp/ge-build/workbench/GeWorkbench"), mode,
                    {"QT_QPA_PLATFORM": platform}, adapter=adapter_name,
                    prefix=prefix, timeout=60,
                )
                self.assertEqual(run_call.call_args.kwargs["timeout"], 60)
                self.assertEqual(
                    run_call.call_args.kwargs["env"]["QT_FORCE_STDERR_LOGGING"], "1")
                command = run_call.call_args.args[0]
                self.assertEqual(command[:len(prefix)], prefix)
                self.assertIn("--verify-pixels", command)
                self.assertIn(mode, command)
        for completed, error in (
            (mock.Mock(returncode=1, stdout=""), "failed"),
            (mock.Mock(returncode=0, stdout="wrong output"), "strict verification"),
        ):
            with self.assertRaisesRegex(ValueError, error), \
                    patch.object(lane.subprocess, "run", return_value=completed):
                lane.run_workbench_probe(
                    Path("/tmp/x/GeWorkbench"), "image", {}, timeout=60)
        bad_adapter = mock.Mock(
            returncode=0,
            stdout=lane.PROBE_MESSAGES["surface"] + "\n"
            + adapter.replace("vendor 0x1414", "vendor 0x10DE"),
        )
        with self.assertRaisesRegex(ValueError, "WARP"), \
                patch.object(lane.subprocess, "run", return_value=bad_adapter):
            lane.run_workbench_probe(
                Path("/tmp/x/GeWorkbench"), "surface", {}, adapter="warp", timeout=60)
        legacy_stdout = io.TextIOWrapper(io.BytesIO(), encoding="cp949", errors="strict")
        completed = mock.Mock(
            returncode=0,
            stdout=lane.PROBE_MESSAGES["surface"] + "\nCalibrated \ufffd \u00b5m\n" + adapter,
        )
        with patch.object(lane.subprocess, "run", return_value=completed), \
                patch("sys.stdout", legacy_stdout):
            lane.run_workbench_probe(
                Path("/tmp/x/GeWorkbench"), "surface", {}, adapter="warp", timeout=60)
        legacy_stdout.flush()


class WindowsLaneRuntimeAndTreeTests(unittest.TestCase):
    def test_windows_lane_requires_clean_exact_materialized_tree(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            def git(*args):
                return subprocess.check_output(
                    ["git", "-C", str(source), *args], text=True, encoding="utf-8"
                ).strip()

            git("init", "-q")
            git("config", "user.name", "Test")
            git("config", "user.email", "test@example.invalid")
            git("config", "commit.gpgSign", "false")
            git("commit", "-q", "--allow-empty", "-m", "base")
            base = git("rev-parse", "HEAD")
            fixture = source / "fixture.txt"
            fixture.write_text("admitted candidate\n", encoding="utf-8")
            git("add", "fixture.txt")
            git("commit", "-q", "-m", "head")
            head = git("rev-parse", "HEAD")
            tree = git("rev-parse", "HEAD^{tree}")
            checkout = git("commit-tree", tree, "-p", base, "-p", head, "-m", "lane")
            git("checkout", "-q", "--detach", checkout)
            windows.verify_tree(source, base, head, tree)
            for expected in ((head, base, tree), (base, head, git("rev-parse", f"{base}^{{tree}}"))):
                with self.subTest(expected=expected), self.assertRaisesRegex(ValueError, "exact"):
                    windows.verify_tree(source, *expected)
            fixture.write_text("not the admitted file\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "clean"):
                windows.verify_tree(source, base, head, tree)

    def test_verify_main_tree_requires_clean_exact_main_commit(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            def git(*args):
                return subprocess.check_output(
                    ["git", "-C", str(source), *args], text=True, encoding="utf-8"
                ).strip()

            git("init", "-q")
            git("config", "user.name", "Test")
            git("config", "user.email", "test@example.invalid")
            git("config", "commit.gpgSign", "false")
            fixture = source / "fixture.txt"
            fixture.write_text("trusted main\n", encoding="utf-8")
            git("add", "fixture.txt")
            git("commit", "-q", "-m", "main")
            main_sha = git("rev-parse", "HEAD")
            windows.verify_main_tree(source, main_sha)
            with self.assertRaisesRegex(ValueError, "exact trusted main"):
                windows.verify_main_tree(source, "0" * 40)
            with self.assertRaisesRegex(ValueError, "lowercase main SHA"):
                windows.verify_main_tree(source, "short")
            fixture.write_text("dirty\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "clean"):
                windows.verify_main_tree(source, main_sha)

    def test_prepare_work_dir_is_deterministic_and_cleans_previous_contents(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stale = root / "ge-rhi" / "stale.txt"
            stale.parent.mkdir(parents=True)
            stale.write_text("old", encoding="utf-8")
            work = windows.prepare_work_dir(root)
            self.assertEqual(work, root / "ge-rhi")
            self.assertEqual(list(work.iterdir()), [])

    def test_parse_args_separates_validation_and_cache_warm_modes(self):
        sha = "a" * 40
        normal = windows.parse_args([
            "--source", "/src", "--legacy-sdk-prefix", "/sdk",
            "--base", sha, "--head", sha, "--tree", sha,
            "--sccache-dir", "/cache",
        ])
        self.assertFalse(normal.warm_cache_only)
        self.assertEqual(normal.sccache_dir, Path("/cache"))

        warm = windows.parse_args([
            "--source", "/src", "--legacy-sdk-prefix", "/sdk",
            "--warm-cache-only", "--main-sha", sha, "--sccache-dir", "/cache",
        ])
        self.assertTrue(warm.warm_cache_only)
        self.assertEqual(warm.main_sha, sha)

        for bad in (
            ["--source", "/src", "--legacy-sdk-prefix", "/sdk", "--warm-cache-only"],
            ["--source", "/src", "--legacy-sdk-prefix", "/sdk", "--warm-cache-only",
             "--main-sha", sha],
            ["--source", "/src", "--legacy-sdk-prefix", "/sdk", "--warm-cache-only",
             "--main-sha", sha, "--sccache-dir", "/cache", "--base", sha],
            ["--source", "/src", "--legacy-sdk-prefix", "/sdk", "--main-sha", sha],
            ["--source", "/src", "--legacy-sdk-prefix", "/sdk", "--base", sha],
        ):
            with self.subTest(bad=bad), patch("sys.stderr", io.StringIO()), \
                    self.assertRaises(SystemExit):
                windows.parse_args(bad)

    def test_pinned_runtime_is_staged_app_local_and_never_overwritten(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        build = root / "build"
        build.mkdir()
        executables = [build / f"{name}.exe" for name in windows.TESTS]
        for executable in executables:
            executable.touch()
        qt = root / "pinned"
        (qt / "bin").mkdir(parents=True)
        for name in windows.PROBE_RUNTIME:
            (qt / "bin" / name).write_bytes(f"pinned {name}".encode())
        windows.stage_probe_runtime(build, qt)
        self.assertEqual(
            {path.name for path in build.iterdir()},
            {*(path.name for path in executables), *windows.PROBE_RUNTIME},
        )
        for name in windows.PROBE_RUNTIME:
            self.assertEqual((build / name).read_bytes(), (qt / "bin" / name).read_bytes())
        existing = build / windows.PROBE_RUNTIME[-1]
        with self.assertRaisesRegex(ValueError, "Refusing to replace"):
            windows.stage_probe_runtime(build, qt)
        self.assertEqual(existing.read_bytes(), (qt / "bin" / existing.name).read_bytes())
        fresh = root / "fresh"
        fresh.mkdir()
        (qt / "bin" / windows.PROBE_RUNTIME[-1]).unlink()
        with self.assertRaisesRegex(ValueError, "Missing pinned RHI probe runtime"):
            windows.stage_probe_runtime(fresh, qt, [])
        self.assertEqual(list(fresh.iterdir()), [])
        missing = build / f"{lane.PROBE}.exe"
        missing.unlink()
        with self.assertRaisesRegex(ValueError, "executable"):
            windows.stage_probe_runtime(build, qt)
        missing.touch()


class LinuxLaneTests(unittest.TestCase):
    def test_package_rules_allow_no_second_qt_sdk(self):
        for package in ("libvtk9-dev", "libvtk9.5", "mesa-vulkan-drivers", "vulkan-tools"):
            self.assertIn(package, linux.APT_PACKAGES)
        # The draw core test compiles against the Vulkan headers.
        self.assertIn("libvulkan-dev", linux.APT_PACKAGES)
        for package in linux.FORBIDDEN_QT_SDK_PACKAGES:
            self.assertNotIn(package, linux.APT_PACKAGES)
            with self.assertRaisesRegex(ValueError, package):
                linux.check_no_second_qt_sdk(
                    lambda name: "install ok installed" if name == package else "")
        # libvtk9-dev always brings libvtk9.5-qt; a removed package is not installed.
        linux.check_no_second_qt_sdk(
            lambda name: "install ok installed" if name == "libvtk9.5-qt" else "")
        linux.check_no_second_qt_sdk(lambda name: "deinstall ok config-files")
        self.assertEqual(len(linux.QT_ARCHIVES), 3)
        for _, _, digest in linux.QT_ARCHIVES:
            self.assertRegex(digest, r"^[0-9a-f]{64}$")

    def test_programs_load_only_the_pinned_qt(self):
        kit = Path("/work/qt/lib")
        core = "\tlibQt6Core.so.6 => /work/qt/lib/libQt6Core.so.6 (0x00007f0000000000)\n"
        libc = ("\tlinux-vdso.so.1 (0x00007ffd00000000)\n"
                "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x00007f0000000000)\n"
                "\t/lib64/ld-linux-x86-64.so.2 (0x00007f0000000000)\n")
        self.assertEqual(linux.verify_loaded_qt("probe", core + libc, kit), 1)
        self.assertEqual(linux.verify_loaded_qt("tool", libc, kit), 0)
        for bad in (
            "\tlibQt6Gui.so.6 => /lib/x86_64-linux-gnu/libQt6Gui.so.6 (0x00007f0000000000)\n",
            "\tlibvtkGUISupportQt-9.5.so.1 => /lib/x86_64-linux-gnu/libvtkGUISupportQt-9.5.so.1 (0x0)\n",
        ):
            with self.assertRaisesRegex(ValueError, "outside the pinned kit"):
                linux.verify_loaded_qt("probe", core + bad + libc, kit)
        for bad in ("", core + "\tlibQt6Gui.so.6 => not found\n"):
            with self.assertRaisesRegex(ValueError, "cannot resolve"):
                linux.verify_loaded_qt("probe", bad, kit)


class WorkflowTests(unittest.TestCase):
    CACHE_PREFIX = (
        "ge-win-rhi-sccache-v1-${{ runner.os }}-"
        "${{ hashFiles('trusted/.github/scripts/check-windows-rhi.py', "
        "'trusted/.github/scripts/compiler_cache.py', "
        "'trusted/.github/scripts/windows-qt-vtk-explicit.txt') }}-"
    )

    def test_windows_yaml_uses_new_lane_and_records_run_timings(self):
        text = (HERE.parent / "workflows" / "ge-v2-qt-vtk-windows.yml").read_text(encoding="utf-8")
        self.assertIn("check-windows-rhi.py", text)
        self.assertIn("check-windows-qt-vtk.ps1 -Stage install", text)
        self.assertIn("51224441861", text)
        self.assertIn("15m04s", text)
        self.assertIn("CMAKE_BUILD_PARALLEL_LEVEL: 4", text)
        self.assertIn("--sccache-dir", text)
        self.assertIn("actions/cache/restore@", text)
        self.assertIn("continue-on-error: true", text)
        self.assertIn("GE_CACHE_RESTORE_OUTCOME: ${{ steps.cache.outcome }}", text)
        self.assertIn('if not "%GE_CACHE_RESTORE_OUTCOME%"=="success"', text)
        self.assertIn(self.CACHE_PREFIX + "${{ inputs.tested-base }}", text)
        self.assertNotIn("actions/cache/save@", text)
        for forbidden in ("check-qt-vtk.py", "-Stage probe", "glxinfo", "--map-probe-window"):
            self.assertNotIn(forbidden, text)
        self.assertNotIn("InstalledMeshProjectionConsumer", text)

    def test_headless_yaml_uses_four_way_parallelism(self):
        text = (HERE.parent / "workflows" / "ge-v2-headless.yml").read_text(encoding="utf-8")
        self.assertIn("CMAKE_BUILD_PARALLEL_LEVEL: 4", text)

    def test_main_cache_warm_workflow_is_trusted_main_only_and_matches_cache_key(self):
        text = (HERE.parent / "workflows" / "main-cache-warm.yml").read_text(encoding="utf-8")
        triggers = text.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
        self.assertEqual(re.findall(r"(?m)^  (\w+):", triggers), ["workflow_dispatch", "schedule"])
        self.assertEqual(re.findall(r"cron: '([^']+)'", triggers), ["7 3 * * *"])
        self.assertIn("timezone: 'Asia/Seoul'", triggers)
        self.assertIn("github.repository == 'Minu-Park/GraphicsEngine'", text)
        self.assertIn("github.ref == 'refs/heads/main'", text)
        self.assertIn("toJSON(github.event.repository.private) == 'false'", text)
        self.assertIn("permissions:\n  contents: read", text)
        self.assertNotIn(": write", text)
        self.assertIn("persist-credentials: false", text)
        self.assertIn("path: candidate", text)
        self.assertIn("--warm-cache-only", text)
        self.assertIn("--main-sha \"%GITHUB_SHA%\"", text)
        self.assertIn("actions/cache/restore@", text)
        self.assertIn("actions/cache/save@", text)
        self.assertIn("GE_CACHE_RESTORE_OUTCOME: ${{ steps.cache.outcome }}", text)
        self.assertIn(self.CACHE_PREFIX + "${{ github.sha }}", text)
        self.assertIn("CMAKE_BUILD_PARALLEL_LEVEL: 4", text)


if __name__ == "__main__":
    unittest.main()
