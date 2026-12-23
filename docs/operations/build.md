# Configure and build

Multi-config generators:

```text
cmake -S . -B build -DGRAPHICSENGINE_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

CTest also stores each QtTest suite's verbose output in `Testing/QtTest/<CTest name>.txt` under the top-level build directory.

Single-config generators must also set `-DCMAKE_BUILD_TYPE=Release`. Use `CMAKE_PREFIX_PATH`, `Qt6_DIR`, and `VTK_DIR` to select compatible dependency installations. The DEFAULT renderer needs Qt 6.12 with the Widgets, GuiPrivate and ShaderTools components plus OpenMP. VTK is required only for the Viewer file I/O codecs when `GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS=ON` (default); it supplies no 3D renderer, rendering components or Qt OpenGL dependency. With Apple Clang, configure points FindOpenMP at Homebrew `libomp` (`/opt/homebrew/opt/libomp`, then `/usr/local/opt/libomp`), filling only `OpenMP_CXX_FLAGS`, `OpenMP_CXX_LIB_NAMES`, and `OpenMP_libomp_LIBRARY` entries that are unset or NOTFOUND. Pass these entries to use another runtime, and delete them from the cache after moving the runtime.

Focused test targets are:

- `GraphicsEngineImageValidationTests`
- `GraphicsEngineImageFileWriterTests`
- `GraphicsEngineFrameRoutingTests`
- `GraphicsEnginePresentationSchedulerTests`
- `GraphicsEngineSourceTabsTests`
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
- `GraphicsEngineRhiDrawCoreTests`
- `GeNativeViewerValueProbe` (registered with `GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY=ON`)


Use `QT_QPA_PLATFORM=offscreen` for non-interactive widget tests. The offscreen platform still uses the real QRhi API in `GraphicsEngineRhiDrawCoreTests`; set `GRAPHICSENGINE_TEST_REQUIRE_RHI_DEVICE=1` to turn a missing D3D11, Metal or Vulkan device into a failure instead of a skip. On Linux the offscreen platform has no Vulkan, so that test uses the X11 display when `DISPLAY` is set and otherwise has no device. A passing offscreen suite does not establish native-window RHI presentation, GPU-driver behavior, or visual acceptance. Run `GeNativeViewerValueProbe` and the Workbench surface pixel probe on a real native display.


## Native Frame Plane

Fresh `DEFAULT` and `HEADLESS` builds on Windows, Linux and desktop macOS
enable the same native local-process transport and FramePlane. Set
`GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE=OFF` to omit IPC targets when only the
Engine or Viewer is needed. This no longer selects a Qt fallback. Use separate
build directories for separate profiles.

`GraphicsEngine::FramePlane` uses the private Broker and owns authenticated
sessions, epochs, credits and leases. `GraphicsEngine::NativeIpc` is its message
and descriptor transport.

```text
cmake -S . -B build/native-frame-plane -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_RENDERER=OFF -DGRAPHICSENGINE_BUILD_TESTS=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
cmake --build build/native-frame-plane --config Release
ctest --test-dir build/native-frame-plane -C Release -R "^GraphicsEngineNativeFramePlane(ProcessTests|ReadWriteTest)$" --output-on-failure
```

For a single-config generator, add `-DCMAKE_BUILD_TYPE=Release`. The
tests cover real peer processes, retained pixels, read/write offers and
release/credit accounting. They require OS local-process facilities; macOS
build or sandbox evidence does not substitute for native runtime proof.

### Select native FramePlane in a renderer source build

`DEFAULT` uses native Engine, NativeIpc and FramePlane with the single RHI
Viewer (Metal, D3D11 or Vulkan; VTK only for optional file I/O codecs). Keep the existing host Engine/Broker; enabling a target does not require
a second owner.
The full renderer test registry keeps the IPC, broker, FramePlane, allocation
and real peer-process checks. Its separate
`GraphicsEngineNativeRendererCompositionTest` starts one host and runs one
Viewer image analysis without opening a window. It is not a display test.

### Embed a HEADLESS source build

A parent CMake project can use the same HEADLESS targets without a separate
configure. Select the profile before adding GE:

```cmake
set(GRAPHICSENGINE_PROFILE HEADLESS)
set(GRAPHICSENGINE_BUILD_RENDERER OFF)
add_subdirectory(path/to/GraphicsEngine ge EXCLUDE_FROM_ALL)
target_link_libraries(my_worker PRIVATE GraphicsEngine::FramePlane)
```

Link `GraphicsEngine::Engine` directly if only frame storage is needed. Use one
GE composition per CMake build graph: DEFAULT and HEADLESS define the same
target names. Enable CTest at the parent root if it should discover GE's
optional tests. For a minimal parent project, see
[EmbeddedHeadlessConsumer](../../tests/EmbeddedHeadlessConsumer/CMakeLists.txt).
The Workbenches still require standalone builds; see the [Workbench instructions](../../workbench/README.md).

## Install the frame types

The one CMake package is `GraphicsEngine`. It holds the [frame types](../architecture/frame.md#installed-frame-types-and-binary-compatibility):
`GraphicsEngine/GraphicsFrame.h`, the headers under `GraphicsEngine/frame/` that it
includes, and the target `GraphicsEngine::Contracts`. All other parts come as source.

Nothing has to be compiled before the installation:

```text
cmake -S . -B build/frame-types -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_RENDERER=OFF
cmake --install build/frame-types --config Release --component PluginSDK --prefix /path/to/prefix
```

A host that adds GraphicsEngine with `add_subdirectory()` can put the package into its
own plugin SDK. The files belong to the component `PluginSDK` and are left out of an
installation that does not name it:

```text
cmake --install <host build> --config Release --component PluginSDK --prefix /path/to/sdk
```

The prefix can be moved. A consumer adds it to `CMAKE_PREFIX_PATH`:

```cmake
find_package(GraphicsEngine CONFIG REQUIRED)
target_link_libraries(your_plugin PRIVATE GraphicsEngine::Contracts)
```

`GraphicsEngineEmbeddedPluginSdkTest` checks both ways of installing, the exact file
list, and a separate consumer that includes only `GraphicsEngine/GraphicsFrame.h`.

Changes to installed files or components follow the
[merge route](../workflow/publication.md#merge) with exact-head review and the
applicable official build and package validation. Release metadata, ownership
and trusted policy changes also need explicit owner approval.
