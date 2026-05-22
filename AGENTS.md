# GraphicsEngine Agent Guide

## Core
- 범용 멀티모달 시각화 엔진: image, range frame, point cloud, scene data.
- 센서 종속 코드는 adapter에 격리. adapter는 SDK raw -> neutral `RangeFrame`, engine은 표시 변환.
- 최우선은 실제 스트림 성능. 시각 완성도는 다음.
- `Camera`, `Gocator`, and `Resources` are sibling repos. Do not re-embed them in GraphicsEngine; integration wiring and shared assets belong to a host app.
- `Gocator`는 lifecycle baseline 구현됨. 남은 목표는 hardware 반복 검증과 edge-case hardening. (2026-05-20: UI/Discovery 개선 및 디자인 일관성 확보 완료)

## Hard Rules
1. 측정 원본 데이터와 표시 변환 데이터 분리.
2. `RangeFrame` organized 공통 모델 유지.
3. public API에 외부 라이브러리 타입 과노출 금지.
4. GUI는 네이티브 앱 스타일 유지. 대형 리디자인 금지.
5. 토폴로지 불변 스트림에서 VTK 재할당 금지.
6. 멀티스레딩 가능 구간은 적극 활용.
7. 책임 경계가 애매하면 수정 전 사용자와 협의.

## Docs
- 계획/current focus/프로세스: `docs/DEVELOPMENT_PROCESS.md`
- 구조/소유권/핫패스: `docs/GRAPHICS_ENGINE_STRUCTURE.md`
- 수정 체크리스트/빌드: `docs/DEVELOPMENT_GUIDE.md`
- 압축 이력: `docs/AGENTS_ARCHIVE.md`

필요한 문서의 관련 섹션만 읽기. archive는 이력 확인 때만 읽기.

## Work Loop
- 시작: `git status --short`, 관련 파일 `rg`, public API 영향 확인.
- 수정: 기존 backend/source-display/adapter 경계 유지.
- sibling project changes happen in their own repos. 완료 후 각 repo 상태를 따로 확인.
- Shared QSS/icons live in sibling `Resources`; this library must not own qrc/style files.
- 빌드: repo root `cmake-build-debug`, `cmake-build-release` 사용.
- 종료: 최소 검증 실행, 고신호 변경만 `docs/AGENTS_ARCHIVE.md`에 1줄 기록.
- 루트 `AGENTS.md`에는 장기 계획/로그 누적 금지.

## User Style
- 답변 매우 짧게.
- 존댓말 금지.
- 설명/추론 과정 출력 금지.
- 정확성 우선, 최소 토큰.
- 명사형 선호: `반영`, `확인`, `기록`, `수정중`.
- 종결은 `함`, `했음` 위주.
