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
