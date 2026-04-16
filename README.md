# GraphicsEngine

이 프로젝트는 `Qt + VTK` 기반의 범용 2D/3D 시각화 엔진 `GraphicsEngine`의 뼈대를 제공합니다.

## 목표
- 어느 `Qt` 윈도우에도 붙일 수 있는 재사용 가능한 위젯
- `RangeFrame` 공통 데이터 모델 기반 2D/3D 전환
- 향후 `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8` 어댑터 확장

## 현재 포함 내용
- `GraphicsWidget`: VTK 렌더러를 감싸는 `QWidget`
- `RangeFrame`: 공통 입력 데이터 구조
- `MainWindow`: 2D/3D 전환과 테스트용 샘플 데이터 표시

## 빌드 전제
- `Qt6 Widgets`
- `VTK` with Qt support (`QVTKOpenGLNativeWidget`)

## 다음 확장 포인트
- 센서별 adapter
- OpenCV 기반 전처리
- 2D 전용 빠른 경로와 3D surface/point 렌더링 분리
