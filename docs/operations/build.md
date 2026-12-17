# Configure and build

Multi-config generators:

```text
cmake -S . -B build -DGRAPHICSENGINE_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

CTest also stores each QtTest suite's verbose output in `Testing/QtTest/<CTest name>.txt` under the top-level build directory.

Single-config generators must also set `-DCMAKE_BUILD_TYPE=Release`. Use `CMAKE_PREFIX_PATH`, `Qt6_DIR`, and `VTK_DIR` to select compatible dependency installations. OpenMP is required by the current target. With Apple Clang, configure points FindOpenMP at Homebrew `libomp` (`/opt/homebrew/opt/libomp`, then `/usr/local/opt/libomp`), filling only `OpenMP_CXX_FLAGS`, `OpenMP_CXX_LIB_NAMES`, and `OpenMP_libomp_LIBRARY` entries that are unset or NOTFOUND. Pass these entries to use another runtime, and delete them from the cache after moving the runtime.

Focused test targets are:

- `GraphicsEngineImageValidationTests`
- `GraphicsEngineImageFileWriterTests`
- `GraphicsEngineFrameRoutingTests`
- `GraphicsEnginePresentationSchedulerTests`
- `GraphicsEngineSaveFormatPlanTests`
- `GraphicsEngineSaveCoordinatorTests`
- `GraphicsEngineSceneFileLoaderTests`
- `GraphicsEngineImageViewBackendRoiTests`
- `GraphicsEngineRenderOptionsTests`
- `GraphicsEngineHistogramBinPlannerTests`
- `GraphicsEngineSettingsPanelTests`
- `GraphicsEnginePlotViewWidgetTests`
- `GraphicsEngineAnalysisPanelManagerTests`
- `GraphicsEngineAnalysisComparisonTests`
- `GraphicsEngineVtkViewWidgetTests`


Use `QT_QPA_PLATFORM=offscreen` for non-interactive widget tests. A passing offscreen suite does not establish native OpenGL composition, GPU-driver behavior, or visual acceptance.


For supported standalone profiles, installed SDKs, and Workbench integration, see the [consumer README](../../README.md) and [Workbench instructions](../../workbench/README.md).
