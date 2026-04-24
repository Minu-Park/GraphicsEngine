# GraphicsEngine Structure

## 목적
- 현재 코드 구조를 기준으로 "어느 기능을 어느 파일에서 고치는지" 빠르게 찾기 위한 문서.
- 추상 아키텍처보다 실제 호출 흐름, 소유권, 수정 지점 중심.

## 최상위 흐름
1. 외부 입력은 `GraphicsEngine` public API로 들어옴.
2. `GraphicsEngine`이 scene state와 현재 display mode를 결정함.
3. `QStackedLayout`으로 2D backend 또는 3D backend를 선택함.
4. 실제 렌더링은 `ImageViewWidget` 또는 `VtkViewWidget`이 수행함.
5. toolbar/statusbar/mode popup/color view UI는 `GraphicsEngineChrome`이 담당함.
6. histogram/line profile/projection/statistics dialog 소유는 `GraphDialogManager`가 담당함.

## 디렉터리 맵
- `src/main.cpp`
  - 앱 시작점.
  - `GraphicsEngine` 생성.
  - Basler 2D grab callback을 `setImage()`로 연결.
  - Basler blaze 3D grab callback을 `BlazeAdapter::toScenePayload()` 후 `setSceneData()`로 연결.
  - 3D callback은 현재 display mode 기반 `GraphicsSceneContent` hint를 adapter에 전달.
  - 2D camera `ready()`는 GUI queue 적용 완료 후 호출해 live frame backpressure를 유지.
  - blaze 3D live는 `LatestBlazeSceneDispatcher`가 최신 frame만 보관하고 stale pending frame을 교체한다. 이 경로는 enqueue 후 `cam->ready()`를 호출한다.
- `src/engine/GraphicsEngine.{h,cpp}`
  - public API.
  - scene data 보관.
  - display mode routing.
  - backend stack orchestration.
- `src/engine/GraphicsSceneTypes.h`
  - `GraphicsDisplayMode`
  - `RangeFrameChannel`
  - `GraphicsSceneContent`
  - `ImageColorView`
  - `GraphicsScenePayload`
  - `GraphicsDisplayOptions`
- `src/engine/chrome/GraphicsEngineChrome.{h,cpp}`
  - toolbar/statusbar/action/menu UI.
  - statusbar mode popup.
  - statusbar color view popup.
  - FPS/status text 표시.
- `src/engine/backends/ImageViewBackend.{h,cpp}`
  - 2D backend adapter.
  - image color view 변환 연결.
  - `RangeFrame -> QImage` 변환 연결.
  - `ImageViewWidget`에 표시 요청.
- `src/engine/backends/ImageDisplayTransform.{h,cpp}`
  - source image와 display image 분리.
  - RGB/CMYK/HSL/HSV/YUV/Gray/Alpha layer view.
  - 8-bit 이하 mono source fast path.
  - 16-bit mono window view.
- `src/engine/range/RangeFrameImageConverter.{h,cpp}`
  - `RangeFrame` organized buffer를 `QImage::Format_Grayscale16`로 변환.
  - 재사용 버퍼 보유.
  - `Range`, `Intensity`, `Confidence` 채널 선택.
  - channel buffer 직접 접근으로 per-pixel optional helper 비용 제거.
- `src/engine/color/ColorLayerCatalog.{h,cpp}`
  - color model 이름, channel label, mask, default view 정의.
- `src/engine/backends/VtkViewBackend.{h,cpp}`
  - 3D backend adapter.
  - range surface, point cloud, geometry file을 `VtkViewWidget`으로 전달.
  - `RangeFrame`/`PointCloudData` rvalue 전달 경로 보유.
  - geometry file은 `QtConcurrent::run`으로 worker thread에서 읽고 완료 시 GUI thread에 apply.
  - geometry 비동기 로드 시작/완료 signal 보유.
  - 2D image/sequence 처리는 하지 않음.
- `src/engine/graph/GraphTypes.h`
  - graph request/data/series/statistics 공통 구조.
- `src/engine/graph/GraphDataBuilder.{h,cpp}`
  - source `QImage` 기준 histogram, line profile, projection, statistics data 생성.
  - Range2D LineProfile은 원본 `RangeFrame` active channel 기준으로 생성.
- `src/engine/graph/GraphDialogManager.{h,cpp}`
  - graph/statistics dialog 생성, 재사용, 닫기.
  - LineProfile graph 좌표 편집 signal 중계.
- `src/engine/io/GraphicsInputFileLoader.{h,cpp}`
  - 파일 타입 분기.
  - image / Gocator CSV / geometry 경로 연결.
- `src/engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.{h,cpp}`
  - Gocator CSV를 `RangeFrame`으로 변환.
  - sensor adapter 경로는 `adapters/<Vendor>/<Product>` 규칙 사용.
- `src/engine/adapters/Basler/Blaze/BlazeAdapter.{h,cpp}`
  - blaze `CPylonDataContainer`를 `RangeFrame`/`PointCloudData`로 변환.
  - `Options::content`로 display mode에 필요한 payload만 생성.
- `src/graphics/ImageViewWidget.{h,cpp}`
  - 경량 2D 렌더러.
  - `QGraphicsView`, zoom, fit, hover text.
  - line profile overlay interaction과 graph request emit.
- `src/graphics/GraphViewWidget.{h,cpp}`
  - graph rendering.
  - LineProfile 좌표 입력과 Projection X/Y toggle.
- `src/graphics/StatisticViewWidget.{h,cpp}`
  - graph statistics table 표시.
- `src/graphics/VtkViewWidget.{h,cpp}`
  - VTK 3D 렌더러.
  - surface, point cloud, geometry 표시.
  - 3D point inspection.
  - Surface topology cache, PointCloud VTK buffer reuse, active actor cache 보유.
  - 원본 `RangeFrame`/`PointCloudData`를 widget에 중복 보관하지 않음.
  - VTK 2D image pipeline 없음.
- `src/graphics/GraphicsData.h`
  - `RangeFrame`
  - `PointCloudData`

## Public API
- `GraphicsEngine::setImage(const QImage&, const QString& sourcePixelText = {})`
  - 일반 2D image 표시.
  - `sourcePixelText`는 status summary용 원본 pixel format 설명.
- `GraphicsEngine::setRangeFrame(const RangeFrame&)`
  - organized range frame 입력.
  - `Range2D` 또는 `Surface3D`에서 사용.
- `GraphicsEngine::setRangeFrame(RangeFrame&&)`
  - owned range frame을 scene state로 move.
- `GraphicsEngine::setPointCloud(const PointCloudData&)`
  - point cloud 입력.
  - `PointCloud3D`에서 사용.
- `GraphicsEngine::setPointCloud(PointCloudData&&)`
  - owned point cloud를 scene state로 move.
- `GraphicsEngine::setSceneData(const GraphicsScenePayload&)`
  - image/range/point cloud 묶음 입력.
- `GraphicsEngine::setSceneData(GraphicsScenePayload&&)`
  - live acquisition payload를 scene state로 move.
- `GraphicsEngine::preferredSceneContent()`
  - 현재 display mode 기준 acquisition 쪽에 필요한 content hint 반환.
- `GraphicsEngine::setDisplayMode(GraphicsDisplayMode)`
  - 현재 scene에서 사용 가능한 mode만 허용.
- `GraphicsEngine::setActiveChannel(RangeFrameChannel)`
  - `RangeFrame`의 2D 표시 채널 선택.
- `GraphicsEngine::setColorView(ImageColorView)`
  - image 2D color/layer/mono 표시 변환 선택.

## Scene State 규칙
- 원본 측정 데이터는 `m_sceneData`에 보관.
- 표시 변환 결과는 backend 내부에 보관.
- `RangeFrame` 원본과 `RangeFrame -> QImage` 결과를 섞지 않음.
- `PointCloudData`는 외부 라이브러리 타입 없이 연속 buffer만 public API에 노출.
- invalid payload는 scene state에 저장하지 않거나 mode 전환 대상에서 제외.
- `GraphicsScenePayload::content`에 없는 modality는 기존 scene state를 유지.
- live acquisition은 표시 mode 기준 필요한 content만 생성하는 방향.
- `setSceneData(GraphicsScenePayload&&)`는 scene state로 move해 large payload 복사를 피함.

## Mode Routing
핵심 함수: `GraphicsEngine::refreshVisibleBackend()`

- `Image2D`
  - `m_imageBackend` 표시.
  - 유효 image가 있으면 `ImageViewBackend::setImage()`.
- `Range2D`
  - `m_imageBackend` 표시.
  - 유효 range frame이 있으면 `ImageViewBackend::setRangeFrame()`.
- `Surface3D`
  - `m_vtkBackend` 표시.
  - 유효 range frame이면 `VtkViewBackend::setRangeFrame()`.
  - standalone geometry가 없으면 clear.
- `PointCloud3D`
  - `m_vtkBackend` 표시.
  - 유효 point cloud면 `VtkViewBackend::setPointCloud()`.

공통 후처리:
- mode action availability 갱신.
- toolbar 재구성.
- statusbar 갱신.
- live setter 경로는 pan/zoom 유지.
- 새 file load 경로에서만 view reset 적용.

## 2D Image Path
1. `GraphicsEngine::setImage()`
2. `ImageViewBackend::setImage()`
3. `ImageDisplayTransform::setSourceImage()`
4. `ImageViewBackend::refreshImageView()`
5. `ImageViewWidget::setHoverSourceImage(source)`
6. `ImageViewWidget::setImage(display)`

특징:
- source image와 display image 분리.
- hover는 가능하면 source image 기준.
- color view는 display image만 바꿈.
- 8-bit 이하 mono source는 별도 window 변환 없이 원본 image를 표시.
- graph sampling은 `ImageViewBackend::graphImage()`가 반환하는 source image 기준.
- 같은 해상도 스트리밍 중 manual pan/zoom은 유지.

## 2D Graph/Analysis Path
1. `ImageViewWidget` context menu 또는 line overlay interaction.
2. `ImageViewBackend::graphRequestCreated` signal forwarding.
3. `GraphicsEngine::showGraphFromRequest()`에서 현재 2D mode와 source image 검증.
4. Image2D는 `GraphDataBuilder::fromImage(sourceImage, request)`, Range2D LineProfile은 `GraphDataBuilder::fromRangeFrame(frame, channel, request)`로 graph data 생성.
5. `GraphDialogManager::show(data)`가 graph/statistics dialog 표시.

책임:
- `GraphicsEngine`: 현재 mode/source image 검증, graph data 생성 trigger.
- `GraphDataBuilder`: source image sampling.
- `GraphDialogManager`: dialog/window ownership.
- `ImageViewWidget`: 2D overlay interaction과 request emit.

주의:
- Image2D graph sampling은 display image가 아니라 source image 기준.
- Range2D LineProfile sampling은 표시용 Grayscale16이 아니라 원본 RangeFrame active channel 기준.
- LineProfile graph 좌표 편집은 manager signal을 통해 engine으로 돌아오고, engine이 clamp된 line을 overlay에 재반영.
- ImageViewWidget의 analysis menu/overlay는 아직 완전 분리 전 상태.

## 2D RangeFrame Path
1. `GraphicsEngine::setRangeFrame()`
2. `ImageViewBackend::setRangeFrame(frame, channel)`
3. `RangeFrameImageConverter::convert()`
4. `ImageViewWidget::setHoverTextProvider()`에 원본 RangeFrame value formatter 주입
5. `ImageViewWidget::setImage(rangeImage)`

현재 상태:
- `Range`, `Intensity`, `Confidence` 채널 지원.
- statusbar view popup에서 사용 가능한 채널만 선택 가능.
- invalid sample은 0으로 표시.
- min/max normalize 후 `Grayscale16`로 표시.
- hover는 표시용 gray 값이 아니라 원본 `RangeFrame` active channel 값 기준.
- hover용 `RangeFrame`은 backend가 복사하지 않고 engine-owned frame을 참조.
- Range2D LineProfile도 원본 `RangeFrame` active channel 값을 샘플링.

## 3D Surface Path
1. `GraphicsEngine::setRangeFrame()`
2. `setDisplayMode(Surface3D)`
3. `VtkViewBackend::setRangeFrame()`
4. `VtkViewWidget::setRangeFrame()`
5. surface polydata 재구성.

현재 상태:
- organized grid 기반 triangle surface 생성.
- `xScaleMm`, `yScaleMm`, `zScaleMm`, offset 반영.
- 기본 scalar coloring.
- width/height/validMask가 같으면 triangle connectivity 재사용.
- topology 유지 시 point/scalar buffer는 raw float buffer write 중심으로 갱신.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 `RangeFrame` deep copy 없음.
- OpenMP는 선택 감지일 때만 surface fast path loop에 적용된다.
- VTK 2D image/sequence path는 제거됨.

미완:
- normal/shading 고도화.
- texture/intensity overlay.

## 3D PointCloud Path
1. `GraphicsEngine::setPointCloud()`
2. `VtkViewBackend::setPointCloud()`
3. `VtkViewWidget::setPointCloud()`
4. VTK point buffer/raw array 갱신.

현재 상태:
- XYZ 필수.
- RGB optional.
- intensity optional data 구조만 있음.
- valid mask 검증 있음.
- `vtkPointGaussianMapper` 기반.
- `vtkPoints`, `vtkFloatArray`, RGB scalar buffer 재사용.
- 원본 `PointCloudData`를 widget에 중복 보관하지 않음.
- actor 종류가 같으면 renderer actor/picker 재구성 생략.
- `Verts` cell topology는 만들지 않음.
- point/color 값은 raw array copy로 갱신하고 point count/RGB 구성 변경 시 array tuple 수만 재설정.
- static point-only `vtkPolyData`는 surface actor 대신 PointCloud3D actor로 라우팅.
- invalid mask는 point count를 압축하지 않고 invalid coordinate를 NaN으로 갱신한다.
- blaze adapter는 PointCloud3D payload 생성 시 finite point만 push해 VTK upload point count를 실제 valid point count로 줄인다.
- PointCloud3D apply는 Surface3D data/cache를 clear/invalidate하지 않는다.
- point picking은 버튼 없는 hover에서만 수행하고 drag/rotate/pan 중에는 건너뛴다.
- picker off 비교 후 주 성능 병목 후보에서 제외.
- drag/rotate/pan 중 live frame이 도착하면 heavy VTK buffer apply를 건너뛰고 interaction render를 우선한다.

미완:
- intensity coloring.
- multi-cloud scene composition.

## File Loading
핵심 함수: `GraphicsEngine::loadFile()`

분기:
- image suffix: `QImage(filePath)` 후 `setImage()`.
- Gocator CSV: `GraphicsInputFileLoader::loadGocatorCsv()` 후 `setRangeFrame()`, `Surface3D`로 전환.
- Gocator CSV local frame은 move 전달.
- geometry: `VtkViewBackend::loadGeometryFile()`.
- 샘플 CSV/PCD는 `references/`에 보관.

현재 geometry 지원:
- `ply`
- `stl`
- `obj`
- `vtp`
- geometry reader는 worker thread에서 파싱 후 GUI thread에서 actor apply.

## Chrome/UI
- display mode 선택은 하단 statusbar mode popup.
- image color view 선택은 하단 statusbar view popup.
- `Image2D` view text는 `RGB 32-bit`, `R 32-bit`, `Mono 16-bit`처럼 source bit depth를 포함.
- `Image2D` summary text는 해상도만 표시.
- toolbar는 직접 조작 중심.
- 2D toolbar: open, save, zoom in/out, 1:1, fit.
- open은 folder 계열 아이콘을 사용하고, toolbar 첫 구분선은 두지 않음.
- 2D에는 별도 reset view 액션 없음.
- 3D reset view 액션은 현재 toolbar에 노출하지 않음. 필요 시 3D 전용으로 별도 설계.
- 2D 작업면은 다크모드와 무관하게 흰색, image는 중앙 정렬 유지.
- 전역 `QToolTip`은 흰색 native 톤을 유지.

## Hover/Status
### 2D
- `ImageViewWidget` mouse move.
- scene 좌표를 pixel 좌표로 변환.
- source hover image가 있으면 source 기준 pixel 표시.
- `Grayscale16`이면 `Gray16` 표시.
- 그 외 `Gray` 또는 `RGB` 표시.
- grayscale source는 bit depth와 무관하게 statusbar에서 `Mono N-bit`로 표시.

주의:
- image color view 후에도 hover는 source image 기준.
- Range2D hover는 원본 `RangeFrame`의 active channel 값 기준.
- 2D hover 좌표/색상 검증은 완료 상태로 본다.

### 3D
- `VtkViewWidget` mouse move.
- `vtkPointPicker` 기반.
- XYZ, scalar/RGB 표시.
- point size 기본값은 1px.
- picker는 주 성능 병목 후보에서 제외. drag/rotate/pan 중 picker 호출 금지는 유지.

## 자주 고치는 위치
- live camera image 변환: `src/main.cpp`, `Camera/C++/Utility/Qt/QtConverter.h`
- engine routing: `src/engine/GraphicsEngine.cpp`
- mode availability: `GraphicsEngine::updateModeActions()`
- image color layer: `src/engine/backends/ImageDisplayTransform.cpp`
- range 2D 변환: `src/engine/range/RangeFrameImageConverter.cpp`
- 2D zoom/fit/hover: `src/graphics/ImageViewWidget.cpp`
- 2D graph data: `src/engine/graph/GraphDataBuilder.cpp`
- graph dialog: `src/engine/graph/GraphDialogManager.cpp`
- graph rendering: `src/graphics/GraphViewWidget.cpp`
- toolbar/statusbar: `src/engine/chrome/GraphicsEngineChrome.cpp`
- QSS: `resources/Style.qss`
- Camera dock/node UI: `Camera/C++/Utility/Qt/QCameraWidget.cpp`
- Gocator CSV parse: `src/engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.cpp`
- 3D range surface: `src/graphics/VtkViewWidget.cpp`
- 3D adapter: `src/engine/backends/VtkViewBackend.cpp`

## 유지 규칙
- 2D fast path에 VTK 의존 추가 금지.
- VTK backend에 2D image/sequence path 추가 금지.
- public API에 VTK/Pylon/PCL 타입 직접 노출 금지.
- `RangeFrame`은 organized model 유지.
- 표시용 image와 측정 원본은 분리.
- GUI 대형 리디자인 금지. 작은 native-style 개선만.
- 새 센서는 `adapter -> common data -> engine` 순서로 연결.
- stream/render 갱신 주기 제한은 성능 개선 후보에서 제외.
- 2D `cam->ready()` 기반 permit/backpressure는 유지한다.
- blaze 3D live는 최신 프레임 병합 큐로 stale GUI apply를 폐기한다.
- `GRAPHICSENGINE_BLAZE_PROFILE=1` 로그는 adapter/apply 시간과 renderer 전달 point count를 함께 출력한다.
- `cmake-*`, IDE 파일, `autosync.sh`는 git 추적하지 않음.

## 현재 미완료
- 2D image stream `QPixmap::fromImage()` 비용 검토.
- blaze PointCloud3D adapter point-only mode에서 `orientedIndex()` 계산 제거.
- blaze adapter `PointCloudData`/RGB vector per-frame allocation 재사용 구조 검토.
- RGB triplet point color의 bandwidth 비용과 성능 모드 정책 검토.
- Surface3D scalar range 갱신 정책 분리.
- `Surface3D`, `PointCloud3D` 기능 확장.
- sensor adapter 정식화.
- `GraphicsScenePayload::intensityImage`, `confidenceImage` routing.
- ImageViewWidget analysis menu/overlay controller 추가 분리.
