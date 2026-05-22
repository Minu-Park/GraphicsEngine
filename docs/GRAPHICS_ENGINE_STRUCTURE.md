# GraphicsEngine Structure

## Purpose
- 현재 코드 구조 source of truth.
- 계획/이력은 제외. 수정 지점, 소유권, 성능 경계만 기록.

## Entry Points
- `GraphicsEngine`: public API, scene state, mode routing.
- Public input: `setImage`, `setRangeFrame`, `setPointCloud`, `setScene3D`.
- Adapter request: `scene3DRequest`.
- Mode control: `setDisplayMode`, `setActiveChannel`, `setColorView`.

## Repository Boundaries
- `Camera` and `Gocator` are side projects used by the sample integration layer.
- GraphicsEngine owns neutral contracts, display conversion, routing, and rendering.
- Side projects own SDK runtime access, device-control widgets, and device lifecycle details.
- Integration fixes may touch side project code in this workspace, but commits/uploads are handled per repository.
- `Gocator` lifecycle baseline follows the `Camera` sequence. Remaining side-project work is hardware repeat validation, reconnect/unplug edge cases, and parameter coverage hardening.

## Data Ownership
- image/range 원본 측정 데이터는 `GraphicsEngine` scene state가 소유.
- live 3D full buffer는 기본적으로 backend/render path로 이동하고 engine은 availability/count만 유지.
- 표시 변환 결과는 backend/widget 내부 cache가 소유.
- `GraphicsSceneState`는 image/range engine state만 보관.
- `GraphicsScene3D`는 sensor-neutral 3D resource container.
- `GraphicsScene3DRequest`는 current display mode 기반 neutral raw 요청 snapshot.
- `InitialView3D`는 adapter가 제공하는 sensor-neutral 초기 camera hint.
- `SurfaceMeshData`는 engine common mesh buffer이며 VTK/PCL/SDK 타입을 노출하지 않음.
- `RangeFrame`은 Surface3D/PointCloud3D 공통 neutral raw frame.
- organized depth/range sensor(stereo ace, Gocator, Heliotis 등)는 adapter에서 `RangeFrame`으로 정규화하는 것이 기본 철학.
- `RangeFrame` auxiliary channel bit-depth metadata는 display RGB 변환용. 분석 raw 값은 그대로 유지.
- live `PointCloudData` full buffer는 scene state에 보관하지 않음. `RangeFrame` 기준 display 변환으로 생성.
- live `SurfaceMeshData` full buffer는 기본 미보관. `meta.retainSurfaceMesh=true`일 때만 scene state에 보관.
- Surface3D 표시 source는 last-applied source(`RangeFrame`/`SurfaceMesh`/geometry)로 고정.
- `VtkViewWidget`은 원본 `RangeFrame`/`PointCloudData` 중복 보관 금지.
- public API는 Qt/basic STL/common data만 노출.

## Routing
| Mode | Engine Route | Backend | Widget |
| --- | --- | --- | --- |
| `Image2D` | `setImage` | `ImageViewBackend::setImage` | `ImageViewWidget` |
| `Range2D` | `setRangeFrame` / `setScene3D(rangeFrame)` | `ImageViewBackend::setRangeFrame` | `ImageViewWidget` |
| `Surface3D` | `setRangeFrame` | `VtkViewBackend::setRangeFrame` | `VtkViewWidget` |
| `Surface3D` | `setScene3D(surfaceMesh)` | `VtkViewBackend::setSurfaceMesh` | `VtkViewWidget` |
| `PointCloud3D` | `setRangeFrame` / `setScene3D(rangeFrame)` | `RangeFramePointCloudBuilder` -> `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `PointCloud3D` | `setPointCloud` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `PointCloud3D` | `setScene3D(pointCloud)` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |

핵심 함수: `GraphicsEngine::refreshVisibleBackend()`.

## Module Map
- `src/main.cpp`: app start, Camera dock wiring, request 기반 `GraphicsScene3D` adapter invocation.
- `src/engine/GraphicsEngine.*`: API, scene state, routing, chrome/backend orchestration.
- `src/engine/GraphicsSceneTypes.h`: modes, channels, 2D/3D scene payload/options.
- `src/engine/backends/ImageViewBackend.*`: image/range 2D adapter.
- `src/engine/backends/ImageDisplayTransform.*`: source/display image split, color/layer view.
- `src/engine/range/RangeFrameImageConverter.*`: `RangeFrame` to reusable `Grayscale16 QImage`. Range channel uses `RangeImageDisplayOptions` scalar range mode.
- `src/engine/range/RangeFramePointCloudBuilder.*`: `RangeFrame` to compact `PointCloudData`.
- `src/engine/backends/VtkViewBackend.*`: 3D adapter, geometry async load.
- `src/graphics/data/GraphicsData.h`: sensor-independent `RangeFrame` / `PointCloudData` / `SurfaceMeshData`.
- `src/graphics/data/GraphicsRenderOptions.h`: sensor-independent render option structs (`SurfaceRenderOptions`, `RangeImageDisplayOptions`).
- `src/graphics/image/ImageViewWidget.*`: 2D display, zoom/fit, source hover, controller orchestration.
- `src/graphics/image/ImageOverlayScrollBarController.*`: 2D viewport overlay scrollbar ownership/sync/auto-hide.
- `src/graphics/image/LineProfileOverlayController.*`: 2D line-profile overlay items, context menu, analysis request creation.
- `src/graphics/vtk/VtkViewWidget.*`: 3D actor 전환, render scheduling, release picking.
- `src/graphics/vtk/surface/SurfaceRenderPath.*`: surface/geometry VTK path.
- `src/graphics/vtk/pointcloud/PointCloudRenderPath.*`: point-only VTK path.
- `src/engine/analysis/*`: analysis request/data build and dialog ownership.
- `src/graphics/plot/*`: plot/statistics widgets.
- `src/engine/adapters/Scene3DAdapter.h`: source-specific 3D adapter의 thin CRTP 규격.
- `src/engine/adapters/LMI/Gocator/GocatorDataSetScene3DAdapter.*`: GoPxL GDP dataset -> neutral `RangeFrame`.
- `src/engine/adapters/*`: sensor/file conversion into common data.

## 2D / Range2D
- Source image와 display image 분리 유지.
- Image analysis/hover는 source 기준.
- Range analysis/hover는 원본 `RangeFrame` active channel 기준.
- `RangeFrameImageConverter`는 reusable buffer, detach, channel direct access 유지.
- Range channel: `[displayMin, displayMax]` → `[0, 65535]` 선형 정규화. Intensity/Confidence는 raw uint16 pass-through.
- `RangeImageDisplayOptions` scalar range mode: `FrameAuto`(매 프레임 min/max), `FirstFrame`(첫 프레임 고정), `Fixed`(사용자 지정).
- option path: `ImageViewBackend::setRangeDisplayOptions` → `RangeFrameImageConverter`.
- 같은 해상도 stream에서 manual pan/zoom 유지.
- `ImageViewWidget`은 image scene/zoom/hover만 보유. scrollbar와 line-profile overlay는 전용 controller 보유.

## Surface3D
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
- `SurfaceRenderOptions`는 code-level API만 제공. UI 연결은 보류.
- option path: `GraphicsEngine::setSurfaceRenderOptions` -> `VtkViewBackend` -> `VtkViewWidget` -> `SurfaceRenderPath`.
- scalar range mode: `FrameAuto`, `FirstFrame`, `Fixed`.
- color mode: `Auto`, `Rgb`, `Scalar`, `Height`, `Solid`.
- mesh actor option: shading, solid/edge color, edge visibility, wireframe, opacity, backface culling.
- `FrameAuto`만 매 frame scalar min/max 갱신. `FirstFrame`/`Fixed`는 range 확정 후 min/max scan 생략.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 deep copy 없음.
- non-point geometry 파일도 Surface path로 라우팅.

## PointCloud3D
- `PointCloudData::isValid()`: XYZ/RGB 크기만 검증. finite 여부는 강제하지 않음.
- 기본 live input은 current `RangeFrame`. `GraphicsEngine`이 compact finite XYZ, optional RGB를 생성.
- direct `PointCloudData` 입력은 public/static 호환 경로.
- `PointCloudRenderPath`: mapper/actor/polydata/coordinate/color array 소유.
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
- Surface3D/PointCloud3D 전환 중 camera reset 금지.

## Live Policy
- `GraphicsScene3D`에 여러 resource가 있어도 현재 display mode resource만 backend apply.
- live 3D는 `GraphicsEngine::setScene3D(GraphicsScene3D&&)`로 진입.
- live 3D adapter는 `GraphicsEngine::scene3DRequest()` snapshot 기준 neutral raw payload만 생성.
- `scene3DRequest()`는 worker thread 호출 시 GUI thread에서 blocking snapshot 생성.
- GoPxL/Gocator live 입력은 side project `Gocator` 제어 클래스가 discovery/connect/GDP receive를 맡고, app layer가 fixed `RangeFrame` request로 adapter 변환 후 GUI apply를 queued invoke로 전달한다.
- Gocator dock manages UI state and the dynamic REST parameter tree through the Gocator subproject API; `Gocator` facade owns discovery/connect/GDP receive, typed scan/exposure setters, and scanner/sensor parameter target mapping.
- Gocator dock shutdown order is status callback detach before SDK close. Disconnect/quit state updates must not trigger implicit rediscovery.
- Current hardware validation shows manual `192.168.1.10` info succeeds while SDK discovery fails immediately; keep discovery failure and direct reachability as separate states.
- Camera dock shutdown order is widget callback detach before `CameraSystem` destroys `Camera` instances.
- Gocator dock은 GoPxL enabled build에서 항상 표시한다. `--gocator`는 Gocator 자동 start만 의미하고 Camera dock은 유지한다.
- 3D payload 없음이면 request `RangeFrame`. 원인: neutral raw availability 발견.
- `Image2D`에서 기존 3D payload가 있으면 request `None`. 원인: 표시 무관 3D 변환 제거.
- `Range2D`는 `RangeFrame`, `Surface3D`는 active surface source 기준 `SurfaceMesh` 또는 `RangeFrame`, `PointCloud3D`는 `RangeFrame`.
- request content는 adapter가 지원하지 않는 payload면 `std::nullopt` 가능. source별 fallback은 adapter 책임.
- acquisition cadence는 `cam->ready()` backpressure가 조절한다. `모든 프레임`은 current request/display context에서 admission된 frame 기준이다.
- `setScene3D(surfaceMesh)`는 기본적으로 backend move apply 후 engine에는 availability/count만 유지.
- 정적 surface mesh 재표시가 필요하면 adapter/caller가 `meta.retainSurfaceMesh=true` 설정.
- `surfaceMesh + rangeFrame` 동시 입력은 mesh를 explicit display source로 선택.
- worker thread 호출 시 `GraphicsEngine` public setter가 GUI thread apply를 처리.
- 3D interaction 중 `VtkViewWidget`은 live VTK buffer apply/render를 진행한다. interaction 전용 apply/render drop 없음.
- interaction 외 추가 drop/admission gate는 측정과 경계 확인 후 `GraphicsEngine`/renderer 내부에서만 수정.

## Geometry / Files
- image, Gocator CSV, geometry routing은 `GraphicsInputFileLoader`.
- sensor-specific parser는 adapter 아래 배치.
- GoPxL SDK path 기본값은 `Gocator/GoPxL-SDK`. `--gocator`는 live input auto-start만 의미하고, SDK type은 side project `Gocator`와 `LMI/Gocator` adapter 내부에 격리.
- geometry 파일은 `VtkViewBackend`에서 `QtConcurrent::run`으로 async load.
- `VtkViewBackend`가 PLY header와 loaded `vtkPolyData`를 point-only/geometry로 분류하고, `GraphicsEngine`은 완료 결과로 Surface3D/PointCloud3D state만 갱신.
- GUI thread에서만 VTK apply.
- `GraphicsEngine` installs the QVTK default surface format before constructing `VtkViewBackend`; app `main` should not duplicate QVTK surface setup.

## Analysis / Plot
- interaction request -> backend forwarding -> `GraphicsEngine::showAnalysisFromRequest()` -> `AnalysisDataBuilder` -> `AnalysisDialogManager`.
- dialog ownership은 `AnalysisDialogManager`.
- line-profile overlay/context menu/request 생성은 `LineProfileOverlayController` 책임.
- line 좌표는 overlay controller가 image bounds로 clamp하고, 외부 반영은 `ImageViewWidget::setLineProfileLineFromExternal()` 경로 사용.

## Performance Rules
- 2D fast path 우선.
- copy, allocation, render 호출 억제가 1차 목표.
- topology 불변 VTK 재할당 금지.
- stream/render 주기 제한보다 hot path 비용 제거 우선.
- `GRAPHICSENGINE_VTK_RENDER_PROFILE`: VTK render 측정.
