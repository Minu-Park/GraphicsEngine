# GraphicsEngine Agent Guide

## Repository rules

- Use Korean for chat and English for docs. Source and tests establish current behavior; report discrepancies and update the owning contract.
- Own neutral 2D image, organized range, point-cloud, surface, analysis and presentation behavior. Do not add device SDKs, consumer product names, external module paths, release context or global theme installation.
- Keep plain Qt styling usable. Prefer semantic Qt properties; reserve object names for identity, tests and narrow documented theme hooks.
- Separate measurement/source data from display conversion. Use `RangeFrame` as the canonical organized range contract; keep SDK decoding outside GE. Do not retain temporary SDK or caller storage beyond its documented lifetime.
- Marshal widget and VTK mutation to the GUI thread. Preserve one bounded presentation-ingress authority; do not add an unbounded queue. Treat `QImage` and direct setters as compatibility surfaces; new live producers use neutral payloads and admission.
- Use the [worker pool](docs/operations/performance.md#worker-pool) for parallel loops. Do not add or widen loops on it without workload, thread-budget rule and before/after measurement. Ask before changing ownership, admission, visibility, backpressure, performance policy or compatibility guarantees. Preserve existing compatibility policy unless explicitly changed.

- Do not add AI-tool attribution to commit messages, author/committer identity, PR titles/descriptions or ordinary comments. Automated reviews may use the separate display label in the [review loop](docs/workflow/review.md#4-review-loop). Explicit owner approval is required for module versions, tags and release metadata.

## Work loop

1. Apply this guide once. Read the assigned issue/PR if present; consult [MEMORY.md](MEMORY.md) only for applicable standing decisions, then use the [single routing index](docs/INDEX.md#source-of-truth) to select only applicable contracts. Inspect owning public declarations, implementation and focused tests.
2. Follow [development](docs/workflow/development.md) and [test design](docs/workflow/test-design.md) for changes. Preserve unrelated work, update owning docs, collect [validation](docs/workflow/validation.md) evidence and report limitations. Follow [delegation](docs/workflow/delegation.md#delegation-contract) when applicable.
3. In an enclosing repository, apply its shared workflow and integration acceptance once, then use GE routes for GE-owned contracts. Standalone GE needs no consumer documentation. Follow [publication](docs/workflow/publication.md), [review](docs/workflow/review.md#4-review-loop), [CI evidence](docs/workflow/validation.md#ci-and-merge-evidence), and [merge](docs/workflow/publication.md#merge) at the applicable stage. For GE, authorized trusted-main CI verifies the exact PR revision without reading reviews. Ordinary merge requires explicit authorization, qualifying review and successful trusted CI on the exact head, a clean current squash tree, trusted repository policy, and GitHub acceptance without bypass. CI may have tested that head against an older main; a trusted local Windows failure still blocks. Do not call single-owner approval independent. Module and consumer acceptance remain separate.

## Documentation routing

Follow [documentation maintenance](docs/workflow/documentation.md). The index owns task-to-document routing; do not create client-specific copies. Completed plans and work history belong in Git, not another status document. Record module-local user-visible changes as independent [release-note fragments](docs/workflow/development.md#release-notes); the collected history is `RELEASE_NOTE.md`.
