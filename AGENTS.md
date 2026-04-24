# GraphicsEngine Agent Guide

## Mission
- `GraphicsEngine` = 범용 멀티모달 시각화 엔진.
- 입력: `image`, `range frame`, `point cloud`, 향후 `scene data`.
- 센서: `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8`; 센서 종속 코드는 adapter로 분리.
- 최우선: 실제 성능. 시각 완성도는 다음.

## Hard Rules
1. 측정 원본 데이터와 표시 변환 데이터 분리.
2. `RangeFrame`은 organized 공통 모델 유지.
3. 외부 라이브러리 타입을 public API에 필요 이상 노출 금지.
4. GUI는 네이티브 앱 스타일 유지. 대형 리디자인은 별도 요청 전 금지.
5. 토큰 효율 최우선. 필요한 문서만 추가로 읽기.
6. Git 업로드 시, 변경 사항을 확인한 후 커밋시에 변경사항 함께 입력, 프로젝트 내 서브모듈은 변경사항만 반영.
7. 각 모듈은 독립된 책임 경계를 유지. 경계가 애매하거나 타 모듈 책임으로 우회해야 할 문제는 수정 전 사용자와 협의.
8. **이미지 스트림 엔진**: 정적 데이터가 아닌 실시간 스트림 처리가 본질. 연속 프레임 간 토폴로지(해상도/마스크) 변화가 없을 시 VTK 객체 재할당 없이 내부 데이터만 갱신하는 최적화 경로를 반드시 유지.
9. 성능 개선을 위해 멀티스레딩이 가능한 경우 적극적 활용

## Current Map
- `src/engine`
  - `GraphicsEngine`: public API, backend orchestration
  - `GraphicsSceneTypes`: display mode/range channel/scene payload/color view types
  - `backends/ImageViewBackend`: lightweight 2D path
  - `backends/VtkViewBackend`: VTK 3D path
  - `chrome/GraphicsEngineChrome`: toolbar/statusbar/actions
  - `graph/GraphDataBuilder`: image graph data builder
  - `graph/GraphDialogManager`: graph/statistics dialog ownership
- `src/graphics`
  - `ImageViewWidget`: 2D image view + line profile overlay interaction
  - `VtkViewWidget`: VTK 3D/range/surface experiments
  - `GraphViewWidget`, `StatisticViewWidget`: graph/statistics rendering
- `resources`: icons, app icon, QSS
- `references`: sample/reference CSV/PCD data
- `Camera`: Basler pylon camera submodule
- `docs/DEVELOPMENT_GUIDE.md`: 혼자 수정하기 위한 개발 가이드

## Active State
- `setImage`, `setRangeFrame`, `setPointCloud`, `setSceneData` API 있음.
- `setRangeFrame`, `setPointCloud`, `setSceneData` rvalue 경로 있음.
- 2D/3D backend 분리 진행 중.
- `ImageDisplayTransform`으로 source/display image 분리.
- color view 공통 모델 있음.
- `GraphicsSceneContent`로 표시 모드별 payload 생성 범위 제어함.
- `RangeFrame -> Grayscale16 QImage` 재사용 fast path 있음.
- Range2D statusbar view popup에서 `Range/Intensity/Confidence` 채널 전환 가능.
- load file 분기: image / Gocator CSV / geometry.
- 2D 작업면은 다크모드와 무관하게 흰색.
- 2D toolbar reset view 없음. zoom/original/fit만 유지.
- invalid payload/mode availability/point cloud 검증 1차 보강됨.
- graph dialog ownership은 `GraphDialogManager`로 분리됨.
- graph sampling은 display image가 아니라 source image 기준.
- 2D hover 좌표/색상 추출은 검증 완료로 봄.
- Surface3D topology cache 있음. PointCloud3D는 `vtkPointGaussianMapper` 기반 raw array 갱신, active actor cache 있음.
- static point-only geometry도 surface mapper가 아니라 PointCloud3D point mapper로 라우팅됨.
- blaze live PointCloud3D는 point color를 유지함. 포인트 좌표는 다운샘플링하지 않음.
- blaze PointCloud3D adapter는 finite point만 `PointCloudData`에 넣음. invalid/NaN point는 생성 단계에서 제외.
- PointCloud3D는 `Verts` cell topology를 만들지 않음. point count/RGB 구성 변화 시 array tuple 수만 재설정.
- PointCloud3D apply는 surface data/cache를 clear/invalidate하지 않음.
- 3D hover point picking은 버튼 없는 hover에서만 수행. drag/rotate/pan 중 picker 호출 금지.
- picker off 비교 후 주 성능 병목 후보에서 제외.
- Range2D hover용 `RangeFrame` 전체 복사 제거됨.
- Range2D 변환은 channel buffer 직접 접근 경로 사용.
- Surface3D raw VTK pointer update는 체감 저하로 제거됨. 기존 insert 경로 + topology cache 유지.
- Surface3D topology 유지 fast path는 raw float buffer 갱신 기준으로 정리됨. OpenMP는 선택 감지 시에만 사용.
- `VtkViewWidget`은 원본 `RangeFrame`/`PointCloudData`를 중복 보관하지 않음.
- stream/render 갱신 주기 제한은 성능 개선 후보에서 제외.
- blaze 3D live는 최신 프레임 병합 큐 사용. GUI apply 완료 대기 대신 enqueue 후 `cam->ready()` 호출.
- 3D interaction 중에는 live VTK buffer apply를 건너뛰어 drag/rotate/pan을 우선함.
- geometry file load는 `VtkViewBackend` 내부 `QtConcurrent::run` 비동기 경로 사용.
- Qt 최소 요구는 6.4로 명시됨. 로컬 `/opt/VTK`는 별도 Qt 6.11 요구 가능.
- `references/`는 추적 대상. `cmake-*`, `.idea`, `.DS_Store`, `autosync.sh`는 비추적.

## Next
1. 2D image stream `QPixmap::fromImage()` 비용 검토.
2. blaze PointCloud3D adapter에서 point-only mode의 `orientedIndex()` 계산 제거.
3. blaze adapter `PointCloudData`/RGB vector per-frame allocation 재사용 구조 검토.
4. Surface3D scalar range 갱신 정책 분리.
5. `Surface3D`, `PointCloud3D` backend 기능 확장.

## Read-On-Demand
- 긴 작업 이력: `docs/AGENTS_ARCHIVE.md`
- 구조 상세: `docs/GRAPHICS_ENGINE_STRUCTURE.md`
- 개발 가이드: `docs/DEVELOPMENT_GUIDE.md`
- 평소에는 위 파일 읽지 말고, 관련 맥락 필요할 때만 읽기.

## Log Policy
- 매 턴 종료 시 작업 로그를 남김.
- 로그 본문은 `AGENTS.md`에 남기지 않음.
- 작업 이력은 `docs/AGENTS_ARCHIVE.md`에서 별도 관리.
- 필요할 때만 `docs/AGENTS_ARCHIVE.md`를 참조.
- 루트 `AGENTS.md`는 세션 주입 비용 최소화가 우선.
- archive에는 public API/구조/성능/git 반영 여부 중심으로 기록.

## User Style
- 답변 매우 짧게.
- 존댓말 금지.
- 설명/추론 과정 출력 금지.
- 정확성 우선, 최소 토큰.
- 문장보다 명사형 선호: `반영`, `확인`, `기록`, `수정중`.
- 종결은 `함`, `했음` 위주.

## History
- 작업 이력 파일: `docs/AGENTS_ARCHIVE.md`
