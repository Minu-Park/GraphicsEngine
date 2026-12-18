"""Exercise review-only Markdown previews on real Git history, no GitHub writes."""

import contextlib
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
import docs_merge_preview as preview

DOC = "docs/features/example.md"
REPO = "Owner/Example"


class PreviewTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.name", "Fixture Author")
        self.git("config", "user.email", "fixture@example.invalid")
        self.git("remote", "add", "origin", str(self.root))
        self.write(DOC, "# Old\n")
        self.write("src/engine.cpp", "int base;\n")
        self.git("add", ".")
        self.git("commit", "-qm", "initial")
        self.fork = self.git("rev-parse", "HEAD").strip()
        self.git("switch", "-qc", "candidate")
        self.write(DOC, "# Edited\n")
        self.head = self.commit()
        self.git("switch", "-q", "main")
        self.write("src/engine.cpp", "int current;\n")
        self.base = self.commit()
        self.set_trial()

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True,
                              encoding="utf-8").stdout

    def write(self, path, text):
        file = self.root / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text, encoding="utf-8")

    def commit(self):
        self.git("add", "-A")
        self.git("commit", "-qm", "fixture")
        return self.git("rev-parse", "HEAD").strip()

    def set_trial(self, tree=None, *, parent=None):
        if tree is None:
            tree = self.git("merge-tree", "--write-tree", self.base, self.head).splitlines()[0]
        self.merge = self.git("commit-tree", tree, "-p", parent or self.base,
                              "-p", self.head, "-m", "GitHub-style test merge").strip()
        self.git("update-ref", "refs/pull/8/head", self.head)
        self.git("update-ref", "refs/pull/8/merge", self.merge)

    def pr(self, **extra):
        return dict(number=8, state="open", draft=False, mergeable=True,
                    head={"sha": self.head, "ref": "candidate", "repo": {"full_name": REPO}},
                    base={"ref": "main", "repo": {"full_name": REPO}}, merge_commit_sha=self.merge, **extra)

    def inspect(self, validate=None, **pr):
        return preview.inspect(self.git, lambda: self.pr(**pr),
                               validate or (lambda _base, _merge, _entries: "docs passed"), 8, REPO)

    def assert_refuses(self, reason, *args, **kwargs):
        with self.assertRaisesRegex(preview.PreviewRefused, reason):
            self.inspect(*args, **kwargs)

    def test_stale_docs_exact_git_tree(self):
        states = []

        def verify(base, merge, entries):
            states.append((base, merge, tuple(e.path for e in entries)))
            self.assertEqual(self.git("show", f"{merge}:{DOC}"), "# Edited\n")
            self.assertEqual(self.git("show", f"{merge}:src/engine.cpp"), "int current;\n")
            return "docs passed"

        refs = self.git("show-ref")
        base, head, merge, tree, docs = self.inspect(verify)
        self.assertEqual((base, head, merge, docs), (self.base, self.head, self.merge, "docs passed"))
        self.assertEqual(states, [(self.base, self.merge, (DOC,))])
        self.assertEqual(tree, self.git("rev-parse", f"{merge}^{{tree}}").strip())
        self.assertEqual(refs, self.git("show-ref"))
        self.assertEqual("", self.git("status", "--porcelain"))

    def test_missing_trial_and_moved_advertised_head(self):
        self.git("update-ref", "refs/pull/8/head", self.fork)
        self.assert_refuses("metadata and GitHub refs disagree")
        self.git("update-ref", "-d", "refs/pull/8/merge")
        self.assert_refuses("merge ref unavailable")

    def test_stale_trial_has_wrong_first_parent(self):
        self.set_trial(parent=self.fork)
        self.assert_refuses("exact live main and PR head")

    def test_base_movement_during_check_refuses(self):
        def move(_base, _merge, _entries):
            self.write("src/engine.cpp", "int new_main;\n")
            self.commit()
            return "docs passed"

        self.assert_refuses("changed while checking", move)

    def test_trial_must_preserve_exact_delta_and_preimage(self):
        self.set_trial(tree=self.git("rev-parse", f"{self.head}^{{tree}}").strip())
        self.assert_refuses("preserve the exact")

    def test_same_path_overlap_or_noop_is_not_reusable(self):
        self.write(DOC, "# Edited\n")
        self.base = self.commit()
        self.set_trial()
        self.assert_refuses("preserve the exact")

    def test_main_build_drift_refuses_even_with_docs_only_head(self):
        self.write("CMakeLists.txt", "project(Current LANGUAGES CXX)\n")
        self.base = self.commit()
        self.set_trial()
        self.assert_refuses("protected or unclassified input")

    def test_rename_and_deletion_refused(self):
        self.git("switch", "-q", "candidate")
        self.git("mv", DOC, "docs/features/renamed.md")
        self.head = self.commit()
        self.set_trial()
        self.assert_refuses("outside ordinary added/edited prose")

    def test_pr_policy_doc_and_source_refused(self):
        for path in ("docs/workflow/policy.md", "docs/features/api/code.md",
                     "docs/architecture/application-api.md", "docs/features/mcp-validation.md",
                     "docs/features/sdk-install.md", "src/engine.cpp"):
            with self.subTest(path=path):
                self.assertFalse(preview.plain_prose(path))
        self.git("switch", "-q", "candidate")
        self.write("docs/workflow/notes.md", "# New workflow\n")
        self.head = self.commit()
        self.set_trial()
        self.assert_refuses("outside ordinary added/edited prose")

    def test_gitlink_and_mode_change_refused(self):
        self.git("switch", "-q", "candidate")
        self.git("update-index", "--add", "--cacheinfo", f"160000,{self.fork},docs/features/attachment.md")
        self.git("commit", "-qm", "gitlink with markdown name")
        self.head = self.git("rev-parse", "HEAD").strip()
        self.set_trial()
        self.assert_refuses("outside ordinary added/edited prose")
        self.git("reset", "--soft", f"{self.head}^")
        self.git("update-index", "--force-remove", "docs/features/attachment.md")
        self.git("update-index", "--chmod=+x", DOC)
        self.git("commit", "-qm", "mode change")
        self.head = self.git("rev-parse", "HEAD").strip()
        self.set_trial()
        self.assert_refuses("outside ordinary added/edited prose")

    def test_declared_dependencies_and_protected_scope_not_previewed(self):
        for body in ("Merge: delegator-only", "Merges after: #7", "Depends on: #7"):
            self.assert_refuses("ordinary PR targeting main", body=body)

    def test_local_object_replacement_refuses(self):
        self.git("replace", self.head, self.fork)
        self.assert_refuses("replacement objects")

    def test_dry_run_preview_does_not_call_standard_merge_gate(self):
        import merge_pr

        gate = "collect" if hasattr(merge_pr, "collect") else "eligibility"
        with (patch.object(merge_pr, "preview_docs") as inspect_mode,
              patch.object(merge_pr, gate, side_effect=AssertionError("entered normal merge gate"))):
            self.assertEqual(merge_pr.main(["8", "--dry-run", "--preview-docs"]), 0)
            inspect_mode.assert_called_once()

    def test_real_preview_policy_reads_exact_trial_from_foreign_repository(self):
        import _workflow as flow
        import merge_pr

        scripts = self.root / ".github/scripts"
        scripts.mkdir(parents=True)
        for name in ("ge_validation_plan.py", "ge_documentation_policy.py"):
            shutil.copyfile(flow.ROOT / ".github/scripts" / name, scripts / name)
        with tempfile.TemporaryDirectory() as foreign:
            subprocess.run(["git", "init", "-q", foreign], check=True)
            previous = os.getcwd()
            try:
                os.chdir(foreign)
                with (patch.multiple(flow, ROOT=self.root, REPO=REPO, git=self.git,
                                     pull=lambda *_a, **_k: self.pr(),
                                     verify_origin=lambda: None, verify_tools_at_base=lambda *_a: None),
                      patch.object(sys, "path", list(sys.path)),
                      patch.dict(sys.modules, {k: v for k, v in sys.modules.items()
                                               if k not in ("ge_validation_plan", "ge_documentation_policy")}, clear=True),
                      contextlib.redirect_stdout(io.StringIO()) as output):
                    self.assertEqual(merge_pr.main(["8", "--preview-docs", "--dry-run"]), 0)
                self.assertIn("trusted main Markdown policy passed (1 edited", output.getvalue())
                self.assertEqual(Path.cwd(), Path(foreign).resolve())
            finally:
                os.chdir(previous)

    def test_preview_subprocess_failure_is_a_cli_refusal(self):
        import merge_pr

        for failure in (subprocess.CalledProcessError(1, ["git", "ls-tree"]),
                        subprocess.TimeoutExpired(["git", "cat-file"], 30)):
            with (self.subTest(kind=type(failure).__name__),
                  patch.object(merge_pr, "preview_docs", side_effect=failure),
                  contextlib.redirect_stderr(io.StringIO()) as message):
                self.assertEqual(merge_pr.main(["8", "--preview-docs", "--dry-run"]), 1)
                self.assertIn("documentation preview refused:", message.getvalue())
                self.assertNotIn("Traceback", message.getvalue())

    def test_preview_cli_cannot_fall_through_to_merge(self):
        script = Path(__file__).with_name("merge_pr.py")
        proc = subprocess.run([sys.executable, "-B", str(script), "8", "--preview-docs"],
                              cwd=self.root, capture_output=True, encoding="utf-8")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("requires --dry-run", proc.stderr)


if __name__ == "__main__":
    unittest.main()
