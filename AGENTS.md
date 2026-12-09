# GraphicsEngine Agent Guide

## Read Order

For a standalone checkout, start here and open only the applicable section of the [development guide](docs/DEVELOPMENT_GUIDE.md). When working inside an enclosing repository, use its documentation index for shared workflow and acceptance; apply this file only for GraphicsEngine-specific rules and do not restart the shared reading order.

## Scope

- Own neutral 2D image, organized range, point-cloud, surface, analysis, and presentation behavior.
- Do not add device SDKs, consumer product names, external module paths, release context, or global theme installation.
- Keep the library usable with plain Qt styling. Prefer semantic Qt properties for shared presentation; reserve object names for identity, tests and narrow documented exceptions when a consumer theme needs a hook.

## Hard Rules

1. Separate measurement/source data from display conversion.
2. Use `RangeFrame` as the canonical organized range contract.
3. Keep SDK-specific decoding outside this repository.
4. Marshal widget and VTK mutation to the GUI thread.
5. Preserve one bounded presentation-ingress authority; do not add an unbounded frame queue.
6. Do not add an OpenMP region or increase its scope without a workload, thread-budget rule, and before/after measurement.
7. Do not retain temporary SDK or caller storage beyond its documented lifetime.
8. Treat `QImage` and direct setter overloads as compatibility surfaces; new live producers use neutral native payloads and presentation admission.

## Documentation

- `docs/GRAPHICS_ENGINE_STRUCTURE.md`: current ownership, routing, dependencies, and active debt.
- `docs/DEVELOPMENT_GUIDE.md`: build, test, and change checklists.
- `RELEASE_NOTE.md`: module-local user-visible changes only.

Completed plans and work history belong in git, not another status document.

## Work Loop

- Start with `git status --short` and inspect the owning public contract plus backend.
- Keep changes incremental and add the smallest focused contract test.
- Run `git diff --check`, the focused test, and the full configured test set when shared routing or ownership changes.
- Measure high-resolution live paths before describing a performance improvement.
