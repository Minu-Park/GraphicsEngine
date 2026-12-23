"""Exercise the path selector and the production verdict shell on a hosted runner."""

import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch

from ge_documentation_policy import check_markdown, markdown_anchors
from ge_validation_plan import classify, compare_squash_scope, plan

BASE = "a" * 40
HEAD = "b" * 40
TREE = "c" * 40
RESULT = "d" * 40
PLANNER = Path(__file__).with_name("ge_validation_plan.py").resolve()
WORKFLOW = Path(__file__).resolve().parent.parent / "workflows" / "validation.yml"


def raw(path, status=b"M", old_mode=b"100644", new_mode=b"100644"):
    return b":" + b" ".join([old_mode, new_mode, b"abc1234", b"bcd1234", status]) + b"\0" + path + b"\0"


class ScopeTests(unittest.TestCase):
    def test_only_known_regular_markdown_is_docs(self):
        self.assertEqual(classify(raw(b"README.md") + raw(b"docs/a/Guide.md", b"A", b"000000")), "docs")

    def test_other_changes_are_full(self):
        for diff in (
            b"", b"malformed\0", raw(b"docs/a.md")[:-1], raw(b"src/a.md"),
            raw(b"docs/AGENTS.md"), raw(b"docs/data.json"), raw(b"AGENTS.md"),
            raw(b".github/workflows/validation.yml"), raw(b"tools/git/push.py"),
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

            for prefix in ("```inline```\n", "```html\n<!-- literal\n```\n", "`<!--` inline\n"):
                with self.subTest(prefix=prefix):
                    run("reset", "--hard", next_head.decode())
                    (repo / "docs" / "doc.md").write_text(prefix + "[untracked link](target.md)\n")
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


    def test_inbound_links_on_unchanged_sources_use_the_exact_head(self):
        def run(*args: str) -> str:
            return subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True, text=True).stdout.strip()

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            run("init", "--quiet")
            run("config", "user.name", "Test")
            run("config", "user.email", "test@example.invalid")
            (repo / "README.md").write_text("[part](guide.md#kept-heading)\n")
            (repo / "guide.md").write_text("## Kept heading\n")
            run("add", ".")
            run("commit", "--quiet", "-m", "base")
            base = run("rev-parse", "HEAD")

            for mode, failure in (
                ("heading", "missing Markdown anchor"),
                ("delete", "missing tracked link target"),
                ("rename", "missing tracked link target"),
                ("preserve", None),
            ):
                with self.subTest(mode=mode):
                    run("reset", "--hard", base)
                    if mode == "delete":
                        run("rm", "guide.md")
                    elif mode == "rename":
                        run("mv", "guide.md", "new-guide.md")
                    else:
                        replacement = "## Another heading\n"
                        if mode == "preserve":
                            replacement += '<a name="kept-heading"></a>\n'
                        (repo / "guide.md").write_text(replacement)
                    run("add", "-A")
                    run("commit", "--quiet", "-m", mode)
                    head = run("rev-parse", "HEAD")
                    # A local untracked/dirty repair cannot make the tested commit pass.
                    (repo / "guide.md").write_text("## Kept heading\n")
                    result = subprocess.run(
                        [sys.executable, "-B", str(PLANNER)], cwd=repo,
                        env={**os.environ, "GE_VALIDATION_BASE": base, "GE_VALIDATION_HEAD": head,
                             "GITHUB_OUTPUT": str(repo / "output")},
                        capture_output=True, text=True,
                    )
                    if failure:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("'README.md':1", result.stderr)
                        self.assertIn(failure, result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    (repo / "output").unlink(missing_ok=True)


class DocumentationTests(unittest.TestCase):
    def test_valid_local_links_and_examples(self):
        links = b"""[guide](Other.md#title)
[spaced](<Sub Dir/file.md>)
[guide][guide-ref]
[guide-ref]: ../README.md "README"
[external](https://example.invalid/no-network)
[anchor](#inside)
## Inside
`[example](ignore-inline.md)`
```markdown
[example](ignore-fenced.md)
""" + b"<" * 7 + b" example content\n```\n"
        targets = {"docs/Guide.md", "docs/Other.md", "docs/Sub Dir/file.md", "README.md"}
        check_markdown("docs/Guide.md", links, targets.__contains__,
                       lambda p: markdown_anchors(links) if p == "docs/Guide.md" else {"title"})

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
                    check_markdown("docs/Guide.md", data, lambda _: False, lambda _: set())


    def test_heading_slug_duplicates_formatting_and_explicit_anchors(self):
        source = """# RGB & VTK
## The _engine_  contract
## The _engine_  contract
## Render_Options
## Section 1 <em>point</em>
## Theta Θ
Simple setext
-------------
<a name="stable-contract"></a>
<a id='manual-id'></a>
<a data-id="not-an-anchor" title="id='also-not-an-anchor'"></a>
<!-- <a name="not-rendered"></a> -->
```
# ignored
```
""".encode()
        self.assertEqual(markdown_anchors(source), {
            "rgb--vtk", "the-engine--contract", "the-engine--contract-1", "render_options",
            "section-1-point", "theta-θ", "simple-setext", "stable-contract", "manual-id",
        })

    def test_fragment_targets_are_checked_without_external_or_non_markdown_fragments(self):
        source = (
            b"## Same heading\n"
            b"[same](#same-heading)\n[other](Other.md#repeat-1)\n"
            b"[explicit](Other.md#manual)\n[line](code.py#L50)\n"
            b"[external](https://example.invalid/Other.md#does-not-exist)\n"
        )
        target = b'## Repeat\n## Repeat\n<a id="manual"></a>\n'
        anchors = {
            "docs/Guide.md": markdown_anchors(source),
            "docs/Other.md": markdown_anchors(target),
        }
        tracked = {"docs/Guide.md", "docs/Other.md", "docs/code.py"}.__contains__
        check_markdown("docs/Guide.md", source, tracked, anchors.__getitem__)
        for link in (b"[broken](#bad)\n", b"[old](Other.md#repeat-2)\n"):
            with self.subTest(link=link):
                with self.assertRaisesRegex(ValueError, "missing Markdown anchor"):
                    check_markdown("docs/Guide.md", source + link, tracked, anchors.__getitem__)


    def test_leading_backtick_span_does_not_hide_document_content(self):
        opening = b"  ```inline```\n"
        path = "docs/Guide.md"
        heading = b"## Visible section\n"
        self.assertEqual(markdown_anchors(opening + heading), {"visible-section"})
        for bad, message in (
            (b"[broken](#missing-section)\n", "missing Markdown anchor"),
            (b"[broken](missing.md)\n", "missing tracked link target"),
            (b"<<<<<<< HEAD\n", "unresolved merge conflict"),
        ):
            with self.subTest(bad=bad):
                data = opening + heading + bad
                with self.assertRaisesRegex(ValueError, message):
                    check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))

    def test_real_fences_keep_invalid_closers_as_literal_content(self):
        path = "docs/Guide.md"
        data = (
            "   ````python\n"
            "```\n"               # Shorter than opening fence.
            "~~~\n"               # Wrong fence marker.
            "````text\n"           # Non-whitespace after closing marker.
            "````\u00a0\n"         # Non-ASCII whitespace is not a closing suffix.
            "[ignored](missing.md)\n"
            "## Ignored backtick heading\n"
            "   ````` \t\n"       # Longer same marker, ASCII trailing whitespace.
            "~~~ info`with`ticks\n"  # Tilde opener info may contain backticks.
            "[ignored](missing.md)\n"
            "## Ignored tilde heading\n"
            "~~~\t\n"
            "## Visible heading\n"
            "[visible](#visible-heading)\n"
        ).encode("utf-8")
        self.assertEqual(markdown_anchors(data), {"visible-heading"})
        check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))


    def test_code_comments_are_literal_but_real_multiline_comments_hide_markup(self):
        path = "docs/Guide.md"
        for prefix in (b"```html\n<!-- fenced sample\n```\n", b"`<!--` inline example\n"):
            with self.subTest(prefix=prefix):
                data = prefix + b"## Visible\n[broken](missing.md)\n"
                self.assertEqual(markdown_anchors(data), {"visible"})
                with self.assertRaisesRegex(ValueError, "missing tracked link target"):
                    check_markdown(path, data, lambda item: item == path, lambda _: markdown_anchors(data))

        real = (
            b"<!-- real multiline comment\n"
            b"```html\n## Hidden\n[ignored](missing.md)\n"
            b"-->\n"
            b"## Visible\n"
            b"<!-- inline -->[visible](#visible)\n"
        )
        self.assertEqual(markdown_anchors(real), {"visible"})
        check_markdown(path, real, lambda item: item == path, lambda _: markdown_anchors(real))


def step_shell(name):
    workflow = WORKFLOW.read_text(encoding="utf-8")
    block = workflow.split(f"- name: {name}\n", 1)[1]
    return textwrap.dedent(block.split("        run: |\n", 1)[1].split("\n      - ", 1)[0])


class AdmissionTests(unittest.TestCase):
    def invoke(self, **overrides):
        shell = step_shell("Verify trusted dispatch and exact PR revision")
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            mock = home / "python3"
            mock.write_text('#!/bin/bash\nprintf "%s\n" "$@" > "$ARGUMENTS"\nprintf "%s\n" "$MOCK_OUTPUT"\nexit "$MOCK_EXIT"\n')
            mock.chmod(0o700)
            arguments = home / "arguments"
            output = home / "output"
            env = {
                **os.environ, "PATH": str(home) + os.pathsep + os.environ["PATH"],
                "GITHUB_EVENT_NAME": "workflow_dispatch", "GITHUB_REF": "refs/heads/main",
                "GITHUB_RUN_ATTEMPT": "1",
                "GITHUB_SHA": BASE, "GE_VALIDATION_PR": "35",
                "GE_VALIDATION_HEAD": HEAD, "GE_VALIDATION_BASE": BASE,
                "MOCK_EXIT": "0", "MOCK_OUTPUT": "",
                "ARGUMENTS": str(arguments), "GITHUB_OUTPUT": str(output),
                **overrides,
            }
            result = subprocess.run(["bash", "-e", "-o", "pipefail", "-c", shell],
                                    env=env, capture_output=True, text=True)
            return (result, arguments.read_text().splitlines() if arguments.exists() else [],
                    output.read_text().splitlines() if output.exists() else [])

    def test_validated_pr_binding_emitted_after_trusted_admission(self):
        result, arguments, output = self.invoke()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(arguments, ["-B", "tools/git/validate_pr.py", "35", "--expect-head",
                                     HEAD, "--expect-base", BASE, "--admit"])
        self.assertEqual(output, ["pr=35", f"head={HEAD}", f"base={BASE}"])

    def test_binding_is_not_read_from_helper_stdout(self):
        result, _, output = self.invoke(MOCK_OUTPUT=f"head={BASE}\nreview_record=fake")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(output, ["pr=35", f"head={HEAD}", f"base={BASE}"])

    def test_non_main_and_stale_or_invalid_dispatch_refused_before_admission(self):
        for override in (
            {"GITHUB_EVENT_NAME": "pull_request"}, {"GITHUB_REF": "refs/heads/topic"},
            {"GITHUB_RUN_ATTEMPT": "2"}, {"GITHUB_RUN_ATTEMPT": ""},
            {"GITHUB_SHA": HEAD}, {"GE_VALIDATION_PR": "35\nhead=x"},
            {"GE_VALIDATION_HEAD": "not-a-sha"}, {"GE_VALIDATION_BASE": ""},
        ):
            with self.subTest(override=override):
                result, arguments, output = self.invoke(**override)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(arguments)
                self.assertFalse(output)

    def test_run_determines_base_and_tree_instead_of_reading_dispatch_inputs(self):
        text = WORKFLOW.read_text(encoding="utf-8")
        inputs = text.split("    inputs:\n", 1)[1].split("\npermissions:", 1)[0]
        required = dict(re.findall(r"(?ms)^      ([a-z]+):\n.*?^        required: (true|false)$", inputs))
        self.assertEqual(required, {"pr": "true", "head": "true", "base": "false", "tree": "false"})
        self.assertNotIn("inputs.base", text)
        self.assertNotIn("inputs.tree", text)
        self.assertIn("          GE_VALIDATION_BASE: ${{ github.sha }}\n",
                      text.split("- name: Verify trusted dispatch and exact PR revision\n", 1)[1].split("run: |", 1)[0])
        # Only the plan defines the tree; a lane must reproduce the planned one.
        self.assertNotIn("--expect-tree", step_shell("Check out candidate as data"))
        for path in WORKFLOW.parent.glob("ge-v2-*.yml"):
            self.assertIn('--expect-tree "$GE_EXPECTED_TREE"', path.read_text(encoding="utf-8"), path.name)

    def test_rejected_dispatch_has_no_outputs(self):
        result, arguments, output = self.invoke(MOCK_EXIT="1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--admit", arguments)
        self.assertFalse(output)

    def test_no_automatic_pr_push_or_pilot_trigger(self):
        text = WORKFLOW.read_text(encoding="utf-8")
        self.assertIn("\non:\n  workflow_dispatch:\n", text)
        self.assertNotRegex(text, r"(?m)^  (?:push|pull_request|pull_request_target):")
        jobs = dict(re.findall(r"(?ms)^  ([a-z][a-z-]*):\n(.*?)(?=^  [a-z][a-z-]*:\n|\Z)",
                               text.split("\njobs:\n", 1)[1]))
        plan = jobs["plan"]
        self.assertIn("actions: read", plan)
        self.assertIn("pull-requests: read", plan)
        self.assertIn("GH_TOKEN: ${{ github.token }}", plan)
        for lane in ("headless", "windows-qt-vtk", "validation"):
            self.assertNotIn("actions: read", jobs[lane])
            self.assertNotIn("GH_TOKEN", jobs[lane])
        publishers = {"status-plan-failure", "status-pending", "status-result"}
        self.assertEqual({name for name, job in jobs.items() if "statuses: write" in job}, publishers)
        self.assertEqual(re.findall(r"(?m)^\s+([a-z-]+):\s*write\s*$", text), ["statuses", "statuses", "statuses"])
        # Protect each caller and callee even if a partial rerun reuses the
        # previous attempt's successful planner outputs.
        self.assertEqual(text.count("github.run_attempt == 1"), 3)
        for path in WORKFLOW.parent.glob("ge-v2-*.yml"):
            self.assertIn("\non:\n  workflow_call:\n", path.read_text(encoding="utf-8"))
            self.assertNotRegex(path.read_text(encoding="utf-8"), r"(?m)^  (?:push|pull_request|workflow_dispatch):")
            self.assertEqual(path.read_text(encoding="utf-8").count("github.run_attempt == 1"), 1)


    def test_status_publishers_use_expected_inputs_and_no_candidate_checkout(self):
        caller = WORKFLOW.read_text(encoding="utf-8")
        publish = WORKFLOW.with_name("ge-validation-status.yml").read_text(encoding="utf-8")
        self.assertIn("\n  status-pending:\n    needs: plan\n    if: needs.plan.result == 'success'\n", caller)
        self.assertIn("\n  status-result:\n    needs: [plan, status-pending, validation]\n"
                      "    if: always() && needs.plan.result == 'success'\n", caller)
        for name, value in (("pr", "pr"), ("head", "head_sha"), ("base", "base_sha"), ("tree", "tree")):
            self.assertEqual(caller.splitlines().count(f"      {name}: ${{{{ needs.plan.outputs.{value} }}}}"), 2)
        self.assertIn("      result: ${{ needs.validation.result }}", caller)
        self.assertIn("      result: pending", caller)
        from ge_validation_status import BINDING_STEP, PLAN_JOB, PLAN_STEPS
        failed = caller.split("\n  status-plan-failure:\n", 1)[1].split("\n  status-pending:\n", 1)[0]
        self.assertIn("needs: plan", failed)
        self.assertIn("if: ${{ !cancelled() && needs.plan.result == 'failure' }}", failed)
        self.assertIn("uses: ./.github/workflows/ge-validation-status.yml", failed)
        self.assertNotIn("needs.plan.outputs", failed)
        for name, value in (("pr", "inputs.pr"), ("head", "inputs.head"), ("base", "github.sha")):
            self.assertIn(f"      {name}: ${{{{ {value} }}}}", failed)
        self.assertNotIn("      tree:", failed)
        self.assertIn("      result: plan-failure", failed)
        plan = caller.split("\n  plan:\n", 1)[1].split("\n  status-plan-failure:\n", 1)[0]
        self.assertIn(f"    name: {PLAN_JOB}\n", plan)
        for name in (BINDING_STEP, *PLAN_STEPS):
            self.assertEqual(plan.count(f"- name: {name}\n"), 1)
        self.assertNotIn("GE_STATUS_ADMISSION", publish)
        self.assertNotIn("review_record", caller)
        self.assertIn("\non:\n  workflow_call:\n", publish)
        self.assertNotRegex(publish, r"(?m)^  (?:push|pull_request|pull_request_target|workflow_dispatch):")
        self.assertIn("github.run_attempt == 1", publish)
        self.assertIn("github.ref == 'refs/heads/main'", publish)
        self.assertIn("github.sha == inputs.base", publish)
        self.assertIn("ref: ${{ github.sha }}", publish)
        self.assertIn("persist-credentials: false", publish)
        self.assertNotIn("ref: ${{ inputs.head }}", publish)
        self.assertNotIn("secrets", publish)
        self.assertEqual(re.findall(r"(?m)^\s+([a-z-]+):\s*write\s*$", publish), ["statuses"])
        self.assertIn("continue-on-error: true", publish)

    def test_manual_dispatches_do_not_share_a_global_main_lane_lock(self):
        caller = WORKFLOW.read_text(encoding="utf-8")
        self.assertIn("group: ge-manual-validation-${{ github.ref }}-${{ inputs.pr }}-${{ inputs.head }}", caller)
        self.assertIn("cancel-in-progress: false", caller)
        for lane in WORKFLOW.parent.glob("ge-v2-*.yml"):
            self.assertNotIn("\nconcurrency:", lane.read_text(encoding="utf-8"), lane.name)


class PreviousScopeTests(unittest.TestCase):
    def test_old_docs_green_cannot_cover_full_current_plan(self):
        with patch("ge_validation_plan.git", side_effect=[raw(b"docs/guide.md"), raw(b"src/a.cpp")]):
            with self.assertRaisesRegex(ValueError, "needs full validation"):
                compare_squash_scope(BASE, HEAD, RESULT)

    def test_current_docs_are_rechecked_before_promoting_old_tree(self):
        with (patch("ge_validation_plan.git", side_effect=[raw(b"src/a.cpp"), raw(b"docs/guide.md")]),
              patch("ge_validation_plan.validate_changed_markdown", side_effect=ValueError("invalid link")) as policy):
            with self.assertRaisesRegex(ValueError, "invalid link"):
                compare_squash_scope(BASE, HEAD, RESULT)
            self.assertEqual(policy.call_args.args[1], RESULT)


class VerdictTests(unittest.TestCase):
    def verdict(self, **overrides):
        shell = step_shell("Require all planned validation lanes")
        env = {
            **os.environ, "GITHUB_RUN_ATTEMPT": "1", "PLAN_RESULT": "success", "PLAN_SCOPE": "full",
            "EXPECTED_PR": "35", "TESTED_PR": "35",
            "EXPECTED_HEAD": HEAD, "TESTED_HEAD": HEAD,
            "GITHUB_SHA": BASE, "TESTED_BASE": BASE, "TESTED_TREE": TREE,
            "HEADLESS": "success", "WINDOWS_QT_VTK": "success",
            **overrides,
        }
        return subprocess.run(["bash", "-e", "-o", "pipefail", "-c", shell],
                              env=env, capture_output=True, text=True)

    def test_run_name_and_v4_proof_bind_exact_squash_without_review(self):
        binding = "run-name: 'GE PR #${{ inputs.pr }} head ${{ inputs.head }} base ${{ github.sha }}'"
        proof = ("      - name: 'Verified GE validation v4 for GE PR #${{ needs.plan.outputs.pr }} head "
                 "${{ needs.plan.outputs.head_sha }} base ${{ needs.plan.outputs.base_sha }} "
                 "tree ${{ needs.plan.outputs.tree }}'")
        lines = WORKFLOW.read_text(encoding="utf-8").splitlines()
        self.assertIn(binding, lines)
        self.assertIn(proof, lines)
        for field, source in (("base", "base_sha"), ("head", "head_sha"), ("tree", "tree")):
            self.assertEqual(lines.count(f"      tested-{field}: ${{{{ needs.plan.outputs.{source} }}}}"), 2)
        self.assertNotIn("          ref: ${{ steps.admit.outputs.merge }}", lines)
        for path in WORKFLOW.parent.glob("ge-v2-*.yml"):
            lane = path.read_text(encoding="utf-8")
            self.assertIn("ref: ${{ github.sha }}", lane)
            self.assertIn("persist-credentials: false", lane)
            self.assertIn("working-directory: candidate", lane)
            self.assertIn("working-directory: trusted", lane)
            self.assertIn('validate_pr.py --materialize ../candidate', lane)
            header, _, steps_block = lane.partition("\n    steps:\n")
            self.assertTrue(steps_block, f"{path.name} missing steps")
            self.assertNotIn("continue-on-error", header)
            steps = re.split(r"(?m)^      - name: ", steps_block)[1:]
            self.assertGreaterEqual(len(steps), 3, f"{path.name} missing expected steps")
            for step in steps:
                if "continue-on-error" in step:
                    # Only the optional read-only compiler cache restore step may
                    # fall back on cache service or archive errors; never a build,
                    # checkout, materialization or verification step.
                    self.assertIn("uses: actions/cache/restore@", step)
                    self.assertNotIn("actions/cache/save@", step)
                    self.assertNotRegex(step, r"(?m)^        run:")
        self.assertGreater(lines.index(proof), lines.index("      - name: Require all planned validation lanes"))
        self.assertEqual(lines[lines.index(proof) + 1].strip(), "run: 'true'")
        for obsolete in ("Verified owner approval", "GE Owner Validation", "review_record", "ADMISSION"):
            self.assertNotIn(obsolete, "\n".join(lines))

    def test_scope_result_pairs(self):
        r = self.verdict()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = self.verdict(PLAN_SCOPE="docs", HEADLESS="skipped",
                         WINDOWS_QT_VTK="skipped")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_gate_refuses_incomplete_or_untrusted_evidence(self):
        for override in (
            {"PLAN_RESULT": "skipped"}, {"PLAN_SCOPE": ""}, {"TESTED_HEAD": BASE},
            {"GITHUB_RUN_ATTEMPT": "2"}, {"GITHUB_RUN_ATTEMPT": ""},
            {"EXPECTED_PR": "34"}, {"TESTED_PR": ""}, {"TESTED_PR": "35\n"},
            {"TESTED_BASE": HEAD}, {"GITHUB_SHA": "c" * 40}, {"TESTED_HEAD": ""}, {"TESTED_BASE": ""},
            {"TESTED_TREE": ""}, {"TESTED_TREE": "not-a-tree"},
            {"PLAN_SCOPE": "docs"}, {"HEADLESS": "skipped"}, {"HEADLESS": "cancelled"},
            {"WINDOWS_QT_VTK": "failure"}, {"WINDOWS_QT_VTK": ""}, {"WINDOWS_QT_VTK": "neutral"},
        ):
            with self.subTest(override=override):
                self.assertNotEqual(self.verdict(**override).returncode, 0)


if __name__ == "__main__":
    unittest.main()
