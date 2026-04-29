# GraphicsEngine Structure

## 목적
- 실제 수정 지점을 빠르게 찾기 위한 문서.
- 추상 설명보다 호출 흐름, 소유권, 성능 경계 우선.

## Top-Level Flow
1. 외부 입력은 `GraphicsEngine` public API로 진입.
2. `GraphicsEngine`이 scene state와 display mode를 결정.
3. `QStackedLayout`으로 2D backend 또는 3D backend 선택.
4. 2D는 `ImageViewWidget`, 3D는 `VtkViewWidget`이 렌더 수행.
5. toolbar/statusbar/popup은 `GraphicsEngineChrome` 담당.
6. graph/statistics dialog는 `GraphDialogManager`가 소유.

## Directory Map
- `src/main.cpp`
  - 앱 시작점.
  - 2D Basler callback은 `setImage()` 연결.
  - blaze 3D callback은 adapter 변환 후 `setSceneData()` 연결.
  - 2D는 GUI apply 완료 후 `cam->ready()` 호출.
  - blaze 3D live는 single-slot latest-frame dispatcher 사용.
  - blaze 3D는 dispatcher enqueue 후 `cam->ready()` 호출.
- `src/engine/GraphicsEngine.{h,cpp}`
  - public API, scene state, mode routing, backend stack orchestration.
- `src/engine/GraphicsSceneTypes.h`
  - `GraphicsDisplayMode`, `RangeFrameChannel`, `GraphicsSceneContent`, `ImageColorView`, `GraphicsScenePayload`, `GraphicsDisplayOptions`.
- `src/engine/backends/ImageViewBackend.{h,cpp}`
  - image/range 2D backend adapter.
- `src/engine/backends/ImageDisplayTransform.{h,cpp}`
  - source/display image 분리, color/layer view 변환.
- `src/engine/range/RangeFrameImageConverter.{h,cpp}`
  - `RangeFrame` -> `QImage::Format_Grayscale16` 변환, 재사용 버퍼 관리.
- `src/engine/backends/VtkViewBackend.{h,cpp}`
  - surface/point cloud/geometry 3D backend adapter.
  - geometry file 비동기 로드.
- `src/engine/graph/*`
  - graph data 생성, dialog ownership, signal 중계.
- `src/engine/io/GraphicsInputFileLoader.{h,cpp}`
  - image / Gocator CSV / geometry 파일 분기.
- `src/engine/adapters/*`
  - 센서/포맷별 변환 경로.
- `src/graphics/ImageViewWidget.{h,cpp}`
  - 2D view, zoom/pan, hover, line profile overlay.
- `src/graphics/GraphViewWidget.{h,cpp}`
  - graph 렌더링, line profile 좌표 입력, projection toggle.
- `src/graphics/StatisticViewWidget.{h,cpp}`
  - statistics 표시.
- `src/graphics/VtkViewWidget.{h,cpp}`
  - surface, point cloud, geometry 렌더링, 3D release picking.
- `src/graphics/GraphicsData.h`
  - `RangeFrame`, `PointCloudData`.

## Public API
- `GraphicsEngine::setImage(const QImage&, const QString& sourcePixelText = {})`
- `GraphicsEngine::setRangeFrame(const RangeFrame&)`
- `GraphicsEngine::setRangeFrame(RangeFrame&&)`
- `GraphicsEngine::setPointCloud(const PointCloudData&)`
- `GraphicsEngine::setPointCloud(PointCloudData&&)`
- `GraphicsEngine::setSceneData(const GraphicsScenePayload&)`
- `GraphicsEngine::setSceneData(GraphicsScenePayload&&)`
- `GraphicsEngine::preferredSceneContent()`
- `GraphicsEngine::setDisplayMode(GraphicsDisplayMode)`
- `GraphicsEngine::setActiveChannel(RangeFrameChannel)`
- `GraphicsEngine::setColorView(ImageColorView)`

## Scene State Rules
- 원본 측정 데이터는 `GraphicsEngine` scene state가 소유.
- 표시 변환 결과는 backend/widget 내부 캐시에 보관.
- `RangeFrame` 원본과 표시용 `QImage` 혼합 금지.
- `PointCloudData`는 외부 라이브러리 타입 없이 연속 buffer로 유지.
- live `PointCloudData` full buffer는 scene state에 보관하지 않고 availability/point count만 보관.
- invalid payload는 저장/전환 대상에서 제외.
- `GraphicsScenePayload::content`에 없는 modality는 기존 상태 유지.
- live setter의 rvalue 경로는 대용량 복사 회피 목적.

## Mode Routing
핵심 함수: `GraphicsEngine::refreshVisibleBackend()`

- `Image2D`
  - `ImageViewBackend::setImage()`
- `Range2D`
  - `ImageViewBackend::setRangeFrame()`
- `Surface3D`
  - `VtkViewBackend::setRangeFrame()`
- `PointCloud3D`
  - `VtkViewBackend::setPointCloud()`

공통 후처리:
- mode action availability 갱신.
- toolbar/statusbar 동기화.
- live setter 경로는 pan/zoom 유지.
- 새 file load 경로에서만 view reset 적용.

## 2D Path
1. `GraphicsEngine::setImage()`
2. `ImageViewBackend::setImage()`
3. `ImageDisplayTransform::setSourceImage()`
4. `ImageViewBackend::refreshImageView()`
5. `ImageViewWidget::setHoverSourceImage(source)`
6. `ImageViewWidget::setImage(display)`

현재 메모:
- source image와 display image 분리 유지.
- graph sampling은 display가 아니라 source 기준.
- 8-bit 이하 mono는 원본 image fast path 유지.
- 같은 해상도 스트리밍 중 manual pan/zoom 유지.

## Range2D Path
1. `GraphicsEngine::setRangeFrame()`
2. `ImageViewBackend::setRangeFrame(frame, channel)`
3. `RangeFrameImageConverter::convert()`
4. hover formatter 주입
5. `ImageViewWidget::setImage(rangeImage)`

현재 메모:
- `Range`, `Intensity`, `Confidence` 채널 지원.
- `RangeFrame -> Grayscale16 QImage` 재사용 fast path 있음.
- 변환은 channel buffer 직접 접근 경로 사용.
- hover용 `RangeFrame` 전체 복사 제거됨.
- statusbar popup에서 채널 전환 가능.
- graph line profile은 표시 image가 아니라 원본 active channel 기준.

## Surface3D Path
1. `GraphicsEngine::setRangeFrame()`
2. `VtkViewBackend::setRangeFrame()`
3. `VtkViewWidget::setRangeFrame()`
4. surface polydata apply

현재 메모:
- organized grid 기반 triangle surface 생성.
- topology cache 유지.
- topology 불변 시 raw float buffer 갱신 중심 fast path 유지.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 deep copy 없음.
- raw VTK pointer update 실험은 제거, 기존 insert 경로 + topology cache 유지.
- OpenMP는 필수 빌드 의존성.
- AppleClang + Homebrew `libomp` 감지 보정 있음.

## PointCloud3D Path
1. `GraphicsEngine::setPointCloud()`
2. `VtkViewBackend::setPointCloud()`
3. `VtkViewWidget::setPointCloud()`
4. `PointCloudRenderPath` point/color array bind

현재 메모:
- live PointCloud3D는 `GraphicsEngine` scene state에 full cloud를 보관하지 않음.
- `PointCloudRenderPath`가 point-only mapper/actor/array 소유.
- `vtkPolyDataMapper + Verts` 기반 exact point path 유지.
- `Verts` topology는 single poly-vertex cell이며 point count 변경 시에만 재생성.
- pointcloud mapper는 VBO shift/scale과 point sphere rendering을 끔.
- rvalue cloud는 vector ownership move 후 VTK array에 직접 bind.
- const cloud만 내부 vector copy.
- 같은 point/RGB layout에서는 `vtkPolyData` 재수정 없이 coordinate/color array MTime만 갱신.
- live PointCloud3D hot frame은 statusbar/toolbar 문자열 갱신을 500ms timer로 넘김.
- `PointCloudData`는 XYZ/RGB만 보유. invalid point는 adapter에서 compact 제거.
- unlit exact point rendering 유지.
- VTK surface format은 MSAA 0, swap interval 0.
- VTK widget은 HiDPI framebuffer를 1x로 고정.
- actor 종류가 같으면 actor/picker 재구성 생략.
- camera interaction 중 actor 교체 금지.
- point inspection은 left-release-only. hover/move 중 picker 호출 금지.
- picked point는 overlay renderer의 red marker로 표시, camera 이동 중 유지.
- live frame에서는 pointId 재사용 대신 marker 좌표 주변 nearest point로 재추적하고 statusbar 좌표 갱신.
- drag/rotate/pan/wheel zoom 중 picker 호출 금지.
- 3D interaction 중 `VtkViewWidget`은 live VTK buffer apply를 즉시 return하며 payload를 widget 내부에 보관하지 않음.
- interaction 중 들어온 frame은 현재 정책상 renderer 경계에서 skip/drop될 수 있음.
- all-frames 보장 또는 pending-latest 재적용은 dispatcher/engine/renderer 책임 경계 확정 후 수정 필요.
- `VtkViewWidget`은 원본 `RangeFrame`/`PointCloudData` 중복 보관 안 함.
- static point-only geometry도 PointCloud3D mapper로 라우팅.

## blaze Adapter Notes
- finite point만 `PointCloudData`에 push.
- invalid/NaN point는 생성 단계에서 제외.
- point-only mode는 `orientedIndex()` 계산 안 함.
- all-finite frame은 row offset compact path 생략.
- live 3D는 최신 프레임 병합 큐 사용.
- GUI apply 완료 대기 대신 enqueue 후 `cam->ready()` 호출.
- `GRAPHICSENGINE_BLAZE_PROFILE`: adapter/queue/apply 평균 출력.
- `GRAPHICSENGINE_VTK_RENDER_PROFILE`: VTK render 평균 출력.

## Graph / Analysis
1. `ImageViewWidget` interaction 또는 context menu
2. backend signal forwarding
3. `GraphicsEngine::showGraphFromRequest()`
4. `GraphDataBuilder` 계산
5. `GraphDialogManager::show()`

규칙:
- Image2D graph sampling은 source image 기준.
- Range2D line profile은 원본 `RangeFrame` active channel 기준.
- dialog ownership은 `GraphDialogManager`에 유지.
- clamp된 line 좌표를 engine이 overlay와 graph에 재반영.

## Performance-Critical Rules
- 2D fast path 우선.
- 정적 뷰어가 아니라 스트림 엔진 관점 유지.
- 토폴로지 불변 연속 프레임에서 VTK 객체 재할당 금지.
- copy 제거, allocation 제거, render 호출 억제가 1차 우선순위.
- stream/render 갱신 주기 제한은 주 개선 후보 아님.
- 3D interaction 우선. drag 중 live apply가 camera render를 끊지 않게 유지.
- frame admission/drop policy는 `LatestBlazeSceneDispatcher`와 renderer guard에 분산된 상태. 정책 변경 전 경계 확인 필요.

## Current Focus
1. 2D image stream `QPixmap::fromImage()` 비용 측정.
2. blaze adapter `PointCloudData`/RGB vector pool 검토.
3. live frame admission/drop policy 모듈화.
4. Surface3D scalar range 갱신 정책 분리.
5. geometry async loading status/cancel 정책.
6. `Surface3D`, `PointCloud3D` backend 기능 확장.
