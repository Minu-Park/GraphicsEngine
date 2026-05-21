# GraphicsEngine Archive

## Purpose
- 압축 이력만 보관.
- 현재 판단은 `GRAPHICS_ENGINE_STRUCTURE.md`, 작업 체크는 `DEVELOPMENT_GUIDE.md` 우선.
- 상세 과거 로그는 git history 기준.

## Current Snapshot
- Public API: `setImage`, `setRangeFrame`, `setPointCloud`, `setScene3D`.
- Source/display data 분리 유지.
- `RangeFrame -> Grayscale16 QImage` reusable buffer 유지.
- Scene3D path: `scene3DRequest()` -> sensor adapter -> neutral `RangeFrame`/`GraphicsScene3D` -> `setScene3D`.
- Surface3D: `SurfaceRenderPath`, topology cache, live full mesh engine 미보관, static redisplay는 `retainSurfaceMesh`.
- PointCloud3D: current `RangeFrame` -> `RangeFramePointCloudBuilder` -> `PointCloudRenderPath`, full cloud engine 미보관.
- Interaction 중 live VTK apply/render drop guard 없음.
- `모든 프레임`: raw sensor total 아님. `cam->ready()` backpressure와 current display/request 기준 admission frame.

## Decision Log
- `2026-05-21`: `feature/gocator-integration` prepared for merge to main. Cause: Gocator runtime/dock/UI baseline reached stabilization stage. Effect: docs now mark the branch as integration baseline and remaining work as hardware/reconnect/parameter hardening.
- `2026-05-21`: Camera/Gocator tree branch icons and row metrics aligned. Cause: native disclosure was unavailable under the current QSS and Gocator leaf rows added extra height. Effect: branch keeps the high-res PNG path with a smaller slot and Gocator rows follow Camera editor size hints.
- `2026-05-21`: 2D Range 정규화 추가. 원인: 음수 zValues(Gocator 등)가 전부 검정 표시. 결과: `RangeImageDisplayOptions`(FrameAuto/FirstFrame/Fixed) 추가, `RangeFrameImageConverter`에 min/max 정규화 적용. 센서 무관 설계.
- `2026-05-20`: Side project policy updated. Cause: Camera/Gocator are integration dependencies but independent repos. Effect: allow integration-required changes in workspace, keep git upload separate, and keep Gocator validation/hardening separate from GraphicsEngine commits.
- `2026-05-20`: Documentation refreshed after Gocator lifecycle baseline. Cause: old docs still described Gocator as pre-lifecycle/incomplete and referenced removed live-source wrapper. Effect: docs now describe baseline implemented, hardware validation remaining, and side-project boundary.
- `2026-05-20`: Camera dock shutdown path hardened. Cause: `CameraSystem` can destroy `Camera` before `QCameraWidget` QObject teardown. Effect: detach widget callbacks on app quit before Camera destruction.
- `2026-05-20`: Gocator dock shutdown path hardened. Cause: Cmd+Q/close could turn status false into UI rediscovery/reopen-like network work. Effect: detach widget callbacks before SDK close and block implicit discovery on disconnect.
- `2026-05-20`: Gocator REST JSON 스키마 기반 동적 파라미터 트리 파싱 및 JSON Merge Patch 연동 구현 완료. UI 리팩토링 및 정상 컴파일 빌드 확인.
- `2026-05-20`: Gocator one-shot/lifecycle hardening. Cause: Grab One stopped immediately before frame delivery and finite-frame stop could run inside the GDP callback. Effect: one-shot uses `grab(1)`, stop is deferred off the callback, connection controls keep connected-state locking, and GoPxL runtime init uses the shared side-project runtime.
- `2026-05-20`: Removed unused `GocatorLiveSource` wrapper. Cause: current app path uses side project `Gocator` for discovery/connect/GDP receive and adapter only for SDK dataset -> neutral scene conversion. Effect: duplicate live-source code and stale docs removed.
- `2026-05-20`: Gocator side project dead helper cleanup. Cause: schemaFor/childUris/readTool wrappers had no caller after UI/CLI paths settled. Effect: unused public helper surface reduced without touching connect/configure/grab paths.
- `2026-05-20`: Gocator UI 크기 및 레이아웃을 QCameraWidget과 100% 동일하게 일치시킴. 콤보박스 및 툴버튼에 전용 스타일시트를 주입하여 크기 보정 완료.
- `2026-05-20`: QGocatorWidget 및 Gocator API 고도화 완료. 기기 Discover/Connect UI 분리 및 Scan Mode, Exposure, Intensity, Spacing 등 촬영 파라미터 제어 연동.
- `2026-05-20`: Gocator 클래스의 네임스페이스를 제거하여 전역 Gocator로 명칭 변경 및 연동 완료.
- `2026-05-20`: Camera 서브프로젝트 구조를 본딴 gocator::Gocator 제어 클래스 구현 및 QGocatorWidget 바인딩 리팩토링 완료.
- `2026-05-20`: Gocator 제어 위젯 QGocatorWidget 신규 구현 및 main.cpp에 Camera Dock과 함께 이중 도킹 구조 연동 완료.
- `2026-05-20`: Gocator 서브모듈 추가 및 CMakeLists.txt 연동 완료. GoPxL SDK 경로를 Gocator 서브모듈 경로로 변경.
- `2026-05-18`: GoPxL/Gocator live source baseline 추가. 원인: LMI SDK 연결 필요. 결과: `--gocator`가 GDP dataset을 adapter 내부에서 neutral `RangeFrame`으로 변환.
- `2026-05-18`: Gocator dock 추가. 원인: IP/start/stop 관리 필요. 결과: main dock에서 IP, scan length local option, profile output 관리.
- `2026-05-14`: Surface3D/PointCloud3D display mode 전환 중 picked marker 유지. 원인: actor-kind 변경 시 `applyActiveActor()`가 marker를 clear.
- `2026-05-14`: sensor 확장 철학은 organized depth/range -> adapter `RangeFrame` 정규화 우선. 대상 후보: stereo ace, Gocator, Heliotis.
- `2026-05-14`: geometry async load 완료 결과에 Surface/PointCloud kind와 stale-result 폐기 추가. PCL PLY는 header `range_grid`/`is_mesh 0`로 PointCloud 판정.
- `2026-05-14`: 2D/3D source 전환은 `main.cpp` 조건문 없이 `GraphicsEngine::setImage`/`setScene3D` 입력 경계에서 stale opposite payload 정리 후 mode switch.
- `2026-05-14`: `setScene3D(rangeFrame)` 최초 live 진입 기본은 Range2D. Surface/PointCloud는 사용자 선택 뒤 live frame에서만 유지.
- `2026-05-14`: ace→blaze 재연결 실패는 camera event handler 누적이 원인. close/open 전 deregister, 새 등록은 optional 처리.
- `2026-05-14`: `ImageViewWidget`에서 2D overlay scrollbar와 line-profile overlay를 전용 controller로 분리. 원인: image/zoom, scrollbar, analysis overlay 책임 혼재.
- `2026-05-14`: 2D initial view는 fit mode 기본 활성화. 원인: 이미지 진입 시 수동 zoom 시작보다 전체 프레임 가시성 우선.
- `2026-05-14`: 2D scrollbars는 viewport 공간을 차지하지 않는 `ImageViewWidget` overlay auto-hide scrollbar로 전환. 원인: 기본 `QGraphicsView` scrollbar가 우하단 흰 여백 생성.
- `2026-05-13`: 3D picked-point marker는 GL point-size 의존 제거, fixed-pixel 2D overlay disk로 변경. 원인: OS/driver별 point-size clamp/HiDPI 차이.
- `2026-05-12`: sensor별 neutral raw adapter 확장은 신규 센서 사용 전까지 예비 후보로 강등. active focus는 Camera lifecycle 검증과 geometry async UX 경계 확정.
- `2026-05-12`: next task는 Camera lifecycle 검증, geometry async UX 경계 확정, sensor별 neutral raw adapter 확장 순서.
- `2026-05-12`: Camera shutdown garbage name은 destructor에서 explicit `close()`로 정리. Feature tree widget column out-of-bounds는 value column `1`로 수정.
- `2026-05-12`: build dir 정책은 repo root `cmake-build-debug`, `cmake-build-release` 기준으로 복귀. `build/` 중첩 build root 폐기.
- `2026-05-12`: startup camera enumerate 중복 제거. `main.cpp` 선행 update는 삭제, widget 초기 refresh와 open 직전 createDevice check만 유지.
- `2026-05-12`: Camera feature tree 초기 표시는 camera root만 expand, feature category는 collapsed.
- `2026-05-12`: Camera connect/open/close는 `QCameraWidget` worker thread에서 실행. 원인: pylon open/event 등록/close join의 UI thread blocking.
- `2026-05-08`: PointCloud3D live source를 `RangeFrame` 기준 engine 변환으로 이동. 정지 중 Surface/PointCloud 전환은 마지막 neutral raw frame 기준 재표시.
- `2026-05-08`: Camera live stop button은 GUI thread join 대신 `requestStop()`만 호출. 원인: grab callback의 GUI blocking apply와 stop join deadlock.
- `2026-05-08`: `SurfaceRenderOptions` code-level API 추가. scalar range/color/mesh actor options는 Engine->Backend->Widget->SurfaceRenderPath 경로, UI는 보류.
- `2026-05-08`: frame admission/apply 측정은 live 성능 저하 재현 또는 drop gate 검토 전까지 보류. 다음 focus는 Surface3D scalar range 정책.
- `2026-05-08`: 문서/레거시 주석 압축. `SCENE3D_REFACTOR_PLAN.md` 삭제, Scene3D 계약은 structure 문서로 흡수.
- `2026-05-08`: interaction 중 RangeFrame/PointCloud apply guard, scheduled render guard, pointer interaction state/timer 제거.
- `2026-05-08`: `BlazeScene3DAdapter` template dispatch 적용. callback은 `scene3DAdapter.convert(...)`만 호출.
- `2026-05-06`: request-driven Scene3D 추가. bootstrap은 `All`, 이후 current display mode 기준 최소 payload.
- `2026-05-06`: live/static surface mesh 보관 정책 분리. live mesh는 backend move apply 후 availability/count만 유지.
- `2026-05-06`: `SurfaceMeshData` rvalue move path를 `VtkViewBackend -> VtkViewWidget -> SurfaceRenderPath`까지 연결.
- `2026-05-06`: Range analysis를 display `QImage`가 아니라 raw `RangeFrame` channel 기준으로 수정.
- `2026-05-06`: Camera `UserSetLoad` crash guard는 Camera submodule 내부 변경.
- `2026-05-01`: legacy `setSceneData`, scene hint, scratch buffer 제거. current 3D entry는 `setScene3D`.
- `2026-04-30`: `SurfaceRenderPath` 추출. `VtkViewWidget`은 actor 전환/render/picking 중심.
- `2026-04-30`: `src/graphics`를 data/image/vtk/plot 계층으로 분리. explicit CMake source list 수동 갱신 필요.
- `2026-04-27`: PointCloud3D live fast lane 기준 확정. OpenMP 필수, color 유지, downsample 우선 금지.
