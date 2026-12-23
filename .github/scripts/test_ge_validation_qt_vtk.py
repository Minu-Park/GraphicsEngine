"""Offline checks for the Qt/VTK test registration and result rules."""

import contextlib
import importlib.util
import io
from pathlib import Path
import unittest
import xml.etree.ElementTree as ET

SCRIPT = Path(__file__).with_name("check-qt-vtk.py")
SPEC = importlib.util.spec_from_file_location("check_qt_vtk", SCRIPT)
lane = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lane)


def cases(names, child=""):
    return [ET.fromstring(f'<testcase name="{name}">{child}</testcase>') for name in names]


class RegistrationTests(unittest.TestCase):
    def register(self, names):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            lane.check_registration(names)
        return output.getvalue()

    def test_required_list_is_accepted_silently(self):
        self.assertEqual(self.register(list(lane.EXPECTED)), "")

    def test_new_test_is_accepted_and_named(self):
        self.assertIn("NewFeatureTests", self.register([*lane.EXPECTED, "NewFeatureTests"]))

    def test_missing_renamed_or_duplicate_test_is_refused(self):
        required = list(lane.EXPECTED)
        for names, found in (
            (required[1:], required[0]),
            ([*required[1:], "Renamed" + required[0]], required[0]),
            ([*required, required[0]], "duplicates"),
            ([], "missing"),
        ):
            with self.subTest(found=found, count=len(names)):
                with self.assertRaisesRegex(SystemExit, found):
                    self.register(names)


class ResultTests(unittest.TestCase):
    registered = [*lane.EXPECTED, "NewFeatureTests"]

    def test_every_registered_test_passed_once(self):
        lane.check_results(cases(self.registered), self.registered)

    def test_new_test_without_a_result_is_refused(self):
        with self.assertRaisesRegex(SystemExit, "NewFeatureTests"):
            lane.check_results(cases(lane.EXPECTED), self.registered)

    def test_unexpected_or_repeated_result_is_refused(self):
        for extra in ("UnregisteredTests", "NewFeatureTests"):
            with self.subTest(extra=extra):
                with self.assertRaises(SystemExit):
                    lane.check_results(cases([*self.registered, extra]), self.registered)

    def test_new_or_listed_test_that_did_not_pass_is_refused(self):
        for name in ("NewFeatureTests", lane.EXPECTED[0]):
            others = [other for other in self.registered if other != name]
            for result in ("<failure/>", "<error/>", "<skipped/>"):
                with self.subTest(name=name, result=result):
                    with self.assertRaisesRegex(SystemExit, name):
                        lane.check_results(cases(others) + cases([name], result), self.registered)


class RegistryTests(unittest.TestCase):
    def registry(self, native=True):
        tests = [{"name": name} for name in lane.EXPECTED if name != "GeNativeViewerValueProbe"]
        tests.append({
            "name": "GeNativeViewerValueProbe",
            "properties": [{"name": "LABELS", "value": ["native-display"]}] if native else [],
        })
        tests.append({"name": "NewFeatureTests"})
        return {"tests": tests}

    def test_native_display_probe_is_required_and_excluded_from_offscreen_run(self):
        offscreen = lane.check_registry(self.registry())
        self.assertNotIn("GeNativeViewerValueProbe", offscreen)
        self.assertIn("NewFeatureTests", offscreen)
        with self.assertRaisesRegex(SystemExit, "native-display"):
            lane.check_registry(self.registry(native=False))


class RhiLogTests(unittest.TestCase):
    witnesses = ("surfaceAppearance()",)

    def text(self, adapter="llvmpipe (LLVM 20, 256 bits)", totals="3 passed, 0 failed, 0 skipped"):
        return "\n".join((
            "Config: Using QtTest library 6.12.0, Qt 6.12.0 (x86_64)",
            "QINFO  : GraphicsRhiDrawCoreTests::initTestCase() GraphicsRhiDrawCoreTests backend Vulkan",
            f"QDEBUG : GraphicsRhiDrawCoreTests::row() qt.rhi.general: Adapter 0: '{adapter}' "
            "(vendor 0x10005 device 0x0 flags 0x0)",
            "QDEBUG : GraphicsRhiDrawCoreTests::row() qt.rhi.general:   using this adapter",
            "PASS   : GraphicsRhiDrawCoreTests::surfaceAppearance()",
            f"Totals: {totals}, 0 blacklisted, 3000ms",
        ))

    def verify(self, text):
        return lane.verify_rhi_log(
            "GraphicsRhiDrawCoreTests", text, test_class="GraphicsRhiDrawCoreTests",
            identity="GraphicsRhiDrawCoreTests backend Vulkan",
            witnesses=self.witnesses, adapter="lavapipe")

    def test_accepts_lavapipe_and_rejects_bad_logs(self):
        self.assertEqual(self.verify(self.text()), {"llvmpipe (LLVM 20, 256 bits)"})
        for bad, error in (
            (self.text(adapter="AMD Radeon"), "lavapipe"),
            (self.text().replace("using this adapter", "not selected"), "selected RHI adapter"),
            (self.text().replace("PASS   :", "SKIP   :"), "witness"),
            (self.text(totals="2 passed, 0 failed, 1 skipped"), "fewer rows"),
            (self.text().replace("Qt 6.12.0", "Qt 6.11.3"), "identity"),
        ):
            with self.subTest(bad=bad), self.assertRaisesRegex(SystemExit, error):
                self.verify(bad)


class WorkflowContractTests(unittest.TestCase):
    def test_linux_and_windows_lanes_use_pinned_rhi_scripts(self):
        root = Path(__file__).resolve().parent.parent / "workflows"
        linux = (root / "ge-v2-qt-vtk.yml").read_text(encoding="utf-8")
        windows = (root / "ge-v2-qt-vtk-windows.yml").read_text(encoding="utf-8")
        self.assertIn("python3 -B .github/scripts/check-qt-vtk.py", linux)
        self.assertIn("libvtk9-dev libvtk9.5", linux)
        self.assertNotIn("libvtk9-qt-dev ", linux.split("dpkg-query -W -f")[0])
        self.assertIn("libvtk9-qt-dev", linux)  # explicit clash assertion
        self.assertIn("mesa-vulkan-drivers", linux)
        self.assertIn("check-windows-rhi.py", windows)
        self.assertIn("check-windows-qt-vtk.ps1 -Stage install", windows)
        self.assertIn("MeshProjection", windows)
        self.assertNotIn("check-qt-vtk.py --windows", windows)


if __name__ == "__main__":
    unittest.main()
