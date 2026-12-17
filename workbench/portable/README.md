# Portable GE Workbench

This C++17 consumer generates P6 PPM previews without Qt, VTK, a display,
a camera, or Playground. It uses the same immutable render-input contract and
synthetic sources as the Qt Workbench. Both apps use a real Engine producer for
fixtures; this CLI uses the same bounded CPU composition and resource IDs as
the Qt app. The native source identities are `image` and `range`; resource IDs
come from their frame descriptors. The raster library itself only consumes
RenderInput; it does not depend on the Engine or synthetic fixtures.

Configure a standalone GE build using `GRAPHICSENGINE_PROFILE=HEADLESS`,
`GRAPHICSENGINE_BUILD_RENDERER=OFF`, `GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE=ON`
and optionally `GRAPHICSENGINE_BUILD_TESTS=ON`. Build target
`GraphicsEngineWorkbenchPortable`; with tests enabled also build and run
`GraphicsEngineWorkbenchPortableTests`.

Run `GraphicsEngineWorkbenchPortable <existing output directory> [sequence] [generation]`
(defaults 0 and 1). The directory must not already contain any of the output
names. It writes:

- `image.ppm`: native Mono8 mapped to RGB without interpreting row padding.
- `range.ppm`: orthographic height-colored points using GE's physical XY/Z
  and validity semantics. It deliberately does not synthesize a mesh.
- `composition.ppm`: side-by-side native Mono8 revisions composed by the
  GE CPU module. The same module analyzes the output and prints sample metrics.

This is a real second renderer with a small stated format/capability subset,
not a pixel-equivalent replacement for the interactive Qt/VTK backend.
The backend accepts native Mono8 and RGB24 image resources and calibrated
physical range, native point clouds, and triangle meshes with known units.
The focused test validates point/mesh resource ingestion and renders submitted
mesh connectivity as a wire overlay using the same projection as the range. It rejects unsupported formats,
absent resource IDs, and invalid data rather than inventing display values.
It does not own session state, presentation generation ordering, or scheduling.
