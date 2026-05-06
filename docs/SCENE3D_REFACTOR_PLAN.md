# Scene3D Refactor Plan

## Purpose
- 3D 입력 API를 sensor-neutral 구조로 정리.
- `main.cpp`는 callback wiring과 adapter invocation만 유지.
- adapter는 raw source를 neutral 3D scene으로 변환.
- engine은 현재 display mode 하나만 렌더.

## Target Shape
- 2D: `GraphicsEngine::setImage(QImage)`.
- 3D: `GraphicsEngine::setScene3D(GraphicsScene3D&&)`.
- Neutral input: `GraphicsScene3D`.
- Vendor input: adapter 외부 책임.

## Responsibility Boundary
- `GraphicsEngine`: scene availability, mode fallback, visible-resource apply, backend routing.
- `GraphicsScene3D`: range, point cloud, surface mesh resource container.
- `adapters/*`: Basler/LMI/Heliotis raw source -> `GraphicsScene3D`.
- `main.cpp`: camera/widget wiring, QImage conversion, adapter invocation, `ready()` callback connection.
- `Camera`: grab, QImage conversion helper, acquisition control.

## Checklist
- [x] Define `GraphicsScene3DContent`.
- [x] Define `SurfaceMeshData`.
- [x] Define `GraphicsScene3D`.
- [x] Add `GraphicsEngine::setScene3D`.
- [x] Route `RangeFrame` to `Range2D`/`Surface3D`.
- [x] Route `PointCloudData` to `PointCloud3D`.
- [x] Route `SurfaceMeshData` to `Surface3D`.
- [x] Keep stream rendering limited to current display mode.
- [x] Preserve `setImage(QImage)` 2D path.
- [x] Keep vendor SDK types out of `GraphicsEngine.h`.
- [x] Update structure/process docs.
- [x] Add archive progress log.
- [x] Build-check `GraphicsEngine`.
- [x] Move current Basler 3D wiring from `setSceneData` to `setScene3D`.
- [x] Remove external live dispatcher.
- [x] Replace `BlazeAdapter` class with overloadable free `convertScene3D`.
- [x] Remove dead `setSceneData` public API.
- [x] Remove dead `preferredSceneContent` hint API.
- [x] Remove blaze converter scratch buffer.
- [x] Simplify `GraphicsSceneState` to image/range state only.

## Notes
- `GraphicsScene3D` may contain multiple resources.
- Engine applies only the active mode resource during stream updates.
- Missing active resource falls back by availability: image, range, surface, point cloud.
- Live full-buffer retention policy remains performance-sensitive.
- Additional performance policy belongs inside `GraphicsEngine::setScene3D` or renderer internals.
