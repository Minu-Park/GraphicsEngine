# Agent delegation and execution roles

## Delegation contract

- The coordinator owns architecture, integration, design, acceptance, publication and authorized merge; the implementation delegate owns its assigned implementation, tests and corrections. Owner and independent review are governed by [review](review.md#4-review-loop); the implementer never issues its own verdict.
- Reuse the current task and standing owner choices from [MEMORY.md](../../MEMORY.md). Use owner-approved provider/model/effort selections; do not silently substitute a different provider or model. If the assigned delegate cannot start or fails, report the blocker and obtain the owner's decision before rerouting that assignment. Independent work may continue.
- Delegate work when a separate machine, hardware, specialist capability or independent role is required, or when meaningful work can proceed in parallel. Small, well-defined checks may be direct. Do not create delegates simply to repeat selected CI. Serialize overlapping edits to the same source owner; independent non-overlapping work may run in parallel.
- Keep live task/PR state, merge order, environment details and owner decisions in the existing issue or task thread, not a new status document. If a delegate stops early with usable context, resume that delegate before rerouting.

## Brief and execution

Before implementation, record scope, owners, excluded behavior, PR route, design, integration points, affected invariant and owner, lifetime/thread/callback rules when relevant, failure handling, acceptance, required platform and integration evidence, merge order and stop conditions. Use the owning issue for boundary or contract decisions. Leave internal mechanics to the delegate within the approved design. An accepted brief satisfies the development proposal; do not repeat it.

The delegate commits locally, performs assigned validation, and returns exact commits, actual evidence, limitations and proposed PR text. Publication is the coordinator's responsibility. In manual mode the implementer requests the selected reviewer or verified repository owner as specified in the review contract after the coordinator opens the authorized PR. Reviewers post their own verdicts. Delegates do not merge. Pause affected work for an owner decision if approved scope, public API, ownership, threading, acceptance or architecture must change. Report unrelated findings separately.

## Pre-publication check

The coordinator inspects the real candidate diff, affected unchanged callers and callees, owning contracts and production-linked tests before publishing or updating the PR. Apply P0–P3 review coverage. Trace surviving defects to their actual enforcement boundary, return corrections to the implementing delegate, then verify its new commit. A summary or green check is not proof; this preflight is not independent approval or CI. Report unavailable orchestration, review or environment capabilities explicitly.
