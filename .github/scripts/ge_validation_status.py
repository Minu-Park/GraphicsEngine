"""Publish display-only exact-head status from the trusted GE validation run."""

import os
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "git"))
import _workflow as flow

RUN_URL = f"https://github.com/{flow.REPO}/actions/runs/"
PLAN_FAILURE = "plan-failure"
BUILD_LABEL = "GE validation"
PLAN_LABEL = "GE validation plan (display only)"
PLAN_JOB = "Plan GE validation"
BINDING_STEP = "Verify trusted dispatch and exact PR revision"
PLAN_STEPS = (
    "Check trusted planner and verdict contracts",
    "Check out candidate as data",
    "Check changed Markdown and select validation lanes",
)
STATES = {
    "pending": ("pending", "Validation is running"),
    "success": ("success", "Validation passed"),
    "failure": ("failure", "Validation failed"),
    "cancelled": ("error", "Validation was cancelled"),
    "skipped": ("error", "Validation did not complete"),
}


def same_revision(number: int, head: str, base: str) -> dict | None:
    pr = flow.api(f"pulls/{number}")
    if (not isinstance(pr, dict) or pr.get("number") != number or
            pr.get("state") != "open" or pr.get("draft") is not False or
            not all(isinstance(pr.get(side), dict) and
                    flow.repo_name(pr[side].get("repo")) == flow.REPO.casefold()
                    for side in ("head", "base")) or
            pr["base"].get("ref") != flow.MAIN or pr["base"].get("sha") != base or
            not isinstance(pr["head"].get("ref"), str) or not pr["head"]["ref"] or
            pr["head"]["ref"] == flow.MAIN or pr["head"].get("sha") != head or
            flow.remote_tip(flow.MAIN) != base):
        return None
    return pr


def older_than_displayed(run: dict, pr: dict, workflow_id: int,
                         contexts: set[str], history: list[dict]) -> bool:
    # The parent workflow serializes status publishers for this dispatch ref,
    # PR and SHA. Actions need not start queued runs in submission order.
    # Only a newer verifiable earlier publication for this exact binding wins,
    # not an unadmitted newer dispatch that never published a status.
    displayed = set()
    for status in history:
        target = status.get("target_url")
        if status.get("context") not in contexts or not isinstance(target, str):
            continue
        marker = re.fullmatch(re.escape(RUN_URL) + r"([1-9][0-9]{0,18})", target)
        if marker:
            displayed.add(int(marker[1]))
    displayed.discard(run["id"])
    if not displayed:
        return False

    # Find corroboration in the official workflow list, never dereferencing a
    # URL supplied by a status. A deleted/nonexistent run cannot block a fresh
    # status, while a transient or incomplete official lookup still fails closed.
    created = flow.checked_timestamp(run.get("created_at"), "status source run creation")
    pages = flow.api(f"actions/workflows/{workflow_id}/runs", pages=True, query=(
        "event=workflow_dispatch", f"branch={flow.MAIN}", f"head_sha={pr['base']['sha']}",
        f"created=>={created.isoformat()}", "per_page=100",
    ))
    if not isinstance(pages, list) or not pages:
        raise flow.Refused("GitHub did not return the official status ordering pages")
    rows = {}
    expected_count = 0
    for page in pages:
        page = flow.object_value(page, "status ordering page")
        count = page.get("total_count")
        if type(count) is not int or count < 0:
            raise flow.Refused("GitHub did not confirm the official status ordering count")
        expected_count = max(expected_count, count)
        for earlier in flow.list_value(page.get("workflow_runs"), "status ordering runs"):
            rows[flow.positive_id(earlier.get("id"), "status ordering run ID")] = earlier
    if len(rows) < expected_count:
        raise flow.Refused("GitHub returned incomplete official status ordering")
    return any(run_id in displayed and flow.run_is_exact(earlier, pr, workflow_id) and
               flow.positive_id(earlier.get("run_number"), "previous run number") > run["run_number"]
               for run_id, earlier in rows.items())


def authorized_dispatcher(run: dict, env) -> None:
    # Failure display must not give a rejected/unverified caller permission to
    # label an arbitrary repository commit. Match both native Actions actors.
    actor = flow.object_value(run.get("actor"), "validation dispatcher")
    triggering = flow.object_value(run.get("triggering_actor"), "triggering validation dispatcher")
    login = flow.login(actor)
    if (not login or login != flow.login(triggering) or
            login != env.get("GITHUB_ACTOR", "").casefold() or
            login != env.get("GITHUB_TRIGGERING_ACTOR", "").casefold() or
            flow.positive_id(actor.get("id"), "validation dispatcher ID") !=
            flow.positive_id(triggering.get("id"), "triggering validation dispatcher ID") or
            not flow.can_write(login)):
        raise flow.Refused("plan status requires the verified authorized first-attempt dispatcher")


def trusted_plan_failed(run: dict) -> bool:
    # Do not consume failed-plan outputs, parse logs or infer failure from the
    # aggregate result. A trusted binding must have succeeded before a later
    # known Plan/setup step actually failed.
    payload = flow.object_value(flow.api(f"actions/runs/{run['id']}/attempts/1/jobs",
                                         query=("per_page=100",)), "plan status jobs")
    jobs = flow.list_value(payload.get("jobs"), "plan status jobs")
    if type(payload.get("total_count")) is not int or payload["total_count"] != len(jobs):
        raise flow.Refused("GitHub returned incomplete plan status jobs")
    plans = [job for job in jobs if job.get("name") == PLAN_JOB]
    if len(plans) != 1:
        raise flow.Refused("cannot verify one trusted Plan job for the plan status")
    plan = plans[0]
    flow.positive_id(plan.get("id"), "trusted Plan job ID")
    if (plan.get("run_id") != run["id"] or plan.get("run_attempt") != 1 or
            plan.get("head_sha") != run["head_sha"] or plan.get("status") != "completed"):
        raise flow.Refused("Plan job does not bind to this trusted first attempt")
    if plan.get("conclusion") != "failure":
        return False
    steps = flow.list_value(plan.get("steps"), "trusted Plan steps")
    def concluded(name: str, result: str) -> bool:
        found = [step for step in steps if step.get("name") == name]
        if len(found) > 1:
            raise flow.Refused("cannot verify a unique trusted Plan step")
        return bool(found and found[0].get("status") == "completed" and found[0].get("conclusion") == result)

    if not concluded(BINDING_STEP, "success"):
        return False
    failures = [name for name in PLAN_STEPS if concluded(name, "failure")]
    return len(failures) == 1


def post_status(head: str, run_id: int, context: str, state: str, description: str) -> None:
    recorded = flow.object_value(flow.api(f"statuses/{head}", method="POST", fields={
        "context": context, "state": state, "description": description,
        "target_url": RUN_URL + str(run_id),
    }), "published GE commit status")
    if (recorded.get("state") != state or recorded.get("context") != context or
            recorded.get("target_url") != RUN_URL + str(run_id) or recorded.get("description") != description):
        raise flow.Refused("GitHub did not confirm the exact GE commit status")


def publish(env) -> bool:
    number_text = env.get("GE_STATUS_PR", "")
    head = flow.sha(env.get("GE_STATUS_HEAD", ""), "reported PR head")
    base = flow.sha(env.get("GE_STATUS_BASE", ""), "reported base")
    result = env.get("GE_STATUS_RESULT")
    plan_failure = result == PLAN_FAILURE
    valid_result = plan_failure or result in STATES
    run_id_text = env.get("GITHUB_RUN_ID", "")
    if (env.get("GITHUB_ACTIONS") != "true" or env.get("GITHUB_EVENT_NAME") != "workflow_dispatch" or
            env.get("GITHUB_REF") != "refs/heads/main" or env.get("GITHUB_SHA") != base or
            env.get("GITHUB_REPOSITORY") != flow.REPO or env.get("GITHUB_RUN_ATTEMPT") != "1" or
            not re.fullmatch(r"[1-9][0-9]{0,9}", number_text) or
            not re.fullmatch(r"[1-9][0-9]{0,18}", run_id_text) or not valid_result):
        raise flow.Refused("status requires a matching first-attempt GE dispatch on trusted main")

    number, run_id = int(number_text), int(run_id_text)
    pr = same_revision(number, head, base)
    if pr is None:
        return False
    identity = flow.official_workflow()
    run = flow.object_value(flow.api(f"actions/runs/{run_id}"), "status source Actions run")
    if (run.get("id") != run_id or run.get("run_attempt") != 1 or
            not flow.run_is_exact(run, pr, identity)):
        raise flow.Refused("status source run is not official validation for the reported PR, head and base")
    flow.positive_id(run.get("run_number"), "status source run number")

    plan_context = f"{PLAN_LABEL} / PR #{number}"
    build_context = f"{BUILD_LABEL} / PR #{number}"
    if plan_failure:
        authorized_dispatcher(run, env)
        if not trusted_plan_failed(run):
            return False
        branch = pr["head"]["ref"]
        if flow.remote_tip(branch) != head:
            return False
    context = plan_context if plan_failure else build_context
    history = flow.pages(f"commits/{head}/statuses", query=("per_page=100",))
    plan_status = next((row for row in history if row.get("context") == plan_context), None)
    target = RUN_URL + str(run_id)
    if plan_failure and any(row.get("context") == plan_context and row.get("target_url") == target for row in history):
        return False
    contexts = {plan_context, build_context} if plan_failure else {build_context}
    if older_than_displayed(run, pr, identity, contexts, history):
        return False
    # Retire a prior failure only when the current run really passed Plan.
    # An unrelated newer or out-of-order build may not replace that Plan row.
    recover = (result == "pending" and plan_status is not None and plan_status.get("state") == "failure" and
               not older_than_displayed(run, pr, identity, {plan_context}, history))
    current = same_revision(number, head, base)
    if current is None or flow.pr_binding(current) != flow.pr_binding(pr):
        return False
    if plan_failure and flow.remote_tip(branch) != head:
        return False

    suffix = f" (base {base[:12]})"
    state, description = ("failure", "Validation plan failed before builds") if plan_failure else STATES[result]
    post_status(head, run_id, context, state, description + suffix)
    if recover:
        post_status(head, run_id, plan_context, "success", "Validation plan passed on a fresh run" + suffix)
    return True


if __name__ == "__main__":
    try:
        if not publish(os.environ):
            print("Not publishing: no current qualifying result, or an equivalent or newer status is visible.")
    except flow.Refused as exc:
        print(f"::error::GE commit status was not confirmed: {exc}", file=sys.stderr)
        sys.exit(1)
