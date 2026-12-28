"""Commit status display contracts; all GitHub access is mocked."""

from copy import deepcopy
import unittest
from unittest.mock import patch

import ge_validation_status as status
from ge_validation_status import flow

HEAD = "a" * 40
BASE = "b" * 40
OTHER = "c" * 40
TREE = "d" * 40
PR = {
    "number": 42, "state": "open", "draft": False,
    "head": {"sha": HEAD, "ref": "topic", "repo": {"full_name": flow.REPO}},
    "base": {"sha": BASE, "ref": "main", "repo": {"full_name": flow.REPO}},
}
ENV = {
    "GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "workflow_dispatch",
    "GITHUB_REF": "refs/heads/main", "GITHUB_SHA": BASE, "GITHUB_RUN_ATTEMPT": "1",
    "GITHUB_REPOSITORY": flow.REPO, "GITHUB_RUN_ID": "121",
    "GE_STATUS_PR": "42", "GE_STATUS_HEAD": HEAD, "GE_STATUS_BASE": BASE, "GE_STATUS_TREE": TREE,
    "GE_STATUS_RESULT": "pending",
    "GITHUB_ACTOR": "Reviewer", "GITHUB_TRIGGERING_ACTOR": "reviewer",
}
RUN = {
    "id": 121, "run_attempt": 1, "workflow_id": 8, "run_number": 11, "status": "in_progress",
    "head_sha": BASE, "head_branch": "main", "path": flow.WORKFLOW,
    "event": "workflow_dispatch", "display_title": flow.dispatch_title(PR),
    "created_at": "2026-12-18T01:03:20Z",
    "actor": {"login": "Reviewer", "id": 1002}, "triggering_actor": {"login": "Reviewer", "id": 1002},
    "repository": {"full_name": flow.REPO}, "head_repository": {"full_name": flow.REPO},
}

PLAN_FAILURE = {**ENV, "GE_STATUS_TREE": "", "GE_STATUS_RESULT": "plan-failure"}
PLAN_CONTEXT = "GE validation plan (display only) / PR #42"
BUILD_CONTEXT = "GE validation / PR #42"
PENDING = {
    "id": 9001, "context": BUILD_CONTEXT, "state": "pending", "target_url": status.RUN_URL + "121",
    "description": f"Validation is running (base {BASE[:12]})",
    "creator": {"login": "github-actions[bot]", "id": 41898282, "type": "Bot"},
}
PLAN = {
    "id": 2001, "name": "Plan GE validation", "status": "completed", "conclusion": "failure",
    "run_id": 121, "run_attempt": 1, "head_sha": BASE,
    "steps": [
        {"name": "Verify trusted dispatch and exact PR revision", "status": "completed", "conclusion": "success"},
        {"name": "Check trusted planner and verdict contracts", "status": "completed", "conclusion": "failure"},
        {"name": "Check out candidate as data", "status": "completed", "conclusion": "skipped"},
        {"name": "Check changed Markdown and select validation lanes", "status": "completed", "conclusion": "skipped"},
    ],
}


class StatusTests(unittest.TestCase):
    def setUp(self):
        self.pr = deepcopy(PR)
        self.run = deepcopy(RUN)
        self.history = []
        self.old_run = {**self.run, "id": 122, "run_number": 12}
        self.main = BASE
        self.topic = HEAD
        self.allow_write = True
        self.plan = deepcopy(PLAN)
        self.jobs_metadata = None
        self.posts = []
        self.pull_calls = 0
        self.changes_after_history = None
        self.bad_post_response = False
        self.ordering_error = None
        self.ordering_pages = None
        flow_patch = patch.multiple(
            flow, api=self.api, pages=self.pages, remote_tip=self.remote_tip,
            can_write=self.can_write,
            official_workflow=lambda: 8,
        )
        flow_patch.start()
        self.addCleanup(flow_patch.stop)

    def remote_tip(self, branch):
        self.assertIn(branch, ("main", "topic", "different-ref-with-same-sha"))
        return self.main if branch == "main" else self.topic

    def can_write(self, login):
        self.assertEqual(login, "reviewer")
        return self.allow_write

    def api(self, path, *, method="GET", fields=None, pages=False, query=()):
        if path == "pulls/42":
            self.pull_calls += 1
            return deepcopy(self.pr)
        if path == "actions/runs/121":
            return self.run
        if path == "actions/runs/121/attempts/1/jobs":
            self.assertEqual(query, ("per_page=100",))
            return self.jobs_metadata if self.jobs_metadata is not None else {"total_count": 1, "jobs": [self.plan]}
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

    def test_status_never_uses_a_review_mode_as_merge_evidence(self):
        self.assertTrue(status.publish({**ENV, "GE_STATUS_RESULT": "success"}))
        self.assertEqual(self.posts[0]["context"], "GE validation / PR #42")
        self.assertNotEqual(self.posts[0]["context"], flow.CHECK)
        self.assertNotEqual(self.posts[0]["context"], flow.LEGACY_OWNER_APPROVAL_CHECK)

    def test_bad_event_first_attempt_ref_and_invalid_values_make_no_post(self):
        for key, val in (
            ("GITHUB_ACTIONS", "false"), ("GITHUB_EVENT_NAME", "pull_request"),
            ("GITHUB_REF", "refs/heads/other"), ("GITHUB_SHA", HEAD), ("GITHUB_RUN_ATTEMPT", "2"),
            ("GITHUB_REPOSITORY", "someone/GraphicsEngine"), ("GITHUB_RUN_ID", ".."),
            ("GE_STATUS_PR", "0042"), ("GE_STATUS_HEAD", "not-a-sha"),
            ("GE_STATUS_BASE", HEAD), ("GE_STATUS_RESULT", "neutral"),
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
            ("head", "sha", OTHER), ("base", "sha", "malformed"), ("base", "ref", ""),
            ("head", "repo", {"full_name": "someone/GraphicsEngine"}),
            (None, "state", "closed"), (None, "draft", True), (None, "number", 43),
        ):
            with self.subTest(side=side, key=key):
                self.pr = deepcopy(PR)
                (self.pr[side] if side else self.pr)[key] = value
                self.assertFalse(status.publish(ENV))
        self.assertEqual(self.posts, [])

    def test_stacked_pr_shows_the_status_of_its_official_run(self):
        self.pr["base"].update(ref="another-topic", sha=OTHER)
        self.old_run = None
        for env, state in ((ENV, "pending"), ({**ENV, "GE_STATUS_RESULT": "success"}, "success"),
                           (PLAN_FAILURE, "failure")):
            with self.subTest(state=state):
                self.assertTrue(status.publish(env))
                self.assertEqual((self.posts[-1]["state"], self.posts[-1]["description"][-19:]),
                                 (state, f"(base {BASE[:12]})"))

    def test_run_whose_main_moved_still_shows_its_pending_status(self):
        def move_main():
            self.main = OTHER
        for before_first_check in (True, False):
            with self.subTest(before_first_check=before_first_check):
                self.main = OTHER if before_first_check else BASE
                self.changes_after_history = None if before_first_check else move_main
                self.assertTrue(status.publish(ENV))
                self.assertEqual([(post["state"], post["description"], post["target_url"]) for post in self.posts],
                                 [("pending", f"Validation is running (base {BASE[:12]})", status.RUN_URL + "121")])
                self.posts.clear()
        self.changes_after_history = None

        self.history[:] = [{**deepcopy(PENDING), "target_url": status.RUN_URL + "120"}]
        self.assertFalse(status.publish(ENV))  # a visible result of another run stays
        self.history.clear()
        self.topic = OTHER
        self.assertFalse(status.publish(ENV))
        self.topic = HEAD
        self.run["display_title"] = "not the exact PR"
        with self.assertRaisesRegex(flow.Refused, "does not bind"):
            status.publish(ENV)
        self.run = deepcopy(RUN)
        self.allow_write = False
        with self.assertRaisesRegex(flow.Refused, "authorized"):
            status.publish(ENV)
        self.assertEqual(self.posts, [])

    def test_stale_rest_base_does_not_hide_a_current_main_run(self):
        self.pr["base"]["sha"] = OTHER
        self.assertTrue(status.publish(ENV))
        self.assertIn(f"base {BASE[:12]}", self.posts[0]["description"])
        self.assertEqual(self.posts[0]["state"], "pending")

    def test_pr_head_and_branch_are_rechecked_after_ordering(self):
        for binding in ("head", "branch"):
            def move_binding():
                if binding == "head":
                    self.pr["head"]["sha"] = OTHER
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

    def test_legacy_context_other_base_and_foreign_urls_do_not_replace_latest(self):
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

    def test_only_trusted_authorized_post_binding_plan_failure_posts_separate_failure(self):
        self.assertTrue(status.publish(PLAN_FAILURE))
        self.assertEqual(self.posts, [{
            "context": PLAN_CONTEXT, "state": "failure",
            "description": f"Validation plan failed before builds (base {BASE[:12]})",
            "target_url": status.RUN_URL + "121",
        }])
        self.assertNotIn(self.posts[0]["context"], (flow.CHECK, flow.LEGACY_OWNER_APPROVAL_CHECK))

    def test_only_a_failed_plan_may_lack_a_tested_tree(self):
        for result in ("pending", "success", "failure"):
            with self.subTest(result=result), self.assertRaisesRegex(flow.Refused, "squash tree"):
                status.publish({**ENV, "GE_STATUS_TREE": "", "GE_STATUS_RESULT": result})
        self.assertFalse(self.posts)

    def test_plan_failure_never_trusts_wrong_event_head_base_or_actor(self):
        for key, value in (("GITHUB_ACTOR", "someone"), ("GITHUB_TRIGGERING_ACTOR", ""),
                           ("GITHUB_RUN_ATTEMPT", "2"), ("GITHUB_EVENT_NAME", "pull_request"),
                           ("GITHUB_REF", "refs/heads/topic")):
            with self.subTest(key=key), self.assertRaises(flow.Refused):
                status.publish({**PLAN_FAILURE, key: value})
        self.allow_write = False
        with self.assertRaisesRegex(flow.Refused, "authorized"):
            status.publish(PLAN_FAILURE)
        self.allow_write = True
        for actor in (None, {"login": "Reviewer"}, {"login": "Reviewer", "id": 1003}):
            with self.subTest(actor=actor), self.assertRaises(flow.Refused):
                self.run["triggering_actor"] = actor
                status.publish(PLAN_FAILURE)
        self.run = deepcopy(RUN)
        for key, value in (("id", 122), ("display_title", "GE PR #43"), ("head_sha", OTHER), ("run_attempt", 2)):
            with self.subTest(run_field=key), self.assertRaises(flow.Refused):
                self.run = {**RUN, key: value}
                status.publish(PLAN_FAILURE)
        self.assertFalse(self.posts)

    def test_no_false_plan_failure_without_successful_binding_and_failed_setup(self):
        for conclusion in ("success", "skipped", "cancelled", "timed_out"):
            with self.subTest(conclusion=conclusion):
                self.plan["steps"][1]["conclusion"] = conclusion
                self.assertFalse(status.publish(PLAN_FAILURE))
        self.plan = deepcopy(PLAN)
        self.plan["steps"][0]["conclusion"] = "failure"
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.plan = deepcopy(PLAN)
        self.plan["steps"] = [self.plan["steps"][1]]
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.plan = deepcopy(PLAN)
        self.plan["conclusion"] = "success"
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.assertFalse(self.posts)

    def test_each_known_post_binding_setup_failure_is_visible(self):
        for failure_index in (1, 2, 3):
            with self.subTest(failure_index=failure_index):
                self.plan = deepcopy(PLAN)
                for index, step in enumerate(self.plan["steps"]):
                    step["conclusion"] = ("success" if index < failure_index else
                                          "failure" if index == failure_index else "skipped")
                self.assertTrue(status.publish(PLAN_FAILURE))
        self.assertEqual(len(self.posts), 3)
        self.assertTrue(all(post["context"] == PLAN_CONTEXT for post in self.posts))

    def test_plan_failure_native_evidence_must_be_complete_unique_and_current(self):
        for changes in ({"id": None}, {"run_id": 122}, {"run_attempt": 2}, {"head_sha": OTHER}, {"status": "in_progress"},
                        {"steps": PLAN["steps"]+[PLAN["steps"][1]]}):
            with self.subTest(changes=changes), self.assertRaises(flow.Refused):
                self.plan = {**PLAN, **changes}
                status.publish(PLAN_FAILURE)
        for jobs in ({"total_count": 2, "jobs": [PLAN]}, {"total_count": 2, "jobs": [PLAN, PLAN]}):
            with self.subTest(jobs=jobs), self.assertRaises(flow.Refused):
                self.jobs_metadata = jobs
                status.publish(PLAN_FAILURE)
        self.assertFalse(self.posts)

    def test_failed_plan_stale_binding_or_remote_head_does_not_post(self):
        self.topic = OTHER
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.topic = HEAD
        self.changes_after_history = lambda: setattr(self, "topic", OTHER)
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.changes_after_history = None
        self.topic = HEAD
        self.pr["head"]["repo"]["full_name"] = "fork/GraphicsEngine"
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.pr = deepcopy(PR)
        self.pr["head"]["ref"] = None
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.pr = deepcopy(PR)
        self.main = OTHER
        self.assertFalse(status.publish(PLAN_FAILURE))
        self.assertFalse(self.posts)

    def test_duplicate_or_newer_exact_display_prevents_plan_failure_status(self):
        self.history = [{"context": PLAN_CONTEXT, "state": "failure", "target_url": status.RUN_URL + "121"}]
        self.assertFalse(status.publish(PLAN_FAILURE))
        for context in (PLAN_CONTEXT, "GE validation / PR #42"):
            with self.subTest(context=context):
                self.history = [{"context": context, "state": "success", "target_url": status.RUN_URL + "122"}]
                self.assertFalse(status.publish(PLAN_FAILURE))
        self.assertFalse(self.posts)
        self.old_run["head_sha"] = OTHER
        self.assertTrue(status.publish(PLAN_FAILURE))

    def test_fresh_admitted_plan_recovers_earlier_failure_but_not_newer_history(self):
        self.history = [{"context": PLAN_CONTEXT, "state": "failure", "target_url": status.RUN_URL + "122"}]
        self.assertTrue(status.publish(ENV))  # newer approval remains untouched
        self.assertEqual([row["context"] for row in self.posts], ["GE validation / PR #42"])
        self.posts.clear()
        self.old_run["run_number"] = 10
        self.assertTrue(status.publish(ENV))
        self.assertEqual([(row["context"],row["state"]) for row in self.posts],
                         [("GE validation / PR #42", "pending"), (PLAN_CONTEXT, "success")])

    def previous_main(self, result="success"):
        self.pr = deepcopy(PR)
        self.pr["base"]["sha"] = self.main = OTHER
        self.topic = HEAD
        self.run = deepcopy(RUN)
        self.history[:] = [deepcopy(PENDING)]
        plan = deepcopy(PLAN)
        plan["conclusion"] = "success"
        for step in plan["steps"]:
            step["conclusion"] = "success"
        verdict = {
            "id": 2002, "name": "GE Validation", "status": "completed", "conclusion": result,
            "run_id": 121, "run_attempt": 1, "head_sha": BASE,
            "steps": [
                {"name": "Require all planned validation lanes", "status": "completed",
                 "conclusion": "success" if result == "success" else result},
                {"name": flow.validation_proof_title(PR, TREE, 4), "status": "completed",
                 "conclusion": "success" if result == "success" else "skipped"},
            ],
        }
        self.jobs_metadata = {"total_count": 2, "jobs": [plan, verdict]}
        return {**ENV, "GE_STATUS_RESULT": result}

    def test_previous_main_retires_own_pending_with_its_display_only_terminal_status(self):
        # Only a pass is green; it names the tested base and is not merge evidence.
        for result, state, description in (
            ("success", "success", "Passed on previous main; merge tool rechecks"),
            ("failure", "failure", "Failed on previous main; revalidate"),
            ("cancelled", "error", "Cancelled on previous main; revalidate"),
        ):
            with self.subTest(result=result):
                self.assertTrue(status.publish(self.previous_main(result)))
                self.assertEqual(self.posts[-1], {
                    "context": BUILD_CONTEXT, "state": state,
                    "description": f"{description} (base {BASE[:12]})",
                    "target_url": status.RUN_URL + "121",
                })
        self.assertEqual(len(self.posts), 3)

    def test_previous_main_allows_pr_base_metadata_to_catch_up(self):
        env = self.previous_main()
        self.pr["base"]["sha"] = BASE
        self.changes_after_history = lambda: self.pr["base"].update(sha=OTHER)
        self.assertTrue(status.publish(env))
        self.assertEqual(self.posts[0]["state"], "success")

    def test_previous_main_detects_base_moving_while_normal_result_is_being_published(self):
        for result, state in (("success", "success"), ("failure", "failure"), ("cancelled", "error")):
            with self.subTest(result=result):
                self.posts.clear()
                env = self.previous_main(result)
                self.pr["base"]["sha"] = self.main = BASE
                def move_main():
                    self.pr["base"]["sha"] = self.main = OTHER
                self.changes_after_history = move_main
                self.assertTrue(status.publish(env))
                self.assertEqual(len(self.posts), 1)
                self.assertIn("previous main", self.posts[0]["description"])
                self.assertIn(f"(base {BASE[:12]})", self.posts[0]["description"])
                self.assertEqual(self.posts[0]["state"], state)

    def test_previous_main_only_retires_latest_pending_for_its_own_verified_run(self):
        variants = [
            {"id": 9002, "target_url": status.RUN_URL + "122", "state": state,
             "description": f"Newer result (base {OTHER[:12]})"}
            for state in ("pending", "success", "failure", "error")
        ]
        variants += [
            {"state": "error", "description": "Seen terminal result from this run"},
            {"description": f"Validation is running (base {OTHER[:12]})"},
            {"creator": {"login": "reviewer", "id": 1002, "type": "User"}},
            {"creator": {**PENDING["creator"], "id": 1002}},
            {"creator": None},
            {"target_url": status.RUN_URL + "999"},
        ]
        for newer in variants:
            with self.subTest(latest=newer):
                env = self.previous_main()
                self.history.insert(0, {**PENDING, **newer})
                self.assertFalse(status.publish(env))
        env = self.previous_main()
        self.history[0]["context"] = PLAN_CONTEXT
        self.assertFalse(status.publish(env))
        self.assertFalse(self.posts)

    def test_previous_main_rechecks_latest_row_and_current_refs_after_native_result(self):
        for change in ("status", "terminal", "closed", "draft", "head", "base", "branch", "branch_tip"):
            with self.subTest(change=change):
                env = self.previous_main()
                reads = 0
                def change_on_last_read():
                    nonlocal reads
                    reads += 1
                    if reads != 2:
                        return
                    if change == "status":
                        self.history.insert(0, {**PENDING, "id": 9002, "target_url": status.RUN_URL + "122"})
                    elif change == "terminal":
                        self.history.insert(0, {**PENDING, "id": 9002, "state": "error"})
                    elif change == "closed":
                        self.pr["state"] = "closed"
                    elif change == "draft":
                        self.pr["draft"] = True
                    elif change == "head":
                        self.pr["head"]["sha"] = OTHER
                    elif change == "base":
                        self.main = "d" * 40
                    elif change == "branch":
                        self.pr["head"]["ref"] = "different-ref-with-same-sha"
                    else:
                        self.topic = OTHER
                self.changes_after_history = change_on_last_read
                self.assertFalse(status.publish(env))
        self.assertFalse(self.posts)

    def test_previous_main_rejects_unrelated_or_unapproved_runs(self):
        for key, value in (
            ("id", 122), ("run_attempt", 2), ("run_number", None), ("status", "queued"),
            ("workflow_id", 3), ("path", "different-workflow.yml"), ("event", "push"), ("head_sha", OTHER),
            ("head_branch", "topic"), ("display_title", flow.dispatch_title({**PR, "number": 43})),
            ("repository", {"full_name": "fork/GraphicsEngine"}),
            ("head_repository", {"full_name": "fork/GraphicsEngine"}),
            ("triggering_actor", {"login": "Reviewer", "id": 1003}),
        ):
            with self.subTest(key=key), self.assertRaises(flow.Refused):
                env = self.previous_main()
                self.run[key] = value
                status.publish(env)
        env = self.previous_main()
        with self.assertRaises(flow.Refused):
            status.publish({**env, "GITHUB_TRIGGERING_ACTOR": "another-dispatcher"})
        self.allow_write = False
        with self.assertRaises(flow.Refused):
            status.publish(env)
        self.assertFalse(self.posts)

    def test_previous_main_requires_completed_matching_native_plan_and_verdict(self):
        for change in (
            ("plan", "conclusion", "failure"), ("plan_step", "conclusion", "skipped"),
            ("verdict", "conclusion", "failure"), ("gate_step", "conclusion", "failure"),
            ("proof_step", "name", "A proof for another revision"),
        ):
            with self.subTest(change=change):
                env = self.previous_main()
                plan, verdict = self.jobs_metadata["jobs"]
                objects = {"plan": plan, "verdict": verdict, "plan_step": plan["steps"][0],
                           "gate_step": verdict["steps"][0], "proof_step": verdict["steps"][1]}
                objects[change[0]][change[1]] = change[2]
                self.assertFalse(status.publish(env))

        for verdict_edit in (
            {"run_id": 122}, {"run_attempt": 2}, {"head_sha": OTHER}, {"status": "in_progress"},
        ):
            with self.subTest(edit=verdict_edit), self.assertRaises(flow.Refused):
                env = self.previous_main()
                self.jobs_metadata["jobs"][1].update(verdict_edit)
                status.publish(env)
        for contents in ("duplicate_verdict", "missing_plan", "incomplete_pages", "duplicate_gate_step"):
            with self.subTest(job_metadata=contents), self.assertRaises(flow.Refused):
                env = self.previous_main()
                plan, verdict = self.jobs_metadata["jobs"]
                self.jobs_metadata = {
                    "duplicate_verdict": {"total_count": 3, "jobs": [plan, verdict, verdict]},
                    "missing_plan": {"total_count": 1, "jobs": [verdict]},
                    "incomplete_pages": {"total_count": 3, "jobs": [plan, verdict]},
                    "duplicate_gate_step": self.jobs_metadata,
                }[contents]
                if contents == "duplicate_gate_step":
                    verdict["steps"].append(deepcopy(verdict["steps"][0]))
                status.publish(env)
        self.assertFalse(self.posts)

    def test_previous_main_cannot_post_on_closed_fork_changed_head_or_no_completed_result(self):
        for side, key, value in (
            (None, "state", "closed"), (None, "draft", True), ("head", "sha", OTHER),
            ("head", "repo", {"full_name": "fork/GraphicsEngine"}),
            ("base", "ref", ""), ("base", "sha", "malformed"),
        ):
            with self.subTest(side=side, key=key):
                env = self.previous_main()
                (self.pr[side] if side else self.pr)[key] = value
                self.assertFalse(status.publish(env))
        for result in ("pending", "skipped", "plan-failure"):
            with self.subTest(result=result):
                self.assertFalse(status.publish(self.previous_main(result)))
        env = self.previous_main()
        self.topic = OTHER
        self.assertFalse(status.publish(env))
        self.assertFalse(self.posts)

    def test_post_requires_github_to_confirm_state_context_and_target(self):
        self.bad_post_response = True
        with self.assertRaisesRegex(flow.Refused, "did not confirm"):
            status.publish(ENV)


if __name__ == "__main__":
    unittest.main()
