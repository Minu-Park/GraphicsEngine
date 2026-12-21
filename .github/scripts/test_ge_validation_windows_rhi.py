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
    xml = '<testsuites><testsuite><testcase name="GeNativeViewerValueProbe"/></testsuite></testsuites>'

    @classmethod
    def report(cls):
        return "\n".join((
            "Config: Using QtTest library 6.12.0, Qt 6.12.0 (x86_64)",
            "QINFO  : ExperimentalNativeViewerValueProbe::startupSelectorPinsOneProductBackend() "
            "One actual Viewer backend for this process: RHI",
            "QDEBUG : ExperimentalNativeViewerValueProbe::startupSelectorPinsOneProductBackend() "
            "qt.rhi.general: Adapter 0: 'Microsoft Basic Render Driver' (vendor 0x1414 device 0x8C flags 0x2)",
            "QDEBUG : ExperimentalNativeViewerValueProbe::startupSelectorPinsOneProductBackend() "
            "qt.rhi.general:   using this adapter",
            *("PASS   : ExperimentalNativeViewerValueProbe::" + row for row in rhi.REQUIRED_WITNESSES),
            "Totals: 16 passed, 0 failed, 0 skipped, 0 blacklisted, 3000ms",
        ))

    def test_exact_pass_with_selected_software_adapter(self):
        self.assertEqual(rhi.verify_report(self.xml, self.report()), "Microsoft Basic Render Driver")

    def test_reject_missing_failed_skipped_or_other_ctest(self):
        for result in ("<failure/>", "<skipped/>", "<error/>"):
            with self.subTest(result=result):
                with self.assertRaisesRegex(ValueError, "CTest"):
                    rhi.verify_report(self.xml.replace("/>", f">{result}</testcase>"), self.report())
        with self.assertRaisesRegex(ValueError, "CTest"):
            rhi.verify_report(self.xml.replace(rhi.TEST, "OtherProbe"), self.report())

    def test_reject_wrong_qt_or_viewer_backend(self):
        for original, replacement in (
            ("Qt 6.12.0", "Qt 6.11.3"),
            ("QtTest library 6.12.0", "QtTest library 6.11.3"),
            ("process: RHI", "process: VTK"),
        ):
            with self.subTest(replacement=replacement):
                with self.assertRaisesRegex(ValueError, "identity"):
                    rhi.verify_report(self.xml, self.report().replace(original, replacement))

    def test_reject_missing_witness_and_nonzero_qtest_skips(self):
        with self.assertRaisesRegex(ValueError, "perspectiveDolly"):
            rhi.verify_report(self.xml, self.report().replace("perspectiveDolly", "missingDolly"))
        with self.assertRaisesRegex(ValueError, "fewer rows"):
            rhi.verify_report(self.xml, self.report().replace("0 skipped", "1 skipped"))

    def test_reject_enumerated_only_software_or_other_selected_adapter(self):
        with self.assertRaisesRegex(ValueError, "WARP"):
            rhi.verify_report(self.xml, self.report().replace("using this adapter", "not selected"))
        for original, replacement in (("flags 0x2", "flags 0x0"), ("vendor 0x1414", "vendor 0x10DE")):
            with self.subTest(replacement=replacement):
                with self.assertRaisesRegex(ValueError, "WARP"):
                    rhi.verify_report(self.xml, self.report().replace(original, replacement))
        with self.assertRaisesRegex(ValueError, "WARP"):
            rhi.verify_report(self.xml, self.report() + "\nQDEBUG: qt.rhi.general: using this adapter\n")


class WindowsRhiRuntimeTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.build = root / "build"
        self.build.mkdir()
        self.executable = self.build / f"{rhi.TEST}.exe"
        self.executable.touch()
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
                         {self.executable.name, *rhi.PROBE_RUNTIME})
        for name in rhi.PROBE_RUNTIME:
            self.assertEqual((self.build / name).read_bytes(), (self.qt / "bin" / name).read_bytes())
        self.assertEqual((legacy / "Qt6Core.dll").read_bytes(), b"legacy Qt")

    def test_failed_preflight_does_not_copy_a_partial_runtime(self):
        missing = self.qt / "bin" / rhi.PROBE_RUNTIME[-1]
        missing.unlink()
        with self.assertRaisesRegex(ValueError, "Missing pinned RHI probe runtime"):
            rhi.stage_probe_runtime(self.build, self.qt)
        self.assertEqual(list(self.build.iterdir()), [self.executable])

    def test_existing_dll_is_not_overwritten(self):
        existing = self.build / rhi.PROBE_RUNTIME[-1]
        shutil.copyfile(self.qt / "bin" / existing.name, existing)
        with self.assertRaisesRegex(ValueError, "Refusing to replace"):
            rhi.stage_probe_runtime(self.build, self.qt)
        self.assertEqual({p.name for p in self.build.iterdir()}, {self.executable.name, existing.name})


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


if __name__ == "__main__":
    unittest.main()
