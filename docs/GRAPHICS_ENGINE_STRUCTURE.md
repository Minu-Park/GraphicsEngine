# GraphicsEngine 구조 문서

## 문서 목적

이 문서는 현재 저장소에 들어 있는 `GraphicsEngine` 구조를 작업자 기준으로 정확하게 설명하기 위한 문서다.

목표는 추상 설명이 아니라 아래 질문들에 바로 답하는 것이다.

- 입력 이미지가 들어오면 어디로 먼저 가는가
- 어떤 클래스가 모드 전환을 결정하는가
- 2D 변환은 어디서 하는가
- 3D surface 재구성은 어디서 하는가
- 현재 구현된 경로와 미구현 경로는 무엇인가

즉, 이 문서는 "지금 내가 어느 파일의 어느 함수를 고쳐야 하는가"를 바로 찾기 위한 핸드오프 문서다.

## 현재 최상위 구조

- `src/main.cpp`
  - Qt 애플리케이션 시작점
  - `GraphicsEngine` 생성
  - 우측 도크 `QCameraWidget` 생성
  - 카메라 grab callback을 `GraphicsEngine::setImage()`로 연결

- `src/engine/GraphicsEngine.{h,cpp}`
  - 상위 orchestration 레이어
  - scene state, display mode, active channel, backend stack 소유
  - backend 스택 소유

- `src/engine/chrome/GraphicsEngineChrome.{h,cpp}`
  - 공용 chrome 모듈
  - 상단 toolbar, 하단 statusbar, mode popup, status/FPS 표시 담당
  - mode action enable/checked 상태를 UI 쪽에서 관리

- `src/engine/backends/ImageViewBackend.{h,cpp}`
  - 2D backend adapter
  - `RangeFrame`을 `QImage`로 변환
  - 실제 2D 표시 위젯 `ImageViewWidget`으로 전달

- `src/engine/backends/VtkViewBackend.{h,cpp}`
  - 3D backend adapter
  - `RangeFrame`, `PointCloudData`, geometry file을 `GraphicsWidget`으로 전달

- `src/graphics/ImageViewWidget.{h,cpp}`
  - 실제 경량 2D 렌더러
  - `QGraphicsView`, fit/zoom, hover 텍스트 생성 담당

- `src/graphics/GraphicsWidget.{h,cpp}`
  - 실제 VTK 렌더러
  - surface 생성, point cloud 변환, 3D pick/hover 담당

- `src/graphics/GraphicsData.h`
  - 공통 데이터 구조
  - `RangeFrame`
  - `PointCloudData`

- `src/engine/GraphicsEngineTypes.h`
  - 엔진 레벨 enum / scene container
  - `GraphicsDisplayMode`
  - `GraphicsChannel`
  - `GraphicsSceneData`
  - `GraphicsDisplayOptions`

## 라이브 카메라 이미지가 들어올 때 실제 흐름

현재 live camera ingress는 사실상 image-only 경로다.

### 시작점

코드 위치: [src/main.cpp](/Users/minwoo/Documents/Projects/Gocator/src/main.cpp:73)

흐름:

1. `Camera::registerGrabCallback(...)`가 `CPylonImage`를 받는다.
2. `convertPylonImageToQImage(...)`로 `QImage`로 바꾼다.
3. `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`으로 GUI thread로 되돌린다.
4. `GraphicsEngine::setImage(image)`를 호출한다.

### 엔진 라우팅

코드 위치: [src/engine/GraphicsEngine.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/GraphicsEngine.cpp:101)

흐름:

1. 입력 이미지를 `m_sceneData.image`에 저장
2. `m_hasStandaloneGeometryData` 초기화
3. 현재 모드가 `Image2D`가 아니면
   - `m_displayMode = Image2D`
   - `refreshVisibleBackend()` 호출
4. 이미 `Image2D` 모드면
   - `m_imageBackend->setImage(...)` 직접 호출
   - chrome status/FPS 갱신
   - fit 옵션이 켜져 있으면 view reset

## `RangeFrame`이 들어올 때 실제 흐름

### 엔진 진입점

코드 위치: [src/engine/GraphicsEngine.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/GraphicsEngine.cpp:142)

흐름:

1. 입력 `RangeFrame`을 `m_sceneData.rangeFrame`에 저장
2. `m_hasStandaloneGeometryData` 초기화
3. 현재 모드가 `Range2D`가 아니면
   - `refreshVisibleBackend()` 호출
4. 이미 `Range2D` 모드면
   - `m_imageBackend->setRangeFrame(frame, m_activeChannel)` 직접 호출

중요:

- 같은 `RangeFrame`이 2D와 3D 둘 다의 입력이 된다.
- 2D에서는 `ImageViewBackend`
- 3D에서는 `VtkViewBackend`

## 실제 라우터: `refreshVisibleBackend()`

핵심 함수: [src/engine/GraphicsEngine.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/GraphicsEngine.cpp:315)

현재 엔진의 모든 주요 입력 함수는 결국 여기로 수렴한다.

즉, 실제 모드 분기와 backend 선택은 이 함수가 담당한다.

### `Image2D`

1. `QStackedLayout`를 `m_imageBackend`로 전환
2. `m_sceneData.image`가 있으면
   - `m_imageBackend->setImage(...)`
3. 없으면
   - 2D backend clear

### `Range2D`

1. `QStackedLayout`를 `m_imageBackend`로 전환
2. `rangeFrame`이 유효하면
   - `m_imageBackend->setRangeFrame(frame, m_activeChannel)`
3. 아니면
   - 2D backend clear

### `Surface3D`

1. `QStackedLayout`를 `m_vtkBackend`로 전환
2. `rangeFrame`이 유효하면
   - `m_vtkBackend->setRangeFrame(frame)`
3. standalone geometry도 없으면
   - 3D backend clear

### `PointCloud3D`

1. `QStackedLayout`를 `m_vtkBackend`로 전환
2. `pointCloud`가 있으면
   - `m_vtkBackend->setPointCloud(cloud)`
3. pointCloud는 없고 `rangeFrame`이 있으면
   - fallback으로 `m_vtkBackend->setRangeFrame(frame)`
4. 둘 다 없으면
   - 3D backend clear

그 다음 공통 후처리:

1. `updateModeActions()`
2. `rebuildToolBar()`
3. `refreshStatusBar()`
4. 2D 모드 + fit 옵션이면 `m_imageBackend->resetView(...)`

여기서 중요한 점:

- display mode 선택 UI는 더 이상 toolbar에 없다.
- 현재 mode 전환은 `GraphicsEngineChrome`의 statusbar popup 버튼이 담당한다.
- toolbar에는 open/save/reset/zoom 같은 직접 조작 액션만 남아 있다.

## 2D 경로 상세

### 일반 이미지 경로

흐름:

1. `main.cpp`
2. `GraphicsEngine::setImage()`
3. `ImageViewBackend::setImage()`
4. `ImageViewWidget::setImage()`
5. `ImageViewWidget::updateSceneContent()`
6. `ImageViewWidget::applyViewTransform()`

### `RangeFrame -> 2D` 경로

핵심 함수: [src/engine/backends/ImageViewBackend.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/backends/ImageViewBackend.cpp:31)

흐름:

1. `GraphicsEngine::setRangeFrame()`
2. `GraphicsEngine::refreshVisibleBackend()`
3. `ImageViewBackend::setRangeFrame(frame, channel)`
4. `ensureRangeImageBuffer(...)`
5. `computeChannelRange(...)`
6. `channelValueAt(...)`
7. `QImage::Format_Grayscale16` 버퍼 채움
8. `ImageViewWidget::setImage(m_rangeImageBuffer)`

현재 구현된 항목:

- `Range` 채널
- `Intensity` 채널
- `Confidence` 채널
- `validMask` 반영
- 재사용 가능한 grayscale16 버퍼

현재 미구현 또는 부분구현:

- pseudocolor LUT 기반 2D 표시
- `sceneData.intensityImage` 직접 표시 경로
- `sceneData.confidenceImage` 직접 표시 경로
- 물리 좌표 기준 hover 검증 완료 상태

## 3D surface 경로 상세

주요 흐름:

1. `GraphicsEngine::refreshVisibleBackend()`
2. `VtkViewBackend::setRangeFrame(...)`
3. `GraphicsWidget::setFrame(...)`

핵심 함수: [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:95)

`GraphicsWidget::setFrame(...)` 내부:

1. frame 유효성 검사
2. frame 저장
3. point cloud 상태 초기화
4. `rebuildImagePipeline()`
5. `rebuildSurfacePipeline()`
6. `applyViewMode()`
7. `resetCamera()`
8. `Render()`

### `rebuildSurfacePipeline()`

코드 위치: [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:240)

흐름:

1. 모든 valid structured sample 순회
2. pixel grid를 `xScaleMm/yScaleMm/zScaleMm`와 offset으로 world 좌표로 변환
3. VTK point 생성
4. `"Height"` scalar array 생성
5. valid cell마다 최대 두 개 triangle 생성
6. mapper에 polydata 연결
7. scalar range 설정

현재 상태:

- 기본 structured surface 표시 가능
- 최소 수준의 surface reconstruction은 구현됨

미구현/미완성:

- smoothing / decimation
- normal 재계산 / 고급 shading
- large frame 최적화 정책

## 3D point cloud 경로 상세

주요 흐름:

1. `GraphicsEngine::setPointCloud(...)`
2. `GraphicsEngine::refreshVisibleBackend()`
3. `VtkViewBackend::setPointCloud(...)`
4. `GraphicsWidget::setPointCloud(...)`

핵심 함수: [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:117)

흐름:

1. cloud 저장
2. `RangeFrame` 상태 초기화
3. `vtkPoints` 생성
4. vertex cell 생성
5. RGB가 있으면 RGB scalar array 연결
6. mapper visibility 설정
7. 3D 모드 적용
8. camera reset

현재 구현:

- simple point cloud 표시
- optional RGB 지원
- valid mask 지원

미구현/미완성:

- large cloud 가속 정책
- intensity 기반 coloring
- multi-cloud scene composition

## geometry file 경로

주요 흐름:

1. `GraphicsEngine::loadFile(...)`
2. `VtkViewBackend::canLoadGeometryFile(...)`
3. `VtkViewBackend::loadGeometryFile(...)`
4. `GraphicsWidget::setPolyData(...)`

현재 지원 포맷:

- `ply`
- `stl`
- `obj`
- `vtp`

## hover / status / mode popup 흐름

### 2D hover

핵심 함수: [src/graphics/ImageViewWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/ImageViewWidget.cpp:253)

흐름:

1. `ImageGraphicsView`에서 mouse move
2. scene 좌표를 pixel 좌표로 변환
3. pixel 기반 hover text 생성
4. `hoverInfoChanged(text)` emit
5. `ImageViewBackend`가 상위로 전달
6. `GraphicsEngine`가 수신
7. `GraphicsEngineChrome` statusbar pointer pill에 반영

현재 상태:

- 기본 pixel hover는 동작
- `RangeFrame`의 실제 물리 좌표 기반 hover는 완료 상태로 보기 어려움

### 3D hover

핵심 함수: [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:355)

흐름:

1. `TrackingVtkWidget`에서 mouse move
2. `vtkPointPicker`로 pick 시도
3. active data source를 point cloud 또는 surface 중 선택
4. XYZ + scalar/RGB 텍스트 생성
5. `GraphicsEngine`까지 전달
6. `GraphicsEngineChrome` statusbar pointer pill에 표시

## 현재 타입에는 있으나 아직 실제로 쓰이지 않는 것

- `GraphicsSceneData::intensityImage`
  - 타입에는 있음
  - routing에 사용 안 함
  - 실제 표시 안 함

- `GraphicsSceneData::confidenceImage`
  - 타입에는 있음
  - routing에 사용 안 함
  - 실제 표시 안 함

- live 3D camera ingest
  - `main.cpp`에 정식 연결 안 됨
  - 현재 live 경로는 사실상 `QImage` 위주

- 정식 sensor adapter 레이어
  - 아직 formal adapter 모듈 없음
  - camera integration이 아직 app shell 가까이에 있음

## 수정 가이드

### live image ingest를 바꾸고 싶을 때

시작점:

- [src/main.cpp](/Users/minwoo/Documents/Projects/Gocator/src/main.cpp:73)
- [src/engine/GraphicsEngine.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/GraphicsEngine.cpp:101)

### `RangeFrame -> 2D`를 바꾸고 싶을 때

시작점:

- [src/engine/backends/ImageViewBackend.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/backends/ImageViewBackend.cpp:31)

### `RangeFrame -> 3D surface`를 바꾸고 싶을 때

시작점:

- [src/engine/backends/VtkViewBackend.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/backends/VtkViewBackend.cpp:26)
- [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:240)

### point cloud rendering을 바꾸고 싶을 때

시작점:

- [src/engine/backends/VtkViewBackend.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/backends/VtkViewBackend.cpp:35)
- [src/graphics/GraphicsWidget.cpp](/Users/minwoo/Documents/Projects/Gocator/src/graphics/GraphicsWidget.cpp:117)

### toolbar/status/mode popup/FPS 로직을 바꾸고 싶을 때

시작점:

- [src/engine/chrome/GraphicsEngineChrome.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/chrome/GraphicsEngineChrome.cpp:50)
- [src/engine/chrome/GraphicsEngineChrome.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/chrome/GraphicsEngineChrome.cpp:107)
- [src/engine/GraphicsEngine.cpp](/Users/minwoo/Documents/Projects/Gocator/src/engine/GraphicsEngine.cpp:455)
- [resources/Style.qss](/Users/minwoo/Documents/Projects/Gocator/resources/Style.qss:298)

## 추천 다음 구현 순서

1. `main.cpp` 밖으로 sensor adapter 레이어 분리
2. live `RangeFrame` / `PointCloudData` ingress 추가
3. `RangeFrame` 2D hover / 좌표 검증 완료
4. large frame / large cloud 성능 정책 추가
5. 그 다음 3D 기능 확장

## 한 줄 요약

현재 구조에서 모든 실제 scene ingress는 `GraphicsEngine`으로 들어오고, 모든 모드 라우팅은 `refreshVisibleBackend()`에서 결정되며, 실제 그리기는 그 아래 `ImageViewWidget` 또는 `GraphicsWidget`에서 수행된다.
