# Development and change control

## Work loop

1. Apply the root guide and select the relevant [owner routes](../INDEX.md#source-of-truth). Read the assigned issue/PR and inspect the owning public contract, implementation and focused tests. Start with `git status --short`.
2. Before editing, identify the affected owner, scope, validation and approval boundaries. Preserve unrelated work. Obtain explicit owner approval for changes to ownership, admission, visibility, backpressure, performance policy, compatibility guarantees or releases.
3. Keep changes incremental, update the owning contract and add the smallest focused contract test. Follow [test design](test-design.md) and the applicable feature checklist.
4. Follow [validation](../operations/validation.md) and `git diff --check`; run the full configured suite for shared routing or ownership changes. Measure high-resolution live paths before claiming performance improvements. Report untested platform, renderer, SDK and consumer boundaries separately.
5. Publish only with authorization. A consumer's integration acceptance and gitlink update are separate from GE's own validation and publication. Do not claim an inaccessible consumer path was verified.
