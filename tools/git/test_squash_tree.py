"""Exercise the actual Git object/ref path against an isolated local server."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import _workflow as flow
import validate_pr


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
        # Trusted fixture blobs stay LF even when copied from a Windows checkout.
        self.git(self.source, "config", "core.autocrlf", "input")
        empty = folder / "empty-hooks"
        empty.mkdir()
        self.git(self.source, "config", "core.hooksPath", str(empty))
        self.shared = self.source / "shared.txt"
        self.shared.write_text("alpha\n\n\n\nomega\n", encoding="utf-8")
        (self.source / "CMakeLists.txt").write_text("project(GraphicsEngine VERSION 1.0.0)\n",
                                                   encoding="utf-8")
        for name in ("tools/git/_workflow.py", "tools/git/validate_pr.py", flow.WORKFLOW):
            target = self.source / name
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(flow.ROOT / name, target)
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
        return {"number": 42, "base": {"sha": base, "ref": "main"}, "head": {"sha": self.head},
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

    def windows_text_encoding(self):
        run = subprocess.run

        def modeled_run(*args, **kwargs):
            if kwargs.get("text") and "encoding" not in kwargs:
                kwargs["encoding"] = "cp1252"
            return run(*args, **kwargs)

        return patch.object(subprocess, "run", modeled_run)

    def test_trusted_checkout_comparison_is_independent_of_windows_subprocess_encoding(self):
        with patch.object(flow, "ROOT", self.source), self.windows_text_encoding():
            trusted_file = "tools/git/_workflow.py"
            installed = (self.source / trusted_file).read_text(encoding="utf-8")
            self.assertIn("판정: 승인", installed)
            # This is the actual git text stream that used to be compared with UTF-8.
            self.assertNotEqual(flow.git("show", f"{self.fork}:{trusted_file}"), installed)
            flow.verify_dispatch_checkout(self.fork)

    def test_trusted_checkout_accepts_git_crlf_but_not_content_mutation(self):
        checkout = self.source.parent / "windows checkout"
        self.git(self.source, "-c", "core.autocrlf=true", "worktree", "add", "--detach",
                 str(checkout), self.fork)
        script = checkout / "tools/git/_workflow.py"
        with patch.object(flow, "ROOT", self.source):
            original = flow.git_blob(f"{self.fork}:tools/git/_workflow.py")
        self.assertNotIn(b"\r\n", original)
        self.assertEqual(script.read_bytes(), original.replace(b"\n", b"\r\n"))
        with patch.object(flow, "ROOT", checkout):
            flow.verify_dispatch_checkout(self.fork)
            correct = script.read_bytes()
            for edited in (correct.replace(b"GE Validation", b"GE Different", 1),
                           correct.replace(b"\r\n", b"\n", 1)):
                self.assertNotEqual(edited, correct)
                script.write_bytes(edited)
                with self.assertRaisesRegex(flow.Refused, "tool differs from current main"):
                    flow.verify_dispatch_checkout(self.fork)

    def test_validation_and_fresh_lane_recompute_a_real_tree_despite_stale_github_mirror(self):
        for name in (".github/scripts/ge_validation_plan.py", ".github/scripts/ge_documentation_policy.py"):
            target = self.source / name
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(flow.ROOT / name, target)
        actual = self.build_current()
        base = actual["base"]["sha"]
        # A real old test-merge and API base survive after canonical main moves.
        self.git(self.source, "switch", "--detach", self.fork)
        self.git(self.source, "merge", "--no-ff", "-m", "Old preview", "topic")
        old_preview = self.git(self.source, "rev-parse", "HEAD")
        self.git(self.source, "push", "--force", str(self.server), f"{old_preview}:refs/pull/42/merge")
        pr = {"number": 42, "state": "open", "draft": False, "mergeable": None,
              "html_url": f"https://github.com/{flow.REPO}/pull/42",
              "merge_commit_sha": old_preview,
              "base": {"sha": self.fork, "ref": "main", "repo": {"full_name": flow.REPO}},
              "head": {"sha": self.head, "ref": "topic", "repo": {"full_name": flow.REPO}}}
        before_refs = self.git(self.client, "show-ref")
        with (patch.object(flow, "ROOT", self.client), patch.object(flow, "verify_origin"),
              patch.object(flow, "api", return_value=pr)):
            with self.assertRaisesRegex(flow.Refused, "test-merge refs disagree"):
                flow.prospective_squash(pr)
            admitted = flow.validation_admission(42, self.head)
            tree = flow.validation_tree(admitted)
        self.assertEqual(admitted["base"]["sha"], base)
        self.assertNotEqual(tree, self.git(self.source, "rev-parse", f"{old_preview}^{{tree}}"))
        self.assertEqual(tree, self.git(self.source, "rev-parse", f"{actual['merge_commit_sha']}^{{tree}}"))
        self.assertEqual(self.git(self.client, "show-ref"), before_refs)

        # A separate runner has only immutable inputs, not the planner's objects/worktree.
        lane = self.client.parent / "lane"
        self.git(self.client.parent, "clone", "--no-tags", "--single-branch", "-b", "main",
                 str(self.server), str(lane))
        refs_before = self.git(lane, "show-ref")
        candidate = self.client.parent / "candidate path"
        env = {"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch", "GITHUB_REF": "refs/heads/main",
               "GITHUB_SHA": base, "GITHUB_REPOSITORY": flow.REPO, "GITHUB_RUN_ATTEMPT": "1"}
        with (patch.object(flow, "ROOT", lane), patch.object(flow, "verify_origin"),
              patch.dict(os.environ, env), self.windows_text_encoding()):
            # Refuse mismatched plan before producing any candidate worktree.
            with self.assertRaisesRegex(flow.Refused, "recomputation does not match"):
                flow.materialize_validation_tree(base, self.head, "9" * 40, candidate)
            self.assertFalse(candidate.exists())
            self.assertEqual(validate_pr.main(["--materialize", str(candidate), "--expect-base", base,
                                               "--expect-head", self.head, "--expect-tree", tree]), 0)
            # The plan passes no tree: its checkout defines the one that lanes reproduce.
            _, planned = flow.materialize_validation_tree(base, self.head, None, candidate.with_name("plan"))
            self.assertEqual(planned, tree)
            with self.assertRaisesRegex(flow.Refused, "planned squash tree"):
                flow.materialize_validation_tree(base, self.head, "", candidate.with_name("no tree"))
        self.assertEqual(self.git(lane, "show-ref"), refs_before)
        self.assertEqual(self.git(candidate, "rev-parse", "HEAD^{tree}"), tree)
        self.assertEqual(self.git(candidate, "rev-list", "--parents", "-n", "1", "HEAD").split()[1:],
                         [base, self.head])
        self.assertEqual((candidate / "main.cpp").read_text(), "int current_main;\n")
        self.assertEqual((candidate / "shared.txt").read_text().splitlines()[0], "changed by topic")
        self.assertEqual(self.git(candidate, "status", "--porcelain"), "")
        output = self.client.parent / "planner-output"
        local = self.git(candidate, "rev-parse", "HEAD")
        plan = subprocess.run(
            [sys.executable, "-B", str(lane / ".github/scripts/ge_validation_plan.py")],
            cwd=candidate, check=False, capture_output=True, text=True,
            env={**os.environ, "GE_VALIDATION_BASE": base, "GE_VALIDATION_HEAD": local,
                 "GITHUB_OUTPUT": str(output)},
        )
        self.assertEqual(plan.returncode, 0, plan.stdout + plan.stderr)
        self.assertEqual(output.read_text().splitlines(), ["scope=full", f"head_sha={local}", f"base_sha={base}"])

    def test_stacked_head_is_tested_as_main_with_its_whole_stack(self):
        self.git(self.source, "switch", "-c", "upper", "topic")
        (self.source / "upper.cpp").write_text("int upper;\n", encoding="utf-8")
        upper = self.commit("Dependent change")
        self.git(self.source, "switch", "main")
        base = self.build_current()["base"]["sha"]
        self.git(self.source, "push", str(self.server), f"{upper}:refs/heads/upper", f"{upper}:refs/pull/43/head")
        repo = {"full_name": flow.REPO}

        def pr(number, tip, ref, target, body):
            return {"number": number, "state": "open", "draft": False, "mergeable": None, "body": body,
                    "html_url": f"https://github.com/{flow.REPO}/pull/{number}",
                    "base": {"sha": self.fork, "ref": target, "repo": repo},
                    "head": {"sha": tip, "ref": ref, "repo": repo}}

        rows = {"pulls/42": pr(42, self.head, "topic", "main", ""),
                "pulls/43": pr(43, upper, "upper", "topic", "Merges after: #42")}

        def api(path, *, pages=False, query=()):
            return [[row for row in rows.values() if f"head=Minu-Park:{row['head']['ref']}" in query]] \
                if pages else rows[path]

        with (patch.object(flow, "ROOT", self.client), patch.object(flow, "verify_origin"),
              patch.object(flow, "api", api)):
            admitted = flow.validation_admission(43, upper)
            tree = flow.validation_tree(admitted)
            self.assertEqual(admitted["base"]["sha"], base)
            self.assertEqual(self.git(self.client, "show", f"{tree}:main.cpp"), "int current_main;")
            self.assertIn("changed by topic", self.git(self.client, "show", f"{tree}:shared.txt"))
            self.assertEqual(self.git(self.client, "show", f"{tree}:upper.cpp"), "int upper;")

            # A fix lands on the prerequisite branch; the dependent PR has not integrated it.
            self.git(self.source, "switch", "topic")
            (self.source / "fix.cpp").write_text("int fix;\n", encoding="utf-8")
            rows["pulls/42"]["head"]["sha"] = fixed = self.commit("Review fix")
            self.git(self.source, "push", str(self.server), f"{fixed}:refs/heads/topic", f"{fixed}:refs/pull/42/head")
            with self.assertRaisesRegex(flow.Refused, "does not contain the current head of its prerequisite #42"):
                flow.validation_admission(43, upper)

    def test_stacked_head_stays_testable_after_its_prerequisites_landed_as_squashes(self):
        # topic <- middle <- upper; each edits the line next to the previous edit.
        self.git(self.source, "switch", "-c", "middle", "topic")
        self.shared.write_text("changed by topic\nmiddle\n\n\nomega\n", encoding="utf-8")
        middle = self.commit("Middle change")
        self.git(self.source, "switch", "-c", "upper")
        self.shared.write_text("changed by topic\nmiddle\nupper\n\nomega\n", encoding="utf-8")
        upper = self.commit("Upper change")
        self.git(self.source, "switch", "main")
        bases = []
        for branch in ("topic", "middle"):
            (self.source / f"before-{branch}.cpp").write_text("int unrelated;\n", encoding="utf-8")
            self.commit("Unrelated main change")
            self.git(self.source, "checkout", branch, "--", "shared.txt")
            bases.append(self.commit(f"Squash of {branch}"))
        self.shared.write_text("changed by topic\nmiddle\non main\n\nomega\n", encoding="utf-8")
        overlapping = self.commit("Main edits the line of the upper change")
        self.git(self.source, "push", str(self.server), "main", f"{upper}:refs/pull/43/head")
        self.git(self.source.parent, "clone", "--no-tags", "--single-branch", "-b", "main",
                 str(self.server), str(self.client))

        def pr(base, target):
            return {"number": 43, "base": {"sha": base, "ref": target}, "head": {"sha": upper}}

        lane_tree = None
        with patch.object(flow, "ROOT", self.client), patch.object(flow, "verify_origin"):
            for base, landed, files in ((bases[0], self.head, {"before-topic.cpp"}),
                                        (bases[1], middle, {"before-topic.cpp", "before-middle.cpp"})):
                with self.subTest(landed=landed):
                    # The merge tool and a PR on main still see what GitHub sees.
                    with self.assertRaises(flow.SquashConflict):
                        flow.validation_tree(pr(base, "main"))
                    with self.assertRaises(flow.SquashConflict):
                        flow.local_squash(base, upper)
                    lane_tree = flow.validation_tree(pr(base, "middle"))
                    self.assertEqual(flow.landed_stack_part(base, upper), landed)
                    self.assertEqual(self.git(self.client, "show", f"{lane_tree}:shared.txt"),
                                     "changed by topic\nmiddle\nupper\n\nomega")
                    self.assertLessEqual(files, set(self.git(self.client, "ls-tree", "--name-only",
                                                             lane_tree).splitlines()))
            with self.assertRaises(flow.SquashConflict):
                flow.validation_tree(pr(overlapping, "middle"))

        # Another runner reproduces the tree from the two commits alone.
        lane = self.client.parent / "lane"
        self.git(self.client.parent, "clone", "--no-tags", "--single-branch", "-b", "main",
                 str(self.server), str(lane))
        self.git(lane, "reset", "--hard", bases[1])
        env = {"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch", "GITHUB_REF": "refs/heads/main",
               "GITHUB_SHA": bases[1], "GITHUB_REPOSITORY": flow.REPO, "GITHUB_RUN_ATTEMPT": "1"}
        with (patch.object(flow, "ROOT", lane), patch.object(flow, "verify_origin"), patch.dict(os.environ, env)):
            _, tree = flow.materialize_validation_tree(bases[1], upper, lane_tree, lane.with_name("candidate"))
        self.assertEqual(tree, lane_tree)

    def test_conflict_without_a_landed_stack_part_is_still_refused(self):
        pr = self.build_current(conflict=True)
        with patch.object(flow, "ROOT", self.client), patch.object(flow, "verify_origin"):
            with self.assertRaises(flow.SquashConflict):
                flow.validation_tree({**pr, "base": {**pr["base"], "ref": "another-topic"}})
            self.assertIsNone(flow.landed_stack_part(pr["base"]["sha"], self.head))

    def test_ci_tool_ownership_and_version_changes_are_validated_like_any_other_change(self):
        self.git(self.source, "switch", "topic")
        changes = {".github/scripts/check.py": "print('checked')\n", "tools/git/extra.py": "VALUE = 1\n",
                   flow.WORKFLOW: "name: changed\n", ".github/CODEOWNERS": "* @owner\n",
                   "CMakeLists.txt": "project(GraphicsEngine VERSION 1.0.1)\n"}
        for name, text in changes.items():
            target = self.source / name
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_text(text, encoding="utf-8")
        self.head = self.commit("Change CI, tools, ownership and version")
        self.git(self.source, "switch", "main")
        pr = self.build_current()
        base = pr["base"]["sha"]
        candidate = self.client.parent / "candidate"
        env = {"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch", "GITHUB_REF": "refs/heads/main",
               "GITHUB_SHA": base, "GITHUB_REPOSITORY": flow.REPO, "GITHUB_RUN_ATTEMPT": "1"}
        with (patch.object(flow, "ROOT", self.client), patch.object(flow, "verify_origin"),
              patch.dict(os.environ, env)):
            tree = flow.validation_tree(pr)
            flow.materialize_validation_tree(base, self.head, tree, candidate)
        for name, text in changes.items():
            self.assertEqual((candidate / name).read_text(encoding="utf-8"), text)

    def test_clean_same_file_overlap_retains_both_disjoint_edits_in_actual_combined_tree(self):
        final = self.check_success(overlap=True)
        self.assertIn("changed by topic", final)
        self.assertIn("changed disjoint line on main", final)

    def test_conflict_has_no_usable_server_test_merge(self):
        pr = self.build_current(conflict=True)
        with patch.object(flow, "ROOT", self.client), self.assertRaisesRegex(flow.Refused, "test merge"):
            flow.prospective_squash(pr)

    def test_local_squash_still_checks_actual_result_when_server_preview_is_stale(self):
        pr = self.build_current(overlap=True)
        self.git(self.source, "switch", "--detach", pr["base"]["sha"])
        (self.source / "later.cpp").write_text("int later_main;\n", encoding="utf-8")
        later = self.commit("Main after test preview")
        self.git(self.source, "push", str(self.server), f"{later}:refs/heads/main")
        self.git(self.client, "fetch", "--no-tags", "--no-write-fetch-head", "--refmap=",
                 "origin", "refs/heads/main", "refs/heads/topic")
        before = self.git(self.client, "show-ref")
        with patch.object(flow, "ROOT", self.client):
            tree = flow.local_squash(later, self.head)
        self.assertEqual(self.git(self.client, "show-ref"), before)
        self.assertFalse((self.client / ".git/FETCH_HEAD").exists())
        self.git(self.source, "merge", "--squash", "topic")
        self.assertEqual(tree, self.git(self.source, "write-tree"))
        self.assertNotEqual(tree, self.git(self.source, "rev-parse", f"{pr['merge_commit_sha']}^{{tree}}"))
        self.assertIn("int later_main;", self.git(self.client, "show", f"{tree}:later.cpp"))

    def test_local_squash_checks_real_conflict_without_a_server_merge_ref(self):
        pr = self.build_current(conflict=True)
        self.git(self.client, "fetch", "--no-tags", "--no-write-fetch-head", "--refmap=",
                 "origin", "refs/heads/topic")
        with patch.object(flow, "ROOT", self.client), self.assertRaisesRegex(flow.Refused, "clean prospective squash"):
            flow.local_squash(pr["base"]["sha"], self.head)

    def test_exact_landed_tree_runs_trusted_markdown_checker(self):
        folder = self.source / ".github/scripts"
        folder.mkdir(parents=True)
        for name in ("ge_validation_plan.py", "ge_documentation_policy.py"):
            shutil.copyfile(flow.ROOT / ".github/scripts" / name, folder / name)
        readme = self.source / "README.md"
        readme.write_text("# Example\n", encoding="utf-8")
        base = self.commit("Install trusted fixture policy")
        self.git(self.source, "switch", "-c", "docs")
        readme.write_text("# Example\n\n[Missing](not-tracked.md)\n", encoding="utf-8")
        broken = self.commit("Ordinary edit with broken documentation link")
        readme.write_text("# Example\n\n[Tracked](shared.txt)\n", encoding="utf-8")
        valid = self.commit("Repair ordinary documentation link")
        with patch.object(flow, "ROOT", self.source):
            with self.assertRaisesRegex(flow.Refused, "not-tracked.md"):
                flow.check_landed_policy(base, flow.local_squash(base, broken))
            self.assertEqual(flow.check_landed_policy(base, flow.local_squash(base, valid)), "docs")

    def test_push_landed_policy_reads_trusted_base_not_candidate_modules(self):
        folder = self.source / ".github/scripts"
        folder.mkdir(parents=True)
        for name in ("ge_validation_plan.py", "ge_documentation_policy.py"):
            shutil.copyfile(flow.ROOT / ".github/scripts" / name, folder / name)
        readme = self.source / "README.md"
        readme.write_text("# Example\n", encoding="utf-8")
        base = self.commit("Install trusted fixture policy")
        self.git(self.source, "switch", "-c", "docs")
        for name in ("ge_validation_plan.py", "ge_documentation_policy.py"):
            (folder / name).write_text("raise RuntimeError('candidate must not run')\n", encoding="utf-8")
        readme.write_text("# Example\n\n[Missing](not-tracked.md)\n", encoding="utf-8")
        broken = self.commit("Propose policy edits and a broken link")
        readme.write_text("# Example\n\n[Tracked](shared.txt)\n", encoding="utf-8")
        valid = self.commit("Repair the documentation link")
        with patch.object(flow, "ROOT", self.source):
            with self.assertRaisesRegex(flow.Refused, "not-tracked.md"):
                flow.check_landed_policy(base, flow.local_squash(base, broken), use_base_copy=True)
            self.assertEqual(flow.check_landed_policy(base, flow.local_squash(base, valid),
                                                      use_base_copy=True), "full")

    def test_actual_landing_scope_can_widen_when_main_reverts_a_convergent_edit(self):
        scripts = self.source / ".github/scripts"
        scripts.mkdir(parents=True)
        for name in ("ge_validation_plan.py", "ge_documentation_policy.py"):
            shutil.copyfile(flow.ROOT / ".github/scripts" / name, scripts / name)
        source = self.source / "example.cpp"
        source.write_text("int kept = 0;\n", encoding="utf-8")
        base = self.commit("Install known fixture policy and source")
        self.git(self.source, "switch", "-c", "mixed-topic")
        source.write_text("int kept = 1;\n", encoding="utf-8")
        (self.source / "README.md").write_text("# Example\n", encoding="utf-8")
        head = self.commit("Update source and docs")
        self.git(self.source, "switch", "--detach", base)
        source.write_text("int kept = 1;\n", encoding="utf-8")
        tested_base = self.commit("Main independently includes the matching source change")
        source.write_text("int kept = 0;\n", encoding="utf-8")
        live_base = self.commit("Main later reverts its source change")
        with patch.object(flow, "ROOT", self.source):
            flow.ancestor(tested_base, live_base, "fixture historical base must be in live history")
            tested_tree = flow.local_squash(tested_base, head)
            current_tree = flow.local_squash(live_base, head)
            self.assertEqual(flow.check_landed_policy(tested_base, tested_tree), "docs")
            self.assertEqual(flow.check_landed_policy(live_base, current_tree), "full")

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
