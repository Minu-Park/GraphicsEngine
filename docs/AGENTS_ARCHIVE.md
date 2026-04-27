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
- OpenMP는 선택 감지 시에만 사용.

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
