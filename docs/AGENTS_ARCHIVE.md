# GraphicsEngine Archive

## 목적
- 장기 작업 이력 보관.
- 루트 `AGENTS.md`에 남기기 과한 상태/로그를 이관.
- public API, 구조, 성능, git 반영 여부 중심 기록.

## 2026-04-27 Snapshot Migration
기존 `AGENTS.md` 장기 상태 항목을 아래로 압축 이관함.

### API / 구조
- `setImage`, `setRangeFrame`, `setPointCloud`, `setSceneData` API 유지.
- `setRangeFrame`, `setPointCloud`, `setSceneData` rvalue 경로 보유.
- 2D/3D backend 분리 진행.
- `ImageDisplayTransform`으로 source/display image 분리 유지.
- `GraphicsSceneContent`로 표시 모드별 payload 생성 범위 제어.
- graph dialog ownership은 `GraphDialogManager`로 분리 유지.
- geometry file load는 `VtkViewBackend` 내부 `QtConcurrent::run` 비동기 경로 사용.

### 2D / Range2D
- `RangeFrame -> Grayscale16 QImage` 재사용 fast path 유지.
- Range2D statusbar popup에서 `Range/Intensity/Confidence` 채널 전환 가능.
- graph sampling은 display image가 아니라 source image 기준.
- 2D hover 좌표/색상 추출 검증 완료 상태로 간주.
- Range2D hover용 `RangeFrame` 전체 복사 제거됨.
- Range2D 변환은 channel buffer 직접 접근 경로 사용.
- 2D 작업면은 다크모드와 무관하게 흰색.
- 2D toolbar reset view 없음. zoom/original/fit만 유지.

### Surface3D
- topology cache 유지.
- topology 불변 시 raw float buffer 갱신 기준 fast path 유지.
- raw VTK pointer update 실험은 체감 저하로 제거.
- OpenMP는 필수 빌드 의존성.

### PointCloud3D / blaze
- `vtkPointGaussianMapper` 기반 raw array 갱신 경로 유지.
- active actor cache 유지.
- static point-only geometry도 PointCloud3D mapper로 라우팅.
- blaze live PointCloud3D는 point color 유지, 좌표 다운샘플링 금지.
- finite point만 `PointCloudData`에 입력, invalid/NaN point는 생성 단계에서 제외.
- point-only mode는 `orientedIndex()` 계산 안 함.
- all-finite frame은 row offset compact path 생략.
- `Verts` cell topology 생성 안 함.
- point count/RGB 구성 변화 시 tuple 수만 재설정.
- unlit/emissive point rendering 유지.
- contiguous XYZ/RGB upload는 `memcpy` 사용.
- camera interaction 중 actor 교체 금지.
- apply 시 surface data/cache clear/invalidate 금지.

### Interaction / Live Rendering
- 3D hover point picking은 버튼 없는 hover에서만 수행.
- drag/rotate/pan/wheel zoom 중 picker 호출 금지.
- wheel zoom 중 live VTK buffer apply 일시 중지.
- 3D interaction 중 live apply와 예약 render를 settle 이후로 미룸.
- stream/render 갱신 주기 제한은 성능 개선 후보에서 제외.
- blaze 3D live는 최신 프레임 병합 큐 사용.
- GUI apply 완료 대기 대신 enqueue 후 `cam->ready()` 호출.

### Environment / Repo
- load file 분기: image / Gocator CSV / geometry.
- Qt 최소 요구 6.4.
- 로컬 `/opt/VTK`는 별도 Qt 6.11 요구 가능.
- `references/` 추적 대상.
- `cmake-*`, `.idea`, `.DS_Store`, `autosync.sh` 비추적.

### 당시 Next
1. 2D image stream `QPixmap::fromImage()` 비용 검토.
2. blaze adapter per-frame allocation 재사용 검토.
3. PointCloud3D live scene-state 보관 비용 검토.
4. Surface3D scalar range 갱신 정책 분리.
5. `Surface3D`, `PointCloud3D` backend 기능 확장.

## Condensed Milestones

### 2026-04-29
- `TIFF Image Load Mode`
  - 원인: image 확장자 파일이 `QImage` 로딩 실패 시 기존 `Surface3D` 모드가 유지됨. 결과: TIFF 실패 케이스가 surface로 보임.
  - 수정: CMake `TIFFOpen` link probe 통과 시에만 `GRAPHICSENGINE_HAS_TIFF` 활성. 실패 시 `*.tif/*.tiff` image routing/open filter 제외. 활성 시 libtiff fallback으로 16-bit grayscale TIFF를 `Image2D`로 로딩. null image는 `Image2D` 모드로 고정.
  - 확인: `cmake -S . -B cmake-build-debug`에서 `TIFF image loading enabled`. `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 통과. git 미반영.

### 2026-04-16
- 카메라 스트림 경로 정리. 2D Basler는 `setImage()`, blaze 3D는 별도 scene payload 경로로 안정화.
- 공용 chrome, statusbar, toolbar, tree/widget 스타일 반복 조정.
- graph/statistic/line profile UI 다듬기 시작.

### 2026-04-17
- 이미지/Range/PointCloud validation 보강.
- `PointCloudData::isValid()` 추가, mode availability를 valid payload 기준으로 정리.
- Qt converter pixel format 대응 확장.
- 2D 수동 pan 경계 여백 보정.
- 응답 스타일/로그 정책 축약.

### 2026-04-20
- line profile 좌표 UI 정리.
- graph builder 전체 스캔 비용 절감, projection accumulator 기반 최적화.
- graph axis/role/state 계산 캐시 정리.
- 구조 리뷰로 `QPixmap::fromImage()`, backend 경계, widget 책임 비대화 리스크 확인.

### 2026-04-21
- `setRangeFrame()` 표시 경로 재검토.
- 병목 후보를 channel range scan, grayscale 변환 scan, `QPixmap::fromImage()`, hover 원본 값 경로로 정리.

### 2026-04-22 ~ 2026-04-26
- Surface3D topology cache 경계와 PointCloud3D raw buffer reuse 경로 반복 보강.
- blaze live PointCloud3D 최신 frame dispatcher, finite-point adapter, interaction 중 apply 억제 경로 정리.
- `VtkViewWidget`의 원본 data 중복 보관 제거.

## Work Log
- `2026-04-27` `Docs Renewal`
  - `AGENTS.md`를 세션 주입용 축약본으로 재작성.
  - 상세 상태는 `docs/GRAPHICS_ENGINE_STRUCTURE.md`, 장기 이력은 본 archive로 재배치.
  - `docs/DEVELOPMENT_GUIDE.md`는 수정 체크리스트 중심으로 재정리.
  - git 반영 여부: 미반영.
- `2026-04-27` `Structure / Performance Review`
  - `GraphicsEngine`, `ImageViewBackend`, `VtkViewWidget`, `BlazeAdapter` 기준 구조 효율성/핫패스 검토.
  - 장점: backend 분리, 원본/표시 데이터 분리, point/surface VTK cache 유지 경계 확인.
  - 병목 후보: `QPixmap::fromImage()` per-frame 재생성, `RangeFrameImageConverter` 2-pass scan, surface topology 재검사 O(w*h), blaze payload 및 scene-state의 per-frame 대용량 할당.
  - 하드코딩 전용 경로 대비 PointCloud3D/RangeFrame 공용화 오버헤드는 존재하나, 주된 손실은 추상화 자체보다 copy/allocation/재스캔 경로로 판단.
  - git 반영 여부: 미반영.
- `2026-04-27` `Hot Path Optimization`
  - `VtkViewWidget` surface topology 변경 판정을 해상도/좌표모드/validMask 변경 기준으로 축소. 프레임별 renderable 전체 재검사 제거.
  - `RangeFrameImageConverter`에서 per-frame `fill(0)` full pass 제거, invalid/empty일 때만 clear 수행. range scan/convert loop에 OpenMP 경로 추가.
  - blaze 3D callback은 재사용 `BlazeAdapter` 인스턴스로 변경. adapter 내부 row scratch vector 재사용 추가, 초기 scene content hint를 현재 display mode 기준으로 축소.
  - `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 확인.
  - git 반영 여부: 미반영.
- `2026-04-27` `Blaze PointCloud Bootstrap Fix`
  - 원인: scene content hint 축소가 초기 `PointCloud` 요청을 제거. 결과: pointcloud 미생성, PointCloud3D mode availability 비활성.
  - 수정: `GraphicsEngine::preferredSceneContent()`에서 유효 pointcloud가 없을 때만 `PointCloud` bootstrap 요청 추가. 이후 Image/Range mode에서는 기존 cloud 보관으로 per-frame cloud 생성 회피.
  - git 반영 여부: 미반영.
- `2026-04-27` `Blaze Range2D Regression Fix`
  - 원인: aux 채널이 뒤늦게 도착해도 Range2D 채널 메뉴 availability 갱신 조건에서 누락. 결과: Intensity/Confidence 선택 비활성 유지.
  - 원인: 2D grab callback이 Range2D 표시 중에도 `setImage()`를 호출. 결과: Image2D/Range2D live 표시 경합과 깜빡임.
  - 수정: Range2D intensity/confidence availability 변화 시 `updateModeActions()` 호출. Image content 미요청 상태에서는 2D grab callback 변환/적용 생략.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-27` `Range2D Shared Buffer Crash Fix`
  - 원인: `RangeFrameImageConverter` 재사용 `QImage`가 이전 표시 이미지와 implicit-share 상태. 결과: OpenMP row write 중 detach 경합, 가로줄 노이즈와 `malloc(): unaligned tcache chunk detected` crash.
  - 수정: 변환 write 전 `m_buffer.detach()`로 쓰기 버퍼 독립화.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-27` `PointCloud3D Lightweight Redesign Proposal`
  - 원인: PointCloud3D hot path에 live 렌더, static point-only geometry, picker/inspection, scene-state 보관, Surface3D 전환 정리 코드가 공존. 결과: 책임 증가, apply/render 경합, copy/allocation 제거 난이도 상승.
  - 개선 방향: live PointCloud3D fast lane을 별도 경량 모듈로 분리하고, legacy/부가 기능은 opt-in 또는 별도 경로로 격리.
  - git 반영 여부: 미반영.
- `2026-04-27` `PointCloud3D Live Fast Lane`
  - 원인: live cloud가 `GraphicsEngine` scene state와 `VtkViewWidget` memcpy apply를 모두 통과. 결과: 대용량 vector 수명 증가와 GUI-thread memory bandwidth 비용 지속.
  - 수정: `PointCloudRenderPath` 분리. rvalue `PointCloudData`는 vector ownership move 후 VTK array direct bind. `GraphicsEngine`은 live pointcloud full 보관 대신 availability metadata만 유지.
  - 수정: `PointCloudData`에서 pointcloud `intensity`/`validMask` 제거. invalid point는 adapter compact 단계에서 제거. RGB 유지.
  - 수정: 3D point inspection 기본 off. picker hot interaction 비용 제거.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-27` `PointCloud3D FPS Bottleneck Triage`
  - 원인: `cmake-build-debug`에서 `OpenMP_CXX_FLAGS=NOTFOUND`. 결과: adapter와 range converter의 OMP pragma가 모두 비활성, pointcloud compact/fill 단일 스레드 실행.
  - 수정: AppleClang + Homebrew `libomp` 경로 자동 보정. 재configure 후 `GRAPHICSENGINE_HAS_OPENMP=1`, `-Xpreprocessor -fopenmp`, `/opt/homebrew/opt/libomp` 링크 확인.
  - 원인 후보: 기존 `BlazeProfile`은 adapter/queue/apply만 측정하고 실제 `m_renderWindow->Render()` 시간은 미측정. 결과: 낮은 표시 FPS가 GPU/VTK render인지 adapter인지 분리 불가.
  - 수정: `GRAPHICSENGINE_VTK_RENDER_PROFILE` gate 추가. 30 render마다 평균 render ms 출력.
  - 검증: `cmake -S . -B cmake-build-debug`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-27` `OpenMP Required Build`
  - 원인: OpenMP optional이면 환경 감지 실패 시 성능 경로가 조용히 단일 스레드로 퇴행. 결과: pointcloud compact/fill 성능 저하 원인 은폐.
  - 수정: `find_package(OpenMP REQUIRED COMPONENTS CXX)`로 필수화. `OpenMP::OpenMP_CXX`와 `GRAPHICSENGINE_HAS_OPENMP=1` 항상 적용.
  - git 반영 여부: 미반영.
- `2026-04-27` `PointCloud3D Render-Side Tuning`
  - 원인: render가 카메라/획득 제외 상태에서도 느림. 후보: VSync wait, MSAA cost, frame별 `vtkPolyData` MTime 갱신, point gaussian mapper overdraw.
  - 수정: `QSurfaceFormat` sample 0, swap interval 0. `vtkRenderWindow::SetMultiSamples(0)`.
  - 수정: `PointCloudRenderPath`에서 point/RGB layout이 같으면 `vtkPolyData`/points/scalars 재설정 생략, coordinate/color array만 교체 및 Modified.
  - 남은 후보: `vtkPointGaussianMapper`와 `vtkPolyDataMapper + Verts` render 비용 직접 비교. 포인트 손실/색상 손실 없이 mapper만 비교 필요.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-27` `PointCloud3D Far-View Color Fix`
  - 원인: `vtkPointGaussianMapper`/emissive splat overdraw가 far view에서 색상 누적을 만들고 포인트가 백색화됨.
  - 수정: `PointCloudRenderPath`를 `vtkPolyDataMapper + Verts` exact point path로 전환. 동일 point count에서는 `Verts` topology 재사용.
  - 결과: RGB direct scalar 유지, 포인트 손실 없음, far-view splat 백화 제거.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-28` `PointCloud3D Render Hot Path Follow-up`
  - 원인: exact point path 전환 후에도 `Verts`가 point별 cell N개로 구성되고, live frame마다 chrome/status 문자열 갱신이 GUI thread에서 render와 경쟁.
  - 수정: `Verts`를 single poly-vertex cell로 변경. VBO shift/scale, point sphere rendering 비활성화. VTK widget HiDPI framebuffer 1x 고정. live PointCloud3D hot frame의 toolbar/status 즉시 갱신 생략.
  - 결과: 포인트/RGB/point count 유지, topology/index overhead 감소, Retina/HiDPI pixel load 감소, GUI thread render 경쟁 감소.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-28` `Release Picker Red Marker`
  - 원인: 성능 기준으로 point inspection을 기본 off 처리해 picker 결과가 사라짐.
  - 수정: picker 기본 활성화. mouse move/hover pick 제거. left release에서만 pick 실행. picked point는 overlay renderer의 고정 pixel red marker로 표시.
  - 수정: live frame에서 pointId 재사용 금지. 기존 marker 좌표 주변 nearest point로 재추적하고 statusbar 좌표/RGB/scalar 갱신.
  - 결과: 실시간 렌더 hot path 비용 없음, release 시 point/RGB/scalar 정보 표시. camera 이동/drag 중 red marker 유지.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8`, `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-29` `Code / Docs Audit`
  - 전체 tracked source/doc 기준 구조 대조.
  - 확인: public API/backend split/source-display 분리/PointCloud3D exact point path/OpenMP required/live scene-state metadata/Blaze point-only fast path는 문서와 일치.
  - 불일치: old `docs/REPORT.md`, `Camera/README.md` integration 예시, interaction 중 apply defer 표현.
  - 정리: report/current focus/structure/development guide/Camera README를 현재 코드 기준으로 갱신.
  - 남은 결정: latest/drop 유지 vs pending-latest vs all-frames queue는 acquisition/dispatcher/renderer 책임 경계 확정 필요.
  - git 반영 여부: 미반영.
- `2026-04-29` `Toolbar Brand Stability`
  - 원인: `GRAPHICSENGINE / powered by Basler`가 toolbar 끝 fixed-width rich text라 3D action 증가 시 overflow되고 OS별 font metric 차이로 clipping 가능.
  - 수정: `GraphicsEngineChrome`에서 브랜드를 toolbar 우측 plain-label block으로 분리. fixed rich text 제거. 2D/3D backend 미변경.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 미반영.
