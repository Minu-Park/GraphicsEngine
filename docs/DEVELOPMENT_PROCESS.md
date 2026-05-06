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
1. request-driven `GraphicsScene3D` adapter 경계 검증.
2. frame admission/drop 책임 경계와 interaction 예외 관리.
3. Surface3D scalar range 정책 분리.
4. geometry async loading status/cancel 정책.
5. sensor별 `GraphicsScene3D` adapter 추가.

## Active Plan Documents
- `SCENE3D_REFACTOR_PLAN.md`: current neutral 3D contract, request policy, boundary keywords.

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

## Decision Queue
- frame admission/drop: `cam->ready()` backpressure와 current context 기준. interaction 중 skip/drop은 성능상 허용.
- non-interaction frame path: 불필요한 drop gate 추가 금지. 변경 전 측정 필요.
- Surface3D scalar range: 현재 frame min/max auto. flicker/per-frame 비용 분리 필요.
- Surface3D style/invalid-gap 옵션: 내부 옵션부터. public API 승격은 보류.
- geometry async UX: loading status/cancel 정책 미연결.
