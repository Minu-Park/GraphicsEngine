# 📊 GraphicsEngine Module

[![C++ Standard](https://img.shields.io/badge/C%2B%2B-20-blue.svg?style=flat-square)](https://en.cppreference.com/w/cpp/compiler_support)
[![Qt Version](https://img.shields.io/badge/Qt-6.4%20%2B-green.svg?style=flat-square)](https://www.qt.io/)
[![Rendering Engine](https://img.shields.io/badge/Visualization-VTK%209.x-red.svg?style=flat-square)](https://vtk.org/)
[![Acceleration](https://img.shields.io/badge/Acceleration-OpenMP-blueviolet.svg?style=flat-square)](https://www.openmp.org/)

 generic 2D 고속 시각화 및 VTK(Visualization Toolkit) 기반 3D 포인트 클라우드/메쉬 렌더링을 지원하는 고성능 Qt6 그래픽스 위젯 라이브러리입니다.

---

## 🚀 Key Features

* **하이브리드 렌더링 엔진 (2D / 3D 분리 구조)**:
  * **2D Fast Path**: 초당 수백 프레임의 고속 줌/패닝, 픽셀 좌표 실시간 트래킹 및 주석 그리기(QGraphicsView 기반).
  * **3D VTK Path**: 대용량 SurfaceMesh 및 PointCloudData를 CPU/GPU 오버헤드 없이 비동기식으로 렌더링(QVTKOpenGLNativeWidget 연동).
* **고도화된 분석 유틸리티**: 실시간 마우스 오버 트래커, 축별 Overlay 스크롤바, 단면 정보 해석을 위한 `LineProfile` 곡선 차트 분석기 등 프리미엄 시각 분석 도구 제공.
* **비동기 기하 정보 로더**: PLY, OBJ 등 대형 3D 형상 리소스를 `QtConcurrent::run` 멀티스레드 기반으로 로드하여 GUI 스레드를 가로막지 않고 매끄럽게 처리합니다.
* **하드웨어 제로-커플링**: 하드웨어 제조사 SDK에 직접 의존하지 않고 오직 중립 데이터 포맷(`RangeFrame`, `GraphicsScene3D`)만을 입력받아 그래픽 처리를 격리 수행합니다.

---

## 📦 Rendering Pipeline Architecture

입력된 프레임이 데이터 성격(2D/3D)에 따라 각기 다른 최적 경로를 타고 렌더링 영역으로 흘러가는 파이프라인 구조입니다.

```mermaid
graph TD
    InputFrame[Input Frame / Payload] --> TypeCheck{Is 2D or 3D?}
    
    TypeCheck -->|2D QImage| FastPath[2D Fast Path]
    FastPath --> QGV[QGraphicsView / QGraphicsScene]
    QGV --> Viewport2D[2D Viewport Rendering]
    
    TypeCheck -->|3D Scene3D / PLY| VTKPath[3D VTK Path]
    VTKPath --> Converter[Point Cloud / Mesh Converter]
    Converter -->|OpenMP Acceleration| VTKActors[VTK PolyData / Actors]
    VTKActors --> QVTK[QVTKOpenGLNativeWidget]
    QVTK --> Viewport3D[3D Viewport Rendering]
```

---

## 🛠️ Requirements & Dependencies

| Requirement | Description |
| :--- | :--- |
| **OS Support** | macOS 12+ / Windows 10+ |
| **C++ Standard** | C++20 필수 |
| **Qt SDK** | Qt 6.4 이상 (Widgets, Concurrent 필수) |
| **VTK Rendering** | VTK 9.0 이상 (`QVTKOpenGLNativeWidget` 컴포넌트 지원 필수) |
| **OpenMP** | 대용량 포인트 변환 고속 가속화를 위해 컴파일러 레벨 지원 권장 |

---

## 💻 Quick Start

### 1. CMake Integration
상위 프로젝트 CMakeLists.txt에 라이브러리 타겟으로 서브디렉토리를 추가해 링크합니다.

```cmake
# Add module target
add_subdirectory(modules/GraphicsEngine)

# Link to host target
target_link_libraries(YourHostApp PRIVATE GraphicsEngine::GraphicsEngine)
```

### 2. Basic Example
```cpp
#include "engine/GraphicsEngine.h"
#include <QMainWindow>
#include <QApplication>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    
    QMainWindow win;
    GraphicsEngine* engine = new GraphicsEngine(&win);
    win.setCentralWidget(engine);

    // 2D 이미지 데이터 실시간 전달
    QImage frame = // ... 카메라 프레임 수신 ... ;
    engine->setImage(frame);

    // 3D 씬 데이터 설정 (Mesh / PointCloud)
    // GraphicsScene3D scene3d = ... ;
    // engine->setScene3D(std::move(scene3d));

    win.show();
    return app.exec();
}
```

---

## ⚠️ Development Notes

> [!IMPORTANT]
> **제조사 SDK 아키텍처 격리 원칙**
> 이 그래픽 엔진의 헤더 파일(`engine/*.h`) 내부에는 Basler Pylon 이나 Gocator GoPxL 등 특정 제조사 센서 SDK의 타입을 절대 `#include`하거나 파라미터로 노출하지 않아야 합니다. 센서 데이터 타입은 어댑터 패턴을 통해 중립 씬 객체(`GraphicsScene3D`)로 가공해 전달받아야 결합도를 제어할 수 있습니다.

> [!WARNING]
> **스레드 안전 3D 스냅샷**
> GUI 메인 루프 외부의 장치 Grab 백그라운드 스레드에서 3D 공간 연산이나 변환을 실행할 경우, 렌더링 스레드 데이터 정합성 충돌이 일어날 수 있습니다. 반드시 `engine->scene3DRequest()`를 호출해 획득한 GUI 컨트롤 스냅샷 파라미터(카메라 뷰, 가시성 등)를 바탕으로 데이터셋을 전처리하십시오.

> [!TIP]
> **OpenMP 가속화 활성화**
> 수백만 점의 포인트 클라우드를 처리할 때 프레임 레이트 저하를 예방하려면, 빌드 시 OpenMP가 탐색되어 빌드 플래그(`-fopenmp`)가 제대로 컴파일러에 전달되었는지 CMake 로그를 확인해야 합니다.
