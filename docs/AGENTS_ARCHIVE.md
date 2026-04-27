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

## 사용자 선호
- 답변은 매우 짧고 간결하게 유지한다.
- 존댓말은 쓰지 않는다.
- 내용은 빼지 말고 최대한 압축해서 전달한다.
- 종결 표현도 가능한 한 더 줄인다. `한다`보다 `함`, `했다`보다 `했음`처럼 축약 위주로 쓴다.
- 필요하면 문장 대신 `반영`, `확인`, `기록`, `수정중` 같은 명사형 단답만 사용한다.
- 불필요한 설명, 추론 과정 출력은 금지하고 정확성 우선으로 최소 토큰만 사용한다.

## 작업 로그
- `2026-04-17` `Review Fix Pass`
  - 코드 리뷰 후 invalid payload 판정 불일치, `PointCloudData` 버퍼 크기 검증 부재, `PointCloud3D` fallback 표시 혼선, surface scalar range/world Z 불일치를 수정했다. `PointCloudData::isValid()`를 추가하고 engine mode availability를 유효 payload 기준으로 통일했으며, VTK point cloud 입력도 invalid면 clear로 방어했다. `cmake-build-debug` 빌드는 통과했고 git 반영은 하지 않았다.
  - 다음: 실제 invalid/empty point cloud, invalid range, zScale/zOffset 있는 surface 샘플로 UI 모드 버튼과 색상 range 확인
- `2026-04-17` `Minimal Response Hardening`
  - 사용자 응답 규칙에 `불필요한 설명 금지`, `추론 과정 출력 금지`, `정확성 우선`, `최소 토큰`을 명시해 이후 답변 기준을 더 좁혔다. 코드 요청 시 코드만 출력하는 방향도 같은 선호로 유지한다. git 반영은 하지 않았다.
  - 다음: 이후 모든 진행 업데이트와 최종 응답에서 같은 초압축 규칙을 계속 유지
- `2026-04-17` `GraphicsEngine Risk Review`
  - `GraphicsEngine`, `ImageViewBackend`, `ImageViewWidget`, `VtkViewBackend`, `GraphicsWidget`를 기준으로 정적 리뷰와 빌드 확인을 수행했다. 주요 리스크는 `setSceneData`/mode availability의 invalid payload 판정 불일치, 2D fast path 갱신 시 stale hover 유지, `PointCloudData` 입력 검증 부재에 따른 out-of-bounds 가능성, surface scalar range와 world Z 스케일 불일치로 정리했다. `cmake-build-debug` 전체 빌드는 통과했고 코드 수정이나 git 반영은 하지 않았다.
  - 다음: 상기 4개 우선 이슈부터 재현 케이스를 붙여 순차 수정하고, 이후 `intensityImage/confidenceImage` API 의미와 load failure 시 scene clear 정책을 확정
- `2026-04-17` `Noun-Only Reply Preference`
  - 사용자 응답 선호를 다시 압축했다. 필요 시 완전한 문장 없이 `반영`, `확인`, `기록` 같은 명사형 단답만 사용하도록 기준을 추가했다.
  - 다음: 이후 진행 업데이트와 최종 응답에도 같은 단답 스타일 계속 적용
- `2026-04-17` `Response Style Compression Preference`
  - 사용자 응답 선호를 더 압축된 문체로 갱신했다. 이후 답변은 지금보다 더 짧게, 종결도 `함`/`했음` 중심으로 유지한다.
  - 다음: 이후 모든 작업 응답과 요약에 같은 축약 스타일을 일관 적용
- `2026-04-17` `QtConverter Pixel Format Expansion`
  - `Camera/Utility/Qt/QtConverter.h`에서 direct raw copy와 `Pylon::CImageFormatConverter` 경유 변환을 분리했다. `Mono10/12/packed`는 `Grayscale16`, `Mono1/2/4 packed`는 `Grayscale8`, Bayer/RGB/BGR/RGBA/BGRA/YUV/planar/bi-color 계열은 `BGRA8packed -> QImage`로 우선 변환되게 넓혔다.
  - 매핑에 없는 포맷도 마지막에 `BGRA8 -> Mono16 -> Mono8` 순의 best-effort fallback을 추가해 가능한 한 많은 센서 포맷이 바로 보이게 했다. public API/engine backend는 건드리지 않았고 `cmake-build-debug` 빌드는 다시 통과했다.
  - 다음: 실제 Basler 카메라에서 `Mono12p`, Bayer 10/12bit, YUV 계열 입력이 들어올 때 명암 스케일과 채널 순서가 기대대로 보이는지 확인
- `2026-04-17` `Manual View Edge Epsilon Clamp`
  - 우측/하단 끝에서 남는 소폭 여백은 `sceneRect` 우하단 경계의 스크롤 반올림 영향 가능성이 커서, `ImageViewWidget` scene rect에 우하단 방향 `0.01` epsilon clamp를 넣어 scroll range가 경계를 살짝 넘지 않게 보정했다.
  - `cmake-build-debug` 빌드는 다시 통과했다.
  - 다음: 실제 우하단 끝에서 여백이 사라졌는지 확인하고, 여전히 남으면 `QAbstractScrollArea` viewport/corner spacing 쪽을 점검
- `2026-04-17` `Manual View Edge Margin Follow-Up`
  - 우하단 여백이 여전히 3~4px 남는 쪽은 `QGraphicsView` 기본 center alignment 영향 가능성이 커서 `ImageViewWidget` view 정렬을 `AlignLeft | AlignTop`으로 바꾸고, scene rect도 pixmap `boundingRect()` 대신 정수 `pixmap().rect()` 기준으로 더 타이트하게 맞췄다.
  - 빌드는 `cmake-build-debug`에서 다시 통과했다.
  - 다음: 실제 수동 pan에서 우하단 끝 여백이 충분히 줄었는지 보고, 남으면 scroll range 계산을 건드리지 않고 `centerOn` 호출 시점만 추가 점검
- `2026-04-17` `Manual View Edge Margin Trim`
  - `Fit`가 아닐 때 우하단 끝에서 이미지 바깥 1줄 정도 더 보이던 현상은 `QGraphicsView`의 antialiasing 보정 여유와 scene rect 경계 영향 가능성이 커서, `ImageViewWidget`에 `DontAdjustForAntialiasing` 최적화 플래그를 켜고 scene rect도 pixmap bounding rect 기준으로 맞췄다.
  - 코드 복잡도를 늘리지 않기 위해 pan/scroll 로직은 건드리지 않고 view 설정만 최소 조정했다.
  - 다음: 실제 수동 pan 상태에서 우하단 끝 여백이 스크롤바 영역 수준으로 줄었는지 확인하고, 여전히 남으면 alignment 또는 scene rect를 반픽셀 단위로만 추가 보정
- `2026-04-17` `ImageViewWidget Header Build Fix`
  - `ImageViewWidget.h` 수정 중 `private:`가 빠지면서 helper 메서드들이 `signals:` 섹션으로 들어가 `moc`/컴파일 단계에서 깨지는 빌드 에러가 생겼다. 접근 지정자를 복구해 선언 구성을 정상화했다.
  - 다음: 실제 빌드 환경에서 다시 한 번 컴파일해 헤더 선언 불일치가 더 없는지 확인
- `2026-04-17` `Streaming Pan Drift Fix`
  - 첫 pan 유지 보정 이후 스트림 중 viewport가 서서히 좌측으로 밀리던 원인은 manual 모드에서도 매 프레임 center/transform을 다시 적용하면서 `centerOn(...)` 반올림 오차가 누적된 데 있었다. 동일 해상도 스트림에서는 viewport를 전혀 재적용하지 않고 기존 scroll 상태를 그대로 유지하도록 `ImageViewWidget::setImage()` 경로를 수정했다.
  - fit 모드이거나 입력 이미지 해상도가 실제로 바뀔 때만 transform을 다시 적용한다.
  - 다음: 실제 라이브 스트림에서 pan 후 수십 프레임 이상 지나도 drift가 없는지, 해상도 변경 시에는 한 번만 정상 재정렬되는지 확인
- `2026-04-17` `Streaming Pan Hold Fix`
  - 이미지 스트림 중 viewport를 옮겨도 제자리로 돌아가던 원인은 `ImageViewWidget::setImage()`가 새 프레임마다 `applyViewTransform()`를 호출하고, manual zoom 상태에서도 항상 `centerOn(m_pixmapItem)`로 재중심화하던 구조였다. 프레임 교체 직전 viewport scene center를 저장하고, manual 모드에서는 transform 재적용 후 그 center로 복원하도록 바꿔 live update 중 pan이 유지되게 했다.
  - 수정은 `src/graphics/ImageViewWidget` 내부에만 한정했고, backend/public API는 건드리지 않았다.
  - 다음: 실제 카메라/파일 스트림에서 pan 후 연속 frame update 동안 위치가 고정 유지되는지, fit 모드 전환과 reset zoom 동작이 부작용 없이 남아있는지 확인
- `2026-04-17` `Fit Mode Default-Off for Live Camera`
  - 라이브 카메라 프레임 유입 시 `GraphicsEngine` 2D 뷰가 매 프레임 `Fit`으로 되돌아가던 원인은 기본 `GraphicsDisplayOptions.fitOnUpdate = true`였다. 기본값을 `false`로 바꾸고 `ImageViewWidget`의 초기 `Fit` 액션/내부 상태도 함께 `off`로 맞춰 시작 시점부터 수동 줌 기준으로 동작하게 정리했다.
  - public display option 기본값이 바뀌었으므로 이후 명시적으로 auto-fit이 필요한 호출부만 `fitOnUpdate = true`를 직접 넘기도록 사용 기준이 바뀌었다.
  - 다음: 실제 카메라 live view에서 시작 직후 `Fit` 버튼이 비활성 상태로 보이는지, 수동 zoom 후 새 프레임이 들어와도 fit으로 복귀하지 않는지 확인
- `2026-04-17` `Statusbar Empty-State and FPS Throttle`
  - `GraphicsEngine` statusbar가 실제 payload가 없을 때 `No 2D frame` / `No 3D frame` / `FPS 0.0` 같은 placeholder pill을 띄우지 않도록 정리했다. 현재 표시 모드에 데이터가 있을 때만 summary, pointer, zoom, FPS가 보이게 했고, clear 시 stale pointer/FPS state도 같이 비운다.
  - FPS 표시는 최근 1초 샘플 창은 유지하되 문자열 재계산과 statusbar 자동 refresh를 `500ms` 주기로 제한해 초당 약 2회만 변하게 조정했다.
  - 다음: 실제 스트리밍 입력에서 FPS pill이 기대한 cadence로만 바뀌는지, 정지 후 자연스럽게 사라지는지 UI에서 확인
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
- `2026-04-17` `Archive Log Policy`
  - `AGENTS.md`에는 로그 본문을 남기지 않고, 매 턴 종료 로그는 `docs/AGENTS_ARCHIVE.md`에서 관리하도록 정책을 수정했다.
  - 다음: 작업 종료 시 archive에 public API/구조/성능/git 반영 여부 중심으로 기록

## 압축 이력
- `2026-04-21` `Graph Dialog Manager Split`
  - `GraphDialogManager`를 추가해 Histogram/LineProfile/ProjectionProfile/StatisticsBar dialog 생성, 재사용, 닫기 책임을 `GraphicsEngine`에서 분리했다.
  - `GraphicsEngine`은 현재 2D mode/source image 검증과 `GraphDataBuilder` 호출만 유지하고, line profile 좌표 편집 signal만 manager에서 받아 overlay를 갱신한다.
  - `AGENTS.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/DEVELOPMENT_GUIDE.md`에 graph builder/dialog manager 구조와 source image sampling 규칙을 반영했다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Graph Source Image Sampling Fix`
  - Histogram/LineProfile/ProjectionProfile/StatisticsBar 요청이 현재 display color view를 넘기지 않게 수정했다.
  - 그래프 샘플링은 `ImageViewBackend::graphImage()`의 원본 source image와 기본 Source view 기준으로 처리된다.
  - LineProfile graph 좌표 편집 재계산도 display view가 아닌 원본 기준으로 맞췄다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Graph Structure Review`
  - 구조 점검 결과 2D/3D backend 분리는 유지되지만, graph dialog ownership이 `GraphicsEngine`에 추가되어 상위 engine이 다시 비대해지는 위험을 확인했다.
  - `ImageViewWidget`은 image display 역할에 graph context menu와 line profile drawing state가 섞여, 원래 경량 2D view 책임보다 커진 상태다.
  - 권장 다음: graph/dialog controller 또는 2D analysis controller로 분리하고, ImageViewWidget은 overlay/interaction primitive만 남기기.
- `2026-04-20` `GraphView Proposal`
  - `GraphicsEngine::GraphView` 추가 방향을 검토했다. 기존 `GraphicsSceneTypes`/`GraphicsData` 경계에 graph 공통 포맷을 두고, line profile과 histogram을 같은 `GraphData` 계열로 통합하는 제안으로 정리했다.
  - Gocator line profile 재사용까지 고려해 요청 struct 세분화는 줄이고, `GraphData` + `GraphRequest` + 채널/ROI 조합 중심의 범용 구조로 좁히는 방향을 추가 검토했다.
  - mono 8/12/16, color plane, range channel을 모두 수용하기 위해 `GraphChannel`을 enum 대신 source path/format metadata 기반 descriptor로 두는 방향을 제안했다.
  - 2D image graph는 별도 channel descriptor 없이 `QImage` 자체를 입력으로 받고, color/mono 해석은 `QImage::format()`과 기존 `ImageColorView` 기반으로 단순 처리하는 방향으로 다시 축소했다.
  - `GraphMode` 확장 후보를 enum에 저장했다: LineProfile, Histogram, ProjectionProfile, TimeSeries, Scatter, Spectrum, StatisticsBar.
  - 1차 구현으로 2D `QImage` 기반 LineProfile/Histogram/ProjectionProfile/StatisticsBar builder, `GraphViewWidget`, `StatisticViewWidget`, ImageView 우클릭 메뉴, LineProfile click-to-click draw flow를 추가했다.
  - `GraphViewWidget`에 mouse hover tracking을 추가했다. plot 위에서 가장 가까운 x 샘플을 찾고, crosshair/marker와 전체 series 값을 tooltip으로 표시한다.
  - Histogram mono 계열이 display 8bit window 값처럼 보일 수 있던 경로를 정리했다. `GraphDataBuilder`의 mono sampling에서 `monoWindowBits/monoShift` 적용을 제거해 source `QImage` raw 값을 그대로 사용하고, Histogram/Statistics 통계도 histogram count가 아니라 원본 sample 값 기준으로 계산하게 수정했다.
  - LineProfile X축을 샘플 순번이 아니라 실제 이미지 좌표(X 또는 Y)로 바꿨다. Histogram은 앞뒤 empty bin을 trim하고, graph axis에 실제 표시 시작/끝 label을 노출하도록 `GraphData`에 optional X range를 추가했다.
  - GraphView layout을 font metrics 기반으로 바꿔 좌우 끝 숫자 잘림을 줄이고, x label/legend 배치를 정리했다. RGB hover는 특정 채널 y marker를 따라가지 않고 공통 x cursor line만 표시하며 tooltip에 각 채널 값을 보여주도록 바꿨다.
  - GraphView 시각 스타일을 정돈했다. 배경/plot surface/frame/grid/line pen/legend/title 색과 간격을 네이티브 앱 톤으로 개선했다.
  - Histogram x값을 bin center가 아니라 bin start 정수로 바꾸고, max label은 마지막 visible bin의 끝 정수로 표시하도록 수정했다.
  - GraphView 내부 title/axis/legend margin과 dialog 기본 크기를 줄여 plot 영역 비율을 키웠다.
  - GraphView dialog 초기 고정 resize를 제거하고 `adjustSize()`로 최소 콘텐츠 크기 기준으로 열리게 수정했다.
  - 전역 `QTableWidget/QTreeWidget` 스타일을 Camera tree 기준으로 통일했다. table/tree padding 3px와 transparent header/padding 정책을 전역으로 옮기고 Statistic 전용 override/objectName은 제거했다.
  - ProjectionProfile을 X/Y 각각 별도 메뉴가 아니라 한 번에 함께 표시하도록 바꿨다. Histogram 축 이름은 `Pixel Value`/`Pixel Count`, Projection 축 이름은 `Coordinate`/`Mean Pixel Value`로 명확히 정리했다.
  - Histogram tooltip의 첫 줄을 `X`가 아니라 graph x축 이름(`Pixel Value`)으로 표시하게 바꿨다. ProjectionProfile은 GraphView 상단 X/Y segmented toggle로 선택한 축만 렌더/hover/legend에 표시하도록 정리했다.
  - ProjectionProfile X/Y toggle을 pushbutton처럼 보이지 않게 붙은 segmented control 형태로 다시 그렸다.
  - ProjectionProfile title과 X/Y toggle을 dialog/window 기준이 아니라 plot 영역 좌우 경계에 맞춰 정렬했다.
  - ProjectionProfile toggle 오른쪽 경계를 plot stroke와 같은 half-pixel 기준으로 맞춰 미세한 우측 정렬 차이를 줄였다.
  - LineProfile overlay를 영구 ROI line으로 바꿨다. 흰색 outline + Basler blue inner line/endpoint handle 스타일을 적용하고, 양 끝점 drag 이동과 line 우클릭 삭제 메뉴를 추가했다. 이미지 교체 시 기존 line은 유지하되 좌표는 image bounds로 clamp한다.
  - LineProfile endpoint drag release 시 현재 line 기준 profile을 다시 생성하도록 연결했다. line 밖 우클릭에는 `Clear Line Profile` 메뉴를 추가했고, draw preview도 영구 line과 같은 흰 outline + Basler blue inner 스타일로 맞췄다.
  - LineProfile graph는 위치 변경 시 새 dialog를 띄우지 않고 기존 `GraphViewWidget`을 재사용하도록 바꿨다. LineProfile graph 상단에 X1/Y1/X2/Y2 spinbox를 추가해 좌표 직접 수정 시 image overlay와 graph를 함께 갱신한다.
  - LineProfile 좌표 spinbox가 title/plot과 겹치던 문제를 줄이기 위해 title 아래 전용 control row로 분리했다. line 밖 우클릭 메뉴 문구는 `Clear`로 축약했다.
  - LineProfile `Clear` 실행 시 활성 LineProfile graph dialog도 닫히도록 clear signal을 backend/engine까지 연결했다. 좌표 입력은 graph 하단으로 옮기고 `Start` 그룹(X1/Y1), `End` 그룹(X2/Y2)로 묶었다.
  - `Clear` 실행 시 LineProfile뿐 아니라 열린 graph/statistic dialog들도 모두 닫히도록 dialog tracking을 추가했다. LineProfile line/endpoint 더블클릭 또는 우클릭 `Open Line Profile`으로 기존 line 기준 widget을 다시 열 수 있게 했다.
  - LineProfile 좌표 입력이 image bounds를 넘을 때 clamp 전 line이 GraphData에 남아 그래프/입력 상태가 불안정해지던 문제를 수정했다. Builder에서 line 자체를 image bounds로 clamp하고, 엔진은 clamp된 line을 overlay와 graph에 다시 반영한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
  - 다음: ROI 선택, RangeFrame/Gocator physical axis, graph UI polish 확장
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
- `2026-04-20` `LineProfile Coordinate UI`
  - LineProfile graph 하단 좌표 입력의 `Start/End` 라벨을 `P1/P2`로 줄이고, inline label 대신 두 줄 레이아웃으로 바꿔 각 X/Y 좌표 묶음 위에 `P1/P2`를 중앙 정렬했다. 좌표 spinbox 폭/간격은 plot 폭 기준으로 계산해 작은 dialog에서 `X2/Y2`가 잘리지 않게 유지했다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-20` `Graph Feature Review`
  - Histogram/LineProfile/ProjectionProfile 구현을 점검했다. 주요 위험은 source/display image 선택 기준, GraphView 재계산/상태 결합, histogram/projection 전체 스캔 비용, future enum 선반영으로 정리했다.
- `2026-04-20` `Graph Builder Optimization`
  - Histogram builder에서 전체 pixel value `QVector<double>` 저장을 제거하고 bin 누적과 statistics를 같은 scan에서 처리하도록 바꿨다.
  - StatisticsBar가 Histogram builder를 우회해 stats만 직접 계산하도록 분리했다.
  - ProjectionProfile X/Y 계산을 채널당 ROI 2회 스캔에서 row/column accumulator 기반 1회 스캔으로 줄였다.
  - Projection X/Y 필터를 series name suffix 대신 `GraphSeriesRole`로 구분하게 바꿨고, 미사용 GraphMode/GraphRequest 필드를 제거했다.
  - GraphView axis range 반복 계산을 role별 캐시로 줄였다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-20` `Architecture Review`
  - drawing/analysis/2D/3D 기능이 합쳐진 현재 구조를 점검했다. 큰 방향은 유지 가능하지만, `GraphicsEngine`의 dialog/analysis 소유와 `ImageViewWidget`의 drawing/analysis 메뉴 결합이 다시 비대해지는 주요 리스크로 정리했다.
  - `RangeFrame -> QImage` 변환은 2D fast path를 유지하지만 min/max scan + 변환 2-pass와 `QPixmap::fromImage()` 매프레임 비용이 남아 성능 개선 우선순위로 확인했다.
  - `VtkViewWidget`은 아직 dual-purpose 2D/3D 잔재가 있고, Surface/PointCloud 기능 확장 전 backend 내부 분리 필요성을 확인했다.
  - 빌드/코드 변경 없음. 문서 로그만 기록.
- `2026-04-21` `Next Prep Review`
  - 다음 준비 작업 후보를 `setRangeFrame()` 2D fast path 최적화, 2D hover 좌표/색상 검증, backend 경계 안정화 순서로 정리했다.
  - 코드 변경 없음. 문서 로그만 기록.
- `2026-04-21` `setRangeFrame Review`
  - `GraphicsEngine::setRangeFrame()` 호출 흐름, `ImageViewBackend::setRangeFrame()`, `RangeFrameImageConverter`, `ImageViewWidget::setImage()` 표시 갱신 경로를 확인했다.
  - 현재 병목 후보는 channel range scan, Grayscale16 변환 scan, `QPixmap::fromImage()` 업로드/복사, hover 원본 값 손실로 정리했다.
  - 코드 변경 없음. 문서 로그만 기록.
- `2026-04-21` `RangeFrame Hover Source`
  - 2D widget에는 좌표 기반 hover formatter 주입점만 추가하고, RangeFrame 원본값 해석은 `ImageViewBackend`에 유지했다.
  - Range2D hover가 표시용 Grayscale16 정규화값 대신 원본 `RangeFrame`의 Range/Intensity/Confidence 값을 표시하도록 바꿨다.
  - Range2D status format에 active channel 요약을 추가했다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `RangeFrame LineProfile Source`
  - Range2D LineProfile이 표시용 Grayscale16 이미지를 샘플링하던 경로를 분리해 `GraphDataBuilder::fromRangeFrame()`을 추가했다.
  - Range2D LineProfile graph와 graph 좌표 편집 갱신은 원본 `RangeFrame`의 active channel 값을 사용한다.
  - invalid mask와 NaN 값은 graph sample에서 제외한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Range2D LineProfile Overlay`
  - Range2D의 비균등 pixel aspect view transform 때문에 LineProfile overlay pen/handle이 같이 찌그러지던 문제를 줄였다.
  - LineProfile/preview pen을 cosmetic pen으로 바꾸고, endpoint handle rect는 pixel aspect ratio 역보정으로 화면상 원형에 가깝게 유지한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Graph Y Axis Labels`
  - GraphView에 x축 min/max label만 보이던 구성을 보강해 y축 min/max value label도 plot 왼쪽에 표시하도록 추가했다.
  - y축 값 label 폭을 font metrics 기준으로 계산해 plot left margin을 동적으로 확보한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `LineProfile Mean Baseline`
  - LineProfile graph에서 각 series의 평균값을 계산해 같은 색 dashed horizontal 기준선으로 표시하도록 추가했다.
  - 평균 기준선을 더 긴 dash + 우측 marker로 정돈하고, plot 우측에 series별 `Mean` value label을 추가했다.
  - 평균 label은 plot 내부가 아니라 왼쪽 y축 label/value 영역에 표시하도록 위치를 옮겼다.
  - 평균 label text는 설명 없이 숫자만 표시하도록 줄였다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Structure Review`
  - 전체 파일/모듈 구조, `GraphicsEngine` orchestration, 2D/3D backend, graph/chrome/widget 경계를 현재 worktree 기준으로 점검했다.
  - 주요 확인 사항은 `GraphicsEngine` 비대화, Range2D 변환 2-pass + pixmap 업로드 비용, `ImageViewWidget` 분석 UI 결합, `VtkViewWidget` dual-purpose 잔재로 정리했다.
  - 코드 변경 없음. 문서 로그만 기록.
- `2026-04-21` `VTK 2D Removal`
  - VTK backend는 2D image/sequence 처리를 하지 않는 정책으로 정리했다.
  - `VtkViewWidget`의 `VtkViewMode`, `vtkImageData`, `vtkImageActor`, `rebuildImagePipeline()`, `setPreferFast2D()` 잔재를 제거했다.
  - `VtkViewBackend`의 `setViewMode(ThreeD)` 호출과 CMake의 `VtkViewMode.h`, `VTK::ImagingCore` 의존을 제거했다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Header and Docs Refresh`
  - `src`와 `Camera/C++` public header 상단에 목적/기능 요약을 추가했다.
  - 구조 문서, 개발 가이드, README를 Range2D 원본값 hover/LineProfile과 VTK 3D 전용 정책 기준으로 최신화했다.
  - 검증: header 요약 누락 없음, `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.
  - Camera submodule commit: `526019e`.
- `2026-04-21` `Statusbar Bit Text`
  - 2D statusbar 2번째 view text에 source image depth를 붙여 `RGB 32-bit`, `R 32-bit`, `Mono 16-bit` 형태로 표시한다.
  - 3번째 summary는 해상도만 유지한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Gray8 Statusbar Fix`
  - grayscale 이미지는 bit depth와 무관하게 Mono 모델과 `Mono N-bit` 표시로 통일했다.
  - Mono 8-bit처럼 활성 context menu가 없는 view button은 흰색 일반 status text 스타일로 표시한다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `Status Pointer Variable Size`
  - hover 좌표/픽셀 표시용 `EngineStatusPointer` label을 가변폭 size policy로 되돌렸다.
  - statusbar hover text 변경 시 label 내용 폭에 맞춰 표시되도록 유지했다.
  - 빌드 확인: `cmake --build cmake-build-debug` 성공.
- `2026-04-21` `2D Follow-up Review`
  - 2D fast path 완료 후 추가 고려 요소를 코드 기준으로 점검했다.
  - 우선순위는 Range2D 변환 성능, hover 좌표/색상 정확도, graph/overlay 책임 분리, 스트림 중 viewport 안정성, 테스트/계측 보강으로 정리했다.
  - 코드 변경 없음. 문서 로그만 기록.
- `2026-04-21` `Mono Status Fast Path Update`
  - grayscale source를 `Mono N-bit` status 표시로 통일하면서 8-bit 이하 mono display는 원본 image를 그대로 반환하도록 보강했다.
  - Image2D statusbar view text는 source format/bit depth, summary text는 해상도만 표시하는 정책으로 문서를 갱신했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.
- 초기 단계에서 `Qt + VTK` 프로젝트 skeleton, `RangeFrame`, 샘플 앱, VTK 기본 위젯을 구성했다.
- 이후 기존 2D 스택을 임시 포트했지만, 현재는 경량 2D 이미지 뷰로 다시 정리하는 방향으로 전환했다.
- `Engine API`, `Backend Split` 단계에서 `GraphicsEngine` 상위 API와 2D/3D backend 분리의 기본 골격을 세웠다.
- `2D Fast Path`, `File Loading`, `Native Styling` 단계에서 `RangeFrame -> Grayscale16` 재사용 버퍼, 파일 타입별 로딩 분기, 네이티브 Qt 룩 복구 작업을 누적했다.

- `2026-04-21` `Basler Blaze Live Plan`
  - blaze live 연결 구현 방향을 점검했다. 기존 2D grab callback은 `setImage()`로 연결되어 있고, 3D path는 `Camera::registerGrab3DCallback()`과 `CPylonDataContainer` 기반 adapter를 통해 `RangeFrame`/`PointCloudData`로 정규화하는 방향이 적합하다.
  - 코드 변경 없음. 문서 로그만 기록.

- `2026-04-21` `Adapter Vendor Product Layout`
  - sensor adapter 경로 규칙을 `src/engine/adapters/<Vendor>/<Product>/`로 정리했다.
  - Gocator CSV adapter를 `src/engine/adapters/LMI/Gocator/`로 이동하고 CMake/include/docs/README 참조를 갱신했다.
  - blaze adapter 예정 경로는 `src/engine/adapters/Basler/Blaze/BlazeAdapter.*`로 문서화했다.
  - 검증: `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Basler Blaze Adapter`
  - `src/engine/adapters/Basler/Blaze/BlazeAdapter.*`를 추가했다. blaze `CPylonDataContainer`의 `Coord3D_ABC32f` Range component를 organized `RangeFrame`과 `PointCloudData`로 변환한다.
  - Intensity/Confidence component는 `Mono8/Mono16/Confidence8/Confidence16` 기준으로 `RangeFrame` 채널에 복사하고, point cloud RGB는 intensity grayscale로 채운다.
  - `main.cpp`에 `registerGrab3DCallback()` 연결을 추가해 live 3D grab을 `GraphicsEngine::setSceneData()`로 전달한다. 기본 표시는 `Range2D`, point cloud mode는 기존 전환을 재사용한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Live Mode Preserve Fix`
  - live `setSceneData()`가 매 프레임 display mode를 강제 선택하던 동작을 제거했다. 현재 mode가 새 payload에서 유효하면 유지하고, 유효하지 않을 때만 fallback한다.
  - Camera grab loop에서 3D component가 있는 frame은 2D callback을 보내지 않고 3D callback만 보내도록 수정했다. blaze stream 중 `setImage()`와 `setSceneData()`가 mode를 번갈아 덮는 문제를 차단했다.
  - 3D callback에서도 `cam->ready()`를 호출해 non-trigger stream permit 흐름을 유지했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera 3D Callback Routing`
  - Camera submodule에서 blaze/stereo ace/STA 모델은 grab result를 3D callback 전용으로 route하는 플래그를 추가했다.
  - 3D component가 없는 frame도 일반 2D grab callback으로 fallback하지 않도록 차단했다. non-trigger stream에서 drop 시 permit만 내부 반환한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Mode Action Mutation Removal`
  - live stream 중 2D/3D 화면이 오가는 원인을 재점검했다. `setSceneData()` 이후 `refreshVisibleBackend()`가 호출하는 `updateModeActions()` 내부 fallback이 여전히 `m_displayMode`를 변경하고 있었다.
  - `updateModeActions()`는 action availability/color menu 갱신만 담당하도록 변경하고, display mode 변경은 public setter/load fallback 경로로만 제한했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera Route Recheck`
  - blaze/stereo ace/STA는 `Camera::open()`에서 model name 기준으로 `_routeGrabResultsTo3DOnly=true`가 되고, grab loop에서 2D callback dispatch는 `!_routeGrabResultsTo3DOnly` 조건에서만 실행됨을 재확인했다.
  - main/GraphicsEngine 쪽 임시 완화 패치는 제거했다. Camera `open()` 로그에 `model=<name> route=3D-only|2D`를 추가했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Blaze Callback Recheck`
  - Camera open/grab route를 재점검했다. blaze/stereo ace/STA는 3D-only route로 설정되고, grab loop에서 2D callback fallback이 차단된 상태다.
  - 현재 남은 Camera submodule 변경은 route 판별 로그 추가뿐이다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera Legacy Review`
  - Camera/QCameraWidget/main blaze callback 경로에서 legacy API 문서, route 책임, 사용 변수 후보를 재점검했다.
  - 코드 변경 없음. 정리 필요 후보는 README 구 API명, public API의 SDK 타입 노출, main의 2D/3D callback 동시 등록 구조, 3D route 판별/설정 결합으로 분류했다.

- `2026-04-21` `Camera Cleanup`
  - main wiring은 제외하고 Camera submodule 내부만 정리했다.
  - `Camera::getNode()` 제거, `_routeGrabResultsTo3DOnly` bool을 `StreamKind`로 교체, blaze/stereo ace stream 설정을 별도 함수로 분리했다.
  - Camera README의 legacy callback API명을 `register*Callback` 체계와 3D callback 설명으로 최신화했다.
  - 검증: legacy 심볼 검색 없음, `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera StreamKind Dispatch`
  - open 시 결정한 `StreamKind`를 grab callback dispatch의 단일 기준으로 사용하게 정리했다.
  - per-frame `has3DComponents()` detector를 제거했다. 3D 전용 카메라는 항상 3D container callback, 2D 카메라는 항상 2D image callback으로 전달한다.
  - 검증: `has3DComponents` 심볼 없음, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera Dispatch Cleanup`
  - Camera submodule에서 main과 무관한 내부 정리를 추가했다.
  - 3D component layout one-shot 로그와 관련 helper/state를 제거했다.
  - 얇은 dispatch wrapper와 stream route text/helper wrapper, 미사용 `getSystem()` public accessor를 제거했다.
  - grab dispatch는 `StreamKind` enum 직접 분기로 단순화했다.
  - 검증: 제거 심볼 검색 없음, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Blaze Stream UI Fast Path`
  - live `setSceneData()`/`setPointCloud()`에서 mode 유지 시 active backend payload만 갱신하고 toolbar rebuild를 피하는 fast path를 추가했다.
  - chrome status/action 갱신은 동일 값이면 skip하도록 캐시했다.
  - VTK surface/point cloud 갱신 시 기존 renderable content가 있으면 camera reset을 생략해 stream 중 zoom/viewport를 보존한다.
  - 검증: `cmake --build cmake-build-debug` 성공. `build` 캐시는 다른 프로젝트 경로라 사용 불가.

- `2026-04-21` `File Only View Reset`
  - image/range stream setter와 `refreshVisibleBackend()`의 `fitOnUpdate` 기반 자동 reset을 제거했다.
  - 새 파일 로드 경로(`image`, Gocator CSV, geometry)에서만 `resetView()`를 호출하도록 제한했다.
  - 검증: `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Stream Render Path Check`
  - live `setSceneData()` 경로를 재검증했다. `Range2D`는 `ImageViewBackend::setRangeFrame()`, `Surface3D`는 `VtkViewBackend::setRangeFrame()`, `PointCloud3D`는 `VtkViewBackend::setPointCloud()`만 호출한다.
  - `VtkViewWidget::scheduleRender()`는 VTK surface/point cloud 경로에서만 호출되고, `Range2D`에서는 호출되지 않는다.
  - 프레임 저하 후보는 렌더 중복보다 `BlazeAdapter::toScenePayload()`가 매 프레임 `RangeFrame`과 `PointCloudData`를 모두 생성하는 비용, 그리고 GUI 큐 적용 전 `cam->ready()`가 풀리던 backpressure 문제로 확인했다.
  - `cam->ready()`를 queued GUI 적용 완료 후 호출하도록 이동해 GUI queue 적체를 줄였다.
  - 검증: `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Surface PointCloud Viewport Alignment`
  - blaze `RangeFrame`에 organized X/Y 좌표를 보존하도록 `xValues`/`yValues`를 추가했다.
  - VTK surface mesh 생성 시 X/Y 좌표가 있으면 픽셀 index/scale 대신 원본 world 좌표를 사용하게 수정했다. Z-only RangeFrame은 기존 scale/offset path를 유지한다.
  - Surface3D와 PointCloud3D가 같은 blaze `Coord3D_ABC32f` 좌표계를 공유하므로, mode 전환/이동 시 같은 위치를 바라보는 구조로 맞췄다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera QLabel QSS Size`
  - `QCameraWidget QLabel`에 22px min/max height, horizontal padding, zero margin을 지정해 Camera feature value widget들과 기본 높이를 맞췄다.
  - 검증: QSS diff 확인.

- `2026-04-21` `Camera Rebuild Debug Message`
  - dynamic node 갱신 fallback에서 `Rebuilding feature tree for dynamic node` qDebug 출력을 제거했다.
  - 검증: 문구 검색에서 출력 문자열 없음.

- `2026-04-21` `Camera UserSetLoad Crash Guard`
  - Camera node update queued callback이 `GenApi::INode*` raw pointer를 보관하지 않고 node name만 전달한 뒤 GUI thread에서 현재 node map 기준으로 다시 resolve하도록 변경했다.
  - command 실행 성공 후 feature tree rebuild를 예약해 `UserSetLoad(Default)` 이후 UI가 새 node map 기준으로 갱신되게 했다.
  - 검증: `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Image2D Color View Refresh`
  - `GraphicsEngine::setImage()` fast path에서 새 frame의 pixel format이 바뀌어도 color view menu를 매번 현재 backend 상태로 갱신하게 했다.
  - `setSceneData()` Image2D fast path도 image availability 변화와 무관하게 color view menu를 갱신한다.
  - Mono12/16 계열 입력 후 Mono8 입력으로 전환될 때 stale Mono window control이 남는 문제를 차단했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-21` `Camera UserSetLoad UI Rebuild`
  - Camera `QCameraWidget` node update queued callback이 raw `GenApi::INode*`를 GUI lambda에 보관하지 않고 node name만 전달하도록 정리했다.
  - GUI thread에서 현재 node map 기준으로 node를 다시 resolve하고, unavailable/refresh 실패/예외 시 feature tree rebuild를 예약한다.
  - command node 실행 성공 후 rebuild를 예약해 `UserSetLoad(Default)` 이후 feature UI가 새 node map 상태로 갱신되게 했다.
  - 문서: `GRAPHICS_ENGINE_STRUCTURE.md`의 main camera ingest 경로, live view reset 정책, Camera dock 수정 위치를 최신화했다.

- `2026-04-22` `Display Mode Label Icons`
  - status/mode popup 표시명을 `Image`, `Range`, `Surface`, `PointCloud`로 변경해 `2D/3D` 문구를 제거했다.
  - mode popup QAction과 status mode button에 새 아이콘 리소스를 사용하게 맞췄다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Statusbar Button Spacing`
  - 하단 statusbar 1/2번 버튼 좌우 여백을 일반 status widget과 맞추기 위해 padding 12px -> 6px, right margin 3px -> 2px로 줄였다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Project Goal Review`
  - 현재 프로젝트 구조, README/structure 문서, 핵심 2D/3D backend 경로, dirty diff, 빌드 상태를 재확인했다.
  - 다음 목표는 Range2D 변환 성능, 2D hover 정확도, backend routing 안정화, 3D surface/point cloud 확장, sensor adapter 정식화 순서가 적합한 것으로 정리했다.
  - 검증: `cmake --build cmake-build-debug` no work 상태 확인.

- `2026-04-22` `2D Hover Verification Closed`
  - 사용자가 2D hover 좌표/색상 검증 완료 상태로 확인했다.
  - AGENTS/README/structure 문서에서 2D hover 검증 미완료 항목을 제거하고, 다음 논의 대상을 Range2D 채널/성능으로 전환했다.

- `2026-04-22` `Range2D Channel Popup`
  - statusbar view popup을 Range2D에서 `Range`, `Intensity`, `Confidence` 채널 선택 UI로 재사용하게 했다.
  - `GraphicsEngineChrome::rangeChannelRequested` signal을 추가하고 `GraphicsEngine::setActiveChannel()`에 연결했다.
  - 현재 `RangeFrame`에 없는 optional channel은 disabled 처리하고, 새 frame에서 active channel이 사라지면 `Range`로 fallback한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `3D View Control Proposal`
  - Surface3D/PointCloud3D 공통 Reset View와 방향 회전 액션 추가 가능성을 검토했다.
  - 현재 `GraphicsEngine::resetView()`와 `VtkViewBackend::resetView()`는 있으나 3D toolbar 노출과 방향 회전 API는 없다.
  - 제안: VTK backend 전용 camera action 5개를 추가하고 Image2D/Range2D toolbar와 분리 유지.

- `2026-04-22` `3D View Controls`
  - Surface3D/PointCloud3D toolbar에 `Reset View`, `Rotate Left/Right/Up/Down` 공통 액션을 추가했다.
  - 회전은 `VtkViewWidget::rotateCamera()`에서 VTK camera `Azimuth/Elevation`으로 처리하고 2D backend와 분리했다.
  - `resetCamera()`가 clipping range 갱신과 render 예약까지 수행하게 맞췄다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `3D Reset Pose Fix`
  - 3D Reset View가 현재 bounds 기준 VTK reset을 반복하지 않고 데이터 로드 직후 초기 camera pose를 저장/복원하게 수정했다.
  - toolbar의 좌/우/상/하 회전 방향 매핑을 반전했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `3D Zoom Controls`
  - Surface3D/PointCloud3D toolbar에 `Zoom In`, `Zoom Out`을 추가했다.
  - toolbar 순서를 `Zoom In / Zoom Out / Reset View // Rotate Left / Right / Up / Down`으로 맞췄다.
  - zoom은 VTK camera `Dolly`로 처리하고, reset은 저장된 초기 pose 복원을 유지한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Blaze Disconnect Guard`
  - Camera submodule에서 물리 연결 해제 이벤트 시 grab loop stop request, permit wake, grabbing/connection false status dispatch를 즉시 수행하게 했다.
  - `_deviceAvailable` guard를 추가해 제거된 장치의 node map/UI refresh 접근과 잔여 camera event 처리를 차단했다.
  - device removed/closed/grab stopped 로그에서 제거된 SDK 객체 직접 접근을 줄이기 위해 cached camera name fallback을 사용한다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Module Responsibility Rule`
  - `AGENTS.md` Hard Rules에 모듈별 독립 책임 경계 유지와 경계가 애매한 문제의 사용자 협의 원칙을 추가했다.

- `2026-04-22` `Camera Close AccessException Guard`
  - `QCameraWidget` feature editor 콜백이 `GenApi::INode*` raw pointer를 캡처하지 않고 node name으로 현재 node를 다시 resolve하도록 변경했다.
  - camera close/disconnect 후 feature widget 정리 중 발생하는 Qt value changed signal이 detach된 GenApi node에 접근하지 않게 차단했다.
  - Camera node update callback API도 raw `GenApi::INode*` 대신 node name을 전달하도록 바꿔 queued UI 경로의 dangling node 접근을 차단했다.
  - queued status/rebuild 경로의 `getNodeMap()` 호출을 `rebuildFeaturesIfReady()`로 감싸 close 직후 남은 queued 작업에서 예외가 새지 않게 했다.
  - `OnDetached()`/`OnDestroyed()`에서도 `_deviceAvailable=false`, stop request, grabbing false dispatch를 보강했다.
  - `Camera::close()`에서 `DetachDevice()` 후 `DestroyDevice()` 중복 처리를 제거하고 attached device는 `DestroyDevice()` 한 번으로 정리하게 했다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Blaze Adapter Orientation Options`
  - Basler 문서 기준 blaze는 y축이 아래를 향하므로 일반 y-up 3D view에서 뒤집혀 보인다.
  - `BlazeAdapter::Options`에 2D row/column flip 옵션과 `rotatePointCloudAroundX180` 좌표 보정 옵션을 추가했다.
  - blaze live 경로는 row flip이 아니라 X축 180도 좌표 보정으로 연결했다.
  - `RangeFrame`의 range/intensity/confidence 2D 값은 기존 camera image row 순서를 유지하고, Surface/PointCloud geometry만 y-up view에 맞춘다.
  - 별도 후처리 복사 없이 기존 frame copy 루프 안 destination index/좌표 부호만 조정해 성능 손실을 최소화했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug` 성공.

- `2026-04-22` `Camera Legacy Cleanup`
  - Camera submodule CMake에서 현재 GraphicsEngine 경로에 쓰이지 않는 PCL/OpenMP/pylonDataProcessing/OpenCV legacy 분기를 제거했다.
  - 미사용 `Utility/PCL/PCLConverter` 파일을 삭제해 PCL 타입/의존성이 Camera 빌드에 들어오지 않게 했다.
  - `CameraSystem::createDevice()`의 불필요한 factory 재조회 분기를 제거하고 보관 중인 `_tlFactory`를 직접 사용하게 정리했다.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-22` `Camera Multi Camera Guard`
  - 멀티카메라 사용 기준으로 CameraSystem/Camera open 경로를 점검했다.
  - `open("")`이 첫 장치만 고정 시도하지 않고 현재 accessible 장치를 선택하게 했다.
  - 이름 미매칭/접근 불가 장치가 빈 `CDeviceInfo` fallback으로 잘못 열리지 않게 명시 실패 처리했다.
  - `addCamera()`가 제거 후에도 중복 allotted number를 만들지 않게 `_nextCameraNumber`를 사용하고, `getCamera()`는 vector index가 아니라 allotted number로 찾게 했다.
  - 현재 앱 main은 여전히 1개 카메라 dock/1개 GraphicsEngine 표시 경로만 구성되어 있어, 다중 카메라 동시 표시 UI는 별도 확장 필요하다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-22` `CameraSystem List Accuracy`
  - `CameraSystem`의 전체 camera list 조회 구조를 재점검했다.
  - 기존 `getCameraList()`/`getCameraInfo()`는 `_devices` cache만 읽어 호출자가 `updateCameraList()`를 빠뜨리면 stale list가 될 수 있었다.
  - public 조회/접근성/open 경로가 내부에서 enumerate를 수행하게 하고, `Camera::getUpdatedCameraList()`의 중복 enumerate를 제거했다.
  - `_devices`/`_cameraList` 접근에 mutex를 추가해 다중 camera widget/refresh 확장 시 list 갱신 경합을 줄였다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-22` `Camera README Refresh`
  - Camera submodule `README.md`를 현재 구조/API 기준으로 전면 재작성했다.
  - `CameraSystem` 최신 enumerate 정책, 2D grab, 특정 카메라 연결, 멀티카메라, 3D multipart, Qt widget/converter, status/node callback, 종료 순서, GraphicsEngine 연결 예를 추가했다.
  - PCL/OpenCV/pylonDataProcessing 제거 상태와 앱 레벨 다중 표시 제한을 명시했다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공.

- `2026-04-22` `Camera README Polish`
  - Camera README 상단을 acquisition layer 소개, design goals, capability matrix 중심으로 다듬었다.
  - 섹션명을 `Build`, `Layout`, `Device Selection`, `Multi-Camera Pattern`, `3D Multipart Acquisition`, `Qt Utilities`, `Constraints`, `GraphicsEngine Integration`으로 정리했다.
  - 검증: `git diff --check` 성공, `git -C Camera diff --check` 성공.

- `2026-04-23` `Qt Version Downgrade Review`
  - Qt 6.1~6.4 하향 가능성을 정적 점검했다.
  - 현재 프로젝트 CMake는 `find_package(Qt6 REQUIRED COMPONENTS Widgets Xml)`라 앱 자체 최소 버전 고정은 없지만, 설치된 `/opt/VTK` 9.6 CMake package가 `find_package(Qt6 6.11 ...)`를 요구해 현재 VTK 그대로는 Qt 6.11 미만 구성 불가로 확인했다.
  - 코드상 Qt 6.1~6.4 차단 후보는 `QCheckBox::checkStateChanged`뿐이며 `stateChanged(int)`로 교체 가능하다. `QMouseEvent::position()`은 Qt 6.x 유지 시 문제 없음.
  - Qt 5 하향은 `event->position()` 전부 `pos()` 호환 처리, CMake `qt_add_executable`/`Qt6::` 대상 정리, VTK Qt5 빌드 필요로 별도 작업 범위다.

- `2026-04-23` `Qt 6.4 Target`
  - 루트 CMake의 Qt 요구 버전을 `find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Xml)`로 명시했다.
  - Qt 6.7+에서는 `QCheckBox::checkStateChanged`, Qt 6.4~6.6에서는 `QCheckBox::stateChanged(int)`를 쓰도록 조건부 연결했다.
  - 현재 로컬 `/opt/VTK` 9.6은 Qt 6.11 package를 요구하므로 Qt 6.4 실제 구성에는 Qt 6.4로 빌드된 VTK package가 필요하다.

- `2026-04-23` `3D Render Performance Review`
  - blaze 3D 경로를 정적 점검했다.
  - 현재 `BlazeAdapter::toScenePayload()`가 매 프레임 `RangeFrame`과 `PointCloudData`를 모두 생성하고, Surface3D 표시 중 `VtkViewWidget::rebuildSurfacePipeline()`이 전체 VTK points/cells/scalars를 매번 재생성한다.
  - Surface3D는 organized grid connectivity까지 매 프레임 재생성하고 scalar range도 재스캔해 CPU 비용이 크다.
  - PointCloud3D도 매 프레임 vtkPoints/vtkCellArray/colors를 새로 만들며, hover picking은 mouse move마다 VTK pick을 수행한다.
  - 코드 변경 없음. 제안 중심 분석.

- `2026-04-23` `Surface3D Topology Cache`
  - `VtkViewWidget` Surface3D 경로에 RangeFrame topology cache를 추가했다.
  - width/height/validMask가 동일한 연속 프레임에서는 `vtkCellArray` 삼각형 connectivity를 재생성하지 않고 `vtkPoints`와 scalar 값만 갱신한다.
  - point 갱신 루프에서 scalar min/max를 같이 계산해 별도 `computeScalarRange()` 재스캔을 제거했다.
  - `clearData()`, `setPointCloud()`, `setPolyData()`에서 surface cache를 무효화한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Performance Direction Update`
  - Surface3D topology cache 체감 개선이 제한적임을 확인했다.
  - 이후 최적화는 blaze 등 개별 센서 파인튜닝보다 `RangeFrame`, `PointCloudData`, 2D range, 3D surface/point cloud 공통 시퀀스 기준으로 우선 검토한다.
  - 다음 후보는 payload 생성 정책, 공통 buffer reuse, display mode별 필요 데이터만 생성, VTK point/surface 공통 갱신 경로 정리다.

- `2026-04-23` `Scene Content Policy`
  - 공통 `GraphicsSceneContent` 플래그를 추가해 payload 생성 요청 범위를 표현하게 했다.
  - `GraphicsScenePayload`에 생성 content mask를 추가하고, `GraphicsEngine::setSceneData()`는 이번 payload에서 생성하지 않은 modality를 기존 scene state로 유지한다.
  - `GraphicsEngine::preferredSceneContent()`와 `displayModeChanged` signal을 추가해 현재 표시 mode 기준 필요한 content를 외부 acquisition 경로가 참조할 수 있게 했다.
  - blaze 3D adapter는 `Options::content`에 따라 `RangeFrame`/`PointCloudData`/intensity/confidence/color 복사를 필요한 경우에만 수행한다.
  - `main.cpp`의 blaze 3D callback은 atomic content hint를 사용해 camera callback thread에서 GUI state 직접 접근 없이 payload 생성을 줄인다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `PointCloud Buffer Reuse`
  - `VtkViewWidget` PointCloud3D 경로에서 `vtkPoints`, `vtkCellArray`, `vtkUnsignedCharArray`를 멤버로 재사용하게 했다.
  - 매 프레임 VTK 객체를 새로 만들지 않고 reset/allocate/insert로 갱신한다.
  - `VtkViewWidget`/`VtkViewBackend`에 point cloud rvalue overload를 추가하고, backend의 미사용 `m_cloud` 보관 copy를 제거했다.
  - `GraphicsEngine::setSceneData(GraphicsScenePayload&&)`와 내부 `applySceneData()`를 추가해 acquisition payload가 scene state로 들어올 때 불필요한 상위 payload copy를 줄였다.
  - `main.cpp`의 3D callback은 GUI thread에서 `setSceneData(std::move(payload))`를 호출한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `PointCloud Surface Bottleneck Review`
  - pointcloud/surface 작업 중 이미지 스트림 저하 원인을 공통 운영 경로 기준으로 정적 점검했다.
  - 우선 후보: `GraphicsEngine::applySceneData()`의 미포함 modality 유지 복사, GUI thread에서 VTK polydata 전체 갱신/Render 수행, `QPixmap::fromImage()` 매 프레임 변환, 2D/3D callback별 `cam->ready()`가 GUI 적용 완료까지 지연되는 구조.
  - 코드 변경 없음. 분석 기록.

- `2026-04-23` `SceneData Retain Move`
  - stream/render 갱신 주기 제한은 성능 개선 후보에서 제외하기로 `docs/DEVELOPMENT_GUIDE.md`에 기록했다.
  - `GraphicsEngine::applySceneData()`에서 payload에 포함되지 않은 기존 image/range/pointcloud/auxiliary 데이터를 복사 유지하지 않고 move 유지하게 바꿨다.
  - scene content policy 의미는 유지하면서 large vector/QImage optional 복사 비용을 줄였다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Next 3D Bottleneck Review`
  - 갱신 주기 제한을 제외하고 다음 병목을 정적 점검했다.
  - 우선 후보는 `VtkViewWidget::applyActiveActor()`가 Surface3D/PointCloud3D 연속 프레임마다 `RemoveAllViewProps()`, picker list 초기화, actor 재추가를 수행하는 구조다.
  - `setPointCloud()`도 매 프레임 `m_pointCloudMapper->SetInputData(m_pointCloudData)`를 반복한다.
  - 다음 개선 방향은 active actor/mode 변경 시에만 actor/picker/mapper 구조를 재설정하고, 연속 frame은 data object 내용만 갱신하는 것이다.
  - 코드 변경 없음. 분석 기록.

- `2026-04-23` `VTK Active Actor Cache`
  - `VtkViewWidget`에 active actor kind cache를 추가했다.
  - Surface3D/PointCloud3D 연속 frame에서 actor 종류가 같으면 `RemoveAllViewProps()`, picker list 초기화, actor 재추가를 건너뛴다.
  - PointCloud3D는 초기화 때 연결된 mapper input을 유지하고, 연속 frame마다 `SetInputData()`를 반복하지 않게 했다.
  - pointcloud 무결성 유지를 위해 매 frame `vtkPoints`, `vtkCellArray`, color scalar reset/insert/Modified와 `vtkPolyData` 갱신은 그대로 유지했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Range PointCloud Move Path`
  - `GraphicsEngine::setRangeFrame(RangeFrame&&)`와 `setPointCloud(PointCloudData&&)`를 추가하고 내부 공통 적용 함수로 lvalue/rvalue 경로를 합쳤다.
  - `VtkViewBackend`/`VtkViewWidget`에도 `RangeFrame&&` overload를 추가했다.
  - Gocator CSV load 경로는 local optional frame을 move 전달한다.
  - PointCloud3D widget은 원본 `PointCloudData`를 멤버에 중복 보관하지 않고, const/rvalue 입력 모두 현재 frame의 VTK points/verts/colors로 즉시 재구성한다.
  - camera callback 내부에서 표시 전 추가 processing이 붙어도 마지막 전달 시점에만 move하면 되도록 const API는 유지했다.
  - 무결성: pointcloud valid 검사와 매 frame VTK buffer reset/insert/Modified/SetScalars 갱신은 유지했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Current State Docs Refresh`
  - `AGENTS.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/DEVELOPMENT_GUIDE.md`를 현재 성능/scene content/rvalue/VTK cache 상태 기준으로 최신화했다.
  - 문서에 stream/render 갱신 주기 제한 제외 정책, Qt 6.4 요구, 3D payload content hint, Surface topology cache, PointCloud buffer/actor cache 상태를 반영했다.
  - git 반영 대상: Camera submodule 변경과 루트 변경을 각각 확인 후 반영한다.

- `2026-04-23` `System Bottleneck Review`
  - pointcloud/surface 작업 후 이미지 스트림 저하 원인을 adapter보다 공통 운영 경로 기준으로 재점검했다.
  - 우선 후보는 GUI thread의 `QPixmap::fromImage()` 매 프레임 변환, image/range/pointcloud API의 lvalue 복사 진입, Range2D hover용 `RangeFrame` 전체 복사, VTK point/surface 전체 buffer insert 갱신, GUI 적용 완료 후 `cam->ready()` 호출 구조다.
  - 코드 변경 없음. 분석 기록.

- `2026-04-23` `Range Hover Surface Fast Path`
  - Range2D hover 경로에서 `RangeFrame` 전체 복사를 제거하고 engine-owned frame을 비소유 참조로 조회하게 했다.
  - Surface3D는 `VtkViewWidget`이 원본 `RangeFrame`을 멤버에 보관하지 않고 입력 frame으로 즉시 VTK buffer만 갱신하게 했다.
  - Surface3D topology 유지 시 `vtkPoints`/scalar를 `vtkFloatArray::WritePointer()` raw buffer로 직접 갱신하고 `InsertNextPoint()`/`InsertNextValue()` 반복 호출을 제거했다.
  - organized grid의 x/y scale/offset이 변하지 않으면 연속 frame에서 z/scalar만 갱신한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Surface Raw Update Correction`
  - raw VTK 갱신 후 기존보다 속도가 낮다는 피드백을 반영했다.
  - Surface3D topology 유지 frame에서 매번 `SetNumberOfTuples()`/`WritePointer()`를 호출하지 않고, 기존 buffer의 `GetPointer(0)`만 사용해 덮어쓰도록 수정했다.
  - topology 변경 frame에서만 tuple 크기 설정과 `WritePointer()`를 사용한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Bottleneck Legacy Cleanup`
  - 전체 성능 경로를 재점검하고, 기존보다 느려진 Surface3D raw VTK update 경로를 제거했다.
  - Surface3D는 topology cache + 기존 VTK insert 경로로 되돌리되, `VtkViewWidget::setRangeFrame(const RangeFrame&)`의 전체 `RangeFrame` 복사를 제거했다.
  - `VtkViewWidget`의 미사용 `m_frame`, `m_pointCloud`, `computeScalarRange()`, raw update용 cache 멤버를 제거했다.
  - Range2D 변환에서 픽셀마다 `std::optional` helper를 호출하던 경로를 제거하고 channel buffer 직접 접근으로 바꿨다.
  - untracked 빌드 산출물 `cmake-linux/`는 `.gitignore`에 추가했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-23` `Documentation Refresh`
  - `AGENTS.md`는 루트에 유지하고 현재 성능/ignore/reference 상태를 갱신했다.
  - `README.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/DEVELOPMENT_GUIDE.md`를 최신 구조와 병목 현황 기준으로 갱신했다.
  - 문서에 `references/` 추적, `cmake-*`/`autosync.sh` 비추적, raw VTK update 제거, Range2D 변환/hover 복사 제거 상태를 반영했다.
  - 검증 후 git 반영 예정.

- `2026-04-24` `Surface Topology Fast Path Review`
  - `VtkViewWidget::rebuildSurfacePipeline()`를 재점검한 결과, width/height/validMask 동일 frame에서도 `vtkCellArray`만 재사용하고 `vtkPoints`/scalar는 `Reset()+InsertNext...`로 다시 채우고 있음을 확인했다.
  - topology 유지 frame에서는 캐시된 valid index/point-id 순서를 사용해 `vtkPoints::SetPoint()`와 `vtkFloatArray::SetValue()`만 수행하도록 수정했다.
  - 삼각형 connectivity 재계산은 계속 width/height/validMask 변경 시에만 수행한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-24` `Surface Finite Stability`
  - `Surface3D` 공통 안정성 강화를 위해 surface renderable 조건에 `validMask`뿐 아니라 `world x/y/z` finite 여부를 포함했다.
  - 정상 `validMask` 스트림은 기존 fast path를 유지하고, finite 제외점이 실제로 존재해 cached valid count와 nominal valid count가 어긋나는 경우에만 topology mismatch scan을 수행한다.
  - 이를 통해 `NaN/Inf` 좌표가 VTK point/scalar로 직접 들어가는 경로를 막고, finite 분포 변화 시 surface topology를 다시 구성한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-24` `Blaze Pipeline Trace`
  - blaze 실시간 3D 경로를 정적 추적한 결과, `Camera::grab()`이 permit 1개로 acquisition thread를 직렬화하고 `cam->ready()`는 `BlazeAdapter::toScenePayload()`와 GUI thread `setSceneData()` 적용 이후에만 호출되는 구조임을 확인했다.
  - 병목 실측을 위해 `GRAPHICSENGINE_BLAZE_PROFILE=1` 환경변수로 활성화되는 profiling log를 `src/main.cpp`에 추가했다.
  - 로그는 30 frame마다 adapter 변환 시간, GUI queue 대기 시간, GUI apply 시간 평균을 `CameraSystem::syslog`로 출력한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-24` `Blaze Profile Interpretation`
  - 사용자 정책에 따라 `cam->ready()` 기반 permit/backpressure는 의도된 processing gate로 간주하고 이후 성능 개선 후보에서 제외하기로 문서화했다.
  - blaze profile log 기준 초반 `avgAdapterMs` 약 8ms, `avgApplyMs` 약 7ms 수준이던 경로가 mode 순회 이후 `avgQueueMs` 약 74ms, `avgApplyMs` 약 21ms까지 상승했다.
  - 해석상 현재 주 병목은 acquisition gate 자체가 아니라 GUI thread 대기와 3D apply 누적이며, 특히 `Surface3D`/`PointCloud3D` 적용 비용이 steady-state throughput을 누르고 있는 상태다.
  - 다음 우선 후보는 `BlazeAdapter`의 mode별 불필요 channel 복사 축소와 `VtkViewWidget` point cloud/surface apply 비용 추가 절감이다.

- `2026-04-24` `Blaze Surface Aux Copy Trim`
  - blaze 3D callback에 현재 `GraphicsDisplayMode` atomic hint를 추가해 adapter가 `Range2D`와 `Surface3D`를 구분할 수 있게 했다.
  - `BlazeAdapter::Options`에 `includeRangeAuxiliaryChannels`를 추가하고, `Surface3D`에서는 `RangeFrame`의 intensity/confidence 복사를 건너뛰게 수정했다.
  - `Range2D`는 기존처럼 intensity/confidence 채널을 유지하고, `PointCloud3D`는 point color용 intensity 복사를 그대로 유지한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-24` `3D Adapter Render Pipeline Review`
  - 3D adapter/render 경로를 정적 점검했다.
  - adapter는 SDK 타입을 `RangeFrame`/`PointCloudData`로 정규화하고, 현재 display mode hint로 필요한 payload만 생성한다.
  - 남은 adapter 비용 후보는 blaze `RangeFrame`/`PointCloudData`의 per-frame vector resize/fill, validMask 생성, PointCloud3D intensity->RGB 복사다.
  - render pipeline은 Surface3D topology cache, PointCloud3D VTK 객체 재사용, active actor cache가 적용되어 있으나, 매 frame CPU buffer 갱신과 VTK `Modified()`/render 적용 비용은 그대로 남아 있다.
  - 다음 우선 후보는 all-valid organized frame의 validMask 생략/토폴로지 정책, PointCloud3D organized fast path, 색상 없는 point cloud 옵션, Surface3D scalar range 갱신 정책 분리다.

- `2026-04-24` `PointCloud3D Speed First Path`
  - 포인트 다운샘플링 없이 PointCloud3D 갱신 경로를 모듈 단위로 재점검하고 수정했다.
  - blaze adapter는 all-valid frame에서 `validMask` 생성을 생략하고, invalid point가 실제로 나올 때만 mask를 materialize한다.
  - PointCloud3D color는 유지한다. blaze live에서도 intensity 기반 RGB point color 생성을 유지한다.
  - 느려진 cached point id + `SetPoint()`/`SetTypedTuple()` 경로를 버리고, `vtkFloatArray`/`vtkUnsignedCharArray` raw buffer copy 중심으로 바꿨다.
  - `VtkViewWidget` PointCloud3D는 point count, mask, RGB 유무가 같으면 `vtkCellArray` vertex topology를 재생성하지 않는다.
  - 연속 Surface3D/PointCloud3D frame에서는 반대쪽 VTK cache를 매번 무효화하지 않고 실제 actor 전환 시에만 정리한다.
  - blaze profiling이 꺼져 있으면 frame별 `steady_clock::now()` 호출도 하지 않게 했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine -j 8` 성공.

- `2026-04-24` `PointCloud Interaction Pick Trim`
  - PointCloud3D drag/rotate 중 프레임 드랍 후보를 렌더 경로 기준으로 재점검했다.
  - `TrackingVtkWidget::mouseMoveEvent()`가 VTK interactor 처리 후 매 mouse move마다 `vtkPointPicker::Pick()`을 수행해 interaction render와 picking 비용이 겹치는 구조를 확인했다.
  - point picking은 버튼 없는 hover에서만 수행하고, drag/rotate/pan 중에는 picker 호출을 건너뛰도록 변경했다.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `Blaze 3D Latest Frame Display`
  - blaze 3D live가 GUI apply 완료까지 acquisition permit을 붙잡아 interaction 중 주기적 hitch를 만들 수 있는 구조를 수정했다.
  - `LatestBlazeSceneDispatcher`를 추가해 GUI thread에는 최신 3D scene만 적용하고, 아직 적용 전인 stale pending scene은 새 frame으로 교체한다.
  - blaze 3D callback은 payload enqueue 후 `cam->ready()`를 호출한다. 2D image callback의 GUI apply backpressure는 유지한다.
  - `VtkViewWidget`은 drag/rotate/pan 중 도착한 live frame의 heavy VTK buffer apply를 건너뛰어 pointer interaction을 우선한다.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `PointCloud Topology Mask Decoupling`
  - blaze viewer 대비 느린 원인을 추가 점검해, invalid mask 변화가 PointCloud3D vertex topology 재생성으로 이어지는 구조를 수정했다.
  - PointCloud3D는 point count/RGB 구성만 topology 변경 조건으로 사용하고, invalid mask는 point count를 압축하지 않고 invalid coordinate를 NaN으로 갱신한다.
  - blaze PointCloud3D adapter는 point cloud validMask 생성을 생략해 mask materialize와 mask 비교 비용을 제거했다.
  - point mapper는 direct scalar mode를 명시하고, topology 유지 frame에서는 `vtkPolyData::Modified()` 호출을 피한다.
  - point size를 2px에서 1px로 낮춰 fill cost를 줄였다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `PointCloud Surface Isolation`
  - PointCloud3D apply 시 surface 쪽을 건드리는지 재점검했다.
  - steady-state PointCloud3D는 surface rebuild를 수행하지 않았지만, `applyPointCloudData()`가 surface data/cache 잔존 여부를 검사해 `Initialize()`/`invalidateSurfaceCache()`를 호출하는 전환 비용이 있었다.
  - PointCloud3D apply에서 surface clear/invalidate를 제거했다. actor 전환은 `applyActiveActor()`가 active actor kind 기준으로 처리한다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `Blaze PointCloud Finite Payload`
  - render pipeline/adapter 흐름을 재점검한 결과, viewport에 보이는 점이 적어도 blaze PointCloud3D adapter가 전체 `Coord3D_ABC32f` 픽셀을 `PointCloudData::xyz`로 만들어 VTK에 전체 buffer를 업로드하는 구조가 핵심 병목으로 판단됐다.
  - PointCloud3D adapter는 finite point만 `PointCloudData`에 push하고, invalid/NaN point는 renderer payload 생성 단계에서 제외한다.
  - point color는 intensity component를 같은 loop에서 읽어 finite point에만 RGB로 push한다.
  - PointCloud3D용 기존 전체 intensity->RGB 복사 helper를 제거했다.
  - `GRAPHICSENGINE_BLAZE_PROFILE=1` 로그에 renderer 전달 point count를 추가했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `PointCloud Static Interaction Mapper`
  - stream이 아닌 정적 point cloud 파일도 이동/회전 시 끊기는 문제를 렌더 path 기준으로 점검했다.
  - 기존 point cloud path는 `vtkPolyDataMapper + Verts` cell topology를 사용해 단순 point 표시에도 cell geometry 비용이 붙었다.
  - PointCloud3D mapper를 `vtkPointGaussianMapper`로 바꾸고 `SetScaleFactor(0.0)`로 단순 point 렌더링 경로를 사용하게 했다.
  - PointCloud3D 갱신 path에서 `Verts` cell array 생성을 제거하고 `vtkFloatArray` 좌표/RGB scalar array만 갱신한다.
  - static point-only `vtkPolyData` 파일은 Surface3D mapper가 아니라 PointCloud3D point mapper로 라우팅한다.
  - 검증: `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `PointCloud Remaining Performance Candidates`
  - 추가 개선 후보를 render pipeline/adapter 기준으로 점검했다.
  - 1순위 후보는 blaze PointCloud3D adapter의 point-only mode에서도 `orientedIndex()`를 매 pixel 계산하는 불필요 비용이다. PointCloud3D만 생성할 때는 range image index가 필요 없다.
  - 2순위 후보는 `BlazeAdapter::toScenePayload()`가 매 frame `PointCloudData::xyz`와 RGB vector를 새로 allocation/reserve하는 구조다. reusable payload buffer 또는 adapter-local scratch buffer가 필요하다.
  - 3순위 후보는 point color RGB triplet 생성/업로드 bandwidth다. 현재는 color 유지가 요구사항이므로 제거하지 않았고, 향후 성능 모드 정책으로 분리할 수 있다.
  - 4순위 후보는 버튼 없는 hover에서도 point 수가 많을 때 `vtkPointPicker::Pick()`가 빈번히 발생하는 비용이다. drag 중 pick은 제거됐지만, hover pick coalescing 또는 pixel movement threshold가 추가 후보다.
  - 5순위 후보는 Surface3D의 frame별 scalar min/max scan과 `SetScalarRange()` 갱신 정책이다. PointCloud3D 직접 병목은 아니지만 mode 전환/복합 scene에서 GUI thread 시간을 계속 쓴다.
  - `AGENTS.md`, `README.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/DEVELOPMENT_GUIDE.md`에 다음 작업 후보로 기록했다.

- `2026-04-24` `Temporary Hover Picker Disable`
  - 성능 비교를 위해 3D hover `vtkPointPicker::Pick()` 경로를 임시 비활성화했다.
  - `VtkViewWidget.cpp`에 `kEnable3DHoverPointPicking = false` gate를 추가했다.
  - `setPointInspectionEnabled(true)`가 호출되어도 gate가 꺼져 있으면 hover text를 비우고 pick은 수행하지 않는다.
  - 재활성화는 `kEnable3DHoverPointPicking` 값을 true로 바꾸는 방식으로 제한했다.

- `2026-04-24` `Hover Picker Candidate Excluded`
  - picker off 비교 후 성능 문제가 여전히 발생해 hover picker를 주 병목 후보에서 제외했다.
  - `kEnable3DHoverPointPicking` 임시 gate 변경은 되돌렸다.
  - 기존 정책대로 point picking은 버튼 없는 hover에서만 수행하고, drag/rotate/pan 중 picker 호출 금지는 유지한다.
  - 다음 성능 후보는 blaze PointCloud3D adapter의 point-only index 계산 제거, per-frame vector allocation 재사용, RGB bandwidth 정책, Surface3D scalar range 갱신 분리다.

- `2026-04-24` `Documentation Sync and Defect Review`
  - `README.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`를 현재 코드 기준으로 다시 점검하고 문구를 정리했다.
  - 구조 문서의 `src/main.cpp` 하위 bullet 들여쓰기 오류를 수정해 callback/ready 정책 소속이 명확하게 보이도록 정리했다.
  - 구조 문서의 PointCloud 경로 설명에서 이미 제거된 `vertices` 생성 표현을 실제 구현인 raw array 갱신 경로로 교체했다.
  - README의 PointCloud3D 설명 중 어색한 표현을 정리했다.
  - 문서 결함은 현재 기준으로 위 두 건이 명시적 오류였고, 나머지 주요 상태 서술은 코드와 대체로 일치함을 확인했다.

- `2026-04-24` `Optional OpenMP Guard And Safe Buffer Update`
  - `CMakeLists.txt`에 `find_package(OpenMP QUIET)`를 추가하고, 감지된 경우에만 `OpenMP::OpenMP_CXX` 링크와 `GRAPHICSENGINE_HAS_OPENMP` define을 넣었다.
  - `VtkViewWidget.cpp`의 무조건 `omp.h` include를 제거하고 OpenMP pragma를 compile-time guard로 감쌌다.
  - Surface3D topology 재사용 fast path는 `vtkPoints::SetPoint()`/`vtkFloatArray::SetValue()` 직접 병렬 호출 대신 raw float buffer를 받아 index별로 채우는 방식으로 정리했다.
  - PointCloud3D valid-mask path도 같은 guard를 적용해 OpenMP 없는 툴체인에서 그대로 serial compile 되게 맞췄다.
  - 현재 로컬 VTK 9.6에 없는 `vtkPointGaussianMapper::SetSplatDistance()` 호출을 제거했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.

- `2026-04-24` `Docs Refresh And Git`
  - `README.md`, `docs/GRAPHICS_ENGINE_STRUCTURE.md`, `docs/DEVELOPMENT_GUIDE.md`, `AGENTS.md`, `docs/REPORT.md`를 현재 코드 상태 기준으로 최신화했다.
  - 비동기 geometry load, optional OpenMP 연결, Surface3D raw buffer fast path, Vtk backend loading signal 상태를 문서에 반영했다.
  - performance report는 이미 반영된 항목과 남은 후보를 구분하도록 정리했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.
  - git 반영함.

- `2026-04-27` `PointCloud Frame Drop Pipeline Review`
  - `docs/REPORT.md`, blaze live callback, `LatestBlazeSceneDispatcher`, `BlazeAdapter::toScenePayload()`, `GraphicsEngine::setSceneData()`, `VtkViewWidget::applyPointCloudData()/rebuildPointCloudPipeline()/scheduleRender()`를 점검했다.
  - PointCloud3D 프레임 저하는 adapter의 per-frame vector allocation/fill, point-only 모드에서도 `orientedIndex()` 계산, RGB triplet 생성, GUI thread VTK array copy/Modified/render가 누적되는 구조로 정리했다.
  - 카메라 시점 변경 중 저하는 QVTK interactor render와 stream apply/render가 같은 GUI/OpenGL thread에서 경쟁하고, interaction 중 payload 생성은 계속 진행되는 구조가 원인 후보로 확인됐다.
  - 코드 수정은 하지 않았고, 분석만 수행했다.

- `2026-04-27` `Blaze PointCloud Adapter Fast Path`
  - `BlazeAdapter::toScenePayload()`에 RangeFrame 없는 PointCloud3D 전용 fast path를 추가했다.
  - PointCloud 전용 경로에서 `orientedIndex()` 계산을 제거하고, row valid count + prefix offset 기반 compact fill로 바꿨다.
  - OpenMP 감지 시 valid count scan, point/RGB fill, auxiliary scalar copy loop가 병렬 실행되도록 guard macro를 추가했다.
  - 검증: `git diff --check` 성공, `cmake --build cmake-build-debug --target GraphicsEngine` 성공.
