# GraphicsEngine Development Guide

## 읽는 순서
1. `AGENTS.md`
2. `docs/GRAPHICS_ENGINE_STRUCTURE.md`
3. 이 문서
4. 필요한 소스 파일만 확인

## 개발 원칙
- 스트림 엔진 관점 유지.
- 2D fast path 우선.
- 2D backend / 3D backend 경계 유지.
- 원본 데이터 / 표시 변환 데이터 분리.
- 센서별 코드는 adapter로 격리.
- public API는 Qt/basic STL/common data 중심 유지.
- GUI는 네이티브 앱 스타일 유지.

## 작업 시작 루틴
1. `git status --short` 확인.
2. 관련 파일만 `rg`로 검색.
3. 긴 문서는 필요할 때만 읽기.
4. public API 변경 여부 먼저 판단.
5. 수정 후 최소 빌드 또는 검증 실행.
6. 턴 종료 전 `docs/AGENTS_ARCHIVE.md` 로그 기록.
7. git 업로드 전 `git status --short --ignored` 확인.

## 빌드 루틴
기본:

```bash
cmake --build cmake-build-debug --target GraphicsEngine -j 8
```

대체 build dir:

```bash
cmake --build <build-dir> --target GraphicsEngine -j 8
```

diff 공백 확인:

```bash
git diff --check
```

메모:
- CMake 최소 요구 Qt는 6.4.
- 로컬 `/opt/VTK` 패키지는 별도 Qt 6.11 요구 가능.

## 수정 체크리스트

### 2D image
- 파일: `src/engine/backends/ImageViewBackend.cpp`, `src/engine/backends/ImageDisplayTransform.cpp`, `src/graphics/ImageViewWidget.cpp`
- source/display image 혼합 금지.
- hover는 source 기준 유지.
- 같은 해상도 스트림에서 pan/zoom 흔들림 확인.
- 불필요한 `QImage` copy 증가 금지.

### Range2D
- 파일: `src/engine/range/RangeFrameImageConverter.cpp`, `src/engine/backends/ImageViewBackend.cpp`
- `RangeFrame::isValid()` 기준 유지.
- `validMask`, `intensity`, `confidence` buffer size 방어.
- 변환 버퍼 재사용 유지.
- per-pixel helper 비용 재도입 금지.
- 원본 물리값은 표시 image가 아니라 `RangeFrame`에서 읽기.
- hover용 `RangeFrame` 전체 복사 금지.

### Color view
- 파일: `src/engine/color/ColorLayerCatalog.cpp`, `src/engine/backends/ImageDisplayTransform.cpp`, `src/engine/chrome/GraphicsEngineChrome.cpp`
- `ImageColorView` 기본값과 menu state 일치.
- 8-bit 이하 mono source fast path 유지.
- mono window shift clamp 확인.
- statusbar view text에 source bit depth 반영.

### Mode routing
- 파일: `src/engine/GraphicsEngine.cpp`, `src/engine/chrome/GraphicsEngineChrome.cpp`
- mode availability는 valid payload 기준.
- 없는 payload로 전환 금지.
- routing은 `refreshVisibleBackend()`에 집중.
- toolbar/action/statusbar 상태 동기화.
- `preferredSceneContent()` hint 일관성 확인.

### Graph / analysis
- 파일: `src/engine/graph/*`, `src/graphics/ImageViewWidget.cpp`
- sampling은 source image 기준.
- dialog ownership을 `GraphicsEngine`으로 되돌리지 않기.
- line 좌표 clamp 후 overlay/graph 동기화.
- `ImageViewWidget` 책임은 interaction primitive 중심 유지.

### Surface3D
- 파일: `src/engine/backends/VtkViewBackend.cpp`, `src/graphics/VtkViewWidget.cpp`
- 토폴로지 불변 스트림에서 재할당 금지.
- scale/offset 반영.
- invalid sample cell 생성 방지.
- topology cache invalidation 조건 확인.
- widget 내부 deep copy 금지.
- raw pointer update 재도입 전 실측 우선.
- 2D 정책/의존성 혼입 금지.

### PointCloud3D
- 파일: `src/graphics/GraphicsData.h`, `src/engine/backends/VtkViewBackend.cpp`, `src/graphics/VtkViewWidget.cpp`
- `xyz.size() % 3 == 0`.
- RGB 크기 일치.
- invalid input은 clear.
- 과한 copy/allocation 금지.
- live cloud를 engine scene state에 full 보관 금지.
- `vtkPolyDataMapper + Verts` exact point path 유지.
- `Verts` topology는 single poly-vertex cell로 유지, point count 변경 때만 재생성.
- VBO shift/scale, point sphere rendering은 pointcloud path에서 끔.
- VTK widget HiDPI framebuffer는 1x 고정.
- rvalue point/color buffer direct bind 유지.
- live hot frame에서 chrome/status 문자열 갱신 금지.
- 포인트 다운샘플링 금지.
- actor/picker 재구성은 actor 종류 변경 때만 허용.
- picker는 left release에서만 호출. hover/move 호출 금지.
- picked point red marker는 overlay renderer에 유지. camera move에서 clear 금지.
- live pointcloud marker 추적은 pointId 고정 금지. 이전 marker 좌표 주변 nearest point 기준.
- interaction guard는 현재 payload skip/drop 동작. pending-latest/all-frames 변경은 수정 전 경계 확인.

### 파일 로딩
- 파일: `src/engine/io/GraphicsInputFileLoader.cpp`, `src/engine/adapters/...`, `src/engine/GraphicsEngine.cpp`
- 타입 판정과 실제 load 분리.
- 센서 parser는 adapter 배치.
- 실패 시 scene clear 정책 명확화.
- geometry parse는 UI thread 직접 block 금지.
- GUI thread에서만 VTK apply.
- `loadingStarted`/`loadingFinished`를 chrome/status에 노출할지 여부는 UI 정책 확정 후 수정.

### GUI / QSS
- 파일: `src/engine/chrome/GraphicsEngineChrome.cpp`, `resources/Style.qss`
- 2D toolbar에 reset view 추가 금지.
- mode/color 선택은 statusbar popup 유지.
- toolbar는 직접 조작 위주.
- 가능하면 QSS 우선.
- live update 중 2D 정렬/pan/zoom 흔들림 확인.

## 새 센서 추가 순서
1. SDK 타입을 adapter 파일 안에 가둠.
2. SDK frame을 `QImage`, `RangeFrame`, `PointCloudData` 중 하나로 변환.
3. `GraphicsEngine` public API로 전달.
4. core/public header에 SDK include 추가 금지.
5. sample loader 필요 시 `src/engine/adapters/<Vendor>/<Product>` 아래 배치.

## 디버깅 포인트
- 화면 미갱신: `GraphicsEngine::refreshVisibleBackend()`
- mode 비활성: `GraphicsEngine::updateModeActions()`
- 2D 색 이상: `ImageDisplayTransform::displayImage()`
- 2D hover 이상: `ImageViewWidget::updateHoverInfo()`
- Range2D 명암 이상: `RangeFrameImageConverter::computeChannelRange()`
- Surface3D 깨짐: `VtkViewWidget::rebuildSurfacePipeline()`
- point cloud 미표시: `PointCloudData::isValid()`, `VtkViewBackend::setPointCloud()`
- graph 값 이상: `GraphDataBuilder::*`, `ImageViewBackend::graphImage()`
- statusbar 이상: `GraphicsEngine::refreshStatusBar()`, `GraphicsEngineChrome::setStatusTexts()`

## 최소 테스트 매트릭스
- RGB image load
- 16-bit grayscale image load
- Gocator CSV load
- Range2D / Surface3D 전환
- color view toggle
- Histogram / LineProfile / ProjectionProfile source 값 확인
- Mono16 window shift
- 2D zoom/pan 후 live frame update
- invalid empty image/range/cloud
- geometry `ply/stl/obj/vtp` 중 1개

## Git 기준
- `references/` 추적 대상.
- `cmake-*`, `.idea/`, `.DS_Store`, `autosync.sh` 비추적.
- `Camera` submodule은 실제 submodule 변경만 확인 후 반영.
