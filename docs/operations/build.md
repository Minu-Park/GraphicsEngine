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


## Native Frame Plane

The optional standalone transport is part of the `HEADLESS` source build,
not an installed SDK. It builds the host, peer, native IPC and shared backing
without Qt, VTK or OpenGL. The default Qt LocalIpc SDK stays available in
the `DEFAULT` profile. Do not mix the two FramePlane C++ API variants inside
one process.

```text
cmake -S . -B build/native-frame-plane -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE=ON -DGRAPHICSENGINE_BUILD_RENDERER=OFF -DGRAPHICSENGINE_BUILD_TESTS=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
cmake --build build/native-frame-plane --config Release --target GraphicsEngineNativeFramePlaneProcessTests
ctest --test-dir build/native-frame-plane -C Release -R "^GraphicsEngineNativeFramePlaneProcessTests$" --output-on-failure
```

For a single-config generator, add `-DCMAKE_BUILD_TYPE=Release` at configure time.
The test observes a real worker publication, process exit, retained pixels and
released credits and backing. It requires the platform's local IPC and shared
memory to be allowed in both processes.

For supported standalone profiles, installed SDKs, and Workbench integration, see the [consumer README](../../README.md) and [Workbench instructions](../../workbench/README.md).
