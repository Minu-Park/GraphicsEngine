![img.png](img.png)# GraphicsEngine Project Guide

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
- `2026-04-17` `Mode Button Visual Tuning`
  - statusbar mode button의 기본 popup 화살표를 제거하고, 다른 status pill과 동일한 `12px` 라운드 외곽을 유지하도록 QSS를 보강했다. 배경은 아주 옅은 청회색 톤만 넣어 클릭 가능한 컨트롤이라는 신호만 남기고 과한 강조는 피했다.
  - 다음: 실제 화면에서 mode button 색이 너무 뜨거나 약하지 않은지 확인하고, 필요 시 border 대비만 한 단계 조정
- `2026-04-17` `Mode Button Semantics Fix`
  - statusbar mode selector를 `Mode` 라벨 + 별도 값 영역으로 나눈 구성을 되돌리고, 현재 상태를 포함한 단일 popup 버튼(`Mode: Image 2D`)으로 정리했다. 클릭 타깃과 상태 표시를 같은 컨트롤에 묶어 사용 의도와 실제 동작을 맞췄다.
  - 다음: 실제 화면에서 버튼 폭과 화살표 정렬이 상태바 높이 안에서 자연스러운지 확인하고 필요 시 QSS로 pill 폭만 미세 조정
- `2026-04-17` `Statusbar Mode Popup and FPS`
  - display mode 선택 액션을 상단 toolbar에서 제거하고, 좌측 하단 statusbar의 popup mode selector로 옮겼다. 동시에 zoom 표기는 `100.0%`처럼 값만 보이게 축약하고, 새 payload 유입 기준의 최근 1초 FPS 계산을 statusbar에 추가했다.
  - 다음: statusbar mode button의 QSS 가시성과 popup 위치를 실제 화면에서 확인하고, FPS가 정지 화면에서 너무 빨리 `0.0`으로 떨어지는지 사용감 기준으로 재조정
- `2026-04-17` `Engine Chrome Module Split`
  - `GraphicsEngine`에 섞여 있던 toolbar/statusbar/action 생성 코드를 `src/engine/chrome/GraphicsEngineChrome` 모듈로 분리했다. 엔진은 scene state와 backend 전환에 집중하고, chrome은 공용 액션 wiring과 summary/status 표현을 담당하도록 경계를 세웠다.
  - 다음: toolbar/statusbar 다음 단계로 file action, display mode policy, summary formatting도 presenter/controller 단위로 더 잘게 나눌지 검토하고, 2D hover/status 갱신 경로를 실제 UI에서 재확인
- `2026-04-16` `VTK Resize Freeze Analysis`
  - 2D/3D 전환 뒤 dock 리사이즈 중 멈춤 현상은 `GraphicsWidget`이 데이터 교체, 모드 변경, clear 때마다 즉시 `Render()`를 동기 호출하고, 동시에 hover point picking도 계속 수행하던 구조가 주원인 후보로 확인됐다. `QVTKOpenGLNativeWidget` resize 중에는 render와 pick이 겹치지 않도록 coalesced render와 resize 중 hover suspend를 넣어 과도한 호출을 줄였다.
  - 다음: 실제로 `image <-> ply` 전환과 dock 폭 드래그를 반복해 멈춤 재현이 사라졌는지 확인하고, 남아 있으면 camera grab callback과 backend 전환 타이밍 충돌까지 추가 분리
- `2026-04-16` `Legacy Library Removal and Architecture Handoff`
  - 저장소에 남아 있던 레거시 라이브러리 서브트리와 IDE VCS 매핑을 제거하고, 현재 `GraphicsEngine` 구조와 데이터 흐름을 작업용 상세 문서로 정리했다. 핵심 엔트리 포인트와 backend 전환 지점에는 후속 작업자가 바로 따라갈 수 있도록 코드 주석도 보강했다.
  - 다음: 구조 문서를 기준으로 2D hover 복구, 3D backend 확장, adapter 분리 작업을 순차 진행
- `2026-04-16` `Separator Visibility Boost`
  - `QMainWindow::separator`가 1px에서는 거의 보이지 않아 두께를 `2px`로 올리고 기본 색도 더 진하게 조정했다. hover 색도 같이 올려 도킹 경계가 실제로 눈에 들어오게 보강했다.
  - 다음: 여전히 안 보이면 native dock/separator 동작 특성을 다시 확인
- `2026-04-16` `Dock Separator Target Fix`
  - docked 상태에서 메인 윈도우와 dock 사이 경계는 `QDockWidget` border가 아니라 `QMainWindow::separator`라는 점을 기준으로 수정했다. `QDockWidget` border는 제거하고, separator 선 색만 더 선명하게 올려 실제 분리선이 보이도록 정리했다.
  - 다음: dock 분리감 조정은 `QDockWidget`이 아니라 `QMainWindow::separator` 기준으로 계속 수정
- `2026-04-16` `Dock Separator Lines`
  - `QDockWidget` 외곽 박스 대신 좌우 1px 분리선만 남기도록 수정했다. 상하 border는 제거하고 좌우 line만 유지해 main window와 dock 사이 경계만 보이게 정리했다.
  - 다음: 필요 시 좌우 선 색 대비만 추가 미세 조정
- `2026-04-16` `Tree Inset Padding Retry`
  - `QCameraWidget` tree의 상단 라운드 bleed를 더 줄이기 위해 `QTreeWidget` 자체에 `padding: 3px` inset을 주고, header section의 top padding도 1px 늘렸다. 코드 clipping 없이 QSS 안에서 가능한 완화 폭을 한 단계 더 올린 조정이다.
  - 다음: 상단 corner bleed가 충분히 줄지 않으면 QSS만으로는 중단하고 viewport 코드 처리로 전환
- `2026-04-16` `Tree Header Transparency Test`
  - `QCameraWidget` tree header section 배경을 흰색에서 `transparent`로 바꿨다. 상단 라운드 모서리에서 header 채움색이 직접 드러나던 부분을 줄이기 위한 QSS 수준의 완화책이다.
  - 다음: 실제 화면에서 상단 corner bleed가 줄어드는지 확인
- `2026-04-16` `Tree White Surface Pass`
  - `QCameraWidget`의 tree header와 item 영역 배경을 전부 흰색으로 통일했다. alternating/selected/hover 배경도 흰색으로 정리해 회색 또는 연한 강조색이 튀지 않게 만들고, header 경계선만 아주 약하게 남겼다.
  - 다음: 필요 시 tree item hover는 배경 대신 텍스트/아이콘 수준으로만 약하게 피드백
- `2026-04-16` `Statusbar Rule Consolidation`
  - `QCameraWidget QStatusBar` 전용 규칙을 제거하고, 상태바와 내부 pill 라벨은 전부 전역 `QStatusBar` 규칙만 타도록 정리했다. 같은 역할을 하는 타입별 중복 셀렉터를 없애서 GraphicsEngine과 dock statusbar가 서로 다른 스타일 경로를 타지 않게 만들었다.
  - 다음: statusbar 관련 미세 조정은 전역 `QStatusBar` 규칙 한 군데에서만 수행
- `2026-04-16` `Statusbar Padding Unify`
  - `GraphicsEngine` statusbar와 dock 쪽 statusbar의 크기가 미묘하게 다르던 원인은 서로 다른 QSS padding 값이었다. 둘 다 `min-height: 28px`였지만 `QCameraWidget QStatusBar`는 `3px 6px`, 전역/engine statusbar는 `2px 4px`라 보이는 높이가 달랐고, 이번에 공통 `3px 6px`로 통일했다.
  - 다음: statusbar 관련 차이는 우선 QSS 값 차이부터 확인
- `2026-04-16` `QSS-Owned Statusbar Sizing`
  - `GraphicsEngine`와 `QCameraWidget`의 `QStatusBar::setFixedHeight(...)`를 제거해 상태바 높이를 코드에서 강제하지 않도록 정리했다. 대신 전역 `QStatusBar`와 `QCameraWidget QStatusBar`, `QStatusBar#EngineStatusBar`의 `min-height/padding`만 QSS에 남겨 스타일 옵션만으로 높이가 결정되게 바꿨다.
  - 다음: 이후 statusbar 높이 조정은 QSS에서만 수행
- `2026-04-16` `Global Statusbar Padding`
  - 전역 `QStatusBar` 높이를 키우는 방향으로 정리했다. `GraphicsEngine`와 `QCameraWidget` 모두 고정 높이를 `28px`로 올리고, 공통 status pill 라벨도 `min-height: 22px`와 조금 더 큰 반경/패딩으로 맞춰 위아래 표시가 답답하지 않게 조정했다.
  - 다음: 실제 화면에서 일반 statusbar와 engine statusbar의 내부 상하 여백이 충분한지 확인
- `2026-04-16` `QCameraWidget Default Styling`
  - `QCameraWidget`의 `setObjectName("CameraPanel")`를 제거하고, 기존 `QWidget#CameraPanel` 기반 QSS를 `QCameraWidget` 타입 셀렉터로 옮겼다. 이후 카메라 위젯 스타일은 기본 셋업으로 붙고, `#...` 오브젝트 셀렉터는 추후 별도 용도로 비워 두었다.
  - 다음: 필요 시 타입 기본 스타일 위에 개별 objectName 오버라이드만 추가
- `2026-04-16` `Tree Branch Asset Remap`
  - tree branch 아이콘을 사용자 지정 기준에 맞춰 닫힘은 `icons8-arrow-12`, 열림은 `icons8-expand-arrow-12`로 다시 매핑했고, branch hover/selected는 투명 처리했다.
  - 다음: 실제 화면에서 branch icon 방향과 hover 제거가 의도대로 보이는지 확인
- `2026-04-16` `Tree Cell Spacing Alignment`
  - feature tree value row 높이에서 추가로 주던 `+4px`를 제거하고, tree 내부 `QCheckBox`/`QRadioButton`의 좌우 padding을 `0`으로 덮어써 baseline과 시작점을 맞췄다.
  - 다음: 실제 화면에서 tree 내부 combo/lineedit/checkbox 정렬 재확인
- `2026-04-16` `Tree Row Height Root Cause Fix`
  - feature tree의 `setUniformRowHeights(true)`와 `setSizeHint(22)`가 QSS보다 우선해 row를 잘라내던 문제를 정리하고, 각 value row를 실제 widget `sizeHint()` 기준으로 잡도록 바꿨다.
  - 다음: tree row 미세 조정은 widget sizeHint와 충돌하지 않는 범위에서만 진행
- `2026-04-16` `Grab Log Removal`
  - `src/main.cpp`에 넣어두었던 2D grab 진단용 `syslog` 출력과 null QImage 경고를 제거해, 정상 동작 확인 이후에는 카메라 스트림이 조용하게 흘러가도록 되돌렸다.
  - 다음: 필요 시 별도의 조건부 디버그 스위치가 아닌 이상, 운영 경로에는 grab 로그를 넣지 않기

## 압축 이력
- `2026-04-16` `Camera Bring-Up and Dispatch`
  - `QCameraWidget` 도크 연결, grab callback wire-up, 2D/3D dispatch 분기, main 자동 open/grab, 2D 전용 단순화, 운영 grab 로그 제거까지 카메라 스트림 경로를 단계적으로 정리했다.
  - 결과적으로 2D 카메라는 `GraphicsEngine::setImage()` 경로로 직접 들어가고, 3D 데이터는 별도 콜백으로 분기되는 구조로 안정화했다.
- `2026-04-16` `Engine Chrome and Interaction`
  - shared chrome 도입, 구조 정리, 2D hover 가시성 복구, interaction polish, Basler 스타일 기반 공용 toolbar/statusbar 정리까지 엔진 공통 UI와 상호작용 레이어를 다듬었다.
  - 이후 세부 시각 조정은 QSS와 소규모 코드 보정으로 이어지는 상태다.
- `2026-04-16` `Tree Styling Iteration`
  - branch 아이콘 방향/hover, tree row 높이, embedded widget spacing, checkbox 시작점, rounded edge 완화를 여러 차례 조정했다.
  - 중간에 QSS와 `setSizeHint(22)` 충돌, 과한 row/embedded widget height, branch 자산 오매핑이 있었고 최종적으로는 `widget sizeHint` 기준 row height와 단순한 branch asset remap으로 정리했다.
- `2026-04-16` `Widget Baseline and Statusbar Iteration`
  - combo/spin/lineedit/pushbutton 기준선, checkbox hover, feature/value column drag/stretch, statusbar pill 형태와 높이를 반복 조정했다.
  - 결과적으로 전역 입력 위젯은 `22px` 축으로 맞추고, statusbar는 공통 chrome로 유지하되 padding/height 튜닝만 남긴 상태다.
- 초기 단계에서 `Qt + VTK` 프로젝트 skeleton, `RangeFrame`, 샘플 앱, VTK 기본 위젯을 구성했다.
- 이후 기존 2D 스택을 임시 포트했지만, 현재는 경량 2D 이미지 뷰로 다시 정리하는 방향으로 전환했다.
- `Engine API`, `Backend Split` 단계에서 `GraphicsEngine` 상위 API와 2D/3D backend 분리의 기본 골격을 세웠다.
- `2D Fast Path`, `File Loading`, `Native Styling` 단계에서 `RangeFrame -> Grayscale16` 재사용 버퍼, 파일 타입별 로딩 분기, 네이티브 Qt 룩 복구 작업을 누적했다.
