"""Commit status display contracts; all GitHub access is mocked."""

from copy import deepcopy
import unittest
from unittest.mock import patch

import ge_validation_status as status
from ge_validation_status import flow

HEAD = "a" * 40
BASE = "b" * 40
OTHER = "c" * 40
PR = {
    "number": 42, "state": "open", "draft": False,
    "head": {"sha": HEAD, "ref": "topic", "repo": {"full_name": flow.REPO}},
    "base": {"sha": BASE, "ref": "main", "repo": {"full_name": flow.REPO}},
}
ENV = {
    "GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch",
    "GITHUB_REF": "refs/heads/main", "GITHUB_SHA": BASE, "GITHUB_RUN_ATTEMPT": "1",
    "GITHUB_REPOSITORY": flow.REPO, "GITHUB_RUN_ID": "121",
    "GE_STATUS_PR": "42", "GE_STATUS_HEAD": HEAD, "GE_STATUS_BASE": BASE,
    "GE_STATUS_ADMISSION": "independent", "GE_STATUS_RESULT": "pending",
}
RUN = {
    "id": 121, "run_attempt": 1, "workflow_id": 8, "run_number": 11,
    "head_sha": BASE, "head_branch": "main", "path": flow.WORKFLOW,
    "event": "workflow_dispatch", "display_title": flow.dispatch_title(PR),
    "created_at": "2026-12-18T01:03:20Z",
    "repository": {"full_name": flow.REPO}, "head_repository": {"full_name": flow.REPO},
}


class StatusTests(unittest.TestCase):
    def setUp(self):
        self.pr = deepcopy(PR)
        self.run = deepcopy(RUN)
        self.history = []
        self.old_run = {**self.run, "id": 122, "run_number": 12}
        self.main = BASE
        self.posts = []
        self.pull_calls = 0
        self.changes_after_history = None
        self.bad_post_response = False
        self.ordering_error = None
        self.ordering_pages = None
        flow_patch = patch.multiple(
            flow, api=self.api, pages=self.pages, remote_tip=lambda branch: self.main,
            official_workflow=lambda: 8,
        )
        flow_patch.start()
        self.addCleanup(flow_patch.stop)

    def api(self, path, *, method="GET", fields=None, pages=False, query=()):
        if path == "pulls/42":
            self.pull_calls += 1
            return deepcopy(self.pr)
        if path == "actions/runs/121":
            return self.run
        if path == "actions/workflows/8/runs":
            self.assertTrue(pages)
            self.assertIn(f"head_sha={BASE}", query)
            self.assertIn("created=>=2026-12-18T01:03:20+00:00", query)
            if self.ordering_error:
                raise flow.Refused(self.ordering_error)
            if self.ordering_pages is not None:
                return self.ordering_pages
            rows = [self.run]
            if self.old_run:
                rows.append(self.old_run)
            return [{"workflow_runs": rows, "total_count": len(rows)}]
        if path == f"statuses/{HEAD}" and method == "POST":
            self.posts.append(fields)
            return {} if self.bad_post_response else fields
        raise AssertionError(f"Unexpected GitHub request {method} {path}")

    def pages(self, path, *, query):
        self.assertEqual((path, query), (f"commits/{HEAD}/statuses", ("per_page=100",)))
        if self.changes_after_history:
            self.changes_after_history()
        return self.history

    def test_pending_success_failure_cancel_and_skipped_bind_exact_head_and_run_url(self):
        for result, state in (("pending", "pending"), ("success", "success"), ("failure", "failure"),
                              ("cancelled", "error"), ("skipped", "error")):
            with self.subTest(result=result):
                self.assertTrue(status.publish({**ENV, "GE_STATUS_RESULT": result}))
                self.assertEqual(self.posts[-1]["state"], state)
                self.assertTrue(self.posts[-1]["description"].endswith(f"(base {BASE[:12]})"))
                self.assertEqual(self.posts[-1]["context"], "GE validation / PR #42")
                self.assertEqual(self.posts[-1]["target_url"], status.RUN_URL + "121")
        self.assertEqual(len(self.posts), 5)

    def test_owner_approval_has_a_separate_display_context(self):
        self.assertTrue(status.publish({**ENV, "GE_STATUS_ADMISSION": "owner-approved", "GE_STATUS_RESULT": "success"}))
        self.assertEqual(self.posts[0]["context"], "GE owner validation (display only) / PR #42")
        self.assertNotEqual(self.posts[0]["context"], flow.CHECK)
        self.assertNotEqual(self.posts[0]["context"], flow.OWNER_APPROVAL_CHECK)

    def test_bad_event_first_attempt_ref_and_unadmitted_values_make_no_post(self):
        for key, val in (
            ("GITHUB_ACTIONS", "false"), ("GITHUB_EVENT_NAME", "pull_request"),
            ("GITHUB_REF", "refs/heads/other"), ("GITHUB_SHA", HEAD), ("GITHUB_RUN_ATTEMPT", "2"),
            ("GITHUB_REPOSITORY", "someone/GraphicsEngine"), ("GITHUB_RUN_ID", ".."),
            ("GE_STATUS_PR", "0042"), ("GE_STATUS_HEAD", "not-a-sha"),
            ("GE_STATUS_BASE", HEAD), ("GE_STATUS_ADMISSION", ""), ("GE_STATUS_ADMISSION", "owner-check"), ("GE_STATUS_RESULT", "neutral"),
        ):
            with self.subTest(key=key, val=val), self.assertRaises(flow.Refused):
                status.publish({**ENV, key: val})
        self.assertEqual(self.posts, [])
        self.assertEqual(self.pull_calls, 0)

    def test_run_must_be_exact_registration_not_another_workflow_attempt_or_pr(self):
        for key, val in (
            ("id", 122), ("run_attempt", 2), ("workflow_id", 3), ("path", "other.yml"),
            ("head_branch", "topic"), ("head_sha", HEAD), ("event", "push"),
            ("display_title", "another PR"), ("head_repository", {"full_name": "someone/GraphicsEngine"}),
        ):
            with self.subTest(key=key), self.assertRaises(flow.Refused):
                self.run = {**RUN, key: val}
                status.publish(ENV)
        self.assertEqual(self.posts, [])

    def test_stale_head_base_closed_draft_and_fork_are_ignored(self):
        for side, key, value in (
            ("head", "sha", OTHER), ("base", "sha", OTHER), ("base", "ref", "not-main"),
            ("head", "repo", {"full_name": "someone/GraphicsEngine"}),
            (None, "state", "closed"), (None, "draft", True), (None, "number", 43),
        ):
            with self.subTest(side=side, key=key):
                self.pr = deepcopy(PR)
                (self.pr[side] if side else self.pr)[key] = value
                self.assertFalse(status.publish(ENV))
        self.pr = deepcopy(PR)
        self.main = OTHER
        self.assertFalse(status.publish(ENV))
        self.assertEqual(self.posts, [])

    def test_pr_head_base_and_branch_are_rechecked_after_ordering(self):
        for binding in ("head", "main", "branch"):
            def move_binding():
                if binding == "head":
                    self.pr["head"]["sha"] = OTHER
                elif binding == "main":
                    self.main = OTHER
                else:
                    self.pr["head"]["ref"] = "different-ref-with-same-sha"
            with self.subTest(binding=binding):
                self.pr, self.main = deepcopy(PR), BASE
                self.changes_after_history = move_binding
                self.assertFalse(status.publish(ENV))
        self.assertEqual(self.posts, [])

    def test_newer_visible_same_binding_blocks_both_pending_and_final(self):
        self.history = [{"context": "GE validation / PR #42", "target_url": status.RUN_URL + "122"}]
        for result in ("pending", "success", "failure"):
            self.assertFalse(status.publish({**ENV, "GE_STATUS_RESULT": result}))
        self.assertEqual(self.posts, [])

    def test_other_mode_other_base_and_foreign_urls_do_not_replace_latest(self):
        self.history = [
            {"context": "GE owner validation (display only) / PR #42", "target_url": status.RUN_URL + "122"},
            {"context": "GE validation / PR #42", "target_url": "https://example.invalid/runs/9999"},
            {"context": "GE validation / PR #42", "target_url": status.RUN_URL + "122"},
        ]
        self.old_run["head_sha"] = OTHER
        self.assertTrue(status.publish(ENV))
        self.assertEqual(len(self.posts), 1)

    def test_deleted_or_unverified_old_status_does_not_block_new_publication(self):
        self.history = [{"context": "GE validation / PR #42", "target_url": status.RUN_URL + "122"}]
        self.old_run = None
        self.assertTrue(status.publish(ENV))
        self.old_run = {**RUN, "id": 122, "run_number": 12, "path": "other-workflow.yml"}
        self.assertTrue(status.publish(ENV))
        self.assertEqual(len(self.posts), 2)

    def test_transient_or_incomplete_authoritative_ordering_fails_closed(self):
        self.history = [{"context": "GE validation / PR #42", "target_url": status.RUN_URL + "122"}]
        self.ordering_error = "temporary API HTTP 503"
        with self.assertRaisesRegex(flow.Refused, "HTTP 503"):
            status.publish(ENV)
        self.ordering_error = None
        self.ordering_pages = [{"workflow_runs": [self.run], "total_count": 2}]
        with self.assertRaisesRegex(flow.Refused, "incomplete"):
            status.publish(ENV)
        self.assertEqual(self.posts, [])

    def test_post_requires_github_to_confirm_state_context_and_target(self):
        self.bad_post_response = True
        with self.assertRaisesRegex(flow.Refused, "did not confirm"):
            status.publish(ENV)


if __name__ == "__main__":
    unittest.main()
