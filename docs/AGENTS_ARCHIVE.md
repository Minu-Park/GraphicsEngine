# GraphicsEngine Archive

## Purpose
- 압축 작업 이력.
- 현재 구현 판단은 `GRAPHICS_ENGINE_STRUCTURE.md` 우선.
- 이 문서는 기본 읽기 금지. 원인 추적이나 회귀 확인 때만 사용.

## Milestone Index
- `2026-04-16`: live stream 경로 정리. 2D image는 `setImage`, 3D는 scene payload 경로.
- `2026-04-17`: image/range/pointcloud validation, mode availability, Qt converter 보강.
- `2026-04-20`: graph/statistics/line profile 정리와 projection accumulator 최적화.
- `2026-04-21`: Range2D 표시 병목 후보 정리.
- `2026-04-22..26`: Surface3D topology cache, PointCloud3D buffer reuse, live dispatcher 정리.
- `2026-04-27`: hot path 최적화, OpenMP required, PointCloud3D live fast lane, exact point path 전환.
- `2026-04-28`: single Verts cell, HiDPI 1x, release picker red marker.
- `2026-04-29`: TIFF load mode, code/docs audit, toolbar brand stability, PCL PLY warning triage.
- `2026-04-30`: process doc split, Surface feature extraction plan, docs token-budget redesign.

## Current Facts Snapshot
- Public API: `setImage`, `setRangeFrame`, `setPointCloud`, `setSceneData` 유지.
- Source/display data 분리 유지.
- `RangeFrame -> Grayscale16 QImage` reusable buffer 유지.
- Surface3D는 `SurfaceRenderPath`에서 topology cache와 raw float update fast path 유지.
- PointCloud3D는 `vtkPolyDataMapper + single Verts cell + direct XYZ/RGB bind`.
- OpenMP는 필수 빌드 의존성.
- live PointCloud3D full buffer는 engine scene state에 보관하지 않음.
- current frame policy는 latest-frame 우선, interaction 중 renderer apply skip/drop 가능.

## Recent Work Log
- `2026-04-30` `Surface Render Path Split`
  - 원인: Surface3D VTK 객체/cache/build/update가 `VtkViewWidget` 내부에 남아 PointCloud3D와 render path 경계 불균형.
  - 수정: `SurfaceRenderPath` 신설. Surface/geometry polydata 소유권 분리. `VtkViewWidget`은 actor 전환/render/picking만 유지.
  - 범위: main/camera 변경 없음. public API 변경 없음.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 미반영.
- `2026-04-30` `Graphics Folder Split`
  - 원인: `src/graphics`에 data/2D/3D/pointcloud/plot widget 파일이 평면 배치되어 책임 구분 약함.
  - 수정: `data`, `image`, `vtk`, `vtk/pointcloud`, `plot` 하위 폴더로 파일 이동. include/CMake/구조 문서 갱신.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 미반영.
- `2026-04-30` `Analysis / Plot Rename`
  - 원인: `engine/graph`와 `graphics/graph`가 계산/표시 책임을 같은 graph 이름으로 표현.
  - 수정: engine 쪽은 `analysis`, graphics 쪽은 `plot`으로 분리. `AnalysisDataBuilder`, `AnalysisDialogManager`, `AnalysisTypes`, `PlotViewWidget`, `StatisticsTableWidget`로 rename.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 미반영.
- `2026-04-30` `Basler Logo DPR Sharpness`
  - 원인: toolbar logo를 1x pixmap으로 82x18 축소해 Retina 표시에서 재확대 가능.
  - 수정: logical scale 유지, device pixel ratio 기반 physical pixmap 생성.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 반영.
- `2026-04-30` `Basler Brand Swap`
  - 수정: toolbar legacy rich-text brand 제거, `BASLER_Logo.png` 비율 유지 표시로 대체.
  - 정리: legacy brand image qrc/files 제거.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 반영.
- `2026-04-29` `Code / Docs Audit`
  - 확인: public API/backend split/source-display 분리/PointCloud3D exact point path/OpenMP required/live scene-state metadata 일치.
  - 정리: report/current focus/structure/development guide 갱신.
  - 남은 결정: latest/drop 유지 vs pending-latest vs all-frames queue.
  - git 반영 여부: 미반영.
- `2026-04-29` `Toolbar Brand Stability`
  - 수정: toolbar 우측 plain-label brand block으로 분리. fixed rich text 제거.
  - 검증: `git diff --check`, `cmake --build cmake-build-debug --target GraphicsEngine -j 8`.
  - git 반영 여부: 미반영.
- `2026-04-29` `PCL PLY Header Warning Triage`
  - 확인: PCL organized PLY의 `range_grid` property 때문에 `vtkPLYReader` warning 발생. point vertex/RGB 로드는 가능.
  - 수정: 없음. 필요 시 PCL point-cloud 전용 loader 또는 header 정규화.
  - git 반영 여부: 미반영.
- `2026-04-30` `Surface Feature Extraction Plan`
  - 계획: `SurfaceRenderPath` 내부 모듈 추출, `SurfaceOptions`, scalar range 정책 분리.
  - git 반영 여부: 미반영.
- `2026-04-30` `Development Process Doc Split`
  - 수정: `docs/DEVELOPMENT_PROCESS.md` 신설, `AGENTS.md`는 참조 중심으로 축소.
  - git 반영 여부: 미반영.
- `2026-04-30` `Docs Token Budget Redesign`
  - 수정: 문서 source of truth를 4개로 재분배. `REPORT.md` 제거. archive 압축. `AGENTS.md` 자동 주입 토큰 축소.
  - 검증: `git diff --check`.
  - git 반영 여부: 미반영.
- `2026-04-30` `Code / Docs Exact Match Audit`
  - 확인: public API/routing/source-display split/live pointcloud state/PointCloudRenderPath/OpenMP/geometry async/picker 정책은 문서와 일치.
  - 수정: Surface3D finite/NaN hole 처리는 topology build 단계 조건이며 cache key가 아님을 명시. `PointCloudData::isValid()`는 size/RGB만 검증하고 finite는 adapter 책임임을 명시.
  - git 반영 여부: 미반영.
- `2026-04-30` `Subproject Documentation Boundary`
  - 수정: GraphicsEngine 문서의 외부 subproject 통합 언급 제거. 외부 subproject 문서/소스는 명시 요청 시에만 수정하도록 기록.
  - 수정: 외부 subproject README를 standalone module 문서로 재작성.
  - 검증: 문자열 검색, `git diff --check`.
  - git 반영 여부: 미반영.
