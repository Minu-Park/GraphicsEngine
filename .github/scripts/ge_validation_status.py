"""Publish a display-only exact-head status from an already-admitted GE run."""

import os
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "git"))
import _workflow as flow

RUN_URL = f"https://github.com/{flow.REPO}/actions/runs/"
LABELS = {
    "independent": "GE validation",
    "owner-check": "GE owner check (not merge evidence)",
}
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
            pr["head"].get("ref") == flow.MAIN or pr["head"].get("sha") != head or
            flow.remote_tip(flow.MAIN) != base):
        return None
    return pr


def older_than_displayed(run: dict, pr: dict, workflow_id: int, context: str) -> bool:
    # The parent workflow serializes status publishers for this dispatch ref,
    # PR and SHA. Actions need not start queued runs in submission order.
    # Only a newer verifiable earlier publication for this exact binding wins,
    # not an unadmitted newer dispatch that never published a status.
    head = pr["head"]["sha"]
    for status in flow.pages(f"commits/{head}/statuses", query=("per_page=100",)):
        if status.get("context") != context:
            continue
        previous = re.fullmatch(re.escape(RUN_URL) + r"([1-9][0-9]*)", status.get("target_url") or "")
        if not previous:
            continue
        older_id = int(previous[1])
        if older_id == run["id"]:
            return False
        # A later rerun attempt cannot change what its first attempt published.
        earlier = flow.api(f"actions/runs/{older_id}/attempts/1")
        if (earlier.get("id") == older_id and earlier.get("run_attempt") == 1 and
                flow.run_is_exact(earlier, pr, workflow_id) and
                flow.positive_id(earlier.get("run_number"), "previous run number") > run["run_number"]):
            return True
        # Keep looking if this context's status points to a different binding.
    return False


def publish(env) -> bool:
    number_text = env.get("GE_STATUS_PR", "")
    head = flow.sha(env.get("GE_STATUS_HEAD", ""), "admitted head")
    base = flow.sha(env.get("GE_STATUS_BASE", ""), "admitted base")
    admission = env.get("GE_STATUS_ADMISSION")
    result = env.get("GE_STATUS_RESULT")
    run_id_text = env.get("GITHUB_RUN_ID", "")
    if (env.get("GITHUB_ACTIONS") != "true" or env.get("GITHUB_EVENT_NAME") != "workflow_dispatch" or
            env.get("GITHUB_REF") != "refs/heads/main" or env.get("GITHUB_SHA") != base or
            env.get("GITHUB_REPOSITORY") != flow.REPO or env.get("GITHUB_RUN_ATTEMPT") != "1" or
            not re.fullmatch(r"[1-9][0-9]{0,9}", number_text) or
            not re.fullmatch(r"[1-9][0-9]*", run_id_text) or admission not in LABELS or result not in STATES):
        raise flow.Refused("status requires an admitted first-attempt GE dispatch on trusted main")

    number, run_id = int(number_text), int(run_id_text)
    pr = same_revision(number, head, base)
    if pr is None:
        return False
    identity = flow.official_workflow()
    run = flow.object_value(flow.api(f"actions/runs/{run_id}"), "status source Actions run")
    if (run.get("id") != run_id or run.get("run_attempt") != 1 or
            not flow.run_is_exact(run, pr, identity)):
        raise flow.Refused("status source run is not official validation for the admitted PR, head and base")
    flow.positive_id(run.get("run_number"), "status source run number")

    context = f"{LABELS[admission]} / PR #{number}"
    if older_than_displayed(run, pr, identity, context):
        return False
    current = same_revision(number, head, base)
    if current is None or flow.pr_binding(current) != flow.pr_binding(pr):
        return False

    state, description = STATES[result]
    recorded = flow.object_value(flow.api(f"statuses/{head}", method="POST", fields={
        "context": context, "state": state, "description": description,
        "target_url": RUN_URL + str(run_id),
    }), "published GE commit status")
    if (recorded.get("state") != state or recorded.get("context") != context or
            recorded.get("target_url") != RUN_URL + str(run_id)):
        raise flow.Refused("GitHub did not confirm the exact GE commit status")
    return True


if __name__ == "__main__":
    try:
        if not publish(os.environ):
            print("Not publishing: PR binding moved or a newer validation is already visible.")
    except flow.Refused as exc:
        print(f"::error::GE commit status was not confirmed: {exc}", file=sys.stderr)
        sys.exit(1)
