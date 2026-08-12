# GraphicsEngine Development Process

## Purpose
- 개발 계획, current focus, 작업 프로세스의 source of truth.
- 루트 `AGENTS.md`는 자동 주입용 최소 규칙만 유지.
- 현재 구조는 `GRAPHICS_ENGINE_STRUCTURE.md`, 수정 체크리스트는 `DEVELOPMENT_GUIDE.md`가 소유한다.

## Documentation Architecture
- `AGENTS.md`: 불변 규칙, 문서 라우팅, 사용자 응답 스타일.
- `DEVELOPMENT_PROCESS.md`: 현재 focus, 결정 대기, feature 계획.
- `GRAPHICS_ENGINE_STRUCTURE.md`: 현재 코드 구조, 데이터 소유권, 핫패스.
- `DEVELOPMENT_GUIDE.md`: 작업별 체크리스트, 빌드/검증 명령.

## Current Focus
1. Library boundary stabilization.
   - Done: `GraphicsEngine` builds as a library target, embedded `Camera`/`Gocator` gitlinks are removed, and device runtime/UI wiring is no longer part of this repo.
   - Remaining: host application wiring policy, install/export packaging if external consumers need `find_package(GraphicsEngine)`.
   - Result: this repo owns neutral visualization only; sibling repos own device runtime and UI.
2. geometry async loading status/cancel 정책.
   - 완료: `VtkViewBackend`가 loaded geometry kind 판정, stale result 폐기, `GraphicsEngine` 완료 결과 mode 갱신.
   - 남음: status text, cancel owner, 실패/취소 후 mode 유지.
   - 결과: chrome/status/cancel 경계 확정 후 구현.
3. Stereo color Scene3D contract.
   - Done: optional color image, registration metadata, and organized `RangeFrame::rgb` are available without retaining live point-cloud buffers.
   - Remaining: live Stereo mini/Stereo ace hardware verification and any channel-selection UX required by the host.
   - Result: color camera adapters can preserve RGB input and geometry-associated point colors through the neutral API.

## Deferred Focus
- frame admission/apply 측정: live 성능 저하 재현 또는 drop gate 검토 전까지 보류.
- Surface3D/PointCloud3D/Range2D option UI: connected through the toolbar Settings action and a right-side `GraphicsSettingsPanel` beside the view/analysis splitter. Every control applies directly; there is no modal dialog or OK/Apply/Cancel staging. Display owns one shared color/Rainbow policy, while Surface and Point Cloud tabs retain only their rendering-specific controls; Range2D channel selection remains in the View menu.
- sensor별 neutral raw adapter 확장: GoPxL/Gocator는 adapter-only 유지. runtime/UI는 sibling project. 다음 후보는 stereo ace/Heliotis.

## Process
- 시작 전 `git status --short`.
- `Camera`/`Gocator`는 sibling repo로 취급하고 repo 상태와 upload 단위를 GraphicsEngine과 분리 확인.
- 관련 파일은 `rg`로 좁혀서 읽기.
- public API 변경 여부 먼저 판단.
- build/configure는 repo root `cmake-build-debug`, `cmake-build-release`에서 실행.
- 책임 경계가 불명확하면 수정 전 협의.
- 수정 후 `git diff --check`와 필요한 최소 빌드/검증 실행.
- 현재 계약 변경은 `GRAPHICS_ENGINE_STRUCTURE.md`, 활성 계획 변경은 이 문서에만 기록.

## Planning Rules
- 계획은 이 문서에만 기록.
- 확정 정책과 후보 정책을 분리.
- backend 기능은 우선 내부 모듈/옵션 구조로 격리하고, 필요할 때만 public API 승격.
- 성능 관련 계획은 측정 지점과 회귀 방지 조건을 같이 적기.

## Decision Queue
- Library packaging: add install/export config only when a real external consumer needs package discovery.
- Sibling project boundary: `Camera` and `Gocator` are changed only in their own repositories. GraphicsEngine receives neutral data through public setters/adapters.
- Gocator maturity: lifecycle/UI/discovery/async parameter sync belongs to the sibling `Gocator` repo; this repo keeps only neutral file/GDP adapters.
- Camera lifecycle: live lifecycle 검증은 sibling `Camera` repo 또는 host app에서 수행.
- geometry async UX: `VtkViewBackend` kind 판정/stale discard, `GraphicsEngine` mode 전환 경계 유지. 남은 chrome status/cancel affordance는 변경 전 확정.
- new sensor adapter: SDK raw는 adapter 내부, engine 입력은 `RangeFrame`/`GraphicsScene3D` 유지.
- frame admission/apply: 현재 보류. 필요 시 `cam->ready()` backpressure, adapter convert, GUI apply, VTK render 구간 분리 측정.
- non-interaction frame path: 불필요한 drop gate 추가 금지. 변경 전 측정 필요.
- Surface3D scalar range: `FrameAuto`/`FirstFrame`/`Fixed` are editable in Settings, and frames without RGB/intensity/scalar data follow the explicit fallback policy.
- Surface3D style/invalid-gap 옵션: 내부 옵션부터. public API 승격은 보류.
