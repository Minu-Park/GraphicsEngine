# Public viewport and settings value contracts

## Public Contracts

Viewer value constraints stay with the owning value contracts. Consumers use their
limits and pure validators for input schemas and commands; JSON encoding, caller
permissions, observed revisions and session lifetime remain consumer concerns.
Tests keep independent expected public bounds and verify GUI/command parity,
rather than deriving every expected value from the implementation constants.

| Contract | Authority |
| --- | --- |
| Manual zoom, mapping-coordinate envelope, rotation, dolly and camera representability | `graphics/data/GraphicsViewportState.h` |
| Source layout, display enums/scalar windows, source-qualified channel/Mono changes, Live cap | `engine/GraphicsSceneTypes.h` |
| Opacity, normalized RGB, shading and point size | `graphics/data/GraphicsRenderOptions.h` |
| Manual Rainbow display bounds, including reversed ramps | `graphics/data/GraphicsRainbowRange.h` |

Engine settings and 3D appearance commands reject invalid contract values before
mutation. Validators also identify the first invalid public field; boolean predicates,
consumer errors and engine rejection logs share that diagnostic authority. Applied-settings
notifications are emitted only after acceptance. Widget input bounds and consumer schema
bounds reuse these declarations.
The scalar editor's finite ±1e38 envelope is a presentation limit; the canonical
scalar window accepts finite increasing double endpoints independently of it.

- `GraphicsViewportState.h` owns manual zoom and camera-adjustment limits plus finite/range validation. Camera rotation stays within ±360 degrees and dolly within 0.01–100. Engine, widget and consumer commands share these checks; camera geometry/representability guards remain authoritative before mutation. Rotation and dolly of one adjustment are applied as one change: when the resulting camera is not representable or lies outside the range that the renderer can draw, the adjustment is refused, returns `false` and leaves the camera unchanged.
- Manual Image2D/Range2D zoom supports 5–102,400%, with shared `Graphics2DViewportState` limits for widgets and consumer commands. Higher magnification gives long numeric labels and units room within physically anisotropic Range cells. A zoom step, from the toolbar or Ctrl+wheel, starts at the scale shown now, in Fit as well. A Fit below 5% has no smaller manual zoom, so zooming out keeps it.

- View state copies the complete shared `GraphicsDisplayOptions` value, independently of payload lifetime. The existing settings path owns synchronization into Range2D, Surface3D and PointCloud3D color/range mirrors; height Rainbow bounds use canonical millimetres, while scalar/intensity/confidence bounds retain producer numeric units.
- View state also copies `SurfaceRenderOptions` and `PointCloudRenderOptions`. Existing setters apply their render modifiers while keeping inherited color/range fields synchronized with the shared display policy.
- A populated Image2D page reports its backend's actual `ImageColorView` and control availability. Other modes and empty views report no image color state. The image format determines the color model; channel masks and Mono windows remain page-local through the existing color-view command.
- `GraphicsViewportState.h` defines Qt-free copied 2D fit/zoom/visible source-pixel rectangles and render-camera values. View state reports only the active populated backend. Camera coordinates describe rendered scenes, which may include a local render origin or display transforms; they are not raw source coordinates. Existing manual zoom, fit restoration, camera rotation/dolly and Reset behavior remain authoritative; observation does not share renderer objects or retain source storage.
- Viewport observations include logical source dimensions and the applied scene center. Manual centering uses the existing pan path within source bounds; Fit remains an explicit separate choice. Complete camera assignment validates finite vectors, nondegenerate view/up, clipping, projection values and a conservative numeric envelope. Component magnitudes and view distance are at most 1e100; positive scale, near clipping and view distance are at least 1e-100. Direction/position and clipping separation retain 64 machine-epsilon margins; normalized view/up cross magnitude exceeds 1e-8, and view angle is 0.01–179.99 degrees. Rotation/dolly preflight checks the prospective distance before modifying the camera. The renderer draws a narrower range: component magnitudes and parallel scale up to 1e15, and near clipping and parallel scale from 1e-9. Assignment outside it is refused without changing the camera. Assignment does not replace source data or the initial Reset camera.
- 2D viewport state copies the actual QGraphicsView viewport transform and inverse as row-major homogeneous 3x3 matrices, mapping logical source-pixel positions to viewport-local logical Qt pixels. The matrices incorporate Fit/manual zoom, scrolling and physical pixel aspect ratio. Viewport width/height and device pixel ratio are separate values; consumers multiply viewport logical coordinates by DPR only when they need physical pixels. `transformValid` requires a finite invertible transform; unusable inverse data must not be interpreted as an identity mapping. Nonfinite aspect ratios leave the view unchanged.
