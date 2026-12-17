# Optional runtime diagnostics

## Optional runtime diagnostics

A consumer controls `setDiagnosticsEnabled()` on the GUI thread; it defaults to
OFF. `diagnosticSnapshot()` returns no data when disabled. A new enabled epoch
resets bounded apply, Live calculation, Live GUI result update, complete Live
presentation and VTK CPU Render distributions. `liveAnalysisCpuWall` measures
snapshot capture and numerical calculation; `liveAnalysisGuiWall` measures existing
view/row updates. `livePresentationWall` includes worker scheduling, calculations,
frame application and paint/render completion, excluding the following UI slack.
`livePresentation` reports in-flight state, last processing wall time and UI slack.
`liveAnalysis` reports the optional cycle cap, applied-frame binding requests,
presentation frames coalesced since the enabled epoch, skipped results and transient
pending binding count. `inFlight` includes computation, paint and UI slack; it is
separate from the pending ingress slots in presentationStats. Work started before
a new diagnostics epoch does not contribute its old worker timing. Automatic
calculation is outside `applyCpuWall`; explicit GUI calculations are also recorded
separately. Collection visits retained
CPU array metadata without reading samples or copying scene payloads. Address-span
union prevents source/mirror/VTK aliases from being double-counted; vector capacity
is a separate ledger. Non-contiguous external VTK arrays are excluded to avoid
materialization. Snapshots exclude image staging, GPU buffers, VTK spare capacity,
allocator metadata, pending ingress, worker/analysis snapshots and transient peaks.
VTK CPU timing includes failed Render attempts and does not imply render success. The consumer chooses report cadence and
must label sampled checkpoint peaks and instrumentation overhead accurately.
