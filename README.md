# GraphicsEngine

이 프로젝트는 `Qt + VTK` 기반의 범용 2D/3D 시각화 엔진 `GraphicsEngine`의 뼈대를 제공합니다.

## 목표
- 어느 `Qt` 윈도우에도 붙일 수 있는 재사용 가능한 엔진 위젯
- `RangeFrame` 공통 데이터 모델 기반 멀티모달 2D/3D 전환
- 향후 `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8` 어댑터 확장
- 성능 우선의 `2D fast path` 확보

## 현재 포함 내용
- `GraphicsEngine`: 상위 public API와 scene orchestration
- `ImageViewBackend`: MQIT 기반 2D fast path
- `VtkViewBackend`: VTK 기반 3D backend 초안
- `SceneFileLoader`: 이미지와 Gocator CSV 입력 분기
- `RangeFrame`: 공통 입력 데이터 구조
- `MainWindow`: 현재 엔진 샘플 실행 창

## 빌드 전제
- `Qt6 Widgets`
- `VTK` with Qt support (`QVTKOpenGLNativeWidget`)

## 다음 확장 포인트
- 센서별 adapter
- OpenCV 기반 전처리
- `setRangeFrame()` 경로 추가 최적화
- `Image2D backend` / `VTK backend` 분리 안정화
- geometry / point cloud file format 확장
- GUI 네이티브 스타일 유지 기반 리디자인
