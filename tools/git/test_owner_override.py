"""No-network tests for the explicit owner override route."""

from contextlib import redirect_stdout
import copy
import io
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
import owner_override as override

REPO = "Minu-Park/Fixture"
HEAD = "a" * 40
BASE = "b" * 40
OTHER = "c" * 40
MERGE = "d" * 40
TREE = "e" * 40
N = 57
REASON = "Owner requested this exact squash"


class Fixture:
    def __init__(self):
        owner = {"login": "Minu-Park", "id": 139185865, "type": "User"}
        self.account = owner.copy()
        self.repo = {"full_name": REPO, "owner": owner.copy(), "default_branch": "main"}
        self.pr = {"number": N, "state": "open", "merged": False, "draft": False,
                   "mergeable": True, "mergeable_state": "unstable",
                   "base": {"ref": "main", "sha": OTHER, "repo": self.repo},
                   "head": {"ref": "fixture-code", "sha": HEAD, "repo": self.repo},
                   "body": "Merge: delegator-only\nMerges after: #19"}
        self.commit = {"sha": MERGE, "parents": [{"sha": BASE}], "tree": {"sha": TREE}}
        self.refs = {"refs/heads/main": BASE, "refs/heads/fixture-code": HEAD,
                     f"refs/pull/{N}/head": HEAD}
        self.attempts = []
        self.reads = []
        self.hook = None
        self.ci = "missing"
        self.comparison = {"status": "ahead", "merge_base_commit": {"sha": MERGE}}
        self.refused = False

    def api(self, path, *, method="GET", fields=None):
        if method == "PUT":
            self.attempts.append((path, fields))
            if self.refused:
                raise RuntimeError("GitHub refused this merge under branch protection")
            self.pr.update(merged=True, state="closed", merge_commit_sha=MERGE)
            self.refs["refs/heads/main"] = MERGE
            return {"sha": MERGE, "merged": True}
        self.reads.append(path)
        if self.hook:
            self.hook(path)
        if path == "user":
            return copy.deepcopy(self.account)
        if path == f"repos/{REPO}":
            return copy.deepcopy(self.repo)
        if path == f"repos/{REPO}/pulls/{N}":
            return copy.deepcopy(self.pr)
        if path == f"repos/{REPO}/git/commits/{MERGE}":
            return copy.deepcopy(self.commit)
        if path == f"repos/{REPO}/compare/{MERGE}...{OTHER}":
            return copy.deepcopy(self.comparison)
        raise AssertionError(f"must not query unrelated checks or endpoints: {path} ({self.ci})")

    def git(self, *args):
        if args == ("check-ref-format", "refs/heads/fixture-code"):
            return ""
        if args[:3] == ("ls-remote", "--refs", "origin"):
            return "".join(f"{self.refs[ref]}\t{ref}\n" for ref in args[3:] if ref in self.refs)
        raise AssertionError(f"unexpected write or Git command: {args}")


class OwnerOverrideTests(unittest.TestCase):
    def setUp(self):
        self.f = Fixture()

    def run_route(self, *, head=HEAD, reason=REASON, dry_run=False):
        with redirect_stdout(io.StringIO()) as out:
            result = override.run(self.f.api, self.f.git, REPO, N, head, reason, dry_run=dry_run)
        return result, out.getvalue()

    def assert_no_write(self, message, **kwargs):
        with self.assertRaisesRegex(override.OverrideRefused, message):
            self.run_route(**kwargs)
        self.assertEqual(self.f.attempts, [])

    def test_exact_authenticated_owner_squash_with_every_local_gate_skipped(self):
        for conclusion in ("failed", "cancelled", "missing", "latest failed after an older success"):
            with self.subTest(ci=conclusion):
                self.f = Fixture()
                self.f.ci = conclusion
                merged, report = self.run_route()
                self.assertEqual(merged, MERGE)
                self.assertEqual(len(self.f.attempts), 1)
                path, request = self.f.attempts[0]
                self.assertEqual(path, f"repos/{REPO}/pulls/{N}/merge")
                self.assertEqual(set(request), {"sha", "merge_method", "commit_title", "commit_message"})
                self.assertEqual((request["sha"], request["merge_method"]), (HEAD, "squash"))
                self.assertIn("Explicit repository-owner override", request["commit_message"])
                self.assertNotIn(REASON, request["commit_message"])
                self.assertIn(REASON, report)
                self.assertIn("Skipped checks were not passed", report)
                self.assertIn(TREE, report)

    def test_dry_run_checks_actual_binding_but_never_writes(self):
        merged, report = self.run_route(dry_run=True)
        self.assertIsNone(merged)
        self.assertIn("DRY RUN: OWNER OVERRIDE", report)
        self.assertIn(BASE, report)
        self.assertEqual(self.f.attempts, [])

    def test_writer_with_same_name_but_wrong_id_cannot_override(self):
        self.f.account["id"] = 7
        self.assert_no_write("authenticated repository owner")

    def test_repository_transfer_cannot_grant_override(self):
        self.f.repo["owner"]["id"] = 7
        self.assert_no_write("canonical main repository")

    def test_full_exact_head_and_publicly_safe_reason_are_mandatory(self):
        for supplied in (None, "abc1234", OTHER):
            self.assert_no_write("expect-head", head=supplied)
        for reason in ("  ", None, "unsafe\nline", "unsafe\x1b[31m", "unsafe\u2028line", "x" * 141):
            self.assert_no_write("single-line", reason=reason)

    def test_nonempty_korean_reason_is_accepted_and_terminal_only(self):
        _, report = self.run_route(reason="오너가 이 커밋의 머지를 승인")
        self.assertIn("오너가", report)
        self.assertNotIn("오너가", self.f.attempts[0][1]["commit_message"])

    def test_canonical_main_same_repo_and_one_pr_required(self):
        variants = (("base", {"ref": "experiment", "repo": self.f.repo}),
                    ("head", {"ref": "fixture-code", "sha": HEAD, "repo": {"full_name": "Other/Fork"}}),
                    ("stack", {"number": 8, "size": 2, "position": 2}))
        for field, value in variants:
            with self.subTest(field=field):
                self.f = Fixture()
                self.f.pr[field] = value
                self.assert_no_write("same-repository|GitHub stack")

    def test_draft_unknown_conflict_or_already_merged_refuses(self):
        for field, value in (("draft", True), ("mergeable", None), ("mergeable", False), ("merged", True)):
            with self.subTest(field=field, value=value):
                self.f = Fixture()
                self.f.pr[field] = value
                self.assert_no_write("open, ready PR")

    def test_disagreeing_actual_head_ref_is_refused(self):
        self.f.refs["refs/heads/fixture-code"] = OTHER
        self.assert_no_write("head refs disagree")

    def test_target_moves_before_put_refuses(self):
        def hook(path):
            if path == f"repos/{REPO}/pulls/{N}" and self.f.reads.count(path) == 2:
                self.f.refs["refs/heads/main"] = OTHER
        self.f.hook = hook
        self.assert_no_write("main changed before")

    def test_skipped_local_gates_do_not_bypass_github_refusal(self):
        self.f.refused = True
        with self.assertRaisesRegex(override.OverrideRefused, "GitHub did not confirm.*branch protection"):
            self.run_route()
        self.assertEqual(len(self.f.attempts), 1)

    def test_unexpected_actual_parent_is_reported_after_single_confirmed_write(self):
        self.f.commit["parents"] = [{"sha": OTHER}]
        with self.assertRaisesRegex(override.OverrideRefused, "confirmed merge.*actual squash parent"):
            self.run_route()
        self.assertEqual(len(self.f.attempts), 1)

    def test_post_merge_target_advance_must_contain_actual_commit(self):
        def hook(path):
            if path.endswith(f"/git/commits/{MERGE}"):
                self.f.refs["refs/heads/main"] = OTHER
        self.f.hook = hook
        self.assertEqual(self.run_route()[0], MERGE)
        self.assertIn(f"repos/{REPO}/compare/{MERGE}...{OTHER}", self.f.reads)
        self.f = Fixture()
        self.f.hook = hook
        self.f.comparison = {"status": "diverged", "merge_base_commit": {"sha": BASE}}
        with self.assertRaisesRegex(override.OverrideRefused, "confirmed merge.*current main"):
            self.run_route()
        self.assertEqual(len(self.f.attempts), 1)

    def test_cli_override_never_enters_default_or_preview_gate(self):
        import merge_pr
        normal = "collect" if hasattr(merge_pr, "collect") else "eligibility"
        with (patch.object(merge_pr, "owner_squash") as requested,
              patch.object(merge_pr, normal, side_effect=AssertionError("entered normal merge gate")),
              patch.object(merge_pr, "preview_docs", side_effect=AssertionError("entered preview gate"))):
            self.assertEqual(merge_pr.main([str(N), "--owner-override", "--expect-head", HEAD,
                                           "--reason", REASON, "--dry-run"]), 0)
            requested.assert_called_once_with(N, HEAD, REASON, dry_run=True)

    def test_cli_opt_in_needs_explicit_arguments(self):
        script = Path(__file__).with_name("merge_pr.py")
        for flags in (["--owner-override"], ["--reason", REASON],
                      ["--owner-override", "--expect-head", HEAD, "--reason", REASON,
                       "--dry-run", "--preview-docs"]):
            invocation = subprocess.run([sys.executable, "-B", str(script), str(N), *flags],
                                        capture_output=True, encoding="utf-8")
            self.assertEqual(invocation.returncode, 2)
            self.assertRegex(invocation.stderr, r"\brequire(?:s)?\b")


if __name__ == "__main__":
    unittest.main()
