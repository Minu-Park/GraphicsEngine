# Presentation settings and chrome

## Qt presentation consumers

Presentation widgets expose neutral `layoutRole` and `controlRole` Qt properties
for optional consumer themes. Layout names remain diagnostic identifiers. The
module neither installs DesignSystem nor depends on it; plain-Qt layout defaults
remain available when no consumer theme is installed.

`cmake/GraphicsEnginePresentation.cmake` defines `GraphicsEngine::Presentation` from the actual settings, chrome, frame, image, plot and Measure sources. The runtime includes those objects in its existing library. A Qt consumer that adds GraphicsEngine without its renderer can include the helper and call `graphicsengine_add_presentation()` without VTK, OpenMP or file-decoding dependencies. Synthetic fixtures supply data through the production view APIs; no alternate layout or rendering policy is introduced. `composeGraphicsEngineFrame()` is the engine's own view composition (toolbar, backend stack with optional analysis pane, optional source controls, status bar); the graphics settings live in a single modeless dialog per viewer, created through `GraphicsEngineSettingsDialog::createShell()` (a host shell factory may supply a themed shell); a consumer adds its backend to the returned stack instead of assembling the chrome in a separate layout, and `setGraphicsEngineChromeVisible()` applies the viewport-only chrome rule. `composeAnalysisPanel()` builds the analysis panel's named root layout and movable, non-expanding result tabs; the runtime panel and a renderer-free consumer share it rather than assembling a second layout. `cmake/GraphicsEngineAnalysisPresentation.cmake` adds `GraphicsEngine::AnalysisPresentation`, a renderer-free archive of the production `AnalysisPanelManager`, `AnalysisCalculator` and result factory. It uses `GraphicsEngine::Cpu` from the same build; it does not require Engine or VTK. A consumer drives analysis through the manager's public commands and supplies only source data and state; the factory, tab titles, close buttons and the shared `graphicsEngineImageSizeSummary()` status chip format stay in production code. Compositions (frame root, image source root, grid and page) declare `layoutRole="flush"` rather than fixed metrics; single-content wrappers (backend stack, `ImageViewWidget`) keep zero margins in C++ because viewport geometry drives zoom, labels and hit tests. Presentation remains usable with plain Qt; consumers install their own theme.


### Presentation settings and chrome

`GraphicsDisplayOptions::limitToMonitorRefresh` defaults to `true` and paces 2D
image/range payload application to the current monitor refresh rate. Disabling
it flushes a pending pacing timer and applies subsequently arriving payloads
immediately on the GUI thread. It does not change source acquisition, ingress
slot bounds, Ordered/LatestOnly semantics, vsync, or 3D scheduling.
Consumers use `setDisplayOptions()` and GUI-thread `displayOptions()` readback;
the settings panel uses the same authority. Persistence remains consumer-owned.

The Frame resources section is available after a consumer installs an acquisition binding with
`GraphicsViewer::setFrameResourceBinding()`. Its dedicated Apply action emits
`frameResourceRequestApplied(GraphicsFrameResourceRequest)` only for a changed positive decimal uint32.
The default is 16. The request is a replenishment target for the binding's acquisition classes, not a reserve, guarantee or cap: usable buffers follow budget admission and outstanding leases. The request carries its binding generation, optional peer epoch and request revision.
`setFrameResourceSnapshot()` accepts observations for that binding and current request on the GUI thread.
It accepts only increasing observation revisions within a request. When the binding owner refuses a capacity
request (`requestRefused`) or applies fewer buffers than requested (`appliedFrameCapacity`), one status line
appears directly under Frame capacity (`Not accepted by the device` in the error role, or `Applied X of Y`
in the caption role); it stays hidden when the request applied completely. For each active source of the viewer,
readback shows Reception (`Direct, no copy`, `One copy`, or a muted `—` when unknown — reflecting what actually happened to delivered frames), Buffers (`count × size`), a thin buffer occupancy bar (`Camera` / `In use` / `Free`, omitting any part that is not known, such as `Camera` for ordinary elastic frame memory) with a text legend, and Copied frames (`x of y` shortage copies out of delivered frames; hidden for `One copy` reception). Multiple sources render one compact named group per source using `GraphicsFrameSourceSnapshot::sourceName`; a single source omits its name. Global memory appears as one line (`used of budget`). Missing values display as a muted `—` without shifting layout geometry across refreshes. Readback leaves the editable request intact, and persistence is consumer-owned.

The Rainbow field list offers the scalar fields of the resources that the shown tab uses. A chosen field that they do not
have stays chosen and is marked as unavailable.

Invalid manual image-scalar bounds remain an editor draft. The shared
`graphicsDisplayOptionsInvalidField` validator admits a new scalar window only
when valid; unrelated controls immediately emit a valid snapshot using the last
accepted scalar window. Both scalar editors expose an `invalid` property and a
local tooltip. Synchronous accepted-settings echoes preserve an invalid draft
when the accepted scalar window is unchanged; an external scalar-window change
replaces it. Corrected bounds apply once. Reversed Rainbow ranges remain valid. The range editors show
compact round-trippable numeric values, accepting decimal and scientific notation
on commit within their existing editor envelopes. Unedited image-scalar and per-field Rainbow
endpoints retain their exact accepted values, even when other settings change or an
image-scalar endpoint exceeds the editor envelope.

Every settings dialog opening starts on the General tab. Its Display frame queue section edits policy, pending frame count (1–10, enabled for Ordered) and pending bytes (64 MiB–16 GiB). Spin boxes apply on commit; unedited values are preserved exactly. These limits govern waiting frames. The effective line previews the last frame's admission band:

| Last frame | Admission | Depth shown | Warning / status |
| --- | --- | --- | --- |
| `<= cap` | Normal, within frame and byte caps | `min(Ordered ? maxPendingFrames : 1, cap / last)` | none / `Effective` |
| `last > cap` | Admitted alone; LatestOnly can replace its own sole pending slot | `1 (exclusive)` | policy-specific notice / `Effective` |

Typing a byte cap previews the band before commit. Worst-case retained is
`graphicsWorstCaseRetainedBytes()`: the pending bound plus in-flight and
current frames (`2 x lastFrameBytes`), where the pending bound is the cap, or
`lastFrameBytes` itself in the exclusive band (`3 x lastFrameBytes`). Status shows
`Pending[: reason]` while a config waits for a drain, otherwise `Effective`.
`GraphicsPresentationConfigState::effectiveDepthForLastFrame` uses the same
bands but stays policy-independent (`maxPendingFrames` for both policies).

The settings dialog displays copies of `presentationStats()` and
`presentationConfigState()` on opening, after an applied setting, and on the
existing 500 ms GUI status timer while visible. Counters describe ingress
application outcomes, not GPU renders: Input, Coalesced, Applied, Stale,
Cancelled, Skipped, Pending, Peak pending, Rejected (capacity/oversize), pending,
peak, peak transient and retained MiB, oldest pending age and admission waits.
A Per source table (Source, Input, Coalesced, Rejected, Presented; an empty id
is `Default`) appears only when `perSource` is non-empty. Both diagnostics tables
set the semantic `tableRole="diagnostics"` property, which a consumer theme may
use for shared table presentation; plain Qt styling remains complete. Closing
the dialog adds no polling.

Mode actions start hidden and disabled. A scene with one supported mode uses
`EngineStatusMode`, a plain label; multiple modes use `EngineStatusModeButton`.
Histogram X-axis and Y-axis editor titles use text-only hover/active colors without a panel or border; popup visibility keeps active feedback and manual Y retains its active color. The rotated Y title is centered in its hit rectangle;
non-Histogram X-axis labels remain non-interactive.


### Analysis and Settings

- Analysis uses the same calibrated data contract as hover and rendering.
- Long-running analysis must not block the GUI thread.
- Settings controls apply directly; tests must verify enabled state, mode synchronization, and option propagation.
- Presentation styling stays consumer-owned; this library exposes stable semantic hooks only.
- In UI tests, assert fixed pixel dimensions only when the product contract specifies them; otherwise verify observable behavior using the layout resolved for the current font, Qt style, and display scale.
