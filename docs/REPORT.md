# Graphics Engine Performance Analysis Report

## 1. Executive Summary
본 보고서는 GraphicsEngine 프로젝트의 소스 코드 및 아키텍처 점검을 통해 발견된 주요 퍼포먼스 병목 구간과 잠재적 리스크를 다룹니다. 현재 구조는 기능적으로 잘 분리되어 있으나, 대용량 3D 데이터를 실시간으로 처리할 때 CPU 부하가 집중되는 설계적 한계가 발견되었습니다.

---

## 2. 주요 퍼포먼스 이슈 리스트

### P0: 3D 표면 재구성 오버헤드 (Critical, 일부 반영)
*   **위치:** `src/graphics/VtkViewWidget.cpp` (`rebuildSurfacePipeline`)
*   **원인:** topology 변화가 없는 연속 frame에서도 surface 좌표/scalar 갱신 비용과 scalar range scan 비용이 남아 있음.
*   **영향:** 고해상도(1MP 이상) 데이터 처리 시 CPU 점유율 급증 및 실시간 FPS 저하.
*   **반영 상태:**
    *   해상도/유효 topology가 유지되면 triangle connectivity 재사용 반영됨.
    *   topology 유지 fast path는 raw float buffer 갱신 경로로 정리됨.
    *   OpenMP는 optional dependency로 연결됐고, 감지된 환경에서만 병렬 loop를 사용함.
*   **잔여 개선안:**
    *   topology 변경 frame의 triangle 생성 비용 추가 완화.
    *   scalar range 갱신 정책 분리.

### P0: UI 스레드 블로킹 (High, 반영)
*   **위치:** `src/engine/backends/VtkViewBackend.cpp` (`loadGeometryFile`)
*   **원인:** 대용량 geometry file parse가 UI thread를 오래 점유할 가능성.
*   **영향:** 대용량 모델 로딩 중 "응답 없음" 현상 발생 및 사용자 경험 저하.
*   **반영 상태:** `VtkViewBackend::loadGeometryFile()`가 `QtConcurrent::run` + `QFutureWatcher` 기반 비동기 reader 경로로 변경됨.
*   **잔여 개선안:** 진행률/취소 정책 필요 시 별도 추가.

### P1: 데이터 변환 효율성 (Medium)
*   **위치:** `src/engine/range/RangeFrameImageConverter.cpp`
*   **원인:** 2D 표시용 이미지 변환 시 Min/Max 탐색과 픽셀 값 정규화를 위해 전체 데이터를 두 번 스캔(Double-pass)함.
*   **영향:** 고해상도 프레임 변환 시 불필요한 메모리 대역폭 낭비 및 지연 시간 발생.
*   **개선안:** 
    *   단일 루프 내에서 Min/Max 탐색과 정규화를 동시에 수행.
    *   SIMD(SSE/AVX) 명령어를 활용한 벡터화 최적화.

### P1: 상호작용 중 데이터 드랍 (Medium)
*   **위치:** `src/graphics/VtkViewWidget.cpp` (`setRangeFrame`)
*   **원인:** 마우스 조작(회전, 확대 등) 중에는 새로운 프레임 업데이트를 즉시 리턴하여 무시함.
*   **영향:** 실시간 센서 스트리밍 중 사용자가 화면을 만지면 데이터 갱신이 멈춤.
*   **개선안:** 렌더링 빈도를 조절(Throttling)하되, 백그라운드 데이터 업데이트는 중단되지 않도록 로직 개선.

---

## 3. 아키텍처 및 코드 스타일 의견

*   **Positive:** 
    *   Backend/Adapter 패턴을 통한 UI와 로직의 분리가 우수함.
    *   `std::move`와 Move Semantics를 활용하여 대용량 객체 전달 시 복사를 방지하려 함.
*   **Improvement:**
    *   `RangeFrame` 구조체가 많은 개별 `std::vector`를 보유하고 있어 데이터 지역성(Data Locality) 측면에서 불리할 수 있음.
    *   VTK 객체(`vtkSmartPointer`)의 빈번한 생성/소멸보다는 풀링(Pooling)이나 재사용 전략이 더 필요함.

---

## 4. 우선순위 기반 개선 제안

1.  **순위 1 (P1):** 이미지 변환 단일 루프 최적화 (`RangeFrameImageConverter`)
2.  **순위 2 (P1):** Surface3D scalar range 갱신 정책 분리 (`VtkViewWidget`)
3.  **순위 3 (P1):** blaze adapter per-frame allocation 재사용 (`BlazeAdapter`)
4.  **순위 4 (P2):** interaction 중 데이터 업데이트 처리 방식 개선
