# GraphicsEngine Development Process

## Purpose
- 개발 계획, current focus, 작업 프로세스의 source of truth.
- 루트 `AGENTS.md`는 자동 주입용 최소 규칙만 유지.
- 현재 구조는 `GRAPHICS_ENGINE_STRUCTURE.md`, 수정 체크리스트는 `DEVELOPMENT_GUIDE.md`, 압축 이력은 `AGENTS_ARCHIVE.md`.

## Documentation Architecture
- `AGENTS.md`: 불변 규칙, 문서 라우팅, 사용자 응답 스타일.
- `DEVELOPMENT_PROCESS.md`: 현재 focus, 결정 대기, feature 계획.
- `GRAPHICS_ENGINE_STRUCTURE.md`: 현재 코드 구조, 데이터 소유권, 핫패스.
- `DEVELOPMENT_GUIDE.md`: 작업별 체크리스트, 빌드/검증 명령.
- `AGENTS_ARCHIVE.md`: 압축 이력. 현재 구현 판단용으로 기본 읽기 금지.

## Current Focus
1. Gocator integration stabilization.
   - 완료: runtime/dock baseline, unused `GocatorLiveSource` 제거, discovery/connect/grab controls, dynamic REST parameter tree, Camera-style dock alignment, 비동기(QtConcurrent) 연결/검색/설정 및 트리 증분 갱신(updateFeatureValues).
   - 남음: SDK discovery failure 원인 분리, hardware 반복 검증, reconnect/unplug edge case 확인.
   - 결과: feature branch를 main으로 통합하고 이후 작업은 안정화/검증 단위로 진행.
2. Camera live lifecycle 검증.
   - 원인: open/close/event 등록이 worker thread로 이동.
   - 결과: connect/start/stop/close/app quit 반복에서 UI freeze/crash 재발 여부 확정.
3. geometry async loading status/cancel 정책.
   - 완료: `VtkViewBackend`가 loaded geometry kind 판정, stale result 폐기, `GraphicsEngine` 완료 결과 mode 갱신.
   - 남음: status text, cancel owner, 실패/취소 후 mode 유지.
   - 결과: chrome/status/cancel 경계 확정 후 구현.

## Deferred Focus
- frame admission/apply 측정: live 성능 저하 재현 또는 drop gate 검토 전까지 보류.
- Surface3D option UI: code-level `SurfaceRenderOptions` 적용 이후로 보류.
- sensor별 neutral raw adapter 확장: GoPxL/Gocator는 adapter-only 유지. runtime/UI는 side project. 다음 후보는 stereo ace/Heliotis.

## Process
- 시작 전 `git status --short`.
- `Camera`/`Gocator`는 side project로 취급하고 repo 상태와 upload 단위를 GraphicsEngine과 분리 확인.
- 관련 파일은 `rg`로 좁혀서 읽기.
- public API 변경 여부 먼저 판단.
- build/configure는 repo root `cmake-build-debug`, `cmake-build-release`에서 실행.
- 책임 경계가 불명확하면 수정 전 협의.
- 수정 후 `git diff --check`와 필요한 최소 빌드/검증 실행.
- 턴 종료 전 `AGENTS_ARCHIVE.md`에 고신호 변경만 1줄 기록.

## Planning Rules
- 계획은 이 문서에만 기록.
- 확정 정책과 후보 정책을 분리.
- backend 기능은 우선 내부 모듈/옵션 구조로 격리하고, 필요할 때만 public API 승격.
- 성능 관련 계획은 측정 지점과 회귀 방지 조건을 같이 적기.

## Decision Queue
- Branch direction: merge `feature/gocator-integration` back to `main`; treat the integrated Gocator path as stabilization baseline.
- Side project boundary: `Camera` and `Gocator` can be changed for integration fixes inside this workspace, but remain independent repositories for git upload.
- Gocator maturity: lifecycle/UI/discovery/async parameter sync baseline implemented; current hardware check has manual `192.168.1.10` reachability but SDK discovery failure, so discovery-path triage remains.
- Camera lifecycle: connect/start/stop/close 반복 검증 후 freeze 재발 시 `QCameraWidget` worker path와 GUI blocking invoke 경계부터 확인.
- geometry async UX: `VtkViewBackend` kind 판정/stale discard, `GraphicsEngine` mode 전환 경계 유지. 남은 chrome status/cancel affordance는 변경 전 확정.
- new sensor adapter: SDK raw는 adapter 내부, engine 입력은 `RangeFrame`/`GraphicsScene3D` 유지.
- frame admission/apply: 현재 보류. 필요 시 `cam->ready()` backpressure, adapter convert, GUI apply, VTK render 구간 분리 측정.
- non-interaction frame path: 불필요한 drop gate 추가 금지. 변경 전 측정 필요.
- Surface3D scalar range: code-level `SurfaceRenderOptions`로 `FrameAuto`/`FirstFrame`/`Fixed` 분리. UI는 보류.
- Surface3D style/invalid-gap 옵션: 내부 옵션부터. public API 승격은 보류.
