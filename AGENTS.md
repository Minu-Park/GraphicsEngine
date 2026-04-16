# Gocator Graphics Widget Project Guide

## 목적
- `GraphicsWidget`을 중심으로 `Qt + VTK` 기반의 범용 2D/3D 시각화 위젯을 만든다.
- `Gocator`, `Basler blaze`, `stereo`, `Heliotis H8` 등 서로 다른 센서 데이터를 공통 내부 모델로 정규화한 뒤 동일한 렌더링 파이프라인에 태운다.
- 측정 정확도용 원본 데이터와 보기 좋은 표시용 데이터를 분리할 수 있는 구조를 유지한다.

## 현재 단계
1. 프로젝트 뼈대 구성
2. `GraphicsWidget` 기본 위젯 골격 구현
3. 공통 `RangeFrame` 데이터 모델 정의
4. 2D/3D 전환 가능한 VTK 렌더링 구조 마련

## 디렉터리 구조
- `src/app`: 샘플 애플리케이션과 메인 윈도우
- `src/graphics`: `GraphicsWidget`과 공통 시각화 데이터 구조

## 단계별 개발 가이드
1. `RangeFrame`을 센서 공통 내부 모델로 유지한다.
2. 센서별 파서는 `Adapter` 레이어로 분리한다.
3. `GraphicsWidget`은 입력 데이터를 받아 2D/3D 표현만 담당한다.
4. 렌더링 전처리는 우선 최소화하고, 성능 병목이 확인된 이후에만 추가 최적화를 넣는다.
5. 측정용 로직과 디스플레이용 보간/평활은 반드시 분리한다.

## 다음 우선순위
1. CSV/SDK 입력을 `RangeFrame`으로 변환하는 어댑터 추가
2. 2D 컬러맵, 3D surface mesh, point view를 각각 독립 파이프라인으로 정리
3. OpenCV 기반 전처리 레이어 추가
4. 대용량 데이터와 고FPS 대응을 위한 버퍼 재사용 구조 추가
