"""Unit and command-entrypoint tests; never access a real GitHub repository."""

from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import _workflow as flow
import merge_pr
import open_pr
import pr_status
import push
import validate_pr

BASE = "a" * 40
HEAD = "b" * 40
OTHER = "c" * 40
TREE = "d" * 40
MERGE = "f" * 40
BASE_TREE = "1" * 40
BRANCH = "topic/pr-tools"
PR = 77
REPO = flow.REPO


def pr_state(*, head=HEAD, base=BASE, draft=False, state="open", repo=REPO):
    return {
        "number": PR, "state": state, "draft": draft, "mergeable": True, "merge_commit_sha": MERGE,
        "user": {"login": "pr-author"}, "title": "Example change",
        "created_at": "2026-12-17T19:00:00Z",
        "body": "Context\nRefs #4\nCloses #8\n", "html_url": f"https://github.com/{REPO}/pull/{PR}",
        "head": {"ref": BRANCH, "sha": head, "repo": {"full_name": repo}},
        "base": {"ref": "main", "sha": base, "repo": {"full_name": REPO}},
    }


def review(state="APPROVED", *, reviewer="reviewer", head=HEAD, ident=1, association="COLLABORATOR"):
    actor_id = int.from_bytes(reviewer.encode("utf-8"), byteorder="big") % 100_000 + 200
    return {"state": state, "commit_id": head, "id": ident, "submitted_at": "2026-12-17T20:00:00Z",
            "node_id": f"review-node-{reviewer}-{ident}",
            "user": {"login": reviewer, "id": actor_id}, "author_association": association}


def review_node(row):
    return {"id": row["node_id"], "state": row["state"], "authorAssociation": row["author_association"],
            "author": {"login": row["user"]["login"], "databaseId": row["user"]["id"]},
            "commit": {"oid": row["commit_id"]}, "pullRequest": {"number": PR, "repository": {"nameWithOwner": REPO}},
            "body": row.get("body") or "", "submittedAt": row["submitted_at"], "lastEditedAt": None,
            "includesCreatedEdit": False, "isMinimized": False}


def run(*, ident=20, attempt=1, status="completed", conclusion="success",
        head=HEAD, base=BASE, event="workflow_dispatch", linked=PR, workflow=8, path=flow.WORKFLOW,
        trusted_head=None, branch="main"):
    return {
        "id": ident, "run_attempt": attempt, "run_number": ident,
        "status": status, "conclusion": conclusion,
        "head_sha": trusted_head or base, "head_branch": branch, "workflow_id": workflow,
        "event": event, "path": path, "repository": {"full_name": REPO},
        "display_title": f"GE PR #{linked} head {head} base {base}",
        "head_repository": {"full_name": REPO}, "pull_requests": [],
        "created_at": "2026-12-17T20:01:00Z", "actor": {"login": "dispatcher", "id": 79},
        "triggering_actor": {"login": "dispatcher", "id": 79},
    }


def verdict_step(name, conclusion="success"):
    return {"name": name, "status": "completed", "conclusion": conclusion}


def job(*, conclusion="success", name=flow.CHECK, head=BASE, run_id=20, attempt=1,
        proof=True, tree=TREE):
    steps = [verdict_step("Require all planned validation lanes")]
    if proof:
        steps.append(verdict_step(flow.validation_proof_title(pr_state(base=head), tree)))
    return {"name": name, "status": "completed", "conclusion": conclusion,
            "head_sha": head, "run_id": run_id, "run_attempt": attempt, "steps": steps}


def legacy_owner_job():
    result = job(name=flow.LEGACY_OWNER_APPROVAL_CHECK, proof=False)
    result["steps"].append(verdict_step(f"Verified owner approval v1 for {flow.dispatch_title(pr_state())} review owner-node"))
    return result


def actions_env(actor="dispatcher"):
    return {"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch",
            "GITHUB_REF": "refs/heads/main", "GITHUB_SHA": BASE, "GITHUB_REPOSITORY": REPO,
            "GITHUB_ACTOR": actor, "GITHUB_TRIGGERING_ACTOR": actor,
            "GITHUB_RUN_ID": "20", "GITHUB_RUN_ATTEMPT": "1"}


class Fake:
    """Fixture at the subprocess boundary for the real argparse and preflight code."""

    def __init__(self):
        self.pr_exists = True
        self.pr = pr_state()
        self.review_rows = [review()]
        self.comments = []
        self.prerequisites = {}
        self.runs = [run()]
        self.active_run = run()
        self.jobs = [job()]
        self.branch = BRANCH
        self.push_url = f"git@github.com:{REPO}.git"
        self.status = ""
        self.remote = {"main": BASE, BRANCH: HEAD}
        self.ancestor_error = False
        self.absent_ancestor_pairs = set()
        self.prefix_local = [HEAD]
        self.prefix_remote = HEAD
        self.writes = []
        self.calls = []
        self.permission = "write"
        self.merged_tree = TREE
        self.merged_parent = BASE
        self.preview_commit = MERGE
        self.preview_tree = TREE
        self.local_tree = TREE
        self.local_conflict = False
        self.landed_policy_error = None
        self.merge_rejected = False
        self.preview_parents = [BASE, HEAD]
        self.preview_refs_available = True
        self.historical_tree = TREE
        self.ci_scope = "full"
        self.landed_scope = "full"
        self.missing_ci_jobs = set()
        self.failed_ci_jobs = set()
        self.result_commit = "e" * 40
        self.pr_get_count = 0
        self.trusted_tools = True
        self.workflow_installed = True
        self.checkout_head = HEAD
        self.missing_commits = set()
        self.head_kind = "commit"
        self.permissions = {}
        self.changed_paths = []
        self.version = "2.0.0"
        self.author = "GE developer"
        self.message = "Scoped change"
        self.cleanup = True
        self.authenticated = {"login": "someone-else", "id": 44}
        self.review_node = {}
        self.review_nodes = {}
        self.dispatch_receipt = None
        self.run_reads = []

    def command(self, *args, input_text=None, timeout=120):
        self.calls.append(args)
        if args[0] == "git":
            return self.git(*args[1:])
        if args[0] == sys.executable:
            if args[1:3] == ("-B", "-c") or args[1:4] == ("-I", "-B", "-c"):
                assert args[-2:] == (self.remote["main"], self.local_tree), args
                if self.landed_policy_error:
                    raise flow.Refused(self.landed_policy_error)
                return self.landed_scope + "\n"
            raise AssertionError(args)
        assert args[:4] == ("gh", "api", "--hostname", "github.com"), args
        assert args[4] == "-X", args
        method = args[5]
        if args[6] == "user":
            assert method == "GET"
            return json.dumps(self.authenticated)
        if args[6] == "graphql":
            assert method == "POST"
            request = json.loads(input_text)
            assert request["query"].lstrip().startswith("query(")
            identifier = request["variables"]["id"]
            if identifier == self.review_node.get("id"):
                node = self.review_node
            elif identifier in self.review_nodes:
                node = self.review_nodes[identifier]
            else:
                row = next((row for row in self.review_rows if row.get("node_id") == identifier), None)
                node = review_node(row) if row else None
            return json.dumps({"data": {"node": node}})
        if args[6] == f"repos/{REPO}":
            return json.dumps({"full_name": REPO, "default_branch": "main",
                               "owner": {"login": "Minu-Park", "id": flow.OWNER_ID, "type": "User"}})
        path = next(x for x in args if x.startswith(f"repos/{REPO}/"))[len(f"repos/{REPO}/"):]
        return json.dumps(self.api(method, path, args, json.loads(input_text) if input_text else None))

    def git(self, operation, *args):
        if operation == "remote":
            return self.push_url + "\n"
        if operation == "check-ref-format":
            return ""
        if operation == "symbolic-ref":
            return self.branch + "\n"
        if operation == "status":
            return self.status
        if operation == "rev-parse":
            if args[0].startswith("--disambiguate="):
                return "\n".join(self.prefix_local) + "\n"
            if args[0].endswith("^{tree}"):
                return (self.preview_tree if args[0] == f"{self.preview_commit}^{{tree}}" else BASE_TREE) + "\n"
            return self.checkout_head + "\n"
        if operation == "cat-file":
            assert args[0] == "-t" and args[1] == HEAD
            if args[1] in self.missing_commits:
                raise flow.Refused("git no such object")
            return self.head_kind + "\n"
        if operation == "ls-remote":
            flag, remote, *refs = args
            assert (flag, remote) == ("--refs", "origin"), args
            advertised = {f"refs/heads/{ref}": oid for ref, oid in self.remote.items()}
            if self.preview_refs_available:
                advertised.update({f"refs/pull/{PR}/head": self.pr["head"]["sha"],
                                   f"refs/pull/{PR}/merge": self.preview_commit})
            return "".join(f"{advertised[ref]}\t{ref}\n" for ref in refs if ref in advertised)
        if operation == "replace":
            assert args == ("--list",)
            return ""
        if operation == "fetch":
            assert args[:5] == ("--no-tags", "--no-write-fetch-head", "--refmap=",
                                "--recurse-submodules=no", "--no-auto-maintenance"), args
            return ""
        if operation == "rev-list":
            assert args == ("--parents", "-n", "1", self.preview_commit)
            return " ".join([self.preview_commit, *self.preview_parents]) + "\n"
        if operation == "merge-tree":
            assert args[:1] == ("--write-tree",) and args[2] in (self.remote[BRANCH], self.checkout_head), args
            if self.local_conflict:
                raise flow.Refused("Git reports a content conflict")
            return (self.local_tree if args[1] == self.remote["main"] else self.historical_tree) + "\n"
        if operation == "merge-base":
            if args[0] == "--all":
                return BASE + "\n"
            if self.ancestor_error or tuple(args[1:]) in self.absent_ancestor_pairs:
                raise flow.Refused("git ancestry returns nonzero")
            return ""
        if operation == "show":
            oid, name = args[0].split(":", 1)
            if name == "CMakeLists.txt":
                return f"project(GraphicsEngine VERSION {self.version if oid in (HEAD, self.preview_commit, self.local_tree) else '2.0.0'})\n"
            if name == flow.WORKFLOW and not self.workflow_installed:
                raise flow.Refused("missing workflow on main")
            return (flow.ROOT / name).read_text(encoding="utf-8") if self.trusted_tools else "old tool\n"
        if operation == "diff":
            if args[:2] == ("--name-only", "-z"):
                return "\0".join(path for path in self.changed_paths if
                                 any(path == part or path.startswith(part + "/") for part in args[4:]))
            assert args[:2] == ("--no-ext-diff", "--check"), args
            return ""
        if operation == "log":
            return "\x1f".join([HEAD, self.author, "dev@example.com", "GE developer",
                                "dev@example.com", self.message]) + "\0\n"
        if operation == "push":
            assert "--force" not in args and not any(a.startswith("+") for a in args)
            self.writes.append((operation, args))
            self.remote[BRANCH] = HEAD
            self.pr["head"]["sha"] = HEAD
            return ""
        raise AssertionError((operation, args))

    def api(self, method, path, args, fields):
        if method != "GET":
            self.writes.append((method, path, fields))
        if path == "pulls":
            if method == "POST":
                self.pr_exists = True
                return pr_state(draft=fields["draft"])
            assert "--paginate" in args and "--slurp" in args
            return [[self.pr] if self.pr_exists else []]
        if path == f"pulls/{PR}":
            self.pr_get_count += 1
            return self.pr
        if path == f"pulls/{PR}/reviews":
            assert "--paginate" in args and "--slurp" in args
            return [self.review_rows[:1], self.review_rows[1:]]
        if path == f"issues/{PR}/comments":
            assert "--paginate" in args and "--slurp" in args
            return [self.comments]
        if path.startswith("commits/"):
            return {"sha": self.prefix_remote}
        if path in self.prerequisites:
            return self.prerequisites[path]
        if path.startswith("collaborators/"):
            username = path.split("/")[1]
            return {"permission": self.permissions.get(username, self.permission), "user": {"login": username}}
        if path == "actions/workflows/validation.yml":
            return {"path": flow.WORKFLOW, "id": 8, "state": "active"}
        if path == "actions/workflows/8/runs":
            assert "event=workflow_dispatch" in args and "branch=main" in args and "--slurp" in args
            oid = next((part.split("=", 1)[1] for part in args if part.startswith("head_sha=")), None)
            rows = [row for row in self.runs if oid is None or row["head_sha"] == oid]
            return [{"total_count": len(rows), "workflow_runs": rows}]
        if path == "actions/workflows/8/dispatches":
            assert method == "POST"
            assert f"X-GitHub-Api-Version: {flow.DISPATCH_API_VERSION}" in args
            return self.dispatch_receipt
        if path == "actions/runs/20":
            if self.run_reads:
                result = self.run_reads.pop(0)
                if isinstance(result, Exception):
                    raise result
                return result
            return self.active_run
        if path.startswith("actions/runs/"):
            assert "/attempts/" in path, path
            run_id, attempt = map(int, path.split("/")[2:5:2])
            row = next(row for row in self.runs if row["id"] == run_id)
            native = ("headless / headless (ubuntu-24.04)", "headless / headless (windows-2022)",
                      "linux-qt-vtk / qt-vtk", "windows-qt-vtk / windows-framebuffer")
            wrappers = ("headless", "linux-qt-vtk", "windows-qt-vtk")
            scope = native if self.ci_scope == "full" else wrappers
            concrete = [job(name=name, head=row["head_sha"], run_id=run_id, attempt=attempt, proof=False,
                            conclusion=("failure" if name in self.failed_ci_jobs else
                                        "skipped" if name in wrappers else "success"))
                        for name in ("Plan GE validation", *scope) if name not in self.missing_ci_jobs]
            jobs = self.jobs + concrete
            return {"total_count": len(jobs), "jobs": jobs}
        if path == f"pulls/{PR}/merge":
            if self.merge_rejected:
                raise flow.Refused("GitHub HTTP 405: required branch protection checks not met")
            if self.cleanup:
                self.remote.pop(BRANCH, None)
            return {"merged": True, "sha": self.result_commit}
        if path == f"git/commits/{self.result_commit}":
            return {"sha": self.result_commit, "tree": {"sha": self.merged_tree}, "parents": [{"sha": self.merged_parent}]}
        raise AssertionError((method, path, args, fields))


class ToolTest(unittest.TestCase):
    def setUp(self):
        self.fake = Fake()
        stub = patch.object(flow, "command", self.fake.command)
        stub.start()
        self.addCleanup(stub.stop)
        blobs = patch.object(flow, "git_blob", side_effect=lambda spec: self.fake.git("show", spec).encode("utf-8"))
        blobs.start()
        self.addCleanup(blobs.stop)

    def cli(self, module, *args, success=True):
        with contextlib.redirect_stdout(io.StringIO()) as stdout, contextlib.redirect_stderr(io.StringIO()) as stderr:
            result = module.main(list(args))
        message = stdout.getvalue() if success else stderr.getvalue()
        self.assertEqual(result, 0 if success else 1, stdout.getvalue() + stderr.getvalue())
        return message

    def merge_dry(self, *, success=True):
        return self.cli(merge_pr, str(PR), "--dry-run", success=success)

    def ci_observation(self, *, success=True):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = pr_status.main([str(PR), "--expect-head", HEAD, "--json"])
        result = json.loads(out.getvalue())
        self.assertEqual((code, result["eligible"]), (0, True) if success else (1, False), result)
        if success:
            return f"CI run {result['run'][0]} attempt {result['run'][1]}"
        return result["reason"]

    def test_plain_cli_imports_do_not_dirty_a_clean_tree(self):
        filenames = ("open_pr.py", "push.py", "merge_pr.py", "pr_status.py", "validate_pr.py")
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            for name in ("_workflow.py", *filenames):
                shutil.copyfile(flow.ROOT / "tools/git" / name, folder / name)
            clean_env = {key: value for key, value in os.environ.items() if not key.startswith("PYTHON")}
            for name in filenames:
                invocation = subprocess.run([sys.executable, str(folder / name), "--help"], env=clean_env,
                                            capture_output=True, text=True, check=False)
                self.assertEqual(invocation.returncode, 0, invocation.stderr)
            self.assertFalse((folder / "__pycache__").exists())

    def test_all_dry_runs_are_read_only(self):
        self.assertIn("Would squash", self.merge_dry())
        self.assertIn("Would push", self.cli(push, str(PR), "--dry-run"))
        self.fake.pr_exists = False
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn("Would open", self.cli(open_pr, "--dry-run", "--title", "Test", "--body-file", str(body)))
        self.assertEqual(self.fake.writes, [])

    def test_push_cannot_target_main_or_dirty_worktree(self):
        self.fake.branch = "main"
        self.assertIn("direct pushes", self.cli(push, "--dry-run", success=False))
        self.fake.branch = BRANCH
        self.fake.status = "?? local.txt"
        self.assertIn("uncommitted", self.cli(push, "--dry-run", success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_rejects_wrong_origin_before_api(self):
        self.fake.push_url = "https://github.com/not-owner/GraphicsEngine"
        self.assertIn("origin must have", self.cli(push, success=False))
        self.assertTrue(all(row[0] == "git" for row in self.fake.calls))

    def test_update_non_fast_forward_refused(self):
        self.fake.remote[BRANCH] = OTHER
        self.fake.pr = pr_state(head=OTHER)
        self.fake.absent_ancestor_pairs.add((OTHER, HEAD))
        self.assertIn("overwrite", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_allows_stale_pr_base_on_current_main_history(self):
        self.fake.remote["main"] = OTHER
        self.fake.absent_ancestor_pairs.add((OTHER, HEAD))
        for args in ((str(PR),), ()):
            self.assertIn("Would push", self.cli(push, *args, "--dry-run"))
        self.assertIn(("git", "diff", "--no-ext-diff", "--check", OTHER, self.fake.local_tree),
                      self.fake.calls)
        self.assertEqual(self.fake.writes, [])

    def test_push_current_base_keeps_existing_preflight(self):
        self.fake.landed_policy_error = "this should not run on a current branch"
        self.assertIn("Would push", self.cli(push, str(PR), "--dry-run"))
        self.assertFalse(any(row[:2] == ("git", "merge-tree") for row in self.fake.calls))

    def test_push_new_branch_still_requires_current_main(self):
        self.fake.pr_exists = False
        del self.fake.remote[BRANCH]
        self.fake.remote["main"] = OTHER
        self.fake.absent_ancestor_pairs.add((OTHER, HEAD))
        self.assertIn("does not include current main", self.cli(push, success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_refuses_conflict_empty_tree_or_failed_landed_policy(self):
        self.fake.absent_ancestor_pairs.add((BASE, HEAD))
        self.fake.local_conflict = True
        self.assertIn("clean prospective squash", self.cli(push, str(PR), success=False))
        self.fake.local_conflict = False
        tree = self.fake.local_tree
        self.fake.local_tree = BASE_TREE
        self.assertIn("has no changes", self.cli(push, str(PR), success=False))
        self.fake.local_tree = tree
        self.fake.landed_policy_error = "docs policy failed on prospective tree"
        self.assertIn("docs policy failed", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_refuses_pr_and_origin_head_disagreement(self):
        self.fake.remote[BRANCH] = OTHER
        self.assertIn("origin and GitHub disagree", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_refuses_stale_pr_base_outside_current_main_history(self):
        self.fake.remote["main"] = OTHER
        self.fake.absent_ancestor_pairs.add((BASE, OTHER))
        self.assertIn("not on the current main history", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_pr_base_metadata_can_refresh_but_head_cannot_change(self):
        self.fake.remote["main"] = OTHER
        with patch.object(push, "pull", side_effect=[pr_state(), pr_state(base=OTHER)]):
            self.assertIn("Would push", self.cli(push, str(PR), "--dry-run"))
        with patch.object(push, "pull", side_effect=[pr_state(), pr_state(base=OTHER, head=OTHER)]):
            self.assertIn("PR head or target changed", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_refuses_retarget_or_main_movement(self):
        retargeted = pr_state()
        retargeted["base"]["ref"] = "not-main"
        original_api = self.fake.api
        def changed_api(*args, **kwargs):
            row = original_api(*args, **kwargs)
            if isinstance(row, dict) and row.get("number") == PR and self.fake.pr_get_count == 2:
                return retargeted
            return row
        with patch.object(self.fake, "api", side_effect=changed_api):
            self.assertIn("must target main", self.cli(push, str(PR), success=False))
        with patch.object(push, "pull", side_effect=lambda _: pr_state()) as pull_pr:
            def moving_main(_):
                if pull_pr.call_count == 2:
                    self.fake.remote["main"] = OTHER
                return pr_state()
            pull_pr.side_effect = moving_main
            self.assertIn("main advanced during preflight", self.cli(push, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_push_verified_commit_only(self):
        self.fake.remote[BRANCH] = OTHER
        self.fake.pr = pr_state(head=OTHER)
        self.assertIn(HEAD, self.cli(push, str(PR), "--expect-head", HEAD))
        self.assertEqual(self.fake.writes, [
            ("push", ("--no-follow-tags", "--recurse-submodules=no", "origin",
                      f"{HEAD}:refs/heads/{BRANCH}")),
        ])

    def test_pr_does_not_publish_duplicate(self):
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn("already exists", self.cli(open_pr, "--title", "Test", "--body-file", str(body), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_open_pr_after_checked_push(self):
        self.fake.pr_exists = False
        self.fake.remote.pop(BRANCH)
        with tempfile.TemporaryDirectory() as temp:
            body = Path(temp) / "pr-body.md"
            body.write_text("Review this change", encoding="utf-8")
            self.assertIn(f"/pull/{PR}", self.cli(open_pr, "--draft", "--title", "Test", "--body-file", str(body)))
        self.assertEqual(self.fake.writes[0][0], "push")
        self.assertEqual(self.fake.writes[1], ("POST", "pulls", {
            "title": "Test", "body": "Review this change", "head": BRANCH, "base": "main", "draft": True,
        }))

    def test_merge_refuses_fork_draft_and_unknown_or_conflicting_github_mergeability(self):
        self.fake.pr = pr_state(repo="fork/GraphicsEngine")
        self.assertIn("no fork", self.merge_dry(success=False))
        self.fake.pr = pr_state(draft=True)
        self.assertIn("draft", self.merge_dry(success=False))
        self.fake.pr = pr_state()
        for mergeable in (None, False):
            self.fake.pr["mergeable"] = mergeable
            self.assertIn("not confirmed the PR is mergeable", self.merge_dry(success=False))

    def test_stale_self_comment_and_outsider_cannot_approve(self):
        self.fake.review_rows = [review(head=OTHER), review(reviewer="pr-author", ident=2),
                                 review("COMMENTED", ident=3), review(association="CONTRIBUTOR", ident=4)]
        self.assertIn("independent", self.merge_dry(success=False))
        self.fake.review_rows = [review()]
        self.fake.permissions["reviewer"] = "read"
        self.assertIn("independent", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_exact_conclusive_commented_review_does_not_need_native_approve(self):
        row = {**review("COMMENTED"), "body": "Code review\n리뷰: Dot\n\nRef evidence reviewed.\n\n판정: 승인"}
        self.fake.review_rows = [row]
        self.assertIn("reviewed by reviewer (independent)", self.merge_dry())
        self.fake.runs = []
        self.assertIn("no official manual CI run", self.ci_observation(success=False))
        self.assertFalse(self.fake.writes)

    def test_ordinary_comments_or_untrusted_self_or_stale_reviews_cannot_grant(self):
        body = f"리뷰: Dot\nhead {HEAD}\n\n판정: 승인"
        self.fake.comments = [{"id": 12, "user": {"login": "reviewer"}, "author_association": "COLLABORATOR",
                               "created_at": "2026-12-17T20:00:00Z", "body": body}]
        variants = [
            [],
            [{**review("COMMENTED", head=OTHER), "body": body}],
            [{**review("COMMENTED", reviewer="pr-author"), "body": body}],
            [{**review("COMMENTED", reviewer="reader"), "body": body}],
            [{**review("COMMENTED", association="CONTRIBUTOR"), "body": body}],
            [{**review("COMMENTED"), "body": "자체 리뷰: 지적 없음\n판정: 승인"}],
            [{**review("COMMENTED"), "body": "검토 결과: 지적 없음 (오너 승인 아님)\n리뷰: Dot"}],
        ]
        self.fake.permissions["reader"] = "read"
        for rows in variants:
            with self.subTest(rows=rows):
                self.fake.review_rows = rows
                self.assertIn("exact-head", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_commented_approval_keeps_latest_veto_even_with_ref_or_native_approval(self):
        green = {**review("COMMENTED", reviewer="a", ident=1), "body": "판정: 승인"}
        survivor = review(reviewer="b", ident=2)
        self.fake.review_rows = [green, survivor]
        self.assertIn("reviewed by a, b", self.merge_dry())
        for body in ("판정: 수정 필요", "판정: 승인\nRef\n- [P3·제안] Follow up",
                     "판정: 승인\nRef\nSuggestions: use the existing path"):
            with self.subTest(body=body):
                self.fake.review_rows = [green, survivor, {**green, "id": 3, "body": body}]
                self.assertIn("changes requested by a", self.merge_dry(success=False))
        self.fake.review_rows = [green, {**green, "id": 4, "state": "DISMISSED"}]
        self.assertIn("exact-head", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_independent_approval_requires_a_visible_exact_native_node(self):
        for state in ("COMMENTED", "APPROVED"):
            row = {**review(state), "body": "판정: 승인"}
            node_id = row["node_id"]
            for case in ("minimized", "edited", "absent-node", "missing-visibility", "different-actor",
                         "wrong-head", "wrong-pr", "foreign-repository", "different-body", "different-state"):
                with self.subTest(state=state, case=case):
                    node = review_node(row)
                    if case == "minimized":
                        node["isMinimized"] = True
                    elif case == "edited":
                        node["lastEditedAt"] = "2026-12-17T20:02:00Z"
                    elif case == "absent-node":
                        node = None
                    elif case == "missing-visibility":
                        del node["isMinimized"]
                    elif case == "different-actor":
                        node["author"]["databaseId"] += 1
                    elif case == "wrong-head":
                        node["commit"]["oid"] = OTHER
                    elif case == "wrong-pr":
                        node["pullRequest"]["number"] += 1
                    elif case == "foreign-repository":
                        node["pullRequest"]["repository"]["nameWithOwner"] = "another/GraphicsEngine"
                    elif case == "different-state":
                        node["state"] = "DISMISSED"
                    else:
                        node["body"] = "different body"
                    self.fake.review_rows = [row]
                    self.fake.review_nodes = {node_id: node}
                    self.merge_dry(success=False)
            self.fake.review_nodes = {}
            self.assertIn("reviewed by reviewer (independent)", self.merge_dry())
        self.assertFalse(self.fake.writes)

    def test_unverifiable_latest_approval_cannot_fall_back_to_same_writer_or_clear_a_veto(self):
        older = review("APPROVED")
        recent = {**review("COMMENTED", ident=3), "body": "판정: 승인"}
        self.fake.review_nodes = {recent["node_id"]: {**review_node(recent), "isMinimized": True}}
        self.fake.review_rows = [older, recent]
        self.assertIn("visible", self.merge_dry(success=False))

        different_writer = review(reviewer="another", ident=4)
        self.fake.review_rows.append(different_writer)
        self.assertIn("reviewed by another (independent)", self.merge_dry())
        prior_veto = {**review("COMMENTED", ident=2), "body": "판정: 수정 필요"}
        self.fake.review_rows.append(prior_veto)
        self.assertIn("visible", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_latest_declared_unrated_findings_block_older_exact_approval(self):
        for prior_state in ("COMMENTED", "APPROVED"):
            older = {**review(prior_state), "body": "판정: 승인"}
            other = review(reviewer="another", ident=4)
            for body in ("## Findings\n\n- Output is lost when the worker exits.",
                         "Findings: The exported result is the wrong type.",
                         "판정: 승인\n\nRef\n## Findings\n- Missing SDK coverage.",
                         "판정: 승인\n## 지적 사항\n- 실패 결과가 반영되지 않습니다."):
                with self.subTest(prior=prior_state, body=body):
                    self.fake.review_rows = [older, other, {**review("COMMENTED", ident=3), "body": body}]
                    self.assertIn("changes requested by reviewer", self.merge_dry(success=False))
            # Discussion by this writer or another (not a declared findings
            # section) is not consulted as a positive node or as a veto.
            self.fake.review_rows = [older, other,
                                     {**review("COMMENTED", ident=3), "body": "Could we discuss a follow-up?"},
                                     {**review("COMMENTED", reviewer="unrelated", ident=5),
                                      "body": "The findings from the previous version were archived."},
                                     {**review("COMMENTED", head=OTHER, ident=6),
                                      "body": "## Findings\n- Old head only."}]
            self.fake.review_nodes = {row["node_id"]: None for row in self.fake.review_rows[2:]}
            self.assertIn("reviewed by another, reviewer (independent)", self.merge_dry())
        self.assertFalse(self.fake.writes)

    def test_explicit_self_review_cannot_grant_or_clear_even_with_a_native_approval(self):
        older = review("APPROVED", reviewer="implementer")
        self.fake.review_rows = [older]
        self.assertIn("reviewed by implementer (independent)", self.merge_dry())
        alternate = review(reviewer="another", ident=4)
        prior_veto = {**review("COMMENTED", reviewer="implementer", ident=2), "body": "판정: 수정 필요"}
        for body in ("## 자체 리뷰: 지적 없음", "Self-review: I implemented this change.",
                     "<strong>자체 리뷰:</strong> 지적 없음"):
            with self.subTest(body=body):
                latest = {**review("APPROVED", reviewer="implementer", ident=3), "body": body}
                # The latest native submission should not simply fall back to
                # an older approval from the same self-declared implementer.
                self.fake.review_rows = [older, latest]
                self.assertIn("exact-head", self.merge_dry(success=False))
                self.fake.review_rows.append(alternate)
                self.assertIn("reviewed by another (independent)", self.merge_dry())
                self.fake.review_rows.append(prior_veto)
                self.assertIn("changes requested by implementer", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_later_declared_findings_survive_unsupported_coverage_formatting(self):
        older = review("APPROVED")
        alternate = review(reviewer="another", ident=4)
        coverages = ("<p>Coverage notes.</p>\n\n", "<!-- coverage bookkeeping -->\n\n",
                     "  \x60\x60\x60text\n  Coverage notes.\n  \x60\x60\x60\n\n",
                     "    \x60\x60\x60text\n    Indented audit note.\n\n")
        for state in ("APPROVED", "COMMENTED"):
            for coverage in coverages:
                with self.subTest(state=state, coverage=coverage):
                    latest = {**review(state, ident=3),
                              "body": coverage + "## Findings\n- The documented output is not produced.\n"}
                    self.fake.review_rows = [older, alternate, latest]
                    self.assertIn("changes requested by reviewer", self.merge_dry(success=False))
        # A visible but malformed/uncompleted declaration is not evidence that
        # findings were resolved, even without a usable approval line.
        self.fake.review_rows = [older, alternate, {**review("COMMENTED", ident=3), "body": "## Findings"}]
        self.assertIn("changes requested by reviewer", self.merge_dry(success=False))

        for remark in ("<p>Ordinary coverage conversation.</p>",
                       "<!--\n## Findings: Example kept in an HTML comment.\n-->",
                       "\x60\x60\x60text\n## Findings: Example inside a code excerpt.\n\x60\x60\x60"):
            with self.subTest(remark=remark):
                self.fake.review_rows = [older, {**review("COMMENTED", ident=3), "body": remark}]
                self.assertIn("reviewed by reviewer (independent)", self.merge_dry())
        self.assertFalse(self.fake.writes)

    def test_latest_effective_decision_controls(self):
        # Creation id order is not submission order for a review saved as a draft.
        later = review("CHANGES_REQUESTED", ident=1)
        later["submitted_at"] = "2026-12-17T21:00:00Z"
        self.fake.review_rows = [review(ident=2), later, review(reviewer="another", ident=3)]
        self.assertIn("changes requested", self.merge_dry(success=False))
        self.fake.review_rows[1]["state"] = "DISMISSED"
        self.assertIn("reviewed by another", self.merge_dry())

    def test_approval_with_blocking_finding_cannot_merge(self):
        self.fake.review_rows[0]["body"] = "판정: 승인\n- [P2] Behavior regresses\nRef\n- [P3] evidence"
        self.assertIn("changes requested", self.merge_dry(success=False))
        for heading in ("", "Ref\n", "## Evidence\n"):
            with self.subTest(heading=heading):
                self.fake.review_rows[0]["body"] = f"판정: 승인\n{heading}- [P3] actual finding"
                self.assertIn("changes requested", self.merge_dry(success=False))
                self.fake.review_rows[0]["body"] = f"판정: 승인\n{heading}- Coverage notes, not a finding"
                self.assertIn("Would squash", self.merge_dry())

    def test_trusted_native_red_comment_blocks_without_granting_approval(self):
        note = review("COMMENTED", ident=3, reviewer="checker")
        note["body"] = "판정: 수정 필요"
        self.fake.review_rows = [review(), note]
        self.assertIn("changes requested by checker", self.merge_dry(success=False))
        note["body"] = "판정: 승인\n2. Severity: [P1] Unsupported dependency"
        self.assertIn("changes requested by checker", self.merge_dry(success=False))
        for text in ("2. Severity: [P1] Actual issue", "판정: 수정 필요", "- P2： wrong output"):
            note["body"] = f"판정: 승인\nRef\n{text}"
            self.assertIn("changes requested by checker", self.merge_dry(success=False))
        note["body"] = "판정: 승인\nRef\n- P1::decode is a C++ symbol"
        self.fake.review_rows = [note]
        self.assertIn("reviewed by checker (independent)", self.merge_dry())

    def test_clean_explicit_comment_clears_only_own_textual_veto(self):
        old = {**review("COMMENTED", reviewer="a"), "body": "판정: 수정 필요"}
        clean = {**review("COMMENTED", reviewer="a", ident=2),
                 "body": "리뷰: Maintainer\n판정: 승인\n지적 사항:\n- 없음"}
        b = review(reviewer="b", ident=3)
        self.fake.review_rows = [clean, b, old]
        self.assertIn("reviewed by a, b", self.merge_dry())
        self.fake.review_rows = [old, clean, {**b, "state": "COMMENTED", "body": "판정: 승인"}]
        self.assertIn("reviewed by a, b", self.merge_dry())
        native_red = review("CHANGES_REQUESTED", reviewer="a")
        self.fake.review_rows = [native_red, clean, b]
        self.assertIn("changes requested by a", self.merge_dry(success=False))
        self.fake.review_rows = [old, clean, b, {**old, "user": {"login": "c"}, "id": 4}]
        self.assertIn("changes requested by c", self.merge_dry(success=False))

    def test_contradictory_native_approval_veto_is_textual_but_cannot_grant(self):
        original = review(reviewer="a")
        contradictory = {**review(reviewer="a", ident=2),
                         "body": "판정: 승인\n- [P2] Unresolved behavior"}
        reconciled = {**review("COMMENTED", reviewer="a", ident=3), "body": "판정: 승인"}
        other = review(reviewer="b", ident=4)
        self.fake.review_rows = [original, contradictory, other]
        self.assertIn("changes requested by a", self.merge_dry(success=False))
        self.fake.review_rows.append(reconciled)
        self.assertIn("reviewed by a, b", self.merge_dry())
        self.fake.review_rows.remove(other)
        self.assertIn("reviewed by a", self.merge_dry())
        self.fake.review_rows = [review("CHANGES_REQUESTED", reviewer="a"), contradictory, reconciled, other]
        self.assertIn("changes requested by a", self.merge_dry(success=False))

    def test_stale_implicit_or_forged_comment_cannot_clear_textual_veto(self):
        old = {**review("COMMENTED", reviewer="a"), "body": "판정: 수정 필요"}
        b = review(reviewer="b", ident=5)
        clean = {**review("COMMENTED", reviewer="a", ident=4), "body": "판정: 승인"}
        variants = [
            {**clean, "commit_id": OTHER},
            {**clean, "body": "LGTM"},
            {**clean, "body": "Ref\nThe reviewer wrote `판정: 승인`"},
            {**clean, "author_association": "CONTRIBUTOR"},
            {**clean, "user": {"login": "stranger"}, "body": "리뷰: a\n판정: 승인"},
            {**clean, "id": 6, "submitted_at": "2026-12-17T19:00:00Z"},
        ]
        for invalid in variants:
            with self.subTest(invalid=invalid):
                self.fake.review_rows = [old, b, invalid]
                self.assertIn("changes requested by a", self.merge_dry(success=False))

    def test_independent_route_blocks_explicit_p3_suggestions_even_with_native_approval(self):
        clean = review(reviewer="b", ident=5)
        for state in ("APPROVED", "COMMENTED"):
            for note in ("[P3·제안]", "[P3/suggestion]", "P3·제안", "Suggestions:", "Note: P3：", "[P3]"):
                with self.subTest(state=state, note=note):
                    row = {**review(state, reviewer="a", ident=2), "body": f"판정: 승인\n\n## Audit\n- {note} Wording"}
                    self.fake.review_rows = [row, clean]
                    self.assertIn("changes requested by a", self.merge_dry(success=False))
                    clean_followup = {**review(reviewer="a", ident=3),
                                      "body": "판정: 승인\n- P3::decode and P0–P3 coverage explained"}
                    self.fake.review_rows.append(clean_followup)
                    self.assertIn("Would squash", self.merge_dry())
        self.assertFalse(self.fake.writes)

    def test_old_green_or_wrong_event_never_substitute(self):
        self.fake.runs = [run(), run(ident=21, status="in_progress", conclusion=None)]
        self.assertIn("21 attempt 1", self.ci_observation(success=False))
        self.fake.runs = [run(event="push"), run(ident=22, event="pull_request"),
                          run(ident=21, path=".github/workflows/other.yml")]
        self.assertIn("no official manual", self.ci_observation(success=False))
        for wrong in (run(linked=78), run(head=OTHER),
                      run(trusted_head=HEAD), run(branch=BRANCH)):
            with self.subTest(wrong=wrong):
                self.fake.runs = [wrong]
                self.assertIn("no official manual", self.ci_observation(success=False))

    def test_manual_title_alone_does_not_prove_successful_validation(self):
        exact = run()
        self.fake.runs = [exact]
        self.assertIn("CI run", self.ci_observation())
        self.fake.jobs = [job(proof=False)]
        self.assertIn("lacks successful v3 proof", self.ci_observation(success=False))
        self.fake.jobs = [job()]
        for bad in ("wrong-input", "skipped", "duplicate-proof"):
            with self.subTest(bad=bad):
                step = dict(job()["steps"][1])
                steps = [verdict_step("Require all planned validation lanes"), step]
                if bad == "wrong-input":
                    step["name"] = step["name"].replace(HEAD, OTHER)
                if bad == "skipped":
                    step["conclusion"] = "skipped"
                if bad == "duplicate-proof":
                    steps.append(dict(step))
                self.fake.jobs = [{**job(), "steps": steps}]
                self.assertIn("lacks successful v3 proof", self.ci_observation(success=False))

    def test_operator_dispatch_does_not_read_reviews_or_local_validation_comments(self):
        self.fake.checkout_head = BASE
        self.fake.review_rows = [review("CHANGES_REQUESTED"), review(head=OTHER)]
        self.fake.comments = [{"body": f"Local Windows validation ({HEAD})\nResult: failed"}]
        args = (str(PR), "--expect-head", HEAD)
        self.assertIn("Would dispatch", self.cli(validate_pr, *args, "--dry-run"))
        self.assertEqual(self.fake.writes, [])
        self.assertIn("Dispatch accepted", self.cli(validate_pr, *args, "--dispatch"))
        endpoints = [call[6] for call in self.fake.calls if call[:2] == ("gh", "api")]
        self.assertFalse(any(path.endswith(("/reviews", "/comments")) or path == "graphql" for path in endpoints))
        self.assertEqual(self.fake.writes, [("POST", "actions/workflows/8/dispatches",
                                               {"ref": "main", "inputs": {"pr": str(PR), "head": HEAD, "base": BASE, "tree": TREE}})])

    def test_dispatch_receipt_links_only_the_verified_first_exact_run(self):
        self.fake.checkout_head = BASE
        self.fake.dispatch_receipt = {"workflow_run_id": 20, "html_url": "not-used"}
        self.fake.active_run.update(actor=dict(self.fake.authenticated), triggering_actor=dict(self.fake.authenticated))
        args = (str(PR), "--expect-head", HEAD, "--dispatch")
        expected_url = f"https://github.com/{REPO}/actions/runs/20"
        for reads in ([], [flow.Refused("not yet published")]):
            with self.subTest(reads=reads):
                self.fake.writes.clear()
                self.fake.run_reads = reads.copy()
                with patch.object(flow, "READ_BACKOFF", (0, 0, 0)):
                    self.assertIn(f"Run: {expected_url}", self.cli(validate_pr, *args))
                self.assertEqual(len(self.fake.writes), 1)

    def test_dispatch_stays_accepted_if_run_never_appears_or_does_not_match(self):
        self.fake.checkout_head = BASE
        self.fake.dispatch_receipt = {"workflow_run_id": 20}
        args = (str(PR), "--expect-head", HEAD, "--dispatch")
        lag = [flow.Refused("run unavailable")] * 3
        wrong_try = {**run(attempt=2), "actor": dict(self.fake.authenticated),
                     "triggering_actor": dict(self.fake.authenticated)}
        wrong_head = {**run(head=OTHER), "actor": dict(self.fake.authenticated),
                      "triggering_actor": dict(self.fake.authenticated)}
        for reads in (lag, [wrong_try] * 3, [wrong_head] * 3):
            with self.subTest(reads=reads):
                self.fake.writes.clear()
                self.fake.run_reads = reads.copy()
                with patch.object(flow, "READ_BACKOFF", (0, 0, 0)):
                    result = self.cli(validate_pr, *args)
                self.assertIn("Dispatch accepted", result)
                self.assertIn("exact run is not confirmed yet", result)
                self.assertIn("do not send another dispatch", result)
                self.assertNotIn(f"https://github.com/{REPO}/actions/runs/20", result)
                self.assertEqual(len(self.fake.writes), 1)
                self.assertEqual(self.fake.run_reads, [])

    def owner_setup(self):
        account = {"login": "Minu-Park", "id": flow.OWNER_ID}
        self.fake.checkout_head = BASE
        self.fake.pr["user"] = dict(account)
        self.fake.authenticated = dict(account)
        row = {**review("COMMENTED", reviewer="Minu-Park", association="OWNER"),
               "user": dict(account), "body": "판정: 승인\n\n지적 사항:\n- 없음\n\nRef\n- Coverage: All changed files.",
               "node_id": "owner-node"}
        self.fake.review_rows = [row]
        self.fake.active_run.update(actor=dict(account), triggering_actor=dict(account))
        self.fake.review_node = review_node(row)
        return row

    def owner_merge_setup(self, *, sole_owner_authored=True):
        row = self.owner_setup()
        if not sole_owner_authored:
            self.fake.pr["user"] = {"login": "teammate", "id": 725}
        self.fake.runs = [run()]
        self.fake.jobs = [job()]
        return row

    def test_owner_same_account_can_merge_after_another_writer_dispatches(self):
        for user_authored in (True, False):
            with self.subTest(user_authored=user_authored):
                row = self.owner_merge_setup(sole_owner_authored=user_authored)
                # Both facts bind the same head independently of time and of
                # which authorized collaborator starts the validation.
                row["submitted_at"] = self.fake.review_node["submittedAt"] = "2026-12-17T20:02:00Z"
                args = (str(PR), "--expect-head", HEAD)
                result = json.loads(self.cli(pr_status, *args, "--json"))
                self.assertEqual((result["review_mode"], result["review_record"], result["run"]),
                                 ("trusted-owner-account", "owner-node", [20, 1]))
        self.assertEqual(self.fake.writes, [])
        self.assertIn(self.fake.result_commit, self.cli(merge_pr, str(PR), "--expect-head", HEAD))
        self.assertEqual(self.fake.writes[0][:2], ("PUT", f"pulls/{PR}/merge"))
        self.assertEqual(self.fake.writes[0][2]["sha"], HEAD)

    def test_shared_owner_account_native_verdict_needs_no_extra_owner_statement(self):
        row = self.owner_merge_setup()
        body = ("Review of this exact change\n리뷰: Dot\n\n"
                "Coverage: Docs and the unchanged implementation.\n\n판정: 승인")
        row["body"] = self.fake.review_node["body"] = body
        evidence = json.loads(self.cli(pr_status, str(PR), "--expect-head", HEAD, "--json"))
        self.assertEqual(evidence["review_mode"], "trusted-owner-account")
        self.assertEqual(evidence["review_record"], "owner-node")
        self.assertEqual(evidence["run"], [20, 1])
        # The same declarative review still uses the immutable owner path
        # when the owner reviews another author's PR.
        self.fake.pr["user"] = {"login": "teammate", "id": 725}
        self.fake.review_node["lastEditedAt"] = "2026-12-17T20:03:00Z"
        self.assertIn("unedited", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_owner_display_label_or_plain_issue_comment_is_not_a_verdict(self):
        row = self.owner_merge_setup()
        row["body"] = self.fake.review_node["body"] = "검토 결과: 지적 없음 (오너 승인 아님)\n리뷰: Dot"
        self.fake.comments = [{"id": 14, "user": row["user"], "author_association": "OWNER",
                               "created_at": row["submitted_at"], "body": f"head {HEAD}\n\n판정: 승인"}]
        self.assertIn("latest exact-head owner-account", self.merge_dry(success=False))

    @staticmethod
    def historical_approval() -> str:
        return ("판정: 승인\n\n리뷰: Dot\n\n지적 사항:\n- 없음\n\nRef\n"
                f"- 이전 지적(`{OTHER[:7]}` [P2]): 이전 검증 범위를 구분해 수정됨. 회귀 테스트 확인.\n"
                "- 깊이 등급: 후속 변경 검토.\n")

    def test_resolved_historical_ref_is_allowed_only_in_authentic_current_native_approval(self):
        old = {**review("COMMENTED", head=OTHER, ident=8), "body": "판정: 수정 필요\n- [P2] 이전 문제"}
        body = self.historical_approval()
        for route in ("owner", "independent"):
            with self.subTest(route=route):
                current = self.owner_merge_setup() if route == "owner" else review("COMMENTED", ident=9)
                current["body"] = body
                self.fake.review_rows = [old, current]
                self.fake.review_node = review_node(current)
                self.assertIn("trusted-owner-account" if route == "owner" else "independent", self.merge_dry())
        stale = {**current, "commit_id": OTHER}
        for negative in (stale, {**current, "state": "CHANGES_REQUESTED"}, {**current, "state": "DISMISSED"}):
            self.fake.review_rows = [old, negative]
            self.merge_dry(success=False)
        self.fake.review_rows = [old, current]
        self.fake.review_node["lastEditedAt"] = "2026-12-17T20:02:00Z"
        self.assertIn("unedited", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    @staticmethod
    def compact_followup():
        path, symbol = ".github/scripts/qt-vtk-tests.txt", "GraphicsEngineEmbeddedPluginSdkTest"
        previous = {**review("COMMENTED", head=OTHER, ident=8),
                    "body": f"판정: 수정 필요\n\n지적 사항:\n- [P1] `{path}`: `{symbol}` 누락."}
        current = (f"판정: 승인\n\n**리뷰 결과 ({HEAD[:7]}, 후속 리뷰)**\n리뷰: Reviewer\n\n"
                   f"지적 사항:\n- 없음\n\nRef:\n"
                   f"- 이전 지적 해소: `[P1]` `{symbol}`가 `{path}`에 알파벳 정렬 위치로 추가됨 확인\n"
                   f"- 깊이 등급: (B) 후속 push 리뷰 (`{OTHER[:7]}..{HEAD[:7]}`)\n"
                   f"- 검토 범위: `{path}` (50개 항목 정렬·중복 없음·CTest 등록명 일치 확인)\n"
                   "- 직접 빌드·테스트 미실행\n")
        return previous, current

    def test_compact_followup_qualifies_in_authenticated_owner_merge_preflight(self):
        old, body = self.compact_followup()
        current = self.owner_merge_setup()
        current["body"] = body
        self.fake.review_rows = [old, current]
        self.fake.review_node = review_node(current)
        self.assertIn("trusted-owner-account", self.merge_dry())
        self.assertEqual(self.fake.writes, [])

    def test_compact_followup_does_not_hide_current_or_unbound_findings(self):
        old, body = self.compact_followup()
        kwargs = {"head": HEAD, "history": {OTHER, HEAD}, "prior_reviews": [old]}
        self.assertTrue(flow.clean_commented_approval(body, **kwargs))
        for change in (
            {"history": {HEAD}},
            {"history": {HEAD, OTHER, OTHER[:7] + "1" * 33}},
            {"history": {HEAD, OTHER, HEAD[:7] + "1" * 33}},
            {"prior_reviews": []},
            {"prior_reviews": [{**old, "author_association": "NONE"}]},
            {"prior_reviews": [{**old, "body": old["body"].replace("[P1]", "[P2]")}]},
            {"prior_reviews": [{**old, "body": old["body"].replace("GraphicsEngineEmbeddedPluginSdkTest", "OtherTest")}]},
            {"prior_reviews": [{**old, "body": old["body"].replace("qt-vtk-tests", "another-file")}]},
            {"prior_reviews": [{**old, "body": "```text\n" + old["body"] + "\n```"}]},
        ):
            with self.subTest(change=change):
                self.assertFalse(flow.clean_commented_approval(body, **(kwargs | change)))
        for malformed in (
            body.replace(f"..{HEAD[:7]}", f"..{BASE[:7]}"),
            body.replace(f"`{OTHER[:7]}..", f"`{HEAD[:7]}.."),
            body + f"- 깊이 등급: (B) 후속 push 리뷰 (`{OTHER[:7]}..{HEAD[:7]}`)\n",
            body.replace("- 없음", "- [P2] 새 테스트 실패"),
            body.replace("Ref:", "> Ref:"),
            body.replace("추가됨 확인", "미추가됨"),
            body.replace("추가됨 확인", "추가됨 확인. 아직 재수정 필요"),
            body + "- [P1] Same failure is still open.\n",
            body + "- Suggestions: a new check is necessary.\n",
        ):
            with self.subTest(malformed=malformed):
                self.assertFalse(flow.clean_commented_approval(malformed, **kwargs))

    def test_historical_ref_refuses_active_unknown_ambiguous_or_undelimited_findings(self):
        body = self.historical_approval()
        kwargs = {"head": HEAD, "history": {OTHER}}
        self.assertTrue(flow.clean_commented_approval(body, **kwargs))
        ambiguous = OTHER[:7] + "2" * 33
        for context in ({"head": HEAD, "history": set()},
                        {"head": HEAD, "history": {OTHER, ambiguous}},
                        {"head": OTHER, "history": {OTHER}}):
            self.assertFalse(flow.clean_commented_approval(body, **context))
        for invalid in (
            body.replace("판정: 승인", "판정: 수정 필요"),
            body.replace("판정: 승인", "Coverage only"),
            body.replace("- 없음", "- [P2] 현재 실패"),
            body.replace("Ref\n", "논의\n"),
            body.replace("Ref\n", "> Ref\n"),
            body.replace("Ref\n", "    Ref\n"),
            body.replace("Ref\n", "```text\nRef\n") + "```\n",
            body.replace("Ref\n", "Ref\n```text\n") + "```\n",
            body.replace("수정됨.", "미수정됨."),
            body.replace("수정됨.", "수정됨. 아직 재수정 필요."),
            body.replace("구분해 수정됨.", "구분해야 한다. 이전 문서는 수정됨."),
            body.replace("[P2]", "[P2·제안]"),
            body.replace("수정됨.", "수정됨. [P3] 추가 제안."),
            body + "- [P0] Current error.\n",
            body + "- Suggestions: address this first.\n",
            body + "Ref\n- Other audit.\n",
            body + "\n## Current Findings\n- Bad behavior.\n",
        ):
            with self.subTest(invalid=invalid):
                self.assertFalse(flow.clean_commented_approval(invalid, **kwargs))

    def test_commented_approval_needs_one_visible_standalone_verdict(self):
        self.assertTrue(flow.clean_commented_approval("판정: 승인"))
        self.assertTrue(flow.clean_commented_approval("Files checked.\n\n## **판정: 승인**"))
        for body in ("discussion only", "Ref\nThey wrote '판정: 승인'",
                     "판정: 승인 by Dot", "판정: 승인\n판정: 승인", "판정: 승인\n판정: 수정 필요",
                     "    판정: 승인", "> 판정: 승인", "\x60\x60\x60text\n판정: 승인\n\x60\x60\x60",
                     "<!--\n판정: 승인\n-->", "자체 리뷰: 지적 없음\n판정: 승인",
                     "판정: 승인\n## Findings\n- actual unsupported edge"):
            with self.subTest(body=body):
                self.assertFalse(flow.clean_commented_approval(body))

    def test_exact_head_approval_and_authentic_successful_ci_are_both_required(self):
        self.owner_merge_setup()
        self.fake.review_rows = []
        self.assertIn("exact-head", self.merge_dry(success=False))
        self.owner_merge_setup()
        self.fake.runs = []
        self.assertIn("no official manual CI run", self.ci_observation(success=False))
        self.owner_merge_setup()
        self.fake.review_rows.append(review("CHANGES_REQUESTED", ident=4))
        self.assertIn("changes requested", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_verified_owner_review_stays_fail_closed_on_same_head(self):
        for case in ("current-p3", "hidden", "edited", "identity", "association", "dismissed",
                     "later-comment", "latest-reopened", "stale-review", "node-moved",
                     "missing-schema", "windows-failure"):
            with self.subTest(case=case):
                row = self.owner_merge_setup()
                self.fake.comments = []
                if case == "current-p3":
                    row["body"] = self.fake.review_node["body"] = "판정: 승인\n지적 사항:\n- [P3·제안] Clarify"
                elif case == "identity":
                    row["user"]["id"] = 999
                elif case == "association":
                    row["author_association"] = "COLLABORATOR"
                elif case == "hidden":
                    self.fake.review_node["isMinimized"] = True
                elif case == "edited":
                    self.fake.review_node["lastEditedAt"] = "2026-12-17T20:00:01Z"
                elif case == "dismissed":
                    row["state"] = "DISMISSED"
                elif case in ("latest-reopened", "later-comment"):
                    extra = {"state": "CHANGES_REQUESTED"} if case == "latest-reopened" else {"body": "Not approved."}
                    self.fake.review_rows.append({**row, "id": row["id"] + 1, **extra})
                elif case == "stale-review":
                    row["commit_id"] = OTHER
                elif case == "node-moved":
                    self.fake.review_node["body"] = "native node was edited"
                elif case == "missing-schema":
                    self.fake.review_node.pop("lastEditedAt")
                else:
                    self.fake.comments = [{"id": 5, "created_at": "2026-12-17T20:00:00Z",
                                           "user": {"login": "tester"}, "author_association": "OWNER",
                                           "body": f"Local Windows validation ({HEAD})\nResult: failed"}]
                self.merge_dry(success=False)
        self.assertEqual(self.fake.writes, [])

    def test_fresh_review_can_replace_older_review_without_retesting_exact_same_commit(self):
        row = self.owner_merge_setup()
        self.fake.review_rows.append({**row, "id": row["id"] + 1, "node_id": "new-owner-node",
                                      "submitted_at": "2026-12-17T20:02:00Z"})
        self.fake.review_node.update(id="new-owner-node", submittedAt="2026-12-17T20:02:00Z")
        result = json.loads(self.cli(pr_status, str(PR), "--expect-head", HEAD, "--json"))
        self.assertEqual((result["review_record"], result["run"]), ("new-owner-node", [20, 1]))
        self.assertFalse(self.fake.writes)

    def test_no_legacy_owner_or_v1_independent_proof_is_promoted(self):
        for route in ("owner", "independent"):
            for old_jobs in (
                [job(name=flow.LEGACY_OWNER_CHECK)], [legacy_owner_job()], [legacy_owner_job(), job()],
                [{**job(), "steps": [verdict_step("Require all planned validation lanes"),
                                     verdict_step(f"Verified {flow.dispatch_title(pr_state())}")]}],
            ):
                with self.subTest(route=route, job_names=[j["name"] for j in old_jobs]):
                    self.owner_merge_setup()
                    if route == "independent":
                        self.fake.review_rows.append(review(ident=4))
                    self.fake.jobs = old_jobs
                    self.ci_observation(success=False)
        self.assertFalse(self.fake.writes)

    def test_merge_fails_closed_if_the_review_changes_while_reading_evidence(self):
        row = self.owner_merge_setup()
        before = [row]
        after = [row, {**row, "id": row["id"] + 1, "state": "CHANGES_REQUESTED"}]
        with patch.object(flow, "pages", side_effect=[before, after]):
            self.assertIn("review records changed", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_new_proof_rejects_untrusted_dispatchers_and_incomplete_lanes(self):
        for case in ("read-only-actor", "different-identity", "missing-actor", "missing-gate", "skipped-gate"):
            with self.subTest(case=case):
                self.owner_merge_setup()
                self.fake.permissions.clear()
                if case == "read-only-actor":
                    self.fake.permissions["dispatcher"] = "read"
                elif case == "different-identity":
                    self.fake.runs[0]["triggering_actor"]["id"] = 123
                elif case == "missing-actor":
                    del self.fake.runs[0]["actor"]
                elif case == "missing-gate":
                    self.fake.jobs[0]["steps"].pop(0)
                else:
                    self.fake.jobs[0]["steps"][0]["conclusion"] = "failure"
                self.ci_observation(success=False)
        self.assertFalse(self.fake.writes)

    def test_independent_current_native_review_retains_its_own_route(self):
        self.owner_merge_setup()
        self.fake.review_rows.append({**review(ident=4), "submitted_at": "2026-12-17T20:02:00Z"})
        result = json.loads(self.cli(pr_status, str(PR), "--expect-head", HEAD, "--json"))
        self.assertEqual((result["review_mode"], result["review_record"], result["run"]),
                         ("independent", "review-node-reviewer-4", [20, 1]))
        self.assertFalse(self.fake.writes)
        self.assertEqual(sum(call[6:7] == ("graphql",) for call in self.fake.calls), 1)

    def test_owner_audit_prose_does_not_require_any_heading(self):
        verdict = "판정: 승인\n"
        empty = "지적 사항:\n- 없음\n"
        prose = ("- 깊이 (A) 전체 리뷰: `src/example.cpp` 확인.\n"
                 "- 별도 probe·직접 빌드/테스트 미실행(검증 근거 기록).\n")
        self.assertTrue(flow.clean_commented_approval(verdict + empty))
        for heading in ("", "Ref:\n", "Ref ：\n", "## Evidence\n", "검토 방법:\n",
                        "Ref: Evidence details\n", "> Ref:\n", "    Ref:\n"):
            with self.subTest(heading=heading):
                self.assertTrue(flow.clean_commented_approval(verdict + empty + "\n" + heading + prose))
                self.assertTrue(flow.clean_commented_approval(verdict + heading + prose + "\n" + empty))
        for audit in ("", "## Coverage\nEverything checked.", "Ref\nRef:\nnext paragraph", "```text\nFindings: example (not a declaration)\n```",
                      "Findings from a previous build were archived.", "## Review\n- Files and tests checked."):
            with self.subTest(audit=audit):
                self.assertTrue(flow.clean_commented_approval(verdict + empty + "\n" + audit))
        # A real section boundary also ends a completed empty block without a blank line.
        self.assertTrue(flow.clean_commented_approval(verdict + empty + "Coverage:\n" + prose))
        self.assertTrue(flow.clean_commented_approval(verdict + empty + "## Verification\n" + prose))

    def test_owner_audit_prose_cannot_hide_vetoes_or_forge_empty_findings(self):
        verdict = "판정: 승인\n"
        empty = "지적 사항:\n- 없음\n"
        bodies = {
            "empty heading without declaration": "지적 사항:",
            "heading without empty declaration": "지적 사항:\n## Coverage\nEverything checked.",
            "untagged finding in declared block": "지적 사항:\n- Fix invalid output",
            "untagged finding appended to declared block": empty + "- Fix invalid output",
            "untagged finding on same line": "지적 사항: wrong output",
            "hidden HTML context": '<span style="display:none">\n' + empty + "</span>",
            "hidden empty finding": "지적 사항:\n<!--\n- 없음\n-->",
            "indented empty finding": "지적 사항:\n    - 없음",
            "indented findings authority": "    지적 사항: 없음",
            "quoted findings authority": "> 지적 사항: 없음",
            "fenced empty finding": "지적 사항:\n```text\n- 없음\n```",
            "fenced findings cannot fill a declared section": "지적 사항:\n```text\n" + empty + "```",
            "quoted fence cannot fill a declared section": "지적 사항:\n> ```text\n> 지적 사항: 없음\n> ```",
        }
        for case, body in bodies.items():
            with self.subTest(case=case):
                self.assertFalse(flow.clean_commented_approval(verdict + body))
        for heading in ("", "Ref:\n", "## Audit\n"):
            for veto in (
                "> - P1: current data loss", "- Note: [P2] wrong mapping",
                "- Note: [Severity: P0] loss", "- 수정 필요 ： 문서 수정",
                "- 이전 `[P3·제안]` 해결됨", "- Previously resolved: [P1] bad import",
                "```text\n[P3·제안] quoted\n```", "- Prior P3 · 제안 resolved",
                "- Notes, **Suggestion** ： tighten this.", "- 결론 포함: 판정 : 수정 필요",
                "판정: 승인", "## Findings:\n- New broken output", "- Current findings: new issue",
            ):
                with self.subTest(heading=heading, veto=veto):
                    self.assertFalse(flow.clean_commented_approval(verdict + empty + "\n" + heading + veto))
                    self.assertFalse(flow.clean_commented_approval(verdict + heading + veto + "\n\n" + empty))

    def test_owner_review_markup_is_not_hidden_by_an_inline_or_ended_quote_fence(self):
        prefix = "판정: 승인\n지적 사항: 없음\n\n"
        for markup in (
            "```code```\n",
            "```foo`bar\n",
            "> ```text\n> tool output\n",
            "> ```text\n> tool output\n\n",
            "> > ```text\n> > tool output\n> normal quoted text\n",
        ):
            with self.subTest(markup=markup):
                self.assertTrue(flow.clean_commented_approval(prefix + markup + "Ordinary audit prose."))
                for following in (
                    "## Findings:\n- Additional finding",
                    "<!-- hidden note -->",
                    "<span style='display:none'>hidden note</span>",
                ):
                    with self.subTest(following=following):
                        self.assertFalse(flow.clean_commented_approval(prefix + markup + following))
        # The first shallower line is outside the nested code block, even
        # when there is still an outer quote and no intervening blank.
        self.assertFalse(flow.clean_commented_approval(
            prefix + "> > ```text\n> > output\n> ## Findings:\n> - Additional finding"))

    def test_owner_review_declines_fences_in_ambiguous_markdown_containers(self):
        verdict = "판정: 승인\n\n"
        empty = "지적 사항: 없음\n\n"
        for opener in (
            "- Coverage:\n  ```text\n",
            "  ```text\n",
            "\t~~~text\n",
            "- ```text\n",
            "1. ```text\n",
            "> - ```text\n",
            "  > ```text\n",
            ">  > ```text\n",
            ">  ```text\n",
        ):
            with self.subTest(opener=opener):
                # A dedented heading does not belong to a list item's fence.
                self.assertFalse(flow.clean_commented_approval(
                    verdict + empty + opener + "  Test output\n\n## Findings:\n- Additional finding"))
                self.assertFalse(flow.clean_commented_approval(
                    verdict + empty + opener + "  Test output\n\n<!-- outside the snippet -->"))
                # Unindented content in an indented fence may still render as
                # code. It cannot become the mandatory visible approval field.
                self.assertFalse(flow.clean_commented_approval(verdict + opener + empty + "```"))
        for snippet in ("\x60\x60\x60text\nTest output\n  \x60\x60\x60\n",
                        "> \x60\x60\x60text\n> Test output\n>   \x60\x60\x60\n"):
            with self.subTest(ambiguous_close=snippet):
                self.assertFalse(flow.clean_commented_approval(
                    verdict + empty + snippet + "## Findings:\n- Additional finding"))
        self.assertTrue(flow.clean_commented_approval(verdict + empty + "1. ```inline```\n- ordinary notes"))

    def test_owner_review_preserves_valid_fences_and_checks_the_global_markers(self):
        prefix = "판정: 승인\n지적 사항: 없음\n\n"
        snippets = (
            "````text\n```\nFindings: example log\n````",
            "~~~ `tool`\nFindings: example log\n~~~",
            "> ```text\n> > ```\n> Findings: example log\n> ```",
            "> > ```text\n> > Findings: example log\n> > ```",
        )
        for snippet in snippets:
            with self.subTest(snippet=snippet):
                self.assertTrue(flow.clean_commented_approval(prefix + snippet))
                self.assertFalse(flow.clean_commented_approval(
                    prefix + snippet.replace("Findings: example log", "[P3·제안] explicit advisory")))
                self.assertFalse(flow.clean_commented_approval(
                    prefix + snippet + "\n## Findings:\n- Additional finding"))
        self.assertTrue(flow.clean_commented_approval(
            "판정: 승인\n\n> ```text\n> tool output\n지적 사항: 없음"))

    def test_owner_review_rejects_inline_priorities_and_compound_decisions(self):
        prefix = "판정: 승인\n지적 사항: 없음\n\n"
        for line in (
            "- Note: P1: current data loss",
            "- Note: Severity: P0: crash",
            "- P1： current data loss",
            "- `P1:` crash",
            "- Note: `P1`： error",
            "> **P2** : regression",
            "- 재판정: 수정 필요",
            "- 최종판정: 변경 요청",
            "- 요약: **최종판정** ： `수정 필요`",
            "- 검토판정: 승인",
            "- 최종판정: 반려",
        ):
            for heading in ("", "Ref:\n", "## Evidence\n"):
                with self.subTest(line=line, heading=heading):
                    self.assertFalse(flow.clean_commented_approval(prefix + heading + line))

    def test_owner_review_does_not_mistake_code_scope_or_ordinary_prose_for_findings(self):
        prefix = "판정: 승인\n지적 사항: 없음\n\n"
        for line in (
            "- P1::decode describes a C++ scope",
            "- Notes: `P1::Uploader::load` and `P0::Frame` were read",
            "- Doxygen refers to **P2::hasValue**",
            "- 품질판정: nominal output class",
            "- 코드 검사: `final_verdict_counter`와 여러 후보 단계를 확인했습니다.",
        ):
            for heading in ("", "Ref:\n", "## Evidence\n"):
                with self.subTest(line=line, heading=heading):
                    self.assertTrue(flow.clean_commented_approval(prefix + heading + line))

    def test_owner_merge_rejects_advisories_and_other_trusted_vetoes(self):
        for line in ("- [P3·제안] tighten this", "- [P3/suggestion] clarify", "Ref\n- [P3] zero findings",
                     "- P3·제안 refine", "- this requires fixing", "Suggestions: polish",
                     "판정: 승인", "판정: 수정 필요"):
            with self.subTest(line=line):
                row = self.owner_merge_setup()
                row["body"] = "판정: 승인\n지적 사항: 없음\n" + line
                self.fake.review_node["body"] = row["body"]
                self.merge_dry(success=False)
        self.owner_merge_setup()
        self.fake.review_rows.append(review("CHANGES_REQUESTED", ident=4))
        self.assertIn("changes requested", self.merge_dry(success=False))
        self.assertFalse(self.fake.writes)

    def test_manual_dispatch_rejects_untrusted_checkout_bootstrap_draft_and_read_only_actor(self):
        validate = (str(PR), "--expect-head", HEAD, "--dispatch")
        self.assertIn("checked-out current main", self.cli(validate_pr, *validate, success=False))
        self.fake.checkout_head = BASE
        self.fake.workflow_installed = False
        self.assertIn("not installed on main", self.cli(validate_pr, *validate, success=False))
        self.fake.workflow_installed = True
        self.fake.pr = pr_state(draft=True)
        self.assertIn("draft", self.cli(validate_pr, *validate, success=False))
        self.fake.pr = pr_state()
        self.fake.permissions["someone-else"] = "read"
        self.assertIn("write authority", self.cli(validate_pr, *validate, success=False))
        self.assertEqual(self.fake.writes, [])

    def test_dispatch_uses_server_result_instead_of_requiring_main_in_pr(self):
        self.fake.checkout_head = BASE
        common = (str(PR), "--expect-head", HEAD)
        self.fake.absent_ancestor_pairs.add((BASE, HEAD))
        for action in ("--dry-run", "--dispatch"):
            self.assertIn(TREE, self.cli(validate_pr, *common, action))
        self.assertEqual(self.fake.writes[0][2]["inputs"],
                         {"pr": str(PR), "head": HEAD, "base": BASE, "tree": TREE})

    def test_preview_refuses_conflict_missing_or_wrong_test_merge_and_does_not_dispatch(self):
        self.fake.checkout_head = BASE
        common = (str(PR), "--expect-head", HEAD, "--dispatch")
        for change, value, reason in (
                ("preview_refs_available", False, "test merge ref unavailable"),
                ("preview_parents", [OTHER, HEAD], "exact live main and PR head"),
                ("preview_parents", [BASE, OTHER], "exact live main and PR head"),
                ("preview_commit", OTHER, "test-merge refs disagree"),
                ("preview_tree", BASE_TREE, "no changes")):
            with self.subTest(change=change, value=value), patch.object(self.fake, change, value):
                self.assertIn(reason, self.cli(validate_pr, *common, success=False))
        self.fake.pr["mergeable"] = False
        self.assertIn("not confirmed the PR is mergeable", self.cli(validate_pr, *common, success=False))
        self.assertEqual(self.fake.writes, [])

    def test_previous_ci_validates_its_original_tree_not_the_materially_changed_live_tree(self):
        self.fake.runs = [run(base=OTHER)]
        self.fake.jobs = [job(head=OTHER)]
        self.fake.local_tree = "2" * 40
        self.fake.merged_tree = self.fake.local_tree
        self.fake.preview_refs_available = False
        self.fake.pr["merge_commit_sha"] = None
        self.fake.pr["base"]["sha"] = OTHER
        report = json.loads(self.cli(pr_status, str(PR), "--expect-head", HEAD, "--json"))
        self.assertEqual((report["tested_base"], report["tested_tree"], report["tree"], report["run"]),
                         (OTHER, TREE, self.fake.local_tree, [20, 1]))
        self.assertIn("CI run 20 attempt 1", self.merge_dry())
        for attr, value, message in (
                ("historical_tree", "3" * 40, "successful v3 proof"),
                ("absent_ancestor_pairs", {(OTHER, BASE)}, "not an ancestor"),
                ("runs", [run(base=OTHER), run(ident=23, status="completed", conclusion="failure")],
                 "completed/failure"),
                ("runs", [run(base=OTHER), run(ident=23, base=OTHER, status="in_progress", conclusion=None)],
                 "in_progress/None")):
            with self.subTest(attr=attr), patch.object(self.fake, attr, value):
                self.assertIn(message, self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_v2_exact_head_proof_is_not_a_validated_squash_tree(self):
        self.fake.jobs[0]["steps"][1] = verdict_step(f"Verified GE validation v2 for {flow.dispatch_title(pr_state())}")
        self.assertIn("successful v3 proof", self.ci_observation(success=False))

    def test_actions_admission_checks_dispatch_authority_and_exact_remote_binding(self):
        self.fake.checkout_head = BASE
        admission = (str(PR), "--expect-head", HEAD, "--expect-base", BASE, "--expect-tree", TREE, "--admit")
        for case in ("approved", "actor-permission", "actor-login", "actor-id", "wrong-head", "draft",
                     "wrong-run", "wrong-main", "not-dispatch", "wrong-tree"):
            with self.subTest(case=case):
                env = actions_env()
                self.fake.permissions.clear()
                self.fake.active_run = run()
                self.fake.remote = {"main": BASE, BRANCH: HEAD}
                self.fake.pr = pr_state()
                self.fake.preview_tree = TREE
                if case == "actor-permission":
                    self.fake.permissions["dispatcher"] = "read"
                elif case == "actor-login":
                    env["GITHUB_TRIGGERING_ACTOR"] = "someone-else"
                elif case == "actor-id":
                    self.fake.active_run["triggering_actor"]["id"] = 999
                elif case == "wrong-head":
                    self.fake.remote[BRANCH] = OTHER
                elif case == "draft":
                    self.fake.pr["draft"] = True
                elif case == "wrong-run":
                    self.fake.active_run["display_title"] = "not the exact PR"
                elif case == "wrong-main":
                    self.fake.remote["main"] = OTHER
                elif case == "not-dispatch":
                    env["GITHUB_EVENT_NAME"] = "pull_request"
                elif case == "wrong-tree":
                    self.fake.preview_tree = OTHER
                with patch.dict(os.environ, env, clear=True):
                    self.cli(validate_pr, *admission, success=(case == "approved"))
        self.assertEqual(self.fake.writes, [])

    def test_actions_admission_never_reads_review_records_even_if_absent_or_vetoed(self):
        self.fake.checkout_head = BASE
        self.fake.pr["body"] = "Merges after: #42"
        args = (str(PR), "--expect-head", HEAD, "--expect-base", BASE, "--expect-tree", TREE, "--admit")
        for rows in ([], [review("CHANGES_REQUESTED")], [review(head=OTHER)]):
            with self.subTest(rows=rows):
                self.fake.review_rows = rows
                self.fake.calls.clear()
                with patch.dict(os.environ, actions_env(), clear=True):
                    self.assertIn("Admitted", self.cli(validate_pr, *args))
                endpoints = [call[6] for call in self.fake.calls if call[:2] == ("gh", "api")]
                self.assertFalse(any(path.endswith(("/reviews", "/comments", "/42")) or path == "graphql"
                                     for path in endpoints))
        self.assertFalse(self.fake.writes)

    def test_rerun_cannot_use_cached_clean_admission_even_with_green_proof(self):
        self.fake.runs = [run(ident=19), run(attempt=2)]
        self.fake.jobs = [job(attempt=2)]
        self.assertIn("fresh manual dispatch", self.ci_observation(success=False))
        env = {"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch",
               "GITHUB_REF": "refs/heads/main", "GITHUB_SHA": BASE, "GITHUB_REPOSITORY": REPO,
               "GITHUB_ACTOR": "dispatcher", "GITHUB_TRIGGERING_ACTOR": "rerunner",
               "GITHUB_RUN_ID": "20", "GITHUB_RUN_ATTEMPT": "2"}
        self.fake.checkout_head = BASE
        self.fake.active_run["run_attempt"] = 2
        with patch.dict(os.environ, env, clear=True):
            self.assertIn("fresh manual dispatch", self.cli(validate_pr, str(PR), "--expect-head", HEAD,
                                                            "--expect-base", BASE, "--expect-tree", TREE, "--admit", success=False))
        self.fake.runs.append(run(ident=21))
        self.fake.jobs = [job(run_id=21)]
        self.assertIn("CI run 21 attempt 1", self.ci_observation())
        self.assertEqual(self.fake.writes, [])

    def test_merge_gate_must_match_current_trusted_main(self):
        self.fake.trusted_tools = False
        self.assertIn("tool differs from current main", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_job_filtered_on_exact_first_attempt_and_run(self):
        self.assertIn("attempt 1", self.ci_observation())
        self.assertTrue(any("repos/" + REPO + "/actions/runs/20/attempts/1/jobs" in call for call in self.fake.calls))
        for invalid_jobs in ([job(conclusion="skipped")], [job(head=HEAD)],
                             [job(run_id=19)], [job(), job()], [job(attempt=2)], []):
            with self.subTest(invalid_jobs=invalid_jobs):
                self.fake.jobs = invalid_jobs
                self.assertIn("one success required job", self.ci_observation(success=False))

    def test_handled_api_failure_is_not_a_pass(self):
        with patch.object(flow, "api", side_effect=flow.Refused("GitHub request denied")):
            self.assertIn("denied", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_standard_merge_requires_ci_and_exact_review_without_a_server_preview(self):
        self.fake.pr["base"]["sha"] = OTHER
        self.fake.pr["merge_commit_sha"] = None
        self.fake.preview_refs_available = False
        self.assertIn("local policy passed", self.merge_dry())
        self.assertTrue(any(a.endswith("/reviews") for call in self.fake.calls for a in call))
        self.assertFalse(any(a.endswith(f"/pull/{PR}/merge") for call in self.fake.calls for a in call))
        for runs, reason in (([], "no official manual CI"), ([run(head=OTHER)], "no official manual CI"),
                             ([run(conclusion="failure")], "completed/failure")):
            with patch.object(self.fake, "runs", runs):
                self.assertIn(reason, self.merge_dry(success=False))
        for reviews in ([], [review(head=OTHER)], [review("CHANGES_REQUESTED")]):
            with patch.object(self.fake, "review_rows", reviews):
                self.merge_dry(success=False)
        self.assertEqual(self.fake.writes, [])
        self.assertIn(self.fake.result_commit, self.cli(merge_pr, str(PR), "--expect-head", HEAD))

    def test_original_docs_and_full_lane_manifests_require_complete_successful_evidence(self):
        for scope, lane in (("full", "windows-qt-vtk / windows-framebuffer"), ("docs", "windows-qt-vtk")):
            self.fake.ci_scope = self.fake.landed_scope = scope
            self.assertIn("CI run 20 attempt 1", self.merge_dry())
            with patch.object(self.fake, "missing_ci_jobs", {lane}):
                self.assertIn(lane, self.merge_dry(success=False))
            with patch.object(self.fake, "failed_ci_jobs", {lane}):
                self.assertIn(lane, self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_older_ci_cannot_substitute_docs_only_for_current_full_landing(self):
        self.fake.runs = [run(base=OTHER)]
        self.fake.jobs = [job(head=OTHER)]
        self.fake.local_tree = "2" * 40
        self.fake.ci_scope = "docs"
        self.fake.landed_scope = "docs"
        self.assertIn("CI run 20 attempt 1", self.merge_dry())
        self.fake.landed_scope = "full"
        self.assertIn("docs-only CI does not cover the current full squash", self.merge_dry(success=False))
        self.fake.ci_scope = "full"
        self.assertIn("CI run 20 attempt 1", self.merge_dry())
        self.assertEqual(self.fake.writes, [])

    def test_standard_merge_never_retries_or_bypasses_a_real_github_protection_refusal(self):
        self.fake.merge_rejected = True
        self.assertIn("required branch protection", self.cli(merge_pr, str(PR), "--expect-head", HEAD, success=False))
        [(method, endpoint, fields)] = self.fake.writes
        self.assertEqual((method, endpoint, fields["sha"]), ("PUT", f"pulls/{PR}/merge", HEAD))
        self.assertEqual(set(fields), {"sha", "merge_method", "commit_title", "commit_message"})

    def test_local_squash_conflict_and_landed_markdown_policy_failure_refuse(self):
        self.fake.local_conflict = True
        self.assertIn("content conflict", self.merge_dry(success=False))
        self.fake.local_conflict = False
        self.fake.landed_policy_error = "broken tracked Markdown link in local combined tree"
        self.assertIn("broken tracked Markdown link", self.merge_dry(success=False))
        self.assertEqual(self.fake.writes, [])

    def test_moved_live_base_or_head_refuses_before_github_write(self):
        plan = flow.eligibility(PR)
        with patch.dict(self.fake.remote, {"main": OTHER}):
            with self.assertRaisesRegex(flow.Refused, "merge plan changed"):
                flow.squash(plan)
        with patch.dict(self.fake.remote, {BRANCH: OTHER}):
            with self.assertRaisesRegex(flow.Refused, "disagree about the current head"):
                flow.squash(plan)
        self.assertEqual(self.fake.writes, [])

    def test_merge_uses_atomic_head_squash_and_clean_message(self):
        result = self.cli(merge_pr, str(PR), "--expect-head", HEAD)
        self.assertIn(self.fake.result_commit, result)
        self.assertIn("no longer exists", result)
        self.assertEqual(self.fake.writes, [
            ("PUT", f"pulls/{PR}/merge", {
                "sha": HEAD, "merge_method": "squash", "commit_title": f"Example change (#{PR})",
                "commit_message": "Refs #4\nCloses #8",
            }),
        ])
        self.assertGreaterEqual(self.fake.pr_get_count, 2)

    def test_changes_between_plan_and_commit_refuse(self):
        plan = flow.eligibility(PR)
        self.fake.review_rows = [review("CHANGES_REQUESTED")]
        with self.assertRaisesRegex(flow.Refused, "changes requested"):
            flow.squash(plan)
        self.assertEqual(self.fake.writes, [])

    def owner_flags(self):
        self.fake.authenticated = {"login": "Minu-Park", "id": flow.OWNER_ID, "type": "User"}
        return ("--owner-override", "--expect-head", HEAD, "--reason", "Review and hosted CI exception")

    def test_owner_override_dry_run_and_squash_skip_only_review_and_hosted_ci(self):
        flags = self.owner_flags()
        self.fake.review_rows = [review("CHANGES_REQUESTED")]
        self.fake.runs = [run(status="in_progress", conclusion=None)]
        self.assertIn("local policy passed", self.cli(merge_pr, str(PR), *flags, "--dry-run"))
        self.assertEqual(self.fake.writes, [])
        self.assertIn(self.fake.result_commit, self.cli(merge_pr, str(PR), *flags))
        [(method, endpoint, fields)] = self.fake.writes
        self.assertEqual((method, endpoint, fields["sha"], fields["merge_method"]),
                         ("PUT", f"pulls/{PR}/merge", HEAD, "squash"))
        self.assertIn("Skipped: hosted CI success evidence and review verdict", fields["commit_message"])
        self.assertNotIn("Review and hosted CI exception", fields["commit_message"])
        self.assertFalse(any("/reviews" in arg or "/actions/" in arg
                             for call in self.fake.calls for arg in call))

    def test_owner_override_cannot_bypass_existing_repository_policy(self):
        for expected, name, value in (
            ("clean prospective squash", "local_conflict", True),
            ("disagree about the current head", "remote", {"main": BASE, BRANCH: OTHER}),
            ("delegator", "pr", {**pr_state(), "body": "Merge: delegator-only"}),
            ("CI or merge-policy", "changed_paths", [".github/workflows/validation.yml"]),
            ("not merged", "pr", {**pr_state(), "body": "Merges after: #4"}),
            ("AI-tool", "message", "Generated by Claude"),
            ("current main", "trusted_tools", False),
        ):
            with self.subTest(name=name, expected=expected), patch.object(self.fake, name, value):
                if "not merged" in expected:
                    self.fake.prerequisites["pulls/4"] = {**pr_state(), "number": 4}
                self.assertIn(expected, self.cli(merge_pr, str(PR), *self.owner_flags(), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_owner_override_retains_a_reported_local_failure_and_head_checks(self):
        flags = self.owner_flags()
        self.fake.comments = [{"id": 5, "created_at": "2026-12-17T20:00:00Z",
                               "user": {"login": "tester"}, "author_association": "OWNER",
                               "body": f"Local Windows validation ({HEAD})\nResult: failed"}]
        self.assertIn("Windows validation", self.cli(merge_pr, str(PR), *flags, success=False))
        self.fake.comments = []
        self.fake.pr["head"]["sha"] = OTHER
        self.assertIn("--expect-head", self.cli(merge_pr, str(PR), *flags, success=False))
        self.fake.authenticated["id"] = 99
        self.assertIn("repository owner", self.cli(merge_pr, str(PR), *flags, success=False))
        self.assertFalse(self.fake.writes)

    def test_merge_uses_effective_tree_not_branch_tree_and_detects_late_base_race(self):
        plan = flow.eligibility(PR)
        self.assertEqual(plan.tree, TREE)
        self.fake.merged_parent = OTHER
        with self.assertRaisesRegex(flow.Refused, "exact tree/base verification failed"):
            flow.squash(plan)
        self.assertEqual(len(self.fake.writes), 1)

    def test_merge_rechecks_changed_prospective_tree_before_github_write(self):
        plan = flow.eligibility(PR)
        self.fake.local_tree = OTHER
        self.fake.jobs = [job(tree=OTHER)]
        with self.assertRaisesRegex(flow.Refused, "merge plan changed"):
            flow.squash(plan)
        self.assertEqual(self.fake.writes, [])

    def test_mismatched_merged_tree_stops_release(self):
        self.fake.merged_tree = OTHER
        self.assertIn("do not tag", self.cli(merge_pr, str(PR), "--expect-head", HEAD, success=False))
        self.assertEqual(len(self.fake.writes), 1)


    def test_verified_local_windows_failure_blocks_only_current_head(self):
        record = {"id": 91, "created_at": "2026-12-17T20:00:00Z",
                  "user": {"login": "tester"}, "author_association": "COLLABORATOR"}
        record["body"] = f"## Local Windows validation ({OTHER})\nResult: failed"
        self.fake.comments = [record]
        self.assertIn("Would squash", self.merge_dry())
        record["body"] = f"## Local Windows validation ({HEAD})\nScope: SDK\nResult: failed"
        self.assertIn("comment 91", self.merge_dry(success=False))
        record["author_association"] = "CONTRIBUTOR"
        self.assertIn("Would squash", self.merge_dry())
        record["author_association"] = "COLLABORATOR"
        passed = {**record, "body": f"Local Windows validation ({HEAD})\nScope: Workbench\nResult: passed",
                  "id": 92, "created_at": "2026-12-17T22:00:00Z"}
        self.fake.comments.append(passed)
        self.assertIn("comment 91", self.merge_dry(success=False))
        passed["body"] = passed["body"].replace("Scope: Workbench", "Scope: sdk")
        self.assertIn("Would squash", self.merge_dry())

    def test_short_windows_prefix_requires_unique_local_and_remote_resolution(self):
        comment = {"id": 91, "created_at": "2026-12-17T20:00:00Z", "user": {"login": "tester"},
                   "author_association": "OWNER", "body": f"Local Windows validation ({HEAD[:7]})\nResult: failed"}
        self.fake.comments = [comment]
        self.assertIn("comment 91", self.merge_dry(success=False))
        conflicting = HEAD[:7] + OTHER[7:]
        self.fake.prefix_local = [HEAD, conflicting]
        self.assertIn("prefix is ambiguous", self.merge_dry(success=False))
        self.fake.prefix_local = [HEAD]
        self.fake.prefix_remote = conflicting
        self.assertIn("does not resolve", self.merge_dry(success=False))
        comment["body"] = comment["body"].replace(HEAD[:7], OTHER[:7])
        self.assertIn("Would squash", self.merge_dry())

    def test_unscoped_windows_failure_survives_unscoped_and_scoped_passes(self):
        common = {"user": {"login": "tester"}, "author_association": "OWNER",
                  "created_at": "2026-12-17T20:00:00Z"}
        heading = f"Local Windows validation ({HEAD})"
        self.fake.comments = [
            {**common, "id": 1, "body": f"{heading}\nResult: failed"},
            {**common, "id": 2, "body": f"{heading}\nResult: passed"},
            {**common, "id": 3, "body": f"{heading}\nScope: SDK\nResult: passed"},
        ]
        self.assertIn("comment 1", self.merge_dry(success=False))

    def test_unmerged_or_invalid_dependency_blocks(self):
        self.fake.pr["body"] = "Merges after: #88"
        target = {"ref": "main", "repo": {"full_name": REPO}}
        self.fake.prerequisites["pulls/88"] = {"number": 88, "state": "closed", "base": target, "merged_at": None}
        self.assertIn("prerequisite PR #88", self.merge_dry(success=False))
        done = self.fake.prerequisites["pulls/88"]
        done.update(merged_at="2026-12-17T22:00:00Z", merge_commit_sha=OTHER)
        self.fake.absent_ancestor_pairs.add((OTHER, BASE))
        self.assertIn("absent from validated main", self.merge_dry(success=False))
        self.fake.absent_ancestor_pairs.clear()
        self.assertIn("Would squash", self.merge_dry())
        self.fake.pr["body"] = "Merges after: example.invalid/pull/88"
        self.assertIn("same-repository", self.merge_dry(success=False))
        self.fake.pr["body"] = f"Depends on: #{PR}"
        self.assertIn("itself", self.merge_dry(success=False))

    def test_self_red_native_review_still_blocks_others(self):
        note = review("COMMENTED", ident=3, reviewer="pr-author")
        note["body"] = "판정: 변경 요청"
        self.fake.review_rows = [review(), note]
        self.assertIn("changes requested by pr-author", self.merge_dry(success=False))

    def test_metadata_and_ai_attribution_gates(self):
        self.fake.pr["body"] = "Generated with Codex"
        self.assertIn("AI-tool attribution", self.merge_dry(success=False))
        self.fake.pr["body"] = "Plain description"
        self.fake.message = "Change\n\nCo-authored-by: Codex <dev@example.com>"
        self.assertIn("AI-tool attribution", self.merge_dry(success=False))
        self.fake.message = "Change"
        self.fake.author = "dot"
        self.assertIn("AI-tool Git identity", self.merge_dry(success=False))

    def test_delegator_required_for_policy_versions_and_ownership_not_docs(self):
        self.fake.changed_paths = [".github/workflows/validation.yml"]
        self.assertIn("CI or merge-policy changes", self.merge_dry(success=False))
        self.fake.changed_paths = [".github/CODEOWNERS"]
        self.assertIn("ownership changes", self.merge_dry(success=False))
        self.fake.changed_paths = ["docs/development.md"]
        self.fake.version = "2.0.1"
        self.assertIn("release/version", self.merge_dry(success=False))
        self.fake.version = "2.0.0"
        self.assertIn("Would squash", self.merge_dry())

    def test_status_read_only_and_execute_requires_saved_head(self):
        data = self.cli(pr_status, str(PR), "--json")
        self.assertEqual(json.loads(data)["head"], HEAD)
        self.assertIn("requires --expect-head", self.cli(merge_pr, str(PR), success=False))
        self.assertEqual(self.fake.writes, [])

    def test_verified_branch_retention_does_not_delete(self):
        self.fake.cleanup = False
        result = self.cli(merge_pr, str(PR), "--expect-head", HEAD)
        self.assertIn("no deletion attempted", result)
        self.assertEqual(len(self.fake.writes), 1)


if __name__ == "__main__":
    unittest.main()
