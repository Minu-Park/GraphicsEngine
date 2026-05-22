# GraphicsEngine

> generic 2D 시각화 및 VTK 기반 3D 포인트 클라우드/메쉬 렌더링을 지원하는 고성능 Qt6 그래픽스 위젯 라이브러리입니다.

센서 제조사 SDK 의존성을 노출하지 않고, 중립 데이터 구조(`RangeFrame`, `GraphicsScene3D`)를 입력받아 실시간 그래픽스 처리를 수행합니다.

---

## 📌 주요 특징
- **2D / 3D 분리 렌더링**:
  * **2D Fast Path**: 경량 `QGraphicsView` 기반 고속 줌/패닝 및 좌표 트래킹.
  * **3D VTK Path**: VTK(Visualization Toolkit) 연동을 통한 SurfaceMesh 및 PointCloudData 비동기 렌더링.
- **분석 유틸리티 내장**: 실시간 그래픽 정보 탐색을 위한 마우스 hover 트래커, 영역 내 Overlay 스크롤바, `LineProfile` 단면 곡선 분석 기능 제공.
- **비동기 기하 로딩**: PLY 등 3D 기하 파일을 `QtConcurrent::run` 백그라운드 스레드에서 무중단으로 로드합니다.

## 🛠️ 요구 사양 및 의존성
- **OS**: macOS / Windows
- **언어 표준**: C++20
- **의존 라이브러리**:
  - Qt6 (Widgets, Concurrent - 최소 6.4 이상)
  - VTK (Qt 바인딩 컴포넌트 `QVTKOpenGLNativeWidget` 필수)
  - OpenMP (대용량 연산 및 변환 속도 가속화 필수)

## 🚀 빌드 및 사용 예제

### 1. 빌드 방법
상위 CMake 프로젝트에서 라이브러리 타겟으로 추가하여 링크합니다.
```cmake
add_subdirectory(GraphicsEngine)
target_link_libraries(<target> PRIVATE GraphicsEngine::GraphicsEngine)
```

### 2. 사용 예제
```cpp
#include "engine/GraphicsEngine.h"
#include <QMainWindow>

int main(int argc, char* argv[])
{
    // ... Qt Application 구성 ...
    QMainWindow win;
    GraphicsEngine* engine = new GraphicsEngine(&win);
    win.setCentralWidget(engine);

    // 2D 이미지 데이터 직접 입력
    QImage frame = // ... 이미지 획득 ...;
    engine->setImage(frame);

    // 3D 씬 데이터 설정
    // engine->setScene3D(std::move(scene3d));

    win.show();
}
```

## ⚠️ 개발 주의사항
- **SDK 격리**: 공개 API(헤더)에 장치 SDK 전용 자료형이나 VTK/PCL 클래스 정의를 외부에 노출하지 않아야 합니다.
- **스레드 안전 스냅샷**: 백그라운드에서 3D 씬 변환 연산을 돌릴 때는 GUI 스레드와의 데이터 정합성을 맞추기 위해 `engine->scene3DRequest()` 스냅샷을 획득해 사용합니다.
