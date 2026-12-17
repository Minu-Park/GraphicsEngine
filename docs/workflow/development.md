# Development and change control

## Remote freshness

Begin from the selected remote revision and inspect affected checkouts. Fetch the actual remote refs needed for the decision; do not silently change a consumer pin. A detached GE checkout in a consumer is normal. Preserve unrelated work.

## Work loop

1. Apply the root guide and select the relevant [owner routes](../INDEX.md#source-of-truth). Read the assigned issue/PR and inspect the owning public contract, implementation and focused tests. Start with `git status --short`.
2. Before editing, identify the affected owner, scope, validation and approval boundaries. Preserve unrelated work. Obtain explicit owner approval for changes to ownership, admission, visibility, backpressure, performance policy, compatibility guarantees or releases.
3. Keep changes incremental, update the owning contract and add the smallest focused contract test. Follow [test design](test-design.md) and the applicable feature checklist.
4. Follow [validation](../operations/validation.md) and `git diff --check`; run the full configured suite for shared routing or ownership changes. Measure high-resolution live paths before claiming performance improvements. Report untested platform, renderer, SDK and consumer boundaries separately.
5. Follow [publication](publication.md#publication-preflight), [review](review.md#4-review-loop) and [PR validation](validation.md#ci-and-merge-evidence). Publish and merge only with authorization. Consumer integration acceptance and gitlinks are separate; do not claim an inaccessible consumer path was verified.

## Change-control principles

The smallest diff is not the goal for architecture or ownership work. Choose the structure that serves runtime safety, efficiency, maintainability and explicit ownership, then minimize incidental scope. Keep production API comments concise, English and Doxygen-compatible. Add concise module-local release notes for user-visible changes, not consumer release context. Delegate only under the [delegation contract](delegation.md#delegation-contract).
