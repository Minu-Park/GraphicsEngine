# GraphicsEngine

이 프로젝트는 `Qt + VTK` 기반의 범용 2D/3D 시각화 엔진 `GraphicsEngine`입니다.

## 목표
- 어느 `Qt` 윈도우에도 붙일 수 있는 재사용 가능한 엔진 위젯
- `RangeFrame` neutral raw 모델 기반 멀티모달 2D/3D 전환
- sensor별 adapter는 SDK raw를 engine-neutral raw data로만 변환
- `GraphicsEngine`은 neutral raw에서 Range2D/Surface3D/PointCloud3D 표시 변환 수행
- 실제 stream 성능 우선

## 현재 포함 내용
- `GraphicsEngine`: 상위 public API와 scene orchestration
- `GraphicsEngineChrome`: 공용 toolbar/statusbar와 mode popup/status telemetry 관리
- `ImageViewBackend`: 경량 `QGraphicsView` 기반 2D fast path
- `ImageDisplayTransform`: 2D source/display image 분리와 color layer/mono view 변환
- `RangeFrameImageConverter`: 재사용 buffer 기반 low-8bit raw `RangeFrame -> Grayscale16 QImage` 변환
- `RangeFramePointCloudBuilder`: `RangeFrame -> PointCloudData` 표시 변환
- `Range2D`: statusbar view popup 기반 `Range / Intensity / Confidence` 채널 전환
- `GraphicsScene3D`: sensor-neutral 3D 입력 계약
- `GraphicsScene3DRequest`: 현재 표시 모드 기반 neutral raw 요청
- `Scene3DAdapter`: source-specific 3D converter의 thin compile-time 규격
- `VtkViewBackend`: VTK 기반 3D backend
- `VtkViewWidget`: Surface3D / PointCloud3D / geometry 렌더링
- `InitialView3D`: adapter가 전달하는 sensor-neutral 3D 초기 카메라 hint
- `SurfaceRenderPath`: Surface3D / geometry mapper/actor/cache 경로
- `PointCloudRenderPath`: PointCloud3D mapper/actor/array fast lane
- `ImageViewWidget`: 2D image scene, zoom/fit, source hover orchestration
- `ImageOverlayScrollBarController`: viewport 공간을 차지하지 않는 2D overlay scrollbar
- `LineProfileOverlayController`: LineProfile overlay interaction, analysis context menu
- `GraphicsInputFileLoader`: 이미지, Gocator CSV, geometry 입력 분기
- `GocatorCsvRangeFrameLoader`: `LMI/Gocator` CSV adapter
- `GocatorDataSetScene3DAdapter`: GDP dataset -> neutral `RangeFrame` 변환
- Gocator dock: discovery/connect, scan mode, exposure, intensity, spacing, dynamic REST parameter tree, Camera-aligned UI metrics, and grab controls in GoPxL enabled builds
- `RangeFrame`: 공통 입력 데이터 구조
- `references/`: 샘플 CSV/PCD reference data
- `resources/`: 공용 아이콘셋, tooltip 톤, 스타일 리소스

## 문서
- 에이전트 운영 가이드: `AGENTS.md`
- 개발 프로세스/current focus: `docs/DEVELOPMENT_PROCESS.md`
- 구조 문서: `docs/GRAPHICS_ENGINE_STRUCTURE.md`
- 개발 가이드: `docs/DEVELOPMENT_GUIDE.md`
- neutral raw 전환 기록: `docs/NEUTRAL_RAW_RENDER_CHECKLIST.md`
- 압축 이력: `docs/AGENTS_ARCHIVE.md`

## 현재 계약 / 제약
- 2D source/display 분리. hover/analysis는 source image 또는 원본 `RangeFrame` 기준.
- 2D initial view는 fit mode 기본 활성화.
- 2D scrollbar는 viewport 이동 시 나타나는 overlay handle이다. scrollbar track/layout 공간 생성 금지.
- 2D line profile overlay와 context menu는 `LineProfileOverlayController`가 소유한다.
- mode 전환은 하단 statusbar popup 기준. toolbar 대형 리디자인 금지.
- VTK backend는 3D 전용이다. 2D image/sequence 처리는 `ImageViewBackend` 경로만 사용한다.
- live 3D adapter는 `scene3DRequest()` 기준으로 neutral raw payload만 생성한다.
- GoPxL/Gocator live 입력은 side project `Gocator` 제어 클래스가 GDP callback을 받고, app layer에서 adapter를 거쳐 neutral `GraphicsScene3D`만 engine에 전달한다.
- Gocator dock parameter edits are applied through GoPxL REST JSON resources inside the Gocator subproject; engine input remains neutral `GraphicsScene3D`.
- Gocator shutdown detaches widget status callbacks before SDK close. Disconnect/quit must not trigger implicit rediscovery or reopen-like network work.
- Current Gocator hardware check: SDK discovery can fail while manual `192.168.1.10` info succeeds; treat this as discovery-path failure, not reachability failure.
- `GraphicsEngine` public API는 SDK/VTK/PCL 타입을 노출하지 않는다.
- `Surface3D`: `SurfaceRenderPath`, topology cache, raw float point/scalar update, live full buffer engine 미보관.
- `PointCloud3D`: current `RangeFrame`에서 compact `PointCloudData`를 생성하고 `PointCloudRenderPath`에 전달한다.
- live `PointCloudData` full buffer는 engine scene state에 보관하지 않는다.
- VTK format: `GraphicsEngine` installs the default QVTK surface format before constructing `VtkViewBackend`; pointcloud performance defaults are MSAA 0 and swap interval 0.
- `PointCloud3D`는 Surface/PointCloud 전환 시 마지막 `RangeFrame` 기준으로 재표시한다.
- `PointCloud3D`는 3D view interaction 중 actor를 교체하지 않고 기존 point mapper actor를 유지한다.
- static point-only geometry 파일도 surface mapper가 아니라 PointCloud3D point mapper로 표시한다.
- geometry file load는 `VtkViewBackend`의 `QtConcurrent::run` 기반 비동기 reader path.
- 3D point picking은 left release only. marker는 nearest coordinate 기준으로 live 재추적.
- sensor별 3D 초기 view는 첫 3D payload 진입 또는 Reset View에만 적용한다. Surface/PointCloud 전환 시 camera reset 금지.
- live frame policy는 `cam->ready()` 기반 acquisition/backpressure와 현재 표시 모드를 전제로 한다.
- `모든 프레임`은 sensor가 낸 모든 raw frame이 아니라, 현재 context에서 처리하기로 admission된 frame 기준이다.
- 3D drag/rotate/pan/wheel 중에도 live VTK apply/render를 진행한다.
- 불필요한 drop gate 추가 금지. 변경 시 renderer/engine 경계와 측정 기준 확인 필요.
- `cmake-build-*`, IDE 파일, `autosync.sh`는 git 추적 대상이 아니다.

## Repository Boundaries
- `Camera` and `Gocator` are side projects embedded for integration work, not GraphicsEngine-owned modules.
- Integration-required changes may be made inside this workspace, but upload/push/commit handling stays separate for each repository.
- `Gocator` lifecycle/discovery/UI baseline is implemented. Remaining work is hardware repeat validation, reconnect/unplug edge cases, and parameter coverage hardening.
- GraphicsEngine owns neutral input contracts and rendering. Side projects own SDK runtime details and device-control UI internals.

## 빌드 전제
- 기본 build dir는 repo root의 `cmake-build-debug`, `cmake-build-release`.
- Debug build dir: `cmake-build-debug`
- Release build dir: `cmake-build-release`
- `Qt6 Widgets`
- `Qt6 Concurrent`
- CMake 기준 Qt 최소 요구는 6.4
- `VTK` with Qt support (`QVTKOpenGLNativeWidget`)
- OpenMP는 필수 빌드 의존성이다
- AppleClang + Homebrew `libomp`는 `/opt/homebrew/opt/libomp` 또는 `/usr/local/opt/libomp`에서 자동 감지한다
- `Gocator/GoPxL-SDK`가 있으면 GoPxL/Gocator live input support가 자동 빌드된다.
- `GRAPHICSENGINE_VTK_RENDER_PROFILE=1`은 VTK render timing을 출력한다
- 로컬 `/opt/VTK` package는 별도 Qt 버전을 요구할 수 있음
