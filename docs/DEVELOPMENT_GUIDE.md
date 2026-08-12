# GraphicsEngine Development Guide

## Read Order
1. `AGENTS.md`
2. Task-relevant section in `GRAPHICS_ENGINE_STRUCTURE.md`
3. This checklist

## Commands
```bash
git status --short
rg -n "<symbol>" src docs
cmake -S . -B cmake-build-debug
cmake --build cmake-build-debug --target GraphicsEngine -j 8
git diff --check
```

Notes:
- CMake 최소 Qt 6.4.
- Default target form is shared. Use `-DGRAPHICSENGINE_BUILD_SHARED=OFF` for static host integration.
- 로컬 `/opt/VTK` 패키지는 별도 Qt 6.11 요구 가능.
- configure/build는 repo root `cmake-build-debug`, `cmake-build-release`.
- QVTK surface format is installed once per process by `GraphicsEngine::installDefaultSurfaceFormat()`. Hosts that add the engine after showing another window should call this public API after `QApplication` construction and before creating visible widgets; direct `GraphicsEngine` construction keeps the same fallback.

## Start Checklist
- 관련 파일만 읽기.
- public API 변경 여부 확인.
- source/display 데이터 분리 영향 확인.
- stream hot path copy/allocation 증가 여부 확인.
- `Camera`/`Gocator` are external sibling repos. Check their status separately when host integration changes require them.
- Gocator discovery 실패와 manual IP reachability는 분리 검증. 현재 known check는 `discover` 실패, `192.168.1.10 info` 성공.
- 책임 경계 불명확 시 수정 전 협의.

## Area Checklist

### 2D Image
- Files: `ImageViewBackend`, `ImageDisplayTransform`, `ImageViewWidget`, `ImageOverlayScrollBarController`, `LineProfileOverlayController`.
- source/display image 혼합 금지.
- hover/analysis는 source 기준.
- 8-bit 이하 mono source fast path 유지.
- 같은 해상도 stream pan/zoom 흔들림 금지.
- 기본 진입은 fit mode. manual zoom/pan은 사용자가 명시 조작한 뒤 유지.
- overlay scrollbar는 layout 공간을 차지하지 않아야 함. viewport 이동으로 표시하고, 포인터가 viewport를 떠나면 1초 뒤 숨김.

### Range2D
- Files: `RangeFrameImageConverter`, `ImageViewBackend`.
- `RangeFrame::isValid()` 기준 유지.
- `validMask`, `intensity`, `confidence` size 방어.
- reusable RGB presentation buffer 유지.
- per-pixel helper 비용 재도입 금지.
- 원본 물리값은 `RangeFrame`에서 읽기.
- Range2D presentation always uses an RGB image. Preserve the original uint16/float channel values in `RangeFrame` for raw-source compatibility, but use `RangeFrame::worldZAt()` for the Range channel's display, hover, and analysis so it matches Surface3D/PointCloud3D Height/Z. Do not route numeric values through the Mono MSB/LSB window; Rainbow mapping uses the global per-field range policy for current-frame, first-frame, or manual normalization. Graphics Settings exposes a short Automatic label with tooltip help, shared Height/Z/Intensity/Confidence Rainbow sources, and the first-frame lock directly; invalid and unavailable requested sources are fixed black and have no custom color picker or fallback selector.
- `RangeFrame::lengthUnit` remains the adapter-native unit for organized geometry and samples. Rendering converts coordinates to the engine's millimeter space, while `GraphicsDisplayOptions::lengthDisplayUnit` selects `Automatic` (source unit), millimeter, or micrometer formatting for Range2D hover, line profiles, histograms, projections, and statistics.

### Color View
- Files: `ColorLayerCatalog`, `ImageDisplayTransform`, `GraphicsEngineChrome`.
- `ImageColorView` 기본값/menu state 일치.
- mono window shift clamp 확인.
- status text에 source bit depth 반영.
- `ImageViewBackend` is the single owner of `ImageColorView`; the transform may retain only a synchronized rendering mirror, and the native tile path must not retain independent presentation state.
- Native tile presentation generations must invalidate completed work after a view/source change.
- `MultiSourceImageBackend` defers live-image presentation; refresh the active Image2D chrome after that presentation completes, not only when the frame enters its mailbox.

### Mode Routing
- Files: `GraphicsEngine`, `GraphicsEngineChrome`.
- 없는 payload mode 전환 금지.
- routing은 `refreshVisibleBackend()` 중심.
- `setScene3D`는 현재 display mode resource만 backend apply.
- availability/action/statusbar 동기화.

### Live 3D
- Files: `GraphicsEngine`, adapters, host application.
- Host application code converts raw 2D callbacks to `GraphicsEngine::Image` or native 3D callbacks to `GraphicsScene3D`, then calls public setters. `QImage` is a legacy import/export path.
- `cam->ready()`는 acquisition backpressure 경계다. 처리/폐기 결정 뒤 호출.
- 3D callback request composition is host/controller-owned. GraphicsEngine does not produce acquisition requests.
- adapter가 지원하지 않는 request content fallback은 adapter 안에서 처리.
- `setScene3D(GraphicsScene3D&&)` 내부에서 mode별 backend 분기.
- 별도 dispatcher/bridge로 engine routing 책임 분산 금지.
- direct `PointCloudData` and `SurfaceMeshData` may be retained as engine state when supplied; derived RangeFrame conversions remain lazy.
- Live hot-frame PointCloud/Surface conversion and VTK refresh should update quietly; long-task overlays are for explicit mode changes, file loads, and one-shot work.
- worker thread에서 public setter 호출 시 GUI blocking 비용 확인.
- 3D interaction 중 renderer apply/render drop 없음. interaction 외 drop gate 추가는 측정 후 진행.

### Side Projects
- `Camera` and `Gocator` are independent sibling repositories, not GraphicsEngine-owned modules.
- Touch side project code only in those repositories.
- Check and report each repository status separately before upload.
- `Gocator` lifecycle/async UI baseline exists. Keep further changes aligned with hardware validation and reconnect/unplug hardening.
- Host app shutdown must detach widget callbacks before side project runtime objects are destroyed.

### Analysis / Plot
- Files: `engine/analysis/*`, `graphics/plot/*`, `LineProfileOverlayController`, `ImageViewWidget`.
- sampling은 source image 또는 원본 `RangeFrame` 기준.
- `AnalysisPanelManager` owns embedded result tabs and visibility; keep `GraphicsEngine` focused on scene routing.
- Range2D Line Profile uses `RangeFrame::worldXAt()` or `worldYAt()` for the horizontal coordinate and `worldZAt()` for the Range value; use the selected display unit for all available physical axes and label pixel fallback explicitly.
- `AnalysisRegion` is the shared overlay contract: stable ID, shape, and geometry. Line and Rectangle are active shapes; Polygon and Ellipse reserve the same path for later mask samplers.
- Multiple regions retain independent overlays and tabs. A Line updates only its Line Profile; a Rectangle updates its existing ROI Histogram and ROI Projection (sum) result tabs when moved or resized.
- Rectangle ROI uses interior drag for movement and four corner handles for resize. Context actions create/open/delete ROI Histogram and ROI Projection without creating a second geometry for the same ROI. The active result tab highlights its matching overlay with a slightly thicker halo; active ROI also receives a faint blue fill.
- Overlay outlines use cosmetic pens. Line/Rectangle circular handles derive their geometry from the current viewport inverse X/Y scale, keeping their screen-space thickness and diameter constant through zoom, pan, and pixel-aspect changes. Hover changes only the targeted body or handle inner color to orange.
- plot vertical wheel zooms the X-axis around the cursor; horizontal wheel (or Shift+wheel) pans the X-axis. Left drag also pans; toolbar-style Zoom In/Out and one-shot Fit actions use the GraphicsEngine icons, while double-click also fits the data range.
- Projection labels and hover tooltips use `Coordinate X` or `Coordinate Y` with the selected physical unit when calibrated X/Y axes exist; otherwise they use `Pixel X` or `Pixel Y`. Single-channel gray projections use `Mean Gray Value`.
- plot titles are represented by result tabs, not repeated inside plot surfaces. Series legends occupy the plot's upper-left aligned with Reset; Line Profile coordinates use a compact `P1 X Y  P2 X Y` pixel-editor row, with calibrated physical endpoints shown in unit-tagged point tooltips.
- plot strokes retain a 2px vertical inset while axis values remain exact, so extrema do not clip at the plot border.
- plot surfaces keep a 14px top inset below the embedded result tabbar.
- the minimum X-axis label is inset from the plot edge to keep its text clear of the Y-axis area.
- line 좌표 clamp 후 overlay/plot 동기화.
- line-profile item/context menu는 `LineProfileOverlayController` 책임. `ImageViewWidget`으로 재흡수 금지.

### Surface3D
- Files: `GraphicsData`, `GraphicsRenderOptions`, `VtkViewBackend`, `VtkViewWidget`, `SurfaceRenderPath`.
- `SurfaceMeshData`는 SDK/VTK 타입 없이 유지.
- `SurfaceRenderOptions`는 SDK/VTK 타입 없이 유지.
- topology 불변 stream에서 VTK 재할당 금지.
- scale/offset 반영.
- invalid sample cell 생성 금지.
- topology cache invalidation 조건 확인. hole 변화는 `validMask` 변화로 표현.
- widget 내부 `RangeFrame` deep copy 금지.
- `FrameAuto` 외 scalar range mode에서 per-frame min/max scan 재도입 금지.
- Surface and PointCloud rendering controls remain in the right-side `GraphicsSettingsPanel` tabs, while the shared Range2D/Surface/PointCloud color and Rainbow policy is edited once in Display. Range2D channel selection remains in the View menu; verify that mode changes select Display for Image2D/Range2D and the corresponding 3D rendering tab.
- `InitialView3D` 적용은 첫 3D payload 또는 Reset View 한정. PointCloud 전환 중 camera reset 금지.
- scene이 initial-view hint를 제공하지 않으면 이전 센서 hint를 지워야 함.
- Reset View는 저장된 과거 camera 복원이 아니라 current VTK data bounds 기준 재계산.
- live `SurfaceMeshData` rvalue는 backend/render path까지 move 전달 유지.

### PointCloud3D
- Files: `GraphicsData`, `RangeFramePointCloudBuilder`, `VtkViewBackend`, `VtkViewWidget`, `PointCloudRenderPath`.
- `xyz.size() % 3 == 0`, RGB count 일치.
- invalid input은 clear. finite 여부는 `PointCloudData::isValid()`가 강제하지 않음.
- live cloud full buffer를 engine scene state에 보관 금지.
- live PointCloud3D는 current `RangeFrame` 기준으로 lazy build.
- RangeFrame intensity and confidence remain named scalar fields for PointCloud mapping; they are not silently converted to grayscale RGB. RGB, intensity, confidence, and canonical height/Z are selected through the shared `GraphicsDisplayOptions::colorOptions`; invalid or unavailable requested sources render black. Range2D Range and PointCloud/Surface Height/Z use the same physical-mm Rainbow range.
- 정지 중 Surface3D/PointCloud3D 전환은 마지막 `RangeFrame` 기준 재표시.
- `vtkPolyDataMapper + single Verts cell` 유지.
- rvalue point/color direct bind 유지.
- point downsampling 금지.
- live hot frame chrome/status 즉시 갱신 금지.
- actor/picker 재구성은 actor 종류 변경 때만 허용.
- picker는 left release only.
- marker 추적은 nearest point 기준, pointId 고정 금지.
- interaction apply/render guard 없음. non-interaction frame drop과 분리해서 판단.
- `InitialView3D` 적용은 첫 3D payload 또는 Reset View 한정. Surface 전환 중 camera reset 금지.

### File Loading
- Files: `GraphicsInputFileLoader`, adapters, `GraphicsEngine`, `VtkViewBackend`.
- 타입 판정과 실제 load 분리.
- SDK/parser 코드는 adapter에 격리.
- geometry parse는 UI thread block 금지.
- GUI thread에서만 VTK apply.
- loading status/cancel은 UI 정책 확정 후 연결.

### GUI / QSS
- Files: `GraphicsEngineChrome`, `ImageOverlayScrollBarController`, sibling `Resources/theme/qss/*.qss`.
- 2D toolbar reset view 추가 금지.
- mode/color 선택은 statusbar popup 유지.
- toolbar는 직접 조작 위주.
- 대형 리디자인 금지.
- 2D overlay scrollbar QSS는 `QScrollBar#ImageViewOverlayScrollBar` 범위만 수정. 전역 `QScrollBar` 변경 금지.
- Shared QSS/icons belong to sibling `Resources`; do not add qrc/style ownership back to this library.

## New Sensor
1. SDK 타입은 adapter 내부에 가둠.
2. Convert 2D SDK frames to `GraphicsEngine::Image` in host/controller code; sibling device modules must not depend on GraphicsEngine headers.
3. organized depth/range/XYZ frame은 neutral `RangeFrame` 중심 `GraphicsScene3D`로 변환.
4. `GraphicsEngine` public API로 전달: `setImage`, `setScene3D`.
5. core/public header에 SDK include 금지.
6. Surface/PointCloud 표시 변환은 가능한 한 engine의 `RangeFrame` 경로가 담당.
7. direct `PointCloudData`/`SurfaceMeshData`는 static compatibility 또는 sensor 특수 경로로 제한.
8. stereo ace/Gocator/Heliotis 계열은 우선 depth/range adapter를 만들고 meshing 재구성으로 우회하지 않음.
9. sample loader는 `src/engine/adapters/<Vendor>/<Product>` 아래 배치.

## Debug Pointers
- 화면 미갱신: `GraphicsEngine::refreshVisibleBackend()`
- mode 비활성: `GraphicsEngine::updateModeActions()`
- 2D 색: `ImageDisplayTransform::displayImage()`
- 2D fit/hover: `ImageViewWidget`
- 2D overlay scrollbar: `ImageOverlayScrollBarController`
- 2D line-profile overlay/context menu: `LineProfileOverlayController`
- Range2D raw 표시: `RangeFrameImageConverter::convert()`
- Surface3D 깨짐: `SurfaceRenderPath::setRangeFrame()`
- PointCloud3D 미표시: `RangeFramePointCloudBuilder::build()`, `VtkViewBackend::setPointCloud()`
- analysis 값: `AnalysisDataBuilder`, `ImageViewBackend::analysisSourceImage()`
- statusbar: `GraphicsEngine::refreshStatusBar()`, `GraphicsEngineChrome::setStatusTexts()`

## Minimal Test Matrix
- RGB image load
- 16-bit grayscale image load
- TIFF image load, with Qt image plugin first and libtiff fallback when available
- Gocator CSV load
- Range2D / Surface3D 전환
- color view toggle
- Histogram / LineProfile / ProjectionProfile source 값
- Mono16 window shift
- 2D zoom/pan 후 live update
- 2D fit 기본 진입
- 2D overlay scrollbar: viewport 이동 시 표시, viewport leave 1초 뒤 숨김
- invalid empty image/range/cloud
- geometry `ply/stl/obj/vtp` 중 1개

## Repo Notes
- `cmake-build-*`, `.idea/`, `.DS_Store`, `autosync.sh` 비추적.
- `Camera`/`Gocator` are sibling repositories under the parent workspace. Do not re-embed them in this repo.
