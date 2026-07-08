# 📊 GraphicsEngine Module

[![C++ Standard](https://img.shields.io/badge/C%2B%2B-17-blue.svg?style=flat-square)](https://en.cppreference.com/w/cpp/compiler_support)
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
| **OS Support** | Windows 10+ / Linux / macOS 12+ |
| **C++ Standard** | C++17 이상 필수 |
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

The target builds shared by default. Use `-DGRAPHICSENGINE_BUILD_SHARED=OFF`
when the host wants static integration.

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

### 2.1 Native Image Producer Example
Device modules that only need the 2D image contract can include the lightweight
native image header instead of the full scene type header.

```cpp
#include "engine/GraphicsImage.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

GraphicsImage makeMono8Image(const std::uint8_t* source, int width, int height)
{
    const int stride = width;
    const std::size_t size = static_cast<std::size_t>(stride)
        * static_cast<std::size_t>(height);

    auto storage = std::shared_ptr<const std::uint8_t>(
        new std::uint8_t[size],
        std::default_delete<std::uint8_t[]>());
    std::memcpy(const_cast<std::uint8_t*>(storage.get()), source, size);

    GraphicsImage image;
    image.storage = std::move(storage);
    image.size = size;
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.bitsPerPixel = 8;
    image.pixelFormat = GraphicsImagePixelFormat::Mono8;
    return image;
}
```

Hosts that own a `GraphicsEngine` instance pass the resulting payload through
`GraphicsEngine::setImage(const GraphicsEngine::Image&)`. Device modules should
not include or depend on `GraphicsEngine` widgets unless they also own rendering.

### 3. Host Startup Integration
이미 표시된 host window에 나중에 `GraphicsEngine`을 추가하는 앱은 초기 GL session 생성 시점의 늦은 전역 surface-format 설치를 피하기 위해 startup에서 명시적으로 준비할 수 있습니다. `GraphicsEngine`을 처음부터 직접 생성하는 기본 예제는 내부 fallback만으로 동작합니다.

```cpp
#include "engine/GraphicsEngine.h"
#include <QApplication>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    GraphicsEngine::installDefaultSurfaceFormat(); // before visible widgets
    // Create and show the host window.
    return app.exec();
}
```

---

## ⚠️ Development Notes

> [!WARNING]
> **비동기 스레드 렌더링**
> GUI 메인 스레드 외부(Grab 스레드 등)에서 3D 씬을 업데이트할 때 host/controller가 camera-native `GraphicsScene3D`를 구성한 뒤 public setter로 전달해야 합니다. GraphicsEngine은 acquisition request를 만들지 않고, 보유 데이터에서 표시 가능한 view만 파생합니다.

> [!TIP]
> **OpenMP 가속화 활성화**
> 수백만 점의 포인트 클라우드를 처리할 때 프레임 레이트 저하를 예방하려면, 빌드 시 OpenMP가 활성화되었는지 CMake 구동 로그를 확인해 주십시오.
