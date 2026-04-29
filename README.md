# GraphicsEngine

이 프로젝트는 `Qt + VTK` 기반의 범용 2D/3D 시각화 엔진 `GraphicsEngine`의 뼈대를 제공합니다.

## 목표
- 어느 `Qt` 윈도우에도 붙일 수 있는 재사용 가능한 엔진 위젯
- `RangeFrame` 공통 데이터 모델 기반 멀티모달 2D/3D 전환
- 향후 `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8` 어댑터 확장
- 성능 우선의 `2D fast path` 확보

## 현재 포함 내용
- `GraphicsEngine`: 상위 public API와 scene orchestration
- `GraphicsEngineChrome`: 공용 toolbar/statusbar와 mode popup/status telemetry 관리
- `ImageViewBackend`: 경량 `QGraphicsView` 기반 2D fast path
- `ImageDisplayTransform`: 2D source/display image 분리와 color layer/mono view 변환
- `RangeFrameImageConverter`: 재사용 buffer 기반 `RangeFrame -> Grayscale16 QImage` 변환
- `Range2D`: statusbar view popup 기반 `Range / Intensity / Confidence` 채널 전환
- `VtkViewBackend`: VTK 기반 3D backend
- `VtkViewWidget`: Surface3D / PointCloud3D / geometry 렌더링
- `PointCloudRenderPath`: PointCloud3D mapper/actor/array fast lane
- `ImageViewWidget`: 2D 전용 경량 뷰와 LineProfile overlay interaction
- `GraphicsInputFileLoader`: 이미지, Gocator CSV, geometry 입력 분기
- `GocatorCsvRangeFrameLoader`: `LMI/Gocator` CSV adapter
- `BlazeAdapter`: Basler blaze 3D grab container adapter
- `Camera/`: Basler pylon camera 연동 submodule
- `RangeFrame`: 공통 입력 데이터 구조
- `references/`: 샘플 CSV/PCD reference data
- `resources/`: 공용 아이콘셋, tooltip 톤, 스타일 리소스

## 문서
- 에이전트 운영 가이드: `AGENTS.md`
- 구조 문서: `docs/GRAPHICS_ENGINE_STRUCTURE.md`
- 개발 가이드: `docs/DEVELOPMENT_GUIDE.md`
- 긴 작업 이력: `docs/AGENTS_ARCHIVE.md`

## 현재 제약 / 미완료 항목
- 2D hover 기반 `좌표 / 색상(또는 Gray)` 추출은 source image 기준이다. `Range2D` hover와 LineProfile은 원본 `RangeFrame` active channel 값을 사용한다.
- 현재의 `Image 2D / Range 2D / Surface 3D / PointCloud 3D`는 상단 toolbar가 아니라 하단 statusbar의 mode popup에서 고르는 단일 scene view mode 전환이다.
- `Image 2D` statusbar는 view 영역에 source format/bit depth를 표시하고, summary 영역은 해상도만 표시한다.
- 2D toolbar에는 reset view 액션을 두지 않는다. zoom/fit/original 조작만 유지한다.
- 2D view는 흰색 작업면과 중앙 정렬을 기본으로 유지한다.
- VTK backend는 3D 전용이다. 2D image/sequence 처리는 `ImageViewBackend` 경로만 사용한다.
- `Surface3D`는 topology cache를 유지하되 point/scalar buffer는 매 frame 갱신한다.
- `Surface3D` fast path는 topology 유지 시 raw float buffer 갱신 중심으로 동작한다.
- `PointCloud3D`는 `vtkPolyDataMapper + Verts`와 전용 `PointCloudRenderPath` 경로를 사용한다.
- `PointCloud3D`는 unlit exact point로 렌더링해 조명 계산과 splat overdraw 누적을 피한다.
- `PointCloud3D`는 single poly-vertex cell을 쓰고 동일 point count에서 `Verts` topology를 재사용한다.
- `PointCloud3D` mapper는 VBO shift/scale과 point sphere rendering을 끈다.
- `PointCloud3D` rvalue 입력은 XYZ/RGB vector ownership move 후 VTK array에 직접 bind한다.
- `PointCloud3D` live path는 같은 point/RGB layout에서 `vtkPolyData` 재수정을 피하고 array MTime만 갱신한다.
- live `PointCloud3D` hot frame은 statusbar/toolbar 문자열 갱신을 500ms timer로 넘긴다.
- VTK surface format은 pointcloud 성능 기준으로 MSAA 0, swap interval 0을 사용한다.
- VTK widget은 pointcloud 성능 기준으로 HiDPI framebuffer를 1x로 고정한다.
- live `PointCloud3D`는 engine scene-state에 full cloud를 보관하지 않는다.
- `PointCloud3D`는 camera interaction 중 actor를 교체하지 않고 기존 point mapper actor를 유지한다.
- static point-only geometry 파일도 surface mapper가 아니라 PointCloud3D point mapper로 표시한다.
- `PointCloud3D` apply는 surface cache를 clear/invalidate하지 않는다.
- blaze PointCloud3D adapter는 finite point만 renderer payload로 전달하고, all-finite frame은 compact offset 생성을 생략한다.
- geometry file load는 `VtkViewBackend`에서 `QtConcurrent::run` 기반 비동기 reader path를 사용한다.
- `VtkViewBackend`는 geometry 비동기 로드 시작/완료 signal을 제공한다.
- 3D point picking은 left release에서만 수행한다. hover/move 중 picker 호출 없음.
- picked point는 overlay renderer의 고정 pixel red marker로 표시하고, camera 이동 중 유지한다.
- live frame에서는 기존 pointId가 아니라 marker 좌표 주변 nearest point로 재추적하고 statusbar 좌표도 갱신한다.
- blaze 3D live는 stale frame을 쌓지 않고 최신 frame만 GUI thread에 적용한다.
- 3D drag/rotate/pan/wheel zoom 중에는 live VTK buffer apply보다 interaction을 우선하며, 현재 renderer 경계에서 해당 frame은 보관 없이 skip/drop될 수 있다.
- all-frames 보장 또는 pending-latest 보관은 acquisition/dispatcher/renderer 책임 경계 확정 후 수정한다.
- blaze live `PointCloud3D`는 point color를 유지하며, point 좌표는 다운샘플링하지 않는다.
- `cmake-*`, IDE 파일, `autosync.sh`는 git 추적 대상이 아니다.
- 향후 한 이미지에서 여러 파생 결과를 동시에 다루려면 `document/layer/result-set` 계층이 추가로 필요하다.

## 빌드 전제
- `Qt6 Widgets`
- `Qt6 Concurrent`
- CMake 기준 Qt 최소 요구는 6.4
- `VTK` with Qt support (`QVTKOpenGLNativeWidget`)
- OpenMP는 필수 빌드 의존성이다
- AppleClang + Homebrew `libomp`는 `/opt/homebrew/opt/libomp` 또는 `/usr/local/opt/libomp`에서 자동 감지한다
- `GRAPHICSENGINE_BLAZE_PROFILE=1`은 adapter/queue/apply timing을 출력한다
- `GRAPHICSENGINE_VTK_RENDER_PROFILE=1`은 VTK render timing을 출력한다
- 로컬 `/opt/VTK` package는 별도 Qt 버전을 요구할 수 있음
- `Camera` submodule 사용 시 Basler pylon SDK

## 다음 확장 포인트
- 센서별 adapter
- OpenCV 기반 전처리
- 2D image stream `QPixmap::fromImage()` 비용 검토
- blaze adapter `PointCloudData`/RGB vector pool 검토
- pointcloud render/apply 결과 기준 추가 병목 분리
- live frame admission/drop policy 모듈화
- Surface3D scalar range 갱신 정책 분리
- geometry async loading status/cancel
- geometry / point cloud file format 확장
- 공용 chrome 내 `mode policy`, `status formatting`, `file action` 세분화
