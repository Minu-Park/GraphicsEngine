# GraphicsEngine Project Guide

## 목적
- `GraphicsEngine`을 범용 멀티모달 시각화 엔진으로 개발한다.
- 입력은 `image`, `range frame`, `point cloud`, 향후 `scene data`를 공통 시그니처로 받는다.
- 지원 대상은 `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8` 등이며, 센서 종속 코드는 adapter 레이어로 분리한다.
- 가장 중요한 우선순위는 `실제 성능`이며, 시각적 완성도는 그 다음이다.

## 핵심 원칙
1. `2D fast path`를 항상 최우선으로 유지한다.
2. `2D backend`와 `3D backend`를 분리한다.
3. 측정용 원본 데이터와 표시용 변환 데이터를 분리한다.
4. `RangeFrame`을 organized 공통 데이터 모델로 유지한다.
5. 필요 이상으로 외부 라이브러리 타입을 public API에 노출하지 않는다.
6. GUI는 추후 대폭 정리하되, 현재는 네이티브 앱 스타일을 해치지 않는 방향으로만 수정한다.

## 현재 아키텍처
- `src/engine`
  - `GraphicsEngine`: 상위 public API와 backend orchestration 담당
  - `GraphicsEngineTypes`: `GraphicsDisplayMode`, `GraphicsChannel`, `GraphicsSceneData`, `PointCloudData`
  - `backends/ImageViewBackend`: 경량 `QGraphicsView` 기반 2D fast path
  - `backends/VtkViewBackend`: VTK 기반 3D path
- `src/graphics`
  - `GraphicsWidget`: VTK 기반 3D widget 및 공통 range/surface view 실험 코드
  - `ImageViewWidget`: 경량 2D 이미지 표시 전용 widget
- `resources`
  - 공용 아이콘셋, 앱 아이콘, 스타일시트 리소스

## 현재 상태
1. `GraphicsEngine` 상위 위젯 도입 완료
2. `setImage`, `setRangeFrame`, `setPointCloud`, `setSceneData` 시그니처 도입 완료
3. `ImageViewBackend`와 `VtkViewBackend`로 2D/3D backend 분리 시작
4. `RangeFrame -> Grayscale16 QImage` 2D 변환 버퍼 재사용 경로 도입
5. load file 경로가 `image / Gocator CSV / geometry file`로 분기되도록 확장
6. 전체 다크모드와 무관하게 2D 작업면은 흰색 유지
7. `GraphicsEngine` 단독 위젯 실행 경로와 공용 chrome 구조 정리 진행 중이다
8. 2D hover 기반 `좌표 / 색상 추출`은 아직 신뢰 가능한 상태로 완료되지 않았다

## 다음 우선순위
1. `setRangeFrame()` 2D fast path 추가 최적화
2. `GraphicsEngine` 내부 `Image2D backend` / `VTK backend` 분리 안정화
3. `Surface3D`와 `PointCloud3D`의 실제 backend 기능 확장
4. 센서별 adapter 추가
5. 2D `좌표 / 색상 추출` 동작 복구 및 hover 정보 검증
6. GUI 리디자인 및 네이티브 스타일 정돈

## 작업 로그 운영 규칙
- 매 작업 종료 시 `AGENTS.md`의 `작업 로그`에 한 줄 이상 기록한다.
- 최신 5~8개 항목은 상세하게 유지한다.
- 그보다 오래된 항목은 `압축 이력`으로 묶어서 2~4줄 수준으로 줄인다.
- 로그는 `날짜`, `주제`, `핵심 결과`, `다음 액션` 순으로 짧게 적는다.
- 구조 변경, public API 변경, 성능 관련 변경, git 반영 여부는 반드시 남긴다.

## 작업 로그
- `2026-04-16` `2D Hover Fix`
  - 2D 마우스 좌표가 상태바에 표시되지 않던 가시성 버그를 `GraphicsEngine`에서 수정하고, `ImageViewWidget`에 `m_lastHoverX/Y` 캐싱을 도입하여 중복 갱신을 방지하는 최적화를 수행했다. 또한 Qt 6 호환성을 위해 `event->position()` 기반 좌표 매핑으로 개선했다.
  - 다음: RangeFrame 실좌표(mm) 2D hover 표시 지원, 2D/3D UI 일관성 추가 보강
- `2026-04-16` `Basler UI Refresh`
  - 전역 `Style.qss`를 실제 앱 시작 경로에 연결하고, `GraphicsEngine` 툴바/상태바를 Basler 계열 블루와 차가운 뉴트럴 팔레트 기반의 command bar + telemetry strip 구조로 재정리했으며, 3D `Inspect Points`는 상시 활성 기본 동작으로 전환하고 빈 status 항목은 숨기도록 보정했다. 추가로 2D zoom status 갱신 신호와 3D picker tolerance/pick list를 보강했지만, 2D hover 기반 `좌표 / 색상 추출`은 아직 미완료로 유지
  - 다음: 2D `좌표 / 색상 추출` 복구, 2D/3D별 아이콘 세분화, 상태바 항목별 갱신 빈도 최적화, 실제 스크린샷 기준 미세 간격 조정, 향후 document/layer 기반 멀티뷰 구조 설계
- `2026-04-16` `Interaction Polish`
  - 2D `fit` 스케일을 직접 계산해 흰 여백을 줄이고, 2D 픽셀 hover 정보와 3D point inspection 토글/상태바 연동을 추가
  - 다음: 3D picking 정확도와 surface/point cloud별 표시 포맷, 2D pan/zoom UX 미세 조정
- `2026-04-16` `Structure Cleanup`
  - `MainWindow` 샘플 래퍼와 `src/mqit` 복사본을 제거하고, `GraphicsEngine` 단독 실행 + `ImageViewWidget` 경량 2D backend + 루트 `resources/` 구조로 정리
  - 다음: 공용 toolbar/statusbar의 3D 전용 액션 세분화와 2D dirty update/viewport 상태 고도화
- `2026-04-16` `Shared Chrome`
  - `GraphicsEngine`가 공용 `toolbar/statusbar`를 직접 소유하도록 재구성하고, 2D/3D 모드 전환 액션과 상태 요약을 동적으로 갱신하도록 연결
  - 다음: `Range2D/Surface3D/PointCloud3D`별 세부 툴셋과 상태 정보, 3D 전용 액션 확장
- `2026-04-16` `Git/Repo`
  - `GraphicsEngine` 저장소 초기화, `origin` 연결, `main` 브랜치 push 완료
  - 다음: 작업 단위별 commit/push 유지

## 압축 이력
- 초기 단계에서 `Qt + VTK` 프로젝트 skeleton, `RangeFrame`, 샘플 앱, VTK 기본 위젯을 구성했다.
- 이후 기존 2D 스택을 임시 포트했지만, 현재는 경량 2D 이미지 뷰로 다시 정리하는 방향으로 전환했다.
- `MQIT Port`, `Engine API`, `Backend Split` 단계에서 `GraphicsEngine` 상위 API와 2D/3D backend 분리의 기본 골격을 세웠다.
- `2D Fast Path`, `File Loading`, `Native Styling` 단계에서 `RangeFrame -> Grayscale16` 재사용 버퍼, 파일 타입별 로딩 분기, 네이티브 Qt 룩 복구 작업을 누적했다.
