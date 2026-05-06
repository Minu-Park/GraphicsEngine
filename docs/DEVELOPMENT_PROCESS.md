# GraphicsEngine Development Process

## Purpose
- 개발 계획, current focus, 작업 프로세스의 source of truth.
- 루트 `AGENTS.md`는 자동 주입용 최소 규칙만 유지.
- 현재 구조는 `GRAPHICS_ENGINE_STRUCTURE.md`, 수정 체크리스트는 `DEVELOPMENT_GUIDE.md`, 과거 로그는 `AGENTS_ARCHIVE.md`.

## Documentation Architecture
- `AGENTS.md`: 불변 규칙, 문서 라우팅, 사용자 응답 스타일.
- `DEVELOPMENT_PROCESS.md`: 현재 focus, 결정 대기, feature 계획.
- `GRAPHICS_ENGINE_STRUCTURE.md`: 현재 코드 구조, 데이터 소유권, 핫패스.
- `DEVELOPMENT_GUIDE.md`: 작업별 체크리스트, 빌드/검증 명령.
- `AGENTS_ARCHIVE.md`: 압축 이력. 현재 구현 판단용으로 기본 읽기 금지.

## Current Focus
1. `GraphicsScene3D` neutral 3D input contract 정착.
2. `setScene3D(GraphicsScene3D&&)` 내부 mode routing 검증.
3. Surface3D scalar range 정책 분리.
4. geometry async loading status/cancel 정책.
5. adapter별 `GraphicsScene3D` 변환 추가.

## Active Plan Documents
- `SCENE3D_REFACTOR_PLAN.md`: neutral 3D scene API, adapter boundary, checklist.

## Process
- 시작 전 `git status --short`.
- 관련 파일은 `rg`로 좁혀서 읽기.
- public API 변경 여부 먼저 판단.
- 책임 경계가 불명확하면 수정 전 협의.
- 수정 후 `git diff --check`와 필요한 최소 빌드/검증 실행.
- 턴 종료 전 `AGENTS_ARCHIVE.md`에 public API/구조/성능/git 여부 중심으로 기록.

## Planning Rules
- 계획은 이 문서에만 기록.
- 확정 정책과 후보 정책을 분리.
- backend 기능은 우선 내부 모듈/옵션 구조로 격리하고, 필요할 때만 public API 승격.
- 성능 관련 계획은 측정 지점과 회귀 방지 조건을 같이 적기.

## Surface Feature Extraction Plan
1. 완료: `SurfaceRenderPath.{h,cpp}` 신설.
2. 완료: `VtkViewWidget`에서 surface VTK 객체/cache/build/update 책임 분리.
3. 내부 `SurfaceOptions` 도입. public API 확장은 보류.
4. scalar range: auto/fixed/manual/rolling 후보 분리.
5. style: solid/wireframe/edges/lighting 후보 분리.
6. invalid/gap: valid mask, finite check, max edge length 기준 분리.
7. 검증: topology 불변 스트림에서 VTK 재할당 없음, scalar flicker 제어, 원본/표시 데이터 분리 유지.
