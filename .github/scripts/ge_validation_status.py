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
    "owner-approved": "GE owner validation (display only)",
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
    displayed = set()
    for status in flow.pages(f"commits/{head}/statuses", query=("per_page=100",)):
        target = status.get("target_url")
        if status.get("context") != context or not isinstance(target, str):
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
    description += f" (base {base[:12]})"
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
