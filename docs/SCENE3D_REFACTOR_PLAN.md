# Scene3D Contract

## Keywords
- `GraphicsScene3D`
- `GraphicsScene3DContent`
- `GraphicsScene3DRequest`
- `Scene3DAdapter`
- `SurfaceMeshData`
- `InitialView3D`
- `setScene3D`
- `scene3DRequest`
- `convertScene3D`
- `retainSurfaceMesh`

## Current Contract
- 2D public input: `setImage(QImage)`, `setRangeFrame(RangeFrame)`.
- 3D public input: `setScene3D(GraphicsScene3D&&)`.
- Neutral payload: `RangeFrame`, `PointCloudData`, `SurfaceMeshData`.
- Vendor payload: adapter 내부 책임. engine public API 노출 금지.
- Engine responsibility: availability, mode fallback, visible-resource apply, backend routing.
- Adapter responsibility: raw source를 request 기준 neutral payload로 변환.
- `main.cpp` responsibility: callback wiring, request 조회, adapter 호출, public setter 호출, `ready()`.

## Request Policy
- Bootstrap: 3D payload 없음이면 `All`. 원인: availability 발견 필요.
- `Image2D`: 기존 3D payload 있으면 `None`. 원인: 표시와 무관한 3D 변환 제거.
- `Range2D`: `RangeFrame`, auxiliary 포함. 원인: channel menu/analysis 필요.
- `Surface3D`: current surface source 기준 `SurfaceMesh` 또는 `RangeFrame`.
- `PointCloud3D`: `PointCloud`, color 포함. 원인: point cloud 색상 유지.
- Unsupported request content: adapter가 fallback하거나 `std::nullopt` 반환.

## Surface Retention
- live `SurfaceMeshData`: 기본 `retainSurfaceMesh=false`.
- 결과: backend/render path로 move, engine은 availability/count만 유지.
- static redisplay 필요: `meta.retainSurfaceMesh=true`.
- `surfaceMesh + rangeFrame` 동시 입력: explicit `surfaceMesh` 표시.

## Removed Legacy
- `setSceneData`
- `preferredSceneContent`
- `GraphicsSceneContent`
- external live dispatcher
- blaze scratch buffer
- source-specific engine API

## Open Decisions
- frame admission/drop: `cam->ready()` backpressure와 current display request 기준.
- interaction exception: GUI/OpenGL contention 방지를 위한 renderer apply skip/drop 허용.
- Surface3D scalar range: 현재 frame min/max auto.
- request snapshot cost: worker thread에서 GUI blocking 호출.
