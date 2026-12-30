# GraphicsEngine documentation index

## Read Order

Apply [AGENTS.md](../AGENTS.md) once. Consult [MEMORY.md](../MEMORY.md) only for applicable standing decisions. Read the assigned issue/PR if present, select only applicable owner contracts below, and inspect the public declarations, owning implementation and focused tests. Combine routes for cross-owner changes; read shared rules once. In an enclosing checkout, follow consumer workflow and integration acceptance separately. A standalone checkout never requires consumer documentation.

## Source Of Truth

| Task | Primary contract | Add only when affected |
| --- | --- | --- |
| Development, change scope, repository rules | [development](workflow/development.md) | [test-design](workflow/test-design.md) |
| Review and disposition | [review](workflow/review.md) | [test-design](workflow/test-design.md), affected owner contracts |
| Publication, stack order, merge and cleanup | [publication](workflow/publication.md) | [review](workflow/review.md), [PR validation](workflow/validation.md) |
| PR watch, CI and exact-head evidence | [PR validation](workflow/validation.md) | [test execution](operations/validation.md), [publication](workflow/publication.md) |
| Agent delegation and implementation briefs | [delegation](workflow/delegation.md) | [review](workflow/review.md), [development](workflow/development.md) |
| Release-note fragments and release preparation | [release notes](workflow/development.md#release-notes) | [publication](workflow/publication.md#merge) |
| Documentation changes | [documentation](workflow/documentation.md) | — |
| Test design and regression selection | [test-design](workflow/test-design.md) | [validation](operations/validation.md) |
| Definitions of GF, GFD, Bridge, GE and GV; target API and layers | [engine-api](architecture/engine-api.md) | [engine](architecture/engine.md), [presentation](architecture/presentation.md) |
| SDK targets, dependency boundaries and package composition | [ownership](architecture/ownership.md) | [build](operations/build.md) |
| Frame validation, immutable roots and resource lifetime | [frame](architecture/frame.md) | [engine](architecture/engine.md) |
| Headless engine, managed producer imports, budgets and provisioning | [engine](architecture/engine.md) | [frame](architecture/frame.md), [frame-broker](architecture/frame-broker.md) |
| Source registration, revisions, routing, active selection | [scene](architecture/scene.md) | [presentation](architecture/presentation.md) |
| Logical data tabs, detach/attach, Grid, host topology | [viewer-topology](architecture/viewer-topology.md) | [scene](architecture/scene.md) |
| Admission, Ordered/LatestOnly, tickets, hidden viewers, Live pacing | [presentation](architecture/presentation.md) | [scene](architecture/scene.md) |
| Local IPC, duplex pump and OS mapping rights | [ipc](architecture/ipc.md) | [frame-plane](architecture/frame-plane.md) |
| Shared backing broker, grants and leases | [frame-broker](architecture/frame-broker.md) | [engine](architecture/engine.md), [frame-plane](architecture/frame-plane.md) |
| Peer process sessions, credits and publication | [frame-plane](architecture/frame-plane.md) | [frame-broker](architecture/frame-broker.md), [ipc](architecture/ipc.md), [frame-record](architecture/frame-record.md) |
| Frames as bytes, tagged records | [frame-record](architecture/frame-record.md) | [frame](architecture/frame.md) |
| 2D image, Bayer, native tiles, pixel labels | [image](features/image.md) | [image-validation](operations/image-validation.md), [frame](architecture/frame.md) |
| Frozen PFNC/GEV format identity and interpretation coverage | [PFNC coverage](features/pfnc-coverage.md) | [frame](architecture/frame.md#registry-reference-snapshot), [image](features/image.md) |
| Range2D, calibration, range-derived geometry | [range](features/range.md) | [rendering](features/rendering.md), [frame](architecture/frame.md) |
| VTK, Surface3D, PointCloud3D | [rendering](features/rendering.md) | [presentation](architecture/presentation.md), [validation](operations/validation.md) |
| ROI, analysis results, Live/Static bindings | [analysis](features/analysis.md) | [presentation](architecture/presentation.md), [live-harness](operations/live-harness.md) |
| View state, camera/zoom and public validators | [view-state](features/view-state.md) | [settings](features/settings.md) |
| Settings, plot UI, semantic style hooks and chrome | [settings](features/settings.md) | [analysis](features/analysis.md), [view-state](features/view-state.md) |
| File decoding, save actions, native scalar TIFF and GFD | [file-io](features/file-io.md) | [frame](architecture/frame.md), [scene](architecture/scene.md) |
| Diagnostics, memory observation | [diagnostics](features/diagnostics.md) | [performance](operations/performance.md) |
| Standalone Workbench and portable consumer | [Workbench architecture](../workbench/ARCHITECTURE.md), [build and run](../workbench/README.md) | [portable consumer](../workbench/portable/README.md), [ownership](architecture/ownership.md) |
| Build, native and headless SDK validation | [build](operations/build.md) | [validation](operations/validation.md) |
| Native live harness and measurement acceptance | [live-harness](operations/live-harness.md) | [validation](operations/validation.md) |
| Performance, worker pool, 127 MP, native comparison | [performance](operations/performance.md) | [presentation](architecture/presentation.md) |
| Frame-plane benchmark | [frame-plane-benchmark](operations/frame-plane-benchmark.md) | [frame-plane](architecture/frame-plane.md) |
| Existing architectural and compatibility constraints | [boundary-debt](architecture/boundary-debt.md) | [ownership](architecture/ownership.md) |

## Evidence and history

Current implementation is established by source and tests. Keep task status, dated validation reports and completed plans in the owning issue/PR or Git history. [Collected release notes](../RELEASE_NOTE.md) and [pending fragments](../release-notes/README.md) record module-local user-visible changes; use the [release-note workflow](workflow/development.md#release-notes) for preparation. The former structure and development guides are compatibility navigation only, not additional contracts.
