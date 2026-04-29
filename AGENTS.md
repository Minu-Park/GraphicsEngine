# GraphicsEngine Agent Guide

## Mission
- `GraphicsEngine` = 범용 멀티모달 시각화 엔진.
- 입력: `image`, `range frame`, `point cloud`, 향후 `scene data`.
- 센서 종속 코드는 adapter로 격리.
- 최우선: 실제 성능. 시각 완성도는 다음.

## Hard Rules
1. 측정 원본 데이터와 표시 변환 데이터 분리.
2. `RangeFrame` organized 공통 모델 유지.
3. public API에 외부 라이브러리 타입 과노출 금지.
4. GUI는 네이티브 앱 스타일 유지. 대형 리디자인 금지.
5. 실시간 스트림 기준 최적화 유지. 토폴로지 불변 시 VTK 재할당 없이 내부 데이터만 갱신.
6. 멀티스레딩 가능 구간은 적극 활용.
7. 책임 경계가 애매하면 수정 전 사용자와 협의.

## Current Map
- `src/engine/GraphicsEngine`: public API, scene state, backend orchestration
- `src/engine/backends/ImageViewBackend`: 2D path
- `src/engine/backends/VtkViewBackend`: 3D path
- `src/engine/chrome/GraphicsEngineChrome`: toolbar/statusbar/actions
- `src/engine/graph/*`: graph build / dialog ownership
- `src/graphics/ImageViewWidget`: 2D view + overlay interaction
- `src/graphics/VtkViewWidget`: VTK 3D view
- `docs/GRAPHICS_ENGINE_STRUCTURE.md`: 구조/호출 흐름/성능 메모
- `docs/DEVELOPMENT_GUIDE.md`: 수정 체크리스트

## Current State
- `setImage`, `setRangeFrame`, `setPointCloud`, `setSceneData` API 유지.
- 2D/3D backend 분리 적용중.
- `ImageDisplayTransform`으로 source/display image 분리 유지.
- `Range2D`, `Surface3D`, `PointCloud3D` fast path와 cache 경로 존재.
- graph dialog ownership은 `GraphDialogManager` 유지.
- 상세 상태와 과거 변경 이력은 `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/AGENTS_ARCHIVE.md` 참조.

## Current Focus
1. 2D image stream `QPixmap::fromImage()` 비용 측정.
2. blaze adapter `PointCloudData`/RGB vector pool 검토.
3. live frame policy 정리: 현재 latest-frame + interaction 중 renderer skip/drop.
4. Surface3D scalar range 갱신 정책 분리.
5. geometry async loading status/cancel 정책.
6. `Surface3D`, `PointCloud3D` backend 기능 확장.

## Read-On-Demand
- 구조 상세: `docs/GRAPHICS_ENGINE_STRUCTURE.md`
- 개발 가이드: `docs/DEVELOPMENT_GUIDE.md`
- 작업 이력: `docs/AGENTS_ARCHIVE.md`

## Log Policy
- 매 턴 종료 시 작업 로그는 `docs/AGENTS_ARCHIVE.md`에 기록.
- 루트 `AGENTS.md`에는 장기 로그 누적 금지.
- archive에는 public API/구조/성능/git 반영 여부 중심 기록.

## User Style
- 답변 매우 짧게.
- 존댓말 금지.
- 설명/추론 과정 출력 금지.
- 정확성 우선, 최소 토큰.
- 명사형 선호: `반영`, `확인`, `기록`, `수정중`.
- 종결은 `함`, `했음` 위주.
