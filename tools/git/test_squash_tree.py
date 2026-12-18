"""Exercise the actual Git object/ref path against an isolated local server."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import _workflow as flow


class RealSquashTreeTests(unittest.TestCase):
    def git(self, root, *args, check=True):
        result = subprocess.run(["git", *args], cwd=root, text=True, check=False,
                                capture_output=True, env={**os.environ, "GIT_CONFIG_NOSYSTEM": "1"})
        if check:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return result.stdout.strip()
        return result

    def commit(self, text):
        self.git(self.source, "add", "--all")
        self.git(self.source, "commit", "-m", text)
        return self.git(self.source, "rev-parse", "HEAD")

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="ge-real-squash.")
        self.addCleanup(temp.cleanup)
        folder = Path(temp.name)
        self.source, self.server, self.client = [folder / part for part in ("source", "server", "client")]
        self.git(folder, "init", "--initial-branch=main", str(self.source))
        self.git(folder, "init", "--bare", "--initial-branch=main", str(self.server))
        self.git(self.source, "config", "user.name", "Test fixture")
        self.git(self.source, "config", "user.email", "fixture@example.test")
        self.git(self.source, "config", "commit.gpgsign", "false")
        empty = folder / "empty-hooks"
        empty.mkdir()
        self.git(self.source, "config", "core.hooksPath", str(empty))
        self.shared = self.source / "shared.txt"
        self.shared.write_text("alpha\n\n\n\nomega\n", encoding="utf-8")
        self.fork = self.commit("Common history")
        self.git(self.source, "switch", "-c", "topic")
        self.shared.write_text("changed by topic\n\n\n\nomega\n", encoding="utf-8")
        self.head = self.commit("PR text edit")
        self.git(self.source, "switch", "main")

    def build_current(self, *, overlap=False, conflict=False):
        if conflict:
            self.shared.write_text("changed differently on main\n\n\n\nomega\n", encoding="utf-8")
        elif overlap:
            self.shared.write_text("alpha\n\n\n\nchanged disjoint line on main\n", encoding="utf-8")
        else:
            (self.source / "main.cpp").write_text("int current_main;\n", encoding="utf-8")
        base = self.commit("Main advanced separately")
        self.assertNotEqual(self.git(self.source, "merge-base", "--is-ancestor", base, self.head,
                                     check=False).returncode, 0)
        result = self.git(self.source, "merge", "--no-ff", "-m", "Prospective server merge", "topic", check=False)
        if conflict:
            self.assertNotEqual(result.returncode, 0)
            merge = None
        else:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            merge = self.git(self.source, "rev-parse", "HEAD")
        # 'server' is a newly created temporary *local* bare Git repository,
        # with exactly the same advertised ref names as GitHub.
        self.git(self.source, "push", str(self.server), f"{base}:refs/heads/main",
                 f"{self.head}:refs/heads/topic", f"{self.head}:refs/pull/42/head")
        if merge:
            self.git(self.source, "push", str(self.server), f"{merge}:refs/pull/42/merge")
        self.git(self.source.parent, "clone", "--no-tags", "--single-branch", "-b", "main",
                 str(self.server), str(self.client))
        return {"number": 42, "base": {"sha": base}, "head": {"sha": self.head},
                "merge_commit_sha": merge}

    def check_success(self, *, overlap=False):
        pr = self.build_current(overlap=overlap)
        before = self.git(self.client, "show-ref")
        with patch.object(flow, "ROOT", self.client):
            preview = flow.prospective_squash(pr)
        self.assertEqual(preview.commit, pr["merge_commit_sha"])
        self.assertEqual(preview.tree, self.git(self.source, "rev-parse", f"{preview.commit}^{{tree}}"))
        self.assertNotEqual(preview.tree, self.git(self.source, "rev-parse", f"{self.head}^{{tree}}"))
        self.assertEqual(self.git(self.client, "show-ref"), before)
        self.assertFalse((self.client / ".git/FETCH_HEAD").exists())
        self.assertEqual(self.git(self.client, "status", "--porcelain"), "")
        # Independently produce the squash on current main and check the
        # actual landed tree and sole parent, not only the advertised preview.
        self.git(self.source, "switch", "--detach", pr["base"]["sha"])
        self.git(self.source, "merge", "--squash", "topic")
        self.assertEqual(self.git(self.source, "write-tree"), preview.tree)
        self.git(self.source, "commit", "-m", "Fixture squash")
        self.assertEqual(self.git(self.source, "rev-parse", "HEAD^{tree}"), preview.tree)
        self.assertEqual(self.git(self.source, "rev-list", "--parents", "-n", "1", "HEAD").split()[1:],
                         [pr["base"]["sha"]])
        return self.git(self.client, "show", f"{preview.commit}:shared.txt")

    def test_clean_disjoint_combined_tree_differs_from_reviewed_head_but_does_not_rewrite_refs(self):
        self.assertIn("changed by topic", self.check_success())

    def test_clean_same_file_overlap_retains_both_disjoint_edits_in_actual_combined_tree(self):
        final = self.check_success(overlap=True)
        self.assertIn("changed by topic", final)
        self.assertIn("changed disjoint line on main", final)

    def test_conflict_has_no_usable_server_test_merge(self):
        pr = self.build_current(conflict=True)
        with patch.object(flow, "ROOT", self.client), self.assertRaisesRegex(flow.Refused, "test merge"):
            flow.prospective_squash(pr)

    def test_stale_server_test_merge_with_old_parent_is_refused(self):
        pr = self.build_current()
        new_main = "Main after preview"
        self.git(self.source, "switch", "--detach", pr["base"]["sha"])
        (self.source / "later.cpp").write_text("int later_main;\n", encoding="utf-8")
        later = self.commit(new_main)
        self.git(self.source, "push", str(self.server), f"{later}:refs/heads/main")
        pr["base"]["sha"] = later
        with patch.object(flow, "ROOT", self.client), self.assertRaisesRegex(flow.Refused, "as parents"):
            flow.prospective_squash(pr)


if __name__ == "__main__":
    unittest.main()
