"""Ordinary copied-report fixtures; no CTest process or native test is run."""

from contextlib import redirect_stdout
import io
from pathlib import Path
import tempfile
import unittest

from test_ge_rhi_lanes import windows


class FailureReportCopyTests(unittest.TestCase):
    def test_reported_qtest_and_ctest_files_are_visible(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            temporary = build / "Testing" / "Temporary"
            temporary.mkdir(parents=True)
            qtest = build / "Testing" / "QtTest"
            qtest.mkdir()
            report = build / "ctest.xml"
            report.write_text(
                '<testsuite><testcase name="FrameTest"><failure/></testcase>'
                '<testcase name="OtherTest"/></testsuite>',
                encoding="utf-8",
            )
            (temporary / "LastTest.log").write_text("Normal fixture CTest report", encoding="utf-8")
            (temporary / "LastTestsFailed.log").write_text("42:FrameTest", encoding="utf-8")
            (qtest / "FrameTest.txt").write_text("Normal fixture QtTest row report", encoding="utf-8")
            (qtest / "OtherTest.txt").write_text("Unrelated passing report", encoding="utf-8")
            output = io.StringIO()
            with redirect_stdout(output):
                windows.report_ctest_failure(build, report, ["FrameTest", "OtherTest"])
            text = output.getvalue()
            self.assertIn("CTest JUnit", text)
            self.assertIn("Normal fixture CTest report", text)
            self.assertIn("42:FrameTest", text)
            self.assertIn("QtTest FrameTest", text)
            self.assertIn("Normal fixture QtTest row report", text)
            self.assertNotIn("Unrelated passing report", text)

    def test_ctest_list_identifies_existing_qtest_when_junit_is_unavailable(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            temporary = build / "Testing" / "Temporary"
            temporary.mkdir(parents=True)
            qtest = build / "Testing" / "QtTest"
            qtest.mkdir()
            (temporary / "LastTestsFailed.log").write_text("42:FrameTest", encoding="utf-8")
            (qtest / "FrameTest.txt").write_text("Ordinary QtTest text", encoding="utf-8")
            output = io.StringIO()
            with redirect_stdout(output):
                windows.report_ctest_failure(build, build / "ctest.xml", ["FrameTest"])
            text = output.getvalue()
            self.assertIn("[report unavailable]", text)
            self.assertIn("QtTest FrameTest", text)
            self.assertIn("Ordinary QtTest text", text)

    def test_long_report_retains_start_and_end_with_explicit_bound(self):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "report.txt"
            report.write_text(
                "First ordinary row\n" + "x" * windows.DIAGNOSTIC_BYTES + "\nLast ordinary row",
                encoding="utf-8",
            )
            text, truncated = windows.read_diagnostic(report)
            self.assertTrue(truncated)
            self.assertIn("First ordinary row", text)
            self.assertIn("Last ordinary row", text)
            self.assertIn("[report truncated]", text)
            self.assertLessEqual(len(text), windows.DIAGNOSTIC_BYTES + 64)


if __name__ == "__main__":
    unittest.main()
