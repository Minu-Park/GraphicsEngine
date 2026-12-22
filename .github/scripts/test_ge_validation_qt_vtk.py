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


if __name__ == "__main__":
    unittest.main()
