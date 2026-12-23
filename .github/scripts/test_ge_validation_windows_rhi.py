"""Offline checks for the Windows RHI proof reader."""

import importlib.util
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("check-windows-rhi.py")
SPEC = importlib.util.spec_from_file_location("check_windows_rhi", SCRIPT)
rhi = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(rhi)


class WindowsRhiProofTests(unittest.TestCase):
    xml = "<testsuites><testsuite>" + "".join(
        f'<testcase name="{name}"/>' for name in rhi.TESTS) + "</testsuite></testsuites>"

    @classmethod
    def texts(cls):
        reports = {}
        for name, (test_class, identity, witnesses) in rhi.TESTS.items():
            row = f"{test_class}::firstRow()"
            reports[name] = "\n".join((
                "Config: Using QtTest library 6.12.0, Qt 6.12.0 (x86_64)",
                f"QINFO  : {row} {identity}",
                f"QDEBUG : {row} qt.rhi.general: Adapter 0: 'Microsoft Basic Render Driver' "
                "(vendor 0x1414 device 0x8C flags 0x2)",
                f"QDEBUG : {row} qt.rhi.general:   using this adapter",
                *(f"PASS   : {test_class}::{witness}" for witness in witnesses),
                f"Totals: {len(witnesses) + 2} passed, 0 failed, 0 skipped, 0 blacklisted, 3000ms",
            ))
        return reports

    def assert_each_report_refused(self, error, change):
        for name in rhi.TESTS:
            texts = self.texts()
            changed = change(texts[name])
            self.assertNotEqual(changed, texts[name])
            with self.subTest(test=name), self.assertRaisesRegex(ValueError, error):
                rhi.verify_report(self.xml, {**texts, name: changed})

    def test_exact_pass_with_selected_software_adapter(self):
        self.assertEqual(rhi.verify_report(self.xml, self.texts()), "Microsoft Basic Render Driver")

    def test_reject_missing_failed_skipped_or_other_ctest(self):
        for name in rhi.TESTS:
            case = f'<testcase name="{name}"/>'
            for result in ("<failure/>", "<skipped/>", "<error/>"):
                with self.subTest(test=name, result=result), self.assertRaisesRegex(ValueError, "CTest"):
                    rhi.verify_report(self.xml.replace(case, case.replace("/>", f">{result}</testcase>")),
                                      self.texts())
            for replacement in ("", case * 2, case.replace(name, "OtherProbe")):
                with self.subTest(test=name, replacement=replacement), self.assertRaisesRegex(ValueError, "CTest"):
                    rhi.verify_report(self.xml.replace(case, replacement), self.texts())

    def test_reject_wrong_qt_or_renderer(self):
        self.assert_each_report_refused("identity", lambda text: text.replace("Qt 6.12.0", "Qt 6.11.3"))
        self.assert_each_report_refused(
            "identity", lambda text: text.replace("QtTest library 6.12.0", "QtTest library 6.11.3"))
        self.assert_each_report_refused(
            "identity", lambda text: text.replace("process: RHI", "process: VTK").replace(
                "backend D3D11", "backend Vulkan"))

    def test_reject_missing_witness_and_nonzero_qtest_skips(self):
        self.assert_each_report_refused("witness", lambda text: text.replace("PASS   :", "XPASS  :", 1))
        self.assert_each_report_refused("fewer rows", lambda text: text.replace("0 skipped", "1 skipped"))

    def test_reject_enumerated_only_software_or_other_selected_adapter(self):
        self.assert_each_report_refused("WARP", lambda text: text.replace("using this adapter", "not selected"))
        self.assert_each_report_refused("WARP", lambda text: text.replace("flags 0x2", "flags 0x0"))
        self.assert_each_report_refused("WARP", lambda text: text.replace("vendor 0x1414", "vendor 0x10DE"))
        self.assert_each_report_refused(
            "WARP", lambda text: text + "\nQDEBUG: qt.rhi.general: using this adapter\n")


class WindowsRhiRuntimeTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.build = root / "build"
        self.build.mkdir()
        self.executables = [self.build / f"{name}.exe" for name in rhi.TESTS]
        for executable in self.executables:
            executable.touch()
        self.qt = root / "pinned"
        (self.qt / "bin").mkdir(parents=True)
        for name in rhi.PROBE_RUNTIME:
            (self.qt / "bin" / name).write_bytes(f"pinned {name}".encode())

    def test_only_exact_pinned_runtime_is_copied_next_to_probe(self):
        legacy = self.qt / "legacy"
        legacy.mkdir()
        (legacy / "Qt6Core.dll").write_bytes(b"legacy Qt")
        (self.qt / "bin" / "unrelated.dll").touch()
        rhi.stage_probe_runtime(self.build, self.qt)
        self.assertEqual({p.name for p in self.build.iterdir()},
                         {*(p.name for p in self.executables), *rhi.PROBE_RUNTIME})
        for name in rhi.PROBE_RUNTIME:
            self.assertEqual((self.build / name).read_bytes(), (self.qt / "bin" / name).read_bytes())
        self.assertEqual((legacy / "Qt6Core.dll").read_bytes(), b"legacy Qt")

    def test_failed_preflight_does_not_copy_a_partial_runtime(self):
        missing = self.qt / "bin" / rhi.PROBE_RUNTIME[-1]
        missing.unlink()
        with self.assertRaisesRegex(ValueError, "Missing pinned RHI probe runtime"):
            rhi.stage_probe_runtime(self.build, self.qt)
        self.assertEqual(set(self.build.iterdir()), set(self.executables))

    def test_every_test_executable_is_required(self):
        for executable in self.executables:
            executable.unlink()
            with self.subTest(executable=executable.name), self.assertRaisesRegex(ValueError, "executable"):
                rhi.stage_probe_runtime(self.build, self.qt)
            executable.touch()

    def test_existing_dll_is_not_overwritten(self):
        existing = self.build / rhi.PROBE_RUNTIME[-1]
        shutil.copyfile(self.qt / "bin" / existing.name, existing)
        with self.assertRaisesRegex(ValueError, "Refusing to replace"):
            rhi.stage_probe_runtime(self.build, self.qt)
        self.assertEqual({p.name for p in self.build.iterdir()}, {*(p.name for p in self.executables), existing.name})


class WindowsRhiTreeTests(unittest.TestCase):
    def test_only_clean_checkout_of_admitted_parents_and_tree_passes(self):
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

            rhi.verify_tree(source, base, head, tree)
            for expected in ((head, base, tree), (base, head, git("rev-parse", f"{base}^{{tree}}"))):
                with self.subTest(expected=expected), self.assertRaisesRegex(ValueError, "exact"):
                    rhi.verify_tree(source, *expected)
            fixture.write_text("not the admitted file\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "clean"):
                rhi.verify_tree(source, base, head, tree)


class WindowsRhiRegistryAndWorkbenchTests(unittest.TestCase):
    def test_registry_requires_native_probe_label_and_excludes_it_from_offscreen(self):
        tests = [{"name": name} for name in rhi.EXPECTED if name != rhi.PROBE]
        tests.append({"name": rhi.PROBE, "properties": [{"name": "LABELS", "value": ["native-display"]}]})
        tests.append({"name": "NewFeatureTests"})
        registered = rhi.check_registry({"tests": tests})
        self.assertNotIn(rhi.PROBE, registered)
        self.assertIn("NewFeatureTests", registered)
        tests[-2]["properties"] = []
        with self.assertRaisesRegex(ValueError, "native-display"):
            rhi.check_registry({"tests": tests})

    def test_surface_appearance_witness_cannot_be_skipped_or_missing(self):
        with tempfile.TemporaryDirectory() as directory:
            reports = Path(directory)
            (reports / "GraphicsRhiDrawCoreTests.txt").write_text(
                "PASS   : GraphicsRhiDrawCoreTests::surfaceAppearance()\n")
            rhi.check_witnesses(reports, {"GraphicsRhiDrawCoreTests": ("surfaceAppearance",)})
            (reports / "GraphicsRhiDrawCoreTests.txt").write_text(
                "SKIP   : GraphicsRhiDrawCoreTests::surfaceAppearance() line polygons\n")
            with self.assertRaisesRegex(ValueError, "witness"):
                rhi.check_witnesses(reports, {"GraphicsRhiDrawCoreTests": ("surfaceAppearance",)})
            (reports / "GraphicsRhiDrawCoreTests.txt").write_text("PASS   : Other::surfaceAppearance()\n")
            with self.assertRaisesRegex(ValueError, "witness"):
                rhi.check_witnesses(reports, {"GraphicsRhiDrawCoreTests": ("surfaceAppearance",)})

    def test_workbench_surface_output_requires_explicit_warp_adapter(self):
        log = "\n".join((
            "qt.rhi.general: Adapter 0: 'Microsoft Basic Render Driver' "
            "(vendor 0x1414 device 0x8C flags 0x2)",
            "qt.rhi.general:   using this adapter",
        ))
        self.assertEqual(rhi.verify_warp(log, "Workbench"), {"Microsoft Basic Render Driver"})
        for bad in (log.replace("vendor 0x1414", "vendor 0x10DE"),
                    log.replace("flags 0x2", "flags 0x0"),
                    log.replace("using this adapter", "not selected"),
                    log + "\nqt.rhi.general: using this adapter\n"):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "WARP"):
                rhi.verify_warp(bad, "Workbench")


if __name__ == "__main__":
    unittest.main()
