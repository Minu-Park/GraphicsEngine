# GraphicsEngine

> generic 2D 이미지 시각화 및 VTK 기반 3D 포인트 클라우드/서페이스 메쉬 데이터 렌더링을 제공하는 고성능 Qt6 그래픽스 위젯 라이브러리입니다.

이 모듈은 하드웨어 SDK(Pylon, GoPxL 등)의 세부 명세에 종속되지 않고, 센서 중립적인 데이터 모델(`RangeFrame`, `GraphicsScene3D`)을 입력받아 고해상도 그래픽 데이터로 시각화 및 라인 프로파일 분석 기능을 제공하는 독립 라이브러리입니다.

---

## 📌 주요 특징 (Key Features)
- **센서 중립적 인터페이스 (Neutral Raw Model)**: 특정 센서 SDK 자료형을 직접 참조하지 않는 순수 가상 어댑터 인터페이스(`Scene3DAdapter`) 및 데이터 구조(`RangeFrame`)를 제공하여 라이브러리의 재사용성을 극대화합니다.
- **듀얼 엔진 아키텍처 (2D / 3D 분리)**:
  * **2D Fast Path**: 경량 `QGraphicsView` 기반 프레임워크를 사용하여 실시간 고배율 줌, 패닝, 픽셀 좌표 트래킹 및 성능 지연 없는 렌더링을 보장합니다.
  * **3D VTK Path**: VTK(Visualization Toolkit) 기반의 3D 뷰어 엔진을 결합하여 대용량 3D 데이터(SurfaceMesh, PointCloudData)를 비동기로 빌드하고 렌더링합니다.
- **오버레이 컴포넌트 탑재**: 뷰포트 공간을 효율적으로 사용하기 위해 렌더 영역 내에 마우스를 오버할 때만 활성화되는 스크롤바와, 분석용 `LineProfile` 인터랙션 오버레이 및 컨텍스트 메뉴를 내장하고 있습니다.
- **비동기 기하 데이터 로드**: static PLY 등 파일 시스템 데이터 로딩 시 `QtConcurrent::run` 기반의 백그라운드 리더 패스를 적용하여 UI 스레드가 멈추는 블로킹 현상을 완벽히 방지합니다.

## 🛠️ 요구 사양 및 의존성 (Prerequisites & Dependencies)
- **OS**: macOS / Windows
- **언어 표준**: C++20 이상
- **필수 의존성**:
  - **CMake**: 버전 3.21 이상
  - **Qt6**: 버전 6.4 이상 (Widgets, Concurrent 컴포넌트 필수)
  - **VTK**: Qt 바인딩 컴포넌트(`QVTKOpenGLNativeWidget`)를 지원하는 최신 라이브러리
  - **OpenMP**: 대용량 그래픽 구조체 구축 및 변환 속도 가속을 위한 빌드 의존성
- **선택적 의존성**:
  - 외부 하드웨어 모듈(`Camera`, `Gocator`) 연동을 위한 어댑터 컴파일러 환경

## 🚀 시작하기 (Quick Start & Build)

### 1. 빌드 방법
프로젝트 CMake에 모듈 디렉토리를 포함하여 타겟으로 연결합니다.

```cmake
# CMakeLists.txt 예시
add_subdirectory(modules/GraphicsEngine)
target_link_libraries(<your_target> PRIVATE GraphicsEngine::GraphicsEngine)
```

### 2. 사용 예제 (API Usage)
```cpp
#include "engine/GraphicsEngine.h"
#include "engine/GraphicsSceneTypes.h"
#include <QMainWindow>

int main(int argc, char* argv[])
{
    // ... Qt Application 초기화 ...

    QMainWindow mainWindow;
    GraphicsEngine* engine = new GraphicsEngine(&mainWindow);
    mainWindow.setCentralWidget(engine);

    // 2D 이미지 또는 Range2D 이미지 전송
    QImage frameImage = // ... 데이터 취득 ...;
    engine->setImage(frameImage);

    // 3D 씬 데이터 빌드 요청 파라미터 획득 예제
    GraphicsScene3DRequest request = engine->scene3DRequest();

    // 이후 어댑터를 통해 가공된 GraphicsScene3D 데이터를 setScene3D로 전달
    // engine->setScene3D(std::move(scene3d));

    mainWindow.show();
}
```

---

## 📂 디렉토리 구조 (Directory Structure)

```text
GraphicsEngine/
├── CMakeLists.txt             # 라이브러리 CMake 타겟 설정 및 의존성 검색
├── docs/                      # 개발 프로세스 및 그래픽스 아키텍처 상세 문서
├── src/
│   ├── engine/
│   │   ├── GraphicsEngine.h/.cpp       # 공개 API 및 렌더링 백엔드 통합 조율 클래스
│   │   ├── GraphicsSceneTypes.h        # 2D/3D 디스플레이 모드 및 채널 Payload 정보
│   │   ├── GraphicsInputFileLoader.h   # 이미지, PCD, CSV 등 입력 확장자 판별/라우팅
│   │   ├── analysis/                   # Line Profile 데이터 빌더 및 다이얼로그 클래스
│   │   ├── adapters/                   # 데이터 어댑터 인터페이스 규격
│   │   └── backends/
│   │       ├── ImageViewBackend.h/.cpp # QGraphicsView 기반 2D 초고속 프레임 렌더러
│   │       └── VtkViewBackend.h/.cpp   # VTK 기반 3D 그래픽스 처리 백엔드
│   └── graphics/
│       └── plot/                       # 분석 데이터 통계 그래프 관련 위젯군
└── references/                # 검증 및 시연용 이미지, CSV, PCD 샘플 데이터
```

---

## ⚠️ 아키텍처 규칙 및 제약 (Boundaries & Rules)
- **SDK 비노출 원칙**: `GraphicsEngine` 라이브러리의 모든 공개 헤더 API는 Basler Pylon SDK, LMI GoPxL SDK, 심지어 VTK나 PCL 전용 헤더의 타입이나 자료형을 외부로 노출하지 않아야 합니다. 타입 격리는 개발과 연동의 기본 조건입니다.
- **백엔드 경계 수호**: VTK 백엔드는 3D Surface3D/PointCloud3D 시각화 전용입니다. 2D 이미지의 그레이스케일 스케일링, 색상 맵핑, 시퀀스 플레이 등 모든 2D 프레임은 `ImageViewBackend` 단일 경로로만 렌더링해야 합니다.
- **스레드 안전 스냅샷 (`scene3DRequest()`)**:
  * 3D 데이터 변환을 백그라운드 워커 스레드에서 처리할 때, 실시간 화면 설정 값(표시 모드, 스케일 범위 등)의 동기화를 위해 반드시 `GraphicsEngine::scene3DRequest()`를 통해 안전한 스냅샷을 획득한 후 데이터를 처리해야 합니다.
  * `scene3DRequest()`는 GUI 스레드와의 경계를 넘나들 때 Qt 큐 방식으로 메인 윈도우 스냅샷을 블로킹하여 단 한번 안전하게 생성합니다.
- **지연 없는 그래픽 인터랙션**: 3D 뷰포트를 사용자가 마우스로 드래그, 회전, 줌인하는 동안에도 센서로부터 수신되는 실시간 라이브 프레임 업데이트가 버벅임 없이 자연스럽게 동작하도록 렌더 파이프라인의 임시 오브젝트 생성을 철저히 지양합니다.

## 📝 라이선스 (License)
본 라이브러리는 독점 상용 라이선스를 따르며 사전 동의 없는 복제 및 재배포를 금지합니다.
