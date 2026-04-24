# GraphicsEngine Development Guide

## 읽는 순서
1. `AGENTS.md`
2. `docs/GRAPHICS_ENGINE_STRUCTURE.md`
3. 이 문서
4. 필요한 소스 파일만 열기

## 개발 원칙
- **이미지 스트림 뷰어 정체성**: 본 엔진은 정적 데이터 뷰어가 아닌 실시간 이미지 스트림 뷰어임. 매 프레임 갱신되는 데이터를 효율적으로 처리하는 것이 최우선 과제.
- 먼저 2D fast path 성능 유지.
- 2D backend와 3D backend 경계 유지.
- 원본 데이터와 표시 변환 데이터 분리.
- 센서별 코드는 adapter로 격리.
- public API는 Qt/basic STL/common data 중심.
- 외부 라이브러리 타입은 adapter/backend 안쪽에 가둠.
- GUI는 native app 스타일. 큰 디자인 변경은 별도 작업.

## 빌드 루틴
기본 확인:

```bash
cmake --build cmake-build-debug --target GraphicsEngine -j 8
```

대체 build directory를 쓸 때:

```bash
cmake --build <build-dir> --target GraphicsEngine -j 8
```

현재 CMake는 Qt 6.4 이상을 요구한다. 단, 로컬 VTK package가 더 높은 Qt 버전을 요구할 수 있다.

diff 공백 확인:

```bash
git diff --check
```

## 작업 시작 루틴
1. `git status --short` 확인.
2. 관련 파일만 `rg`로 검색.
3. 큰 문서는 필요할 때만 읽기.
4. 수정 전 public API 변경 여부 판단.
5. 수정 후 최소 빌드 실행.
6. `docs/AGENTS_ARCHIVE.md`에 작업 로그 append.
7. git 업로드 전 `git status --short --ignored`로 ignored/untracked 확인.

## 기능별 수정 가이드

### 2D 이미지 표시 수정
수정 위치:
- `src/engine/backends/ImageViewBackend.cpp`
- `src/engine/backends/ImageDisplayTransform.cpp`
- `src/graphics/ImageViewWidget.cpp`

체크:
- source image와 display image를 섞지 않았는가.
- hover가 source 기준으로 유지되는가.
- 같은 해상도 스트리밍에서 pan/zoom이 흔들리지 않는가.
- `QImage` copy가 불필요하게 늘지 않았는가.

### 2D RangeFrame 변환 수정
수정 위치:
- `src/engine/range/RangeFrameImageConverter.cpp`
- `src/engine/backends/ImageViewBackend.cpp`

체크:
- `RangeFrame::isValid()` 기준 유지.
- `validMask` 반영.
- `intensity/confidence` buffer size 방어.
- 변환 버퍼 재사용 유지.
- per-pixel `std::optional` 같은 helper 비용 재도입 금지.
- 원본 물리값이 필요하면 표시 image가 아니라 `RangeFrame`에서 읽기.
- hover용 원본 `RangeFrame` 전체 복사 금지. engine-owned frame 참조 유지.

### Color View 수정
수정 위치:
- `src/engine/color/ColorLayerCatalog.cpp`
- `src/engine/backends/ImageDisplayTransform.cpp`
- `src/engine/chrome/GraphicsEngineChrome.cpp`

체크:
- `ImageColorView` 기본값과 menu state 일치.
- all-channel view는 source image 반환 가능.
- mono window shift 범위 clamp.
- 8-bit 이하 mono source는 원본 image fast path 유지.
- statusbar view text는 source bit depth 포함.

### Mode 전환 수정
수정 위치:
- `src/engine/GraphicsEngine.cpp`
- `src/engine/chrome/GraphicsEngineChrome.cpp`

체크:
- mode availability는 valid payload 기준.
- 없는 payload로 전환 금지.
- `refreshVisibleBackend()`에 routing 집중.
- toolbar/action 상태와 statusbar 상태 동기화.
- `preferredSceneContent()`가 현재 mode에 맞는 acquisition content hint를 반환하는지 확인.

### 2D Graph/Analysis 수정
수정 위치:
- `src/engine/graph/GraphDataBuilder.cpp`
- `src/engine/graph/GraphDialogManager.cpp`
- `src/graphics/GraphViewWidget.cpp`
- `src/graphics/StatisticViewWidget.cpp`
- `src/graphics/ImageViewWidget.cpp`

체크:
- graph sampling은 display image가 아니라 source image 기준.
- `GraphicsEngine`에 dialog/window ownership을 다시 추가하지 않음.
- dialog 생성/재사용/닫기는 `GraphDialogManager`에 유지.
- LineProfile overlay 좌표와 graph 좌표 편집은 clamp 후 동기화.
- ImageViewWidget에는 2D overlay/interaction primitive 중심으로만 추가.

### 3D Surface 수정
수정 위치:
- `src/engine/backends/VtkViewBackend.cpp`
- `src/graphics/VtkViewWidget.cpp`

체크:
- **스트림 성능 최적화**: 매 프레임 갱신되는 스트림 특성상, 토폴로지 변화가 없는 연속 프레임에 대한 최적화 필수. `InsertNextPoint` 남발 금지.
- `RangeFrame` scale/offset 반영.
- invalid sample cell 생성 방지.
- render 호출 과다 여부.
- topology cache가 width/height/validMask 변경 시에만 무효화되는지 확인.
- `setRangeFrame(const RangeFrame&)`에서 widget 내부 deep copy 금지.
- raw VTK pointer update 재도입 시 기존 insert 경로보다 실제 빠른지 먼저 측정.
- 2D backend와 의존성 섞이지 않음.
- VTK에 2D image/sequence path를 다시 추가하지 않음.

### Point Cloud 수정
수정 위치:
- `src/graphics/GraphicsData.h`
- `src/engine/backends/VtkViewBackend.cpp`
- `src/graphics/VtkViewWidget.cpp`

체크:
- **대용량 스트리밍 방어**: 점 개수가 수백만 개 단위인 스트리밍에서도 렌더링 루프가 멈추지 않아야 함. VTK array 직접 접근(SetTuple 등) 또는 버퍼 재사용 필수.
- `xyz.size() % 3 == 0`.
- RGB는 point count * 3.
- intensity/validMask는 point count.
- invalid input은 clear.
- large cloud 정책 없는 상태에서 과한 copy 금지.
- `vtkPointGaussianMapper` 기반 point path 유지. `vtkPolyDataMapper + Verts` cell path로 되돌리지 않음.
- static point-only geometry 파일도 surface mapper가 아니라 PointCloud3D point mapper로 라우팅.
- point count/RGB 구성이 같으면 `vtkFloatArray`/`vtkUnsignedCharArray` raw buffer copy 중심으로 갱신.
- 포인트 다운샘플링 금지. point color 유지.
- actor/picker 재구성은 actor 종류 변경 때만 수행.
- rvalue 입력 경로에서도 원본 point cloud를 widget에 중복 보관하지 않음.

### 파일 로딩 수정
수정 위치:
- `src/engine/io/GraphicsInputFileLoader.cpp`
- `src/engine/adapters/...`
- `src/engine/GraphicsEngine.cpp`

체크:
- 파일 타입 판정과 실제 load 분리.
- sensor format parser는 adapter에 배치.
- 실패 시 scene clear 정책 명확화.
- geometry file은 VTK backend 내부에서 처리.
- 대용량 geometry file parse는 UI thread에서 직접 block하지 않음.
- geometry reader worker 완료 후 VTK widget apply는 GUI thread에서만 수행.
- 샘플/참조 입력은 루트가 아니라 `references/`에 보관.

### GUI/QSS 수정
수정 위치:
- `src/engine/chrome/GraphicsEngineChrome.cpp`
- `resources/Style.qss`

체크:
- 2D에는 reset view 액션 추가하지 않음.
- mode 선택은 statusbar popup 유지.
- color view도 statusbar popup 유지.
- toolbar는 직접 조작만.
- QSS로 가능한 크기/색 조정은 코드 고정값보다 우선.
- 전역 tooltip 톤은 `resources/Style.qss`의 `QToolTip`에서 관리.
- 2D view 정렬 변경 시 live frame update 중 pan/zoom 흔들림 확인.

## 새 센서 추가 순서
1. 센서 SDK 타입을 adapter 파일 안에 가둠.
2. SDK frame을 `QImage`, `RangeFrame`, `PointCloudData` 중 하나로 변환.
3. `GraphicsEngine` public API로 전달.
4. engine/core 타입에 SDK include 추가 금지.
5. sample file loader가 필요하면 `src/engine/adapters/<Vendor>/<Product>` 아래에 추가.

권장 구조:

```text
src/engine/adapters/<Vendor>/<Product>/
  <Product>ImageAdapter.*
  <Product>RangeFrameLoader.*
  <Product>PointCloudAdapter.*
```

예:
- `src/engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.*`
- `src/engine/adapters/Basler/Blaze/BlazeAdapter.*`

## 디버깅 포인트
- 화면이 안 바뀜: `GraphicsEngine::refreshVisibleBackend()`.
- mode 버튼 비활성: `GraphicsEngine::updateModeActions()`.
- 2D 색이 이상함: `ImageDisplayTransform::displayImage()`.
- 2D hover 값 이상함: `ImageViewWidget::updateHoverInfo()`.
- range 2D 명암 이상함: `RangeFrameImageConverter::computeChannelRange()`.
- 3D surface 깨짐: `VtkViewWidget::rebuildSurfacePipeline()`.
- point cloud 안 보임: `PointCloudData::isValid()`, `VtkViewBackend::setPointCloud()`.
- statusbar 이상함: `GraphicsEngine::refreshStatusBar()`, `GraphicsEngineChrome::setStatusTexts()`.
- graph 값 이상함: `GraphDataBuilder::fromImage()`, `ImageViewBackend::graphImage()`.
- graph dialog 이상함: `GraphDialogManager::show()`.

## 최소 테스트 매트릭스
- 일반 RGB image load.
- 16-bit grayscale image load.
- Gocator CSV load.
- Range2D/Surface3D 전환.
- color view RGB channel toggle.
- Histogram/LineProfile/ProjectionProfile source value 확인.
- Mono16 window shift.
- 2D zoom/pan 후 live frame update.
- invalid empty image/range/cloud.
- geometry `ply/stl/obj/vtp` 중 하나.

## 변경 전 판단 기준
- 성능 경로인가: copy/allocation/render 호출 먼저 확인.
- 성능 개선 후보에서 stream/render 갱신 주기 제한은 제외.
- 2D `cam->ready()` 기반 permit/backpressure는 의도된 processing gate로 유지한다.
- blaze 3D live는 최신 프레임 병합 큐를 사용하므로 GUI apply 완료 대기 backpressure로 되돌리지 않는다.
- 체감 성능 저하 시 raw/low-level 최적화보다 copy 제거와 allocation 제거를 먼저 확인.
- PointCloud3D에서 invalid mask 변화가 vertex topology 재생성으로 이어지면 안 된다.
- PointCloud3D에서 `Verts` cell array를 다시 만들면 static/stream interaction 성능 회귀로 본다.
- PointCloud3D live apply에서 surface data/cache를 건드리면 안 된다.
- blaze PointCloud3D adapter는 invalid/NaN point를 renderer payload에 넣지 않는다.
- blaze PointCloud3D adapter가 point-only mode일 때 range image용 `orientedIndex()`를 매 pixel 계산하면 불필요 비용으로 본다.
- blaze adapter의 per-frame `std::vector` allocation/reserve, RGB triplet 생성 비용은 다음 우선 측정 대상.
- OpenMP는 optional dependency다. 없을 때도 동일 코드가 serial compile 되어야 한다.
- VTK object method를 여러 thread에서 직접 두드리는 방식보다 raw buffer fill 후 `Modified()` 경로를 우선한다.
- picker off 비교 후 주 성능 병목 후보에서 제외. 단, drag/rotate/pan 중 picker 호출 금지는 유지.
- 3D interaction 끊김은 drag/rotate/pan 중 live VTK buffer apply가 끼어드는지도 확인.
- API 변경인가: `GraphicsSceneTypes.h`, public method signature 변경 여부 확인.
- backend 경계 침범인가: 2D 코드에 VTK, 3D 코드에 image widget 정책이 들어가는지 확인.
- VTK 2D 경로 부활인가: `vtkImageData`, `vtkImageActor`, `VtkViewMode::TwoD`류 추가 금지.
- sensor 종속인가: adapter 밖에 SDK 타입이 새는지 확인.
- GUI 리디자인인가: 작게 끝낼 수 있는지 확인.

## 로그 기준
- 루트 `AGENTS.md`는 세션 주입 비용 최소화.
- 긴 상세는 `docs/AGENTS_ARCHIVE.md`에 append.
- 남길 내용: 날짜, 주제, public API/구조/성능/git 여부.

## Git 기준
- `references/`는 추적 가능.
- `cmake-*`, `.idea/`, `.DS_Store`, `autosync.sh`는 추적하지 않음.
- Camera submodule은 실제 submodule 변경만 별도 확인 후 반영.
