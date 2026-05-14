# Neutral Raw Render Checklist

## Goal
- Sensor adapter: SDK raw -> neutral `RangeFrame`.
- `GraphicsEngine`: `RangeFrame` -> Range2D / Surface3D / PointCloud3D display 변환.
- 정지 프레임 기준 Surface/PointCloud 전환 즉시 재표시.
- intensity 색상은 neutral bit-depth metadata 기준 유지.
- stereo ace/Gocator/Heliotis 등 organized depth/range 센서는 `RangeFrame` adapter를 기본 확장 방향으로 둠.

## Checklist
- [x] ~~현재 live 3D 요청/표시 흐름 확인.~~
- [x] ~~`RangeFrame` -> `PointCloudData` engine helper 추가.~~
- [x] ~~PointCloud3D availability를 `RangeFrame` 기준으로 확장.~~
- [x] ~~`scene3DRequest()`를 PointCloud3D에서도 `RangeFrame` 요청으로 변경.~~
- [x] ~~정지 중 Surface3D <-> PointCloud3D 전환 재표시 연결.~~
- [x] ~~구조 문서 갱신.~~
- [x] ~~빌드 검증.~~
- [x] ~~archive 1줄 기록.~~

## Boundary
- SDK/Pylon raw buffer는 `GraphicsEngine` 진입 금지.
- `RangeFrame`이 engine-neutral raw frame.
- live full `PointCloudData` scene-state 보관 금지.
- direct pointcloud meshing은 fallback. organized depth/range가 있으면 adapter에서 `RangeFrame` 생성.
