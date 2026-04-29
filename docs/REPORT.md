# Graphics Engine Code / Docs Audit

## Summary
- 코드와 핵심 문서 대부분 일치.
- PointCloud3D 최신 구현은 `vtkPolyDataMapper + single Verts cell + direct XYZ/RGB bind`.
- OpenMP는 필수 의존성.
- live PointCloud3D full buffer는 engine scene state에 보관하지 않음.
- 현재 frame policy는 latest-frame 우선이며, interaction 중 renderer apply는 skip/drop 가능.

## Module Check
- `GraphicsEngine`: public API, scene state, mode routing 일치.
- `ImageViewBackend` / `ImageDisplayTransform`: source/display image 분리 일치.
- `RangeFrameImageConverter`: reusable `Grayscale16` buffer, detach, OMP scan/convert 일치.
- `VtkViewBackend`: 3D 전용, geometry async reader 일치. loading signal은 아직 chrome/status 미연결.
- `VtkViewWidget`: surface topology cache, point release picking, HiDPI 1x, render profile gate 일치.
- `PointCloudRenderPath`: rvalue vector move 후 VTK array bind, RGB 유지, single poly-vertex cell 일치.
- `BlazeAdapter`: PointCloud-only fast path, finite compact, all-finite offset 생략 일치.
- `Camera`: 2D/3D callback registry, backpressure `ready()`, pylon discovery 경계 일치.

## Fixed Mismatch
- `docs/REPORT.md`의 OpenMP optional, 과거 mapper 후보 내용 갱신.
- `Camera/README.md` integration 예시를 current `LatestBlazeSceneDispatcher` / content hint 흐름으로 갱신.
- `docs/GRAPHICS_ENGINE_STRUCTURE.md`의 "interaction 중 apply를 settle 이후로 미룸" 표현을 실제 renderer skip/drop 동작으로 갱신.

## Residual Risk
- all-frames 보장으로 바꾸려면 `LatestBlazeSceneDispatcher`, `GraphicsEngine`, `VtkViewWidget` 중 frame admission 책임자 확정 필요.

## Next Plan
1. `QPixmap::fromImage()` 비용 측정: 2D live frame 기준 convert/pixmap/apply 시간 분리.
2. blaze vector pool: `PointCloudData::xyz/rgb`, row scratch, RangeFrame buffer reuse 범위 확정.
3. frame policy 결정: current latest/drop 유지, pending-latest 보관, all-frames queue 중 선택.
4. Surface3D scalar range: per-frame full min/max 유지 여부와 fixed/rolling/manual range 정책 분리.
5. geometry async UX: loading signal을 statusbar에 연결할지, cancel/progress를 둘지 결정.
6. render/apply 측정: `GRAPHICSENGINE_BLAZE_PROFILE` + `GRAPHICSENGINE_VTK_RENDER_PROFILE`로 adapter/queue/apply/render 분리.
