# GraphicsEngine Structure

## Purpose
- 현재 코드 구조 source of truth.
- 계획/이력은 제외. 수정 지점, 소유권, 성능 경계만 기록.

## Entry Points
- `GraphicsEngine`: public API, scene state, mode routing.
- Public input: `setImage`, `setRangeFrame`, `setPointCloud`, `setScene3D`.
- Mode control: `setDisplayMode`, `setActiveChannel`, `setColorView`.

## Data Ownership
- 원본 측정 데이터는 `GraphicsEngine` scene state가 소유.
- 표시 변환 결과는 backend/widget 내부 cache가 소유.
- `GraphicsSceneState`는 image/range engine state만 보관.
- `GraphicsScene3D`는 sensor-neutral 3D resource container.
- `InitialView3D`는 adapter가 제공하는 sensor-neutral 초기 camera hint.
- `SurfaceMeshData`는 engine common mesh buffer이며 VTK/PCL/SDK 타입을 노출하지 않음.
- live `PointCloudData` full buffer는 scene state에 보관하지 않음. availability/count만 유지.
- `VtkViewWidget`은 원본 `RangeFrame`/`PointCloudData` 중복 보관 금지.
- public API는 Qt/basic STL/common data만 노출.

## Routing
| Mode | Engine Route | Backend | Widget |
| --- | --- | --- | --- |
| `Image2D` | `setImage` | `ImageViewBackend::setImage` | `ImageViewWidget` |
| `Range2D` | `setRangeFrame` | `ImageViewBackend::setRangeFrame` | `ImageViewWidget` |
| `Surface3D` | `setRangeFrame` | `VtkViewBackend::setRangeFrame` | `VtkViewWidget` |
| `Surface3D` | `setScene3D(surfaceMesh)` | `VtkViewBackend::setSurfaceMesh` | `VtkViewWidget` |
| `PointCloud3D` | `setPointCloud` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |
| `PointCloud3D` | `setScene3D(pointCloud)` | `VtkViewBackend::setPointCloud` | `VtkViewWidget` |

핵심 함수: `GraphicsEngine::refreshVisibleBackend()`.

## Module Map
- `src/main.cpp`: app start, camera callback wiring, QImage conversion, `GraphicsScene3D` adapter invocation.
- `src/engine/GraphicsEngine.*`: API, scene state, routing, chrome/backend orchestration.
- `src/engine/GraphicsSceneTypes.h`: modes, channels, 2D/3D scene payload/options.
- `src/engine/backends/ImageViewBackend.*`: image/range 2D adapter.
- `src/engine/backends/ImageDisplayTransform.*`: source/display image split, color/layer view.
- `src/engine/range/RangeFrameImageConverter.*`: `RangeFrame` to reusable `Grayscale16 QImage`.
- `src/engine/backends/VtkViewBackend.*`: 3D adapter, geometry async load.
- `src/graphics/data/GraphicsData.h`: sensor-independent `RangeFrame` / `PointCloudData` / `SurfaceMeshData`.
- `src/graphics/image/ImageViewWidget.*`: 2D display and interaction widget.
- `src/graphics/vtk/VtkViewWidget.*`: 3D actor 전환, render scheduling, release picking.
- `src/graphics/vtk/surface/SurfaceRenderPath.*`: surface/geometry VTK path.
- `src/graphics/vtk/pointcloud/PointCloudRenderPath.*`: point-only VTK path.
- `src/engine/analysis/*`: analysis request/data build and dialog ownership.
- `src/graphics/plot/*`: plot/statistics widgets.
- `src/engine/adapters/*`: sensor/file conversion into common data.

## 2D / Range2D
- Source image와 display image 분리 유지.
- Image analysis/hover는 source 기준.
- Range analysis/hover는 원본 `RangeFrame` active channel 기준.
- `RangeFrameImageConverter`는 reusable buffer, detach, channel direct access, Range low-8bit-to-Grayscale16 경로 유지.
- 같은 해상도 stream에서 manual pan/zoom 유지.

## Surface3D
- 현재 핵심 구현: `SurfaceRenderPath`.
- `SurfaceMeshData`는 `VtkViewBackend`에서 `vtkPolyData`로 변환 후 Surface path에 연결.
- `SurfaceRenderPath`: mapper/actor/polydata/points/triangles/scalars/topology cache 소유.
- organized grid 기반 triangle surface.
- Topology cache key: width, height, validMask 유무/내용, explicit x/y 좌표 사용 여부.
- Topology 변경 시 points/triangles/scalars 재생성.
- Topology 불변 시 point/scalar raw float buffer만 갱신.
- Topology build 단계에서 invalid/NaN sample은 point/cell 생성 금지.
- finite/NaN 패턴 자체는 cache key가 아님. hole 변화는 `validMask` 변화로 표현해야 함.
- scalar range는 현재 frame min/max auto 갱신. 정책 분리 예정.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 deep copy 없음.
- non-point geometry 파일도 Surface path로 라우팅.

## PointCloud3D
- `PointCloudData::isValid()`: XYZ/RGB 크기만 검증. finite 여부는 강제하지 않음.
- 3D adapter 출력은 compact finite XYZ, optional RGB. invalid point는 adapter에서 제거.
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
- picked point는 overlay renderer red marker로 유지.
- live frame marker는 pointId 고정 대신 이전 marker 좌표 주변 nearest point로 재추적.
- 3D view interaction 중 actor 교체 금지.
- sensor별 initial view는 첫 3D payload 진입 또는 명시적 Reset View에만 적용.
- Surface3D/PointCloud3D 전환 중 camera reset 금지.

## Live Policy
- `GraphicsScene3D`에 여러 resource가 있어도 현재 display mode resource만 backend apply.
- live 3D는 `GraphicsEngine::setScene3D(GraphicsScene3D&&)`로 진입.
- worker thread 호출 시 `GraphicsEngine` public setter가 GUI thread apply를 처리.
- 3D interaction 중 `VtkViewWidget`은 live VTK buffer apply를 skip/drop 가능.
- all-frames/latest 정책 변경은 `GraphicsEngine`/renderer 내부 책임으로만 수정.

## Geometry / Files
- image, Gocator CSV, geometry routing은 `GraphicsInputFileLoader`.
- sensor-specific parser는 adapter 아래 배치.
- geometry 파일은 `VtkViewBackend`에서 `QtConcurrent::run`으로 async load.
- GUI thread에서만 VTK apply.

## Analysis / Plot
- interaction request -> backend forwarding -> `GraphicsEngine::showAnalysisFromRequest()` -> `AnalysisDataBuilder` -> `AnalysisDialogManager`.
- dialog ownership은 `AnalysisDialogManager`.
- line 좌표는 engine이 clamp 후 overlay/plot에 재반영.

## Performance Rules
- 2D fast path 우선.
- copy, allocation, render 호출 억제가 1차 목표.
- topology 불변 VTK 재할당 금지.
- stream/render 주기 제한보다 hot path 비용 제거 우선.
- `GRAPHICSENGINE_VTK_RENDER_PROFILE`: VTK render 측정.
