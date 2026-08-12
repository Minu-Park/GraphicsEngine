# GraphicsEngine Structure

## Purpose
- 현재 코드 구조 source of truth.
- 계획/이력은 제외. 수정 지점, 소유권, 성능 경계만 기록.

## Entry Points
- `GraphicsEngine`: public API, scene state, mode routing, and live presentation ingress.
- Public input: `setImage(GraphicsEngine::Image)`, legacy/static `setImage(QImage)`, `setRangeFrame`, `setPointCloud`, `setScene3D`, and the worker-safe `submitPresentation` contract. The QImage overload is retained for decoded files and compatibility callers; it has no native pixel-format/stride metadata and therefore cannot use native ROI tiles. Live/native producers use `GraphicsEngine::Image`.
- Native image display accepts `GraphicsEngine::Image` and uses the stable `QGraphicsView` interaction path. Live frames are painted directly from `QImage`; the 2D path does not create a `QPixmap` per frame and has no dedicated 2D GPU renderer.
- 2D presentation is selected by format family: tightly-strided Mono8/Mono16/RGB24/BGR24 inputs use zero-copy `QImage` views that retain `GraphicsImage::storage`; in manual zoom, native CPU tiles cover YCbCr422, packed mono/RGB/BGR/RGBA/BGRA/RGBX, Mono32/Binary, RGB48/64, Bayer, and BiColor when the view is Source, Mono, or all RGB channels. Tile requests use the visible logical ROI with 1.1x overscan and format-specific byte/phase alignment. Fit mode uses viewport-sized conversion rather than source-ROI tiling. Mono16 windows, partial color-layer views, JPEG, RangeFrame, save, and analysis retain full-image fallback paths. Raw is not a displayable pixel layout.
- `GraphicsImage::isValid()` is the single storage/layout gate: it checks overflow-safe `size >= stride * height`, the format-specific minimum row bytes, and the even-width requirement for YCbCr422. JPEG is validated as a compressed byte stream, while Raw still requires its advertised rows to be backed by storage. Native tiles, conversion, hover, and export must consume only images that pass this gate.
- Worker-safe 2D/3D presentation has three policies. `Ordered` owns a bounded one-slot FIFO, preserves every admitted frame, and blocks a worker while full. `enqueuePresentation()` selects `LatestOnly` and replaces pending input. `submitPresentationAndWait()` selects `Strict` and completes only after active paint/native-tile or VTK render. GUI-thread ordered submissions apply directly instead of waiting on their own event loop. A neutral route-generation token is checked while ordered admission waits, before admission, and before GUI application without clearing current content. Processing and acquisition policy remain outside this module.
- The statusbar image-format bubble reports `GraphicsImagePixelFormat` from the source payload, not the `QImage` format used by CPU presentation conversion. Labels omit the `-bit` suffix, abbreviate YCbCr 4:2:2 as `YCbCr 422`, and identify Bayer only by its GR/RG/GB/BG pattern. The mode menu exposes only modes whose current scene data can actually render.
- `setImage` and `setScene3D` accept an optional source frame sequence. When supplied, statusbar FPS uses sequence deltas so bounded or delayed presentation still reports source input cadence; calls without a sequence retain presentation-cadence behavior.
- Mode control: `setDisplayMode`, `setActiveChannel`, `setColorView`.
- `setDisplayMode` records an explicit user preference independently from the active mode. Snapshot routing keeps that preference whenever the new scene supports it, falls back only for incompatible scenes, and restores it when a compatible RangeFrame, PointCloudData, or SurfaceMeshData arrives.

## Repository Boundaries
- `Camera` and `Gocator` are external sibling projects, not embedded GraphicsEngine modules.
- `Resources` is an external sibling project that owns qrc, icons, QSS, and brand selectors.
- GraphicsEngine owns neutral contracts, display conversion, routing, and rendering.
- Side projects own SDK runtime access, device-control widgets, and device lifecycle details.
- Host applications own the wiring between external device/resource projects and this library.
- Public headers and target usage requirements use a C++17 baseline.
- The CMake target builds as a shared runtime library by default. Set `GRAPHICSENGINE_BUILD_SHARED=OFF` when a host wants static integration.
- Commits/uploads are handled per repository.

## Data Ownership
- image/range 원본 측정 데이터는 `GraphicsEngine` scene state가 소유.
- live 3D native buffers may be retained in engine scene state when needed for later view derivation.
- 표시 변환 결과는 backend/widget 내부 cache가 소유.
- `GraphicsSceneState`는 image/range engine state, image-to-range registration, scene identity를 보관.
- `GraphicsScene3D`는 sensor-neutral 3D resource container.
- `GraphicsScene3D`는 기본적으로 `Snapshot`이다. `content`에 없는 color/range/point/mesh는
  새 frame에서 명시적으로 제거되며, 이전 resource를 유지하려면 `Patch`와 함께 Set(`content`),
  Keep(두 mask 모두 제외), Clear(`clearContent`)를 사용한다. Set/Clear 중복 patch는 폐기한다.
- `GraphicsScene3DMeta`의 source/cohort/frame identity는 engine scene state에 함께 보관한다.
  Patch는 기존 source/cohort/frame과 불일치하거나 더 오래된 `frameIndex`이면 적용하지 않는다.
- `InitialView3D`는 adapter가 제공하는 sensor-neutral 초기 camera hint.
- `SurfaceMeshData`는 engine common mesh buffer이며 VTK/PCL/SDK 타입을 노출하지 않음.
- Offline geometry import installs a non-interactive VTK output window adapter; reader warnings/errors are routed through the host logging channel and never open a native `vtkOutputWindow` dialog.
- `RangeFrame`은 Surface3D/PointCloud3D 공통 neutral frame이다. Adapter가 vendor별 calibration과 좌표 변환을 끝낸 뒤 전달해야 하며, `worldZAt()`이 Range2D와 derived 3D view가 공유하는 canonical physical Z를 정의한다.
- organized depth/range sensor(stereo ace, Gocator, Heliotis 등)는 adapter에서 `RangeFrame`으로 정규화하는 것이 기본 철학이다. Range2D의 Range channel과 Surface3D/PointCloud3D의 Height/Z coloring은 같은 canonical Z domain을 사용한다.
- `RangeFrame` may retain optional native `uint16` codes for range, intensity, and confidence. They preserve the device's original 16-bit samples for Range2D compatibility; physical float values and `worldZAt()` remain the canonical display, analysis, and 3D contract. `RangeFrameXYCoordinateMode::ImagePixels` is an explicitly labelled preview-only exception: its X/Y values are an adapter-defined image grid while Z remains physical, so it must not be presented as metrically calibrated data.
- `RangeFrame::rgb`는 adapter가 geometry point와 대응시킨 organized RGB만 보관하며 live PointCloud 색 생성에 사용.
- `GraphicsScene3D::colorImage`는 RGB/RGBA 원본 또는 등록 영상을 scalar intensity로 축약하지 않고 전달.
- live `PointCloudData` full buffer is retained when supplied directly; otherwise PointCloud3D is derived from convertible `RangeFrame` or `SurfaceMeshData`.
- live `SurfaceMeshData` full buffer is retained when supplied so Surface3D redisplay and PointCloud3D vertex fallback can use the same payload.
- Scene3D snapshot replacement and patch updates are explicit: omitted snapshot resources clear, patch resources keep unless Set/Clear masks select them.
- Surface3D 표시 source는 last-applied source(`RangeFrame`/`SurfaceMesh`/geometry)로 고정.
- `VtkViewWidget`은 원본 `RangeFrame`/`PointCloudData` 중복 보관 금지.
- public API는 Qt/basic STL/common data만 노출.

## Routing
| Mode | Engine Route | Backend | Widget |
| --- | --- | --- | --- |
| `Image2D` | `setImage` | `ImageViewBackend::setImage` | `ImageViewWidget` |
| `Image2D` | `setImage(GraphicsEngine::Image)` | `ImageViewBackend::setImage(GraphicsImage)` | `ImageViewWidget` |
| `Range2D` | `setRangeFrame` / `setScene3D(rangeFrame)` | `ImageViewBackend::setRangeFrame` | `ImageViewWidget` |
| `Surface3D` | `setRangeFrame` | `VtkViewBackend::setRangeFrame` | `VtkViewWidget` |
| `Surface3D` | `setScene3D(surfaceMesh)` | `VtkViewBackend::setSurfaceMesh` | `VtkViewWidget` |
| `PointCloud3D` | `setRangeFrame` / `setScene3D(rangeFrame)` | `RangeFramePointCloudBuilder` -> `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `PointCloud3D` | `setPointCloud` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `PointCloud3D` | `setScene3D(pointCloud)` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `Image2D` | `setScene3D(colorImage)` | `ImageViewBackend::setImage` | `ImageViewWidget` |

핵심 함수: `GraphicsEngine::refreshVisibleBackend()`.

## Module Map
- `src/engine/GraphicsEngine.*`: API, scene state, routing, chrome/backend orchestration.
- `src/engine/GraphicsPresentation.h`: sensor-neutral live presentation payload, policy, and mailbox statistics contract.
- `src/engine/GraphicsImage.h`: lightweight native 2D image payload and pixel-format contract for external producers.
- `src/engine/GraphicsSceneTypes.h`: modes, channels, 2D/3D scene payload/options; includes `GraphicsImage.h` for compatibility.
- `src/engine/backends/ImageViewBackend.*`: image/range 2D adapter.
- `src/engine/backends/ImageDisplayTransform.*`: source/display image split, color/layer view.
- `src/engine/range/RangeFrameImageConverter.*`: `RangeFrame` to a reusable RGB `QImage` for Range2D. Original RGB and scalar values both use the same presentation buffer; Range2D Range and 3D Height values use the shared canonical Z domain, then normalize through the Rainbow sampler and global range policy.
- `src/engine/range/RangeFramePointCloudBuilder.*`: `RangeFrame` to compact `PointCloudData`.
- `src/engine/settings/GraphicsSettingsPanel.*`: right-side QWidget for shared Display color/Rainbow policy plus Surface3D and PointCloud3D rendering options. It uses scrollable tabs without nested `QGroupBox` cards, exposes a close signal for the panel toggle, maps Image2D/Range2D to Display, selects the current display-mode tab when opened or when the mode changes, and applies every control change directly; it remains usable when Resources is not installed.
- `src/engine/backends/VtkViewBackend.*`: 3D adapter, geometry async load.
- `src/graphics/data/GraphicsData.h`: sensor-independent `RangeFrame` / `PointCloudData` / `SurfaceMeshData`.
- `src/graphics/data/GraphicsRenderOptions.h`: shared Automatic/Original/Rainbow color policy, scalar-field selection, per-field Rainbow ranges, and invalid-source behavior plus independent `SurfaceRenderOptions`, `PointCloudRenderOptions`, and `RangeImageDisplayOptions` values.
- `src/graphics/image/ImageViewWidget.*`: 2D display, zoom/fit, source hover, controller orchestration.
- `src/graphics/image/ImageOverlayScrollBarController.*`: 2D viewport overlay scrollbar ownership/sync/auto-hide.
- `src/graphics/image/LineProfileOverlayController.*`: 2D line-profile overlay items, context menu, analysis request creation.
- `src/graphics/vtk/VtkViewWidget.*`: 3D actor 전환, render scheduling, release picking.
- `src/graphics/vtk/surface/SurfaceRenderPath.*`: surface/geometry VTK path.
- `src/graphics/vtk/pointcloud/PointCloudRenderPath.*`: point-only VTK path.
- `src/engine/analysis/*`: analysis request/data build and dialog ownership.
- `src/graphics/plot/*`: plot/statistics widgets.
- `src/engine/Scene3DAdapter.h`: 소스 특정 3D 어댑터를 위한 thin CRTP 인터페이스 규격.


## 2D / Range2D
- Source image와 display image 분리 유지.
- Image analysis/hover는 source 기준.
- Range analysis/hover는 원본 `RangeFrame` active channel 기준.
- 2D pointer status uses compact readable text: image pixels remain `X192 Y300 | Mono 123`, while calibrated Range2D coordinates use `X0.192 mm Y0.300 mm | Range 12.345 mm`; invalid Range2D samples retain the coordinate text and use `--`. The pointer label hides when the statusbar is too narrow and returns on resize.
- `RangeFrame::lengthUnit` preserves the adapter-native unit for organized geometry and samples. `worldZAt()` retains the canonical millimeter result for compatibility, while `worldZAt(index, unit)` and the corresponding X/Y helpers provide explicit conversion. Range2D/Surface3D/PointCloud3D render geometry is converted to the engine's internal millimeter space; numeric Range2D hover and analysis presentation resolves `Automatic`, millimeter, or micrometer independently.
- `RangeFrameImageConverter`는 reusable buffer, detach, channel direct access 유지.
- Native Range, Intensity, and Confidence codes remain available in the original `RangeFrame` for hover and analysis, while Range2D presentation always uses an RGB `QImage`.
- Range2D scalar values use the selected global Rainbow policy: current-frame min/max by default, a directly visible first-frame lock, or a manual minimum/maximum pair stored for the active field. Range2D Range and 3D Height/Z share one canonical physical-mm range; Intensity, Confidence, and other scalar fields retain native units.
- Range channel selection remains in the Range2D View menu. The retained MSB/LSB control is visible but disabled because it no longer changes the RGB presentation; analysis and hover continue to read the original `RangeFrame` values.
- Each `ImageViewBackend` owns one authoritative `ImageColorView` for its source. `ImageDisplayTransform` keeps only a synchronized rendering mirror, while native CPU tiles consume snapshots of the backend state; Fit, Original, and manual-zoom transitions never create an independent view state.
- Native tile requests carry the current presentation generation. A tile completed for an older Mono window or source is discarded before it can update the viewport.
- 같은 해상도 stream에서 manual pan/zoom 유지. Native tiled content is restarted when a live source changes logical width or height, so an old scene rectangle or tile cannot survive a resolution/ROI change.
- `ImageViewWidget`은 image scene/zoom/hover만 보유. scrollbar와 line-profile overlay는 전용 controller 보유.

## Surface3D

- Organized `RangeFrame` surface presentation keeps the complete input frame
  and builds the display mesh at the same spatial resolution. Surface3D must
  not silently downsample the geometry; acquisition, display, and analysis
  remain aligned for the same `RangeFrame`.
- 현재 핵심 구현: `SurfaceRenderPath`.
- `SurfaceMeshData`는 backend/widget을 거쳐 `SurfaceRenderPath`가 직접 소유/bind.
- `SurfaceRenderPath`: mapper/actor/polydata/points/triangles/scalars/topology cache 소유.
- Surface3D source 선택 기준: last-applied explicit source(`SurfaceMeshData` / `RangeFrame` / standalone geometry).
- 같은 `GraphicsScene3D`에 `surfaceMesh`와 `rangeFrame`이 같이 있으면 Surface3D는 `surfaceMesh` 표시.
- source 전환은 새 payload가 명시적으로 들어올 때만 수행. refresh/mode 전환만으로 source 변경 금지.
- organized grid 기반 triangle surface.
- Topology cache key: width, height, validMask 유무/내용, explicit x/y 좌표 사용 여부.
- Topology 변경 시 points/triangles/scalars 재생성.
- Topology 불변 시 point/scalar raw float buffer만 갱신.
- Topology build 단계에서 invalid/NaN sample은 point/cell 생성 금지.
- finite/NaN 패턴 자체는 cache key가 아님. hole 변화는 `validMask` 변화로 표현해야 함.
- `GraphicsDisplayOptions::colorOptions` owns the shared color policy for Range2D, Surface3D, and PointCloud3D. It is synchronized into the render-path option mirrors; the Display tab exposes Automatic/Original RGB/Rainbow plus Height/Z, Intensity, and Confidence Rainbow sources in one place.
- `SurfaceRenderOptions` is editable in `GraphicsSettingsPanel` and follows `GraphicsEngine::setSurfaceRenderOptions` -> `VtkViewBackend` -> `VtkViewWidget` -> `SurfaceRenderPath`; its tab retains only Surface rendering controls.
- `PointCloudRenderOptions` retains Point Cloud rendering controls and receives the shared color policy. Point size, opacity, sphere rendering, and lighting are exposed directly in its tab.
- `RangeImageDisplayOptions` receives the shared color policy. The existing View menu selects the active Range/Intensity/Confidence channel; Range2D Rainbow selects Height/Z, Intensity, or Confidence independently from the displayed channel; the Range channel is normalized through the same Height/Z domain used by 3D, while Intensity and Confidence retain their native domains. Range2D always emits an RGB image and keeps the retained Mono MSB/LSB control disabled; it has no separate Settings tab.
- Invalid samples and unavailable explicit RGB/scalar sources render black. No missing-data fallback selector is exposed, and a missing source never silently changes to another field.
- scalar range mode: `FrameAuto`, `FirstFrame`, `Fixed`.
- color mode: `Automatic`, `Original`, `Rainbow`; resolved sources are RGB, scalar, height, or unavailable. Numeric values use the Rainbow sampler only.
- `GraphicsDisplayOptions` owns the shared color source and global Rainbow range policy: current-frame automatic, first-frame lock, or manual values. Manual minimum/maximum pairs are stored per `RainbowRangeKey`; the single Height/Z pair is shared by Range2D Range and 3D Height, while other fields remain independent. `RainbowRangeKey::Range` remains only as a source-compatibility alias to Height. GraphicsEngine synchronizes the policy and complete range set into the Range2D, Surface3D, and PointCloud3D mapping paths. The color field selector and first-frame option are shown directly in the Display tab rather than behind an Advanced expander.
- mesh actor option: shading, solid/edge color, edge visibility, wireframe, opacity, backface culling.
- `FrameAuto`만 매 frame scalar min/max 갱신. `FirstFrame`/`Fixed`는 range 확정 후 min/max scan 생략.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 deep copy 없음.
- non-point geometry 파일도 Surface path로 라우팅.

## PointCloud3D
- `PointCloudData::isValid()`: XYZ/RGB와 optional named scalar-field 크기를 검증. finite 여부는 강제하지 않음.
- 기본 live input은 current `RangeFrame`. `GraphicsEngine`이 compact finite XYZ, optional RGB를 생성.
- direct `PointCloudData` 입력은 public/static 호환 경로.
- `PointCloudRenderPath`: mapper/actor/polydata/coordinate/color/scalar arrays와 independent `PointCloudRenderOptions`를 소유.
- `RangeFramePointCloudBuilder`는 RGB가 없을 때 intensity를 임의 grayscale RGB로 변환하지 않는다. 유효한 intensity/confidence는 named scalar field로 보존하여 PointCloud `Color by`의 Rainbow source로 선택할 수 있다.
- VTK path: `vtkPolyDataMapper + single Verts cell`.
- rvalue cloud는 vector ownership move 후 VTK array direct bind.
- const cloud만 내부 vector copy.
- point/RGB layout 불변 시 coordinate/color array MTime만 갱신.
- VBO shift/scale과 point sphere rendering은 끔.
- live hot frame은 chrome/status 문자열 즉시 갱신 안 함.
- static point-only geometry도 PointCloud3D path로 라우팅.

## 3D Interaction / Picking
- Pick은 left release에서만 수행. hover/move pick 금지.
- drag/rotate/pan/wheel 중 picker 호출 금지.
- picked point는 overlay renderer fixed-pixel high-contrast marker로 유지.
- live frame marker는 pointId 고정 대신 이전 marker 좌표 주변 nearest point로 재추적.
- Surface3D/PointCloud3D 전환 중 picked marker는 유지하고 새 active data에서 nearest point로 재추적.
- 3D view interaction 중 actor 교체 금지.
- sensor별 initial view는 첫 3D payload 진입 또는 명시적 Reset View에만 적용.
- Missing scene initial-view hints clear the previous sensor hint; stale Blaze/Stereo hints must not carry across sensor switches.
- Reset View recomputes the camera from the current active VTK data bounds, then applies the current initial-view hint if present.
- Surface3D/PointCloud3D 전환 중 camera reset 금지.

## Live Policy
- `GraphicsScene3D`에 여러 resource가 있어도 현재 display mode resource만 backend apply.
- Live 3D enters through `GraphicsEngine::submitPresentation()` with a `GraphicsScene3D` payload and the caller-selected policy; `setScene3D()` is the GUI/one-shot compatibility setter.
- `GraphicsEngine` is the presentation ingress. `GraphicsPresentationPolicy::Ordered` is the non-coalescing one-slot FIFO; `enqueuePresentation()` is the explicit `LatestOnly` mailbox; `submitPresentationAndWait()` is the `Strict` completion path. `GraphicsPresentationFrame::routeToken` is optional and source-neutral; an invalid token is counted as stale, releases a blocked ordered caller, and cannot alter the last applied frame. `presentationStats()` exposes input, `LatestOnly` coalesced, presented, stale-event/output, and queue-depth counters. File loads and explicit one-shot setters do not use stream ingress.
- live 3D adapter request는 host/controller 책임이다. GraphicsEngine은 acquisition request를 만들지 않는다.
- The host/controller builds a camera-native `GraphicsScene3D` snapshot and submits it with the selected presentation policy. `setScene3D()` remains the GUI/one-shot compatibility setter.
- Live hot-frame updates must not emit long-task overlays for normal PointCloud/Surface conversion or VTK display refresh; overlays are reserved for explicit mode changes, file loads, and one-shot user-visible work.
- GoPxL/Gocator live input is owned by the external `Gocator` project. The host app receives GDP data, converts it through the adapter, and queues neutral `GraphicsScene3D` into the engine.
- Device-control UI, parameter writes, discovery/connect, and shutdown order stay outside this library.
- Current hardware validation shows manual `192.168.1.10` info succeeds while SDK discovery fails immediately; keep discovery failure and direct reachability as separate states.
- 최초 3D scene이 `ColorImage`와 `RangeFrame`을 함께 제공하면 `Image2D`를 초기 표시로 유지하고, color가 없을 때만 `Range2D`로 전환. 원인: Stereo color 입력이 depth 영상으로 가려지지 않아야 함.
- Image2D availability follows the scene snapshot first. The multi-source backend may satisfy availability only for named legacy sources that have no active scene geometry; a RangeFrame/3D payload cannot make a stale backend image selectable.
- `Range2D`는 `RangeFrame`, `Surface3D`는 active surface source 기준 `SurfaceMesh` 또는 `RangeFrame`, `PointCloud3D`는 direct `PointCloudData`, convertible `RangeFrame`, or `SurfaceMesh` vertices.
- adapter가 host/controller request content를 지원하지 못하면 `std::nullopt` 가능. source별 fallback은 adapter 책임.
- The host/controller owns the device admission boundary. Playground's default ordered worker callback returns to a Camera/Framegrabber ready guard after the one-slot FIFO accepts the frame; another host may explicitly choose `LatestOnly` or `Strict`. GraphicsEngine remains device-agnostic and does not call `ready()`.
- `setScene3D(surfaceMesh)`는 engine state에 surface mesh를 보관하여 Surface3D 재표시와 PointCloud3D vertex fallback을 지원한다.
- `surfaceMesh + rangeFrame` 동시 입력은 mesh를 explicit display source로 선택.
- `GraphicsEngineSink` is a thin host adapter: it maps `ProcessingFrame` to `GraphicsPresentationFrame`, supplies the output-mode hint and auxiliary-image callback, and delegates ordered, `LatestOnly`, or `Strict` policy plus GUI marshalling and shutdown cancellation to `GraphicsEngine`. Direct public setters remain GUI mutators and do not themselves define device admission.
- 3D interaction 중 `VtkViewWidget`은 live VTK buffer apply/render를 진행한다. interaction 전용 apply/render drop 없음.
- interaction 외 추가 drop/admission gate는 측정과 경계 확인 후 `GraphicsEngine`/renderer 내부에서만 수정.

## Geometry / Files
- image, Gocator CSV, geometry routing은 `GraphicsInputFileLoader`.
- TIFF files are always routed as image input. Qt image plugins handle supported TIFF variants first; optional libtiff support provides an 8/16-bit grayscale and RGBA fallback.
- `GraphicsSceneFileLoader` is a separate neutral import contract for offline consumers: it supports recognized range CSV, PLY/STL/OBJ/VTP geometry, and single-plane single-channel TIFF/PNG depth rasters plus grayscale PGM input. This does not change the existing `GraphicsEngine::loadFile()` rule that treats TIFF as a 2D image.
- Range CSV import is streamed and bounded to two million `RangeFrame` samples; large files are regularly sampled before the scene reaches the renderer, and the loader returns a diagnostic describing the source and sampled dimensions. This import-time sampling does not change the full-resolution `RangeFrame` rendering contract for already-materialized live or one-shot scene data.
- 외부 장치 SDK 데이터 형식은 호스트 애플리케이션 또는 각 센서 모듈에서 `GraphicsScene3D`로 변환하여 유입시킵니다.
- geometry 파일은 `VtkViewBackend`에서 `QtConcurrent::run`으로 async load.
- Geometry load owns a token and a `Success`/`Failure`/`Cancelled` completion. A newer geometry request or any replacement/clear cancels the old token; `VtkViewWidget::renderFinished` completes only an independent render task and never closes a geometry-load operation.
- `VtkViewBackend`가 PLY header와 loaded `vtkPolyData`를 point-only/geometry로 분류하고, `GraphicsEngine`은 완료 결과로 Surface3D/PointCloud3D state만 갱신.
- GUI thread에서만 VTK apply.
- `GraphicsEngine::installDefaultSurfaceFormat()` installs the QVTK default once per process. Direct widget construction uses the internal fallback; host apps that can add the engine after showing another window should call the same public API after `QApplication` construction and before visible widgets are created.

## Analysis / Plot
- interaction request -> backend forwarding -> `GraphicsEngine::showAnalysisFromRequest()` -> `AnalysisDataBuilder` -> `AnalysisPanelManager`.
- `GraphicsEngine` composes the active backend and an initially hidden vertical-split `AnalysisPanel`; the panel remains inside the engine, above source controls and the statusbar. Its top edge is the closable result tabbar, without a separate titlebar.
- `AnalysisPanelManager` owns dynamically created, closable result tabs with right-aligned close actions and reports the active region ID to the 2D overlay. `AnalysisRegion` carries stable ID, shape, and geometry for all analysis overlays; Line and Rectangle are active now, while Polygon and Ellipse retain the same expansion route. Region ID plus analysis mode reuses the correct result tab on updates.
- `PlotViewWidget` supports cursor-anchored vertical-wheel X-axis zoom, horizontal-wheel (or Shift+wheel) X-axis panning, drag panning, and Reset/double-click reset. Manual ranges survive incoming data updates. Result names belong to tabs; series legends occupy the plot's upper-left aligned with Reset; Line Profile points use one compact `P1 X Y  P2 X Y` row whose editable values remain source pixels, while calibrated physical endpoints are available in unit-tagged tooltips.
- Range2D Line Profile uses calibrated physical X or Y coordinates on its horizontal axis when the `RangeFrame` provides them, and Range values on its vertical axis; both resolve to the selected `Automatic`, millimeter, or micrometer display unit. Range2D Projection Profile and ROI Projection apply the same rule to their X/Y projection axes. Frames without physical X/Y calibration, including a pixel-grid preview, remain explicitly labelled as pixel coordinates.
- Plot strokes use a small vertical inset while axis extrema retain their actual values, preventing top/bottom clipping.
- Plot surfaces keep a 14px top inset so the result tabbar and chart do not visually crowd each other.
- The minimum X-axis label is inset from the plot edge to preserve separation from the Y-axis labels.
- `LineProfileOverlayController` owns analysis-region overlay/context-menu/request creation. Rectangle ROI supports interior drag and four-corner resize; its Profile uses opposite-axis mean and Projection uses opposite-axis sum.
- line 좌표는 overlay controller가 image bounds로 clamp하고, 외부 반영은 `ImageViewWidget::setLineProfileLineFromExternal()` 경로 사용.

## Performance Rules
- 2D fast path priority: retain source storage for compatible Qt image views, paint live frames directly from `QImage` instead of recreating a `QPixmap`, and reuse conversion buffers for live CPU conversion.
- OpenMP row conversion is guarded by output pixel count: Mono/Binary below 1M pixels, ordinary RGB/YCbCr and Range below 512K pixels, and Bayer/BiColor below 256K pixels execute sequentially. Revalidate these starting thresholds with p50/p95 measurements before changing them.
- Each format family must declare whether it is zero-copy, reusable-buffer conversion, one-shot fallback, or unsupported before adding its decoder. Do not add a 2D GPU presentation path without separately revalidating MDI composition and all QGraphicsView interactions.
- copy, allocation, render 호출 억제가 1차 목표.
- topology 불변 VTK 재할당 금지.
- stream/render 주기 제한보다 hot path 비용 제거 우선.
- `GRAPHICSENGINE_VTK_RENDER_PROFILE`: VTK render 측정.
