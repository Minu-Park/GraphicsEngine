"""Exercise the path selector and the production verdict shell on a hosted runner."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch

from ge_documentation_policy import check_markdown
from ge_validation_plan import classify, plan

BASE = "a" * 40
HEAD = "b" * 40
PLANNER = Path(__file__).with_name("ge_validation_plan.py").resolve()
WORKFLOW = Path(__file__).resolve().parent.parent / "workflows" / "ge-validation.yml"


def raw(path, status=b"M", old_mode=b"100644", new_mode=b"100644"):
    return b":" + b" ".join([old_mode, new_mode, b"abc1234", b"bcd1234", status]) + b"\0" + path + b"\0"


class ScopeTests(unittest.TestCase):
    def test_only_known_regular_markdown_is_docs(self):
        self.assertEqual(classify(raw(b"README.md") + raw(b"docs/a/Guide.md", b"A", b"000000")), "docs")

    def test_other_changes_are_full(self):
        for diff in (
            b"", b"malformed\0", raw(b"docs/a.md")[:-1], raw(b"src/a.md"),
            raw(b"docs/AGENTS.md"), raw(b"docs/data.json"), raw(b"AGENTS.md"),
            raw(b".github/workflows/ge-validation.yml"), raw(b"tools/git/push.py"),
            raw(b"docs/a.md", b"D", new_mode=b"000000"),
            raw(b"docs/a.md", b"T", new_mode=b"120000"), raw(b"docs/a.md", new_mode=b"100755"),
            raw(b"docs/a.md") + raw(b"new/unmapped.path"),
        ):
            with self.subTest(diff=diff):
                self.assertEqual(classify(diff), "full")

    def test_missing_comparison_loads_all_lanes(self):
        with patch("ge_validation_plan.git", side_effect=[HEAD.encode(), subprocess.CalledProcessError(1, ["git"])]):
            self.assertEqual(plan(BASE, HEAD)[0], "full")

    def test_wrong_or_invalid_checkout_is_not_validation(self):
        with patch("ge_validation_plan.git", return_value=BASE.encode()):
            with self.assertRaises(ValueError):
                plan(BASE, HEAD)
        with patch("ge_validation_plan.git", side_effect=AssertionError("must not invoke Git")):
            with self.assertRaises(ValueError):
                plan("--not-a-sha", HEAD)

    def test_real_git_cli_binds_revisions_and_keeps_rename_full(self):
        def run(*args):
            return subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True).stdout.strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            run("init", "--quiet")
            run("config", "user.name", "Test")
            run("config", "user.email", "test@example.invalid")
            (repo / "src").mkdir()
            (repo / "docs").mkdir()
            (repo / "src" / "doc.md").write_text("not under docs in the base\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "base")
            base = run("rev-parse", "HEAD")
            run("mv", "src/doc.md", "docs/doc.md")
            run("commit", "--quiet", "-m", "rename")
            head = run("rev-parse", "HEAD")
            def run_planner(want_scope, event_base, event_head):
                output = repo / "output"
                output.write_text("")
                result = subprocess.run(
                    [sys.executable, "-B", str(PLANNER)], cwd=repo,
                    env={**os.environ, "GE_VALIDATION_BASE": event_base.decode(),
                         "GE_VALIDATION_HEAD": event_head.decode(), "GITHUB_OUTPUT": str(output)},
                    capture_output=True, text=True,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(
                    output.read_text().splitlines(),
                    [f"scope={want_scope}", f"head_sha={event_head.decode()}", f"base_sha={event_base.decode()}"],
                )

            run_planner("full", base, head)
            (repo / "docs" / "doc.md").write_text("under docs in both revisions now\n")
            run("add", "docs/doc.md")
            run("commit", "--quiet", "-m", "edit doc")
            next_head = run("rev-parse", "HEAD")
            run_planner("docs", head, next_head)
            run_planner("full", BASE.encode(), next_head)

            (repo / "docs" / "doc.md").write_text("[untracked link](target.md)\n")
            (repo / "docs" / "target.md").write_text("Not in tested commit.\n")
            run("add", "docs/doc.md")
            run("commit", "--quiet", "-m", "broken docs")
            broken_head = run("rev-parse", "HEAD")
            (repo / "output").write_text("")
            result = subprocess.run(
                [sys.executable, "-B", str(PLANNER)], cwd=repo,
                env={**os.environ, "GE_VALIDATION_BASE": next_head.decode(),
                     "GE_VALIDATION_HEAD": broken_head.decode(), "GITHUB_OUTPUT": str(repo / "output")},
                capture_output=True, text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("missing tracked link target", result.stderr)
            self.assertEqual((repo / "output").read_text(), "")


class DocumentationTests(unittest.TestCase):
    def test_valid_local_links_and_examples(self):
        links = b"""[guide](Other.md#title)
[spaced](<Sub Dir/file.md>)
[guide][guide-ref]
[guide-ref]: ../README.md "README"
[external](https://example.invalid/no-network)
[anchor](#inside)
`[example](ignore-inline.md)`
```markdown
[example](ignore-fenced.md)
""" + b"<" * 7 + b" example content\n```\n"
        targets = {"docs/Other.md", "docs/Sub Dir/file.md", "README.md"}
        check_markdown("docs/Guide.md", links, targets.__contains__)

    def test_broken_or_invalid_docs_rejected(self):
        for data, reason in (
            (b"[missing](Missing.md)\n", "missing tracked"),
            (b"[outside](../../outside.md)\n", "escapes repository"),
            (b"[outside](..%2f..%2foutside.md)\n", "escapes repository"),
            (b"not utf-8\xff\n", "not UTF-8"),
            (b"contains\0nul\n", "contains a NUL"),
            (b"<<<<<<< HEAD\n", "unresolved merge conflict"),
            (b"no newline", "without a newline"),
        ):
            with self.subTest(data=data):
                with self.assertRaisesRegex(ValueError, reason):
                    check_markdown("docs/Guide.md", data, lambda _: False)


class VerdictTests(unittest.TestCase):
    def verdict(self, **overrides):
        workflow = WORKFLOW.read_text(encoding="utf-8")
        block = workflow.split("- name: Require all planned validation lanes", 1)[1]
        shell = textwrap.dedent(block.split("        run: |\n", 1)[1])
        env = {
            **os.environ, "PLAN_RESULT": "success", "PLAN_SCOPE": "full",
            "EXPECTED_HEAD": HEAD, "TESTED_HEAD": HEAD,
            "EXPECTED_BASE": BASE, "TESTED_BASE": BASE,
            "HEADLESS": "success", "LINUX_QT_VTK": "success", "WINDOWS_QT_VTK": "success",
            **overrides,
        }
        return subprocess.run(["bash", "-e", "-o", "pipefail", "-c", shell],
                              env=env, capture_output=True, text=True)

    def test_run_name_binds_pr_number_and_base(self):
        binding = "run-name: 'GE PR #${{ github.event.pull_request.number }} base ${{ github.event.pull_request.base.sha }}'"
        self.assertIn(binding, WORKFLOW.read_text(encoding="utf-8").splitlines())

    def test_scope_result_pairs(self):
        r = self.verdict()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = self.verdict(PLAN_SCOPE="docs", HEADLESS="skipped", LINUX_QT_VTK="skipped", WINDOWS_QT_VTK="skipped")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_gate_refuses_incomplete_or_untrusted_evidence(self):
        for override in (
            {"PLAN_RESULT": "skipped"}, {"PLAN_SCOPE": ""}, {"TESTED_HEAD": BASE},
            {"TESTED_BASE": HEAD}, {"EXPECTED_BASE": "c" * 40}, {"TESTED_HEAD": ""}, {"TESTED_BASE": ""},
            {"PLAN_SCOPE": "docs"}, {"HEADLESS": "skipped"}, {"LINUX_QT_VTK": "cancelled"},
            {"WINDOWS_QT_VTK": "failure"}, {"WINDOWS_QT_VTK": ""}, {"WINDOWS_QT_VTK": "neutral"},
        ):
            with self.subTest(override=override):
                self.assertNotEqual(self.verdict(**override).returncode, 0)


if __name__ == "__main__":
    unittest.main()
