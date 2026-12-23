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

The regular `HEADLESS` install provides the transport-only
`GraphicsEngineNativeIpc` package and `GraphicsEngine::NativeIpc` target.
It uses the same installation's native Engine for region descriptor
ownership; mixing prefixes or static and shared Engine/IPC packages is
rejected even if both report the same version.
If installing components separately, include the sibling `WireSDK`,
`CpuSDK`, `EngineSDK` and `NativeIpcSDK` in the same prefix. See the
[GE v2.0.0 source revisions](#standalone-native-framebridge-sdk) below.
`GraphicsEngine::FramePlane` remains source-only:
it uses the private Broker and owns authenticated sessions, epochs, credits
and leases. The installed transport does not expose the Broker or add new
frame or session APIs.

```text
cmake -S . -B build/native-frame-plane -DGRAPHICSENGINE_PROFILE=HEADLESS -DGRAPHICSENGINE_BUILD_RENDERER=OFF -DGRAPHICSENGINE_BUILD_TESTS=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
cmake --build build/native-frame-plane --config Release
ctest --test-dir build/native-frame-plane -C Release -R "^GraphicsEngineNativeFramePlane(ProcessTests|ReadWriteTest)$" --output-on-failure
cmake -Dproducer=/absolute/path/to/build/native-frame-plane -Dwork=/absolute/path/to/fresh-probe -P tests/InstalledNativeIpcConsumer/run.cmake
```

For a single-config generator, add `-DCMAKE_BUILD_TYPE=Release`. Source
FramePlane tests cover real peer processes, retained pixels, read/write
offers and release/credit accounting. The relocated install probe separately
checks native IPC message exchange, a read-only descriptor and peer exit
across fresh connections. Both require OS local-process facilities; macOS
build or sandbox evidence does not substitute for native runtime proof.
After running the probe with both a static and a shared producer, check
that an earlier Engine import or cached Engine package path cannot mix the
two installations:

```text
cmake -Dstatic_prefix=/path/to/static-probe/relocated -Dshared_prefix=/path/to/shared-probe/relocated -Dwork=/path/to/fresh-binding-probe -P tests/InstalledNativeIpcConsumer/check-binding.cmake
```

### Select native FramePlane in a renderer source build

`DEFAULT` uses native Engine, NativeIpc and FramePlane with the single RHI
Viewer (Metal, D3D11 or Vulkan; VTK only for optional file I/O codecs). Keep the existing host Engine/Broker; enabling a target does not require
a second owner. The NativeIpc and optional FrameBridge SDK installations still
require `HEADLESS`; ordinary `DEFAULT` installs do not acquire those components.
For an explicit `DEFAULT` Engine SDK install, install `PluginSDK`,
`CpuSDK` and `EngineSDK` into the same prefix. In standalone builds
`PluginSDK` provides Contracts and RenderInput. With `add_subdirectory`,
`PluginSDK` provides only Contracts; the explicit `EngineSDK` provides
RenderInput without changing the in-tree target.
The full renderer test registry keeps the IPC, broker, FramePlane, allocation
and real peer-process checks. Its separate
`GraphicsEngineNativeRendererCompositionTest` starts one host and runs one
Viewer image analysis without opening a window. It is not a display test.

#### Migrate from Qt LocalIpc

The `GraphicsEngineLocalIpc` package, `LocalIpcSDK` component and
`GraphicsEngine::LocalIpc` target are removed. Applications using those C++
symbols must rebuild; this is an API and ABI break for the former Qt transport,
not a wire-format change or a removal of Qt UI. Reconfigure in a fresh build
directory (or remove an old cached `GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE=OFF`)
and install into a fresh prefix. Do not combine a stale Qt transport binary or
Engine SDK with a native build in the same process.

- Use `GraphicsEngine::NativeIpc` and `Ipc::native::IpcChannel` for messages and
  descriptors. Convert endpoint text to UTF-8 and keep payload lengths at the
  caller boundary; diagnostics now use `std::string`. Region allocation
  stays private to Engine; use `GraphicsEngine::FrameBridge` for the installed
  host/peer frame and ownership API instead of importing private storage types.
- Source FramePlane callers keep the same host/peer and single Broker,
  with `std::string`/`std::string_view` at the frame IPC boundary.
  Rebuild both peers together. The existing transport protocol stays unchanged,
  but no general interoperability guarantee is made for old binary packages.
- Keep the consumer's own GUI, worker control and acknowledgment channels.
  Those channels are not part of GraphicsEngine frame IPC.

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
target names. `EXCLUDE_FROM_ALL` keeps GE's standalone install rules out of the
parent install. Enable CTest at the parent root if it should discover GE's
optional tests. For a minimal parent project, see
[EmbeddedHeadlessConsumer](../../tests/EmbeddedHeadlessConsumer/CMakeLists.txt).
WIRE and the Workbenches still require standalone builds.

For supported standalone profiles, installed SDKs, and Workbench integration, see the [consumer README](../../README.md) and [Workbench instructions](../../workbench/README.md).

## Standalone native FrameBridge SDK

`GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK=ON` enables the optional package in the
native HEADLESS profile. Use the same installation for its `WireSDK`, `CpuSDK`,
`EngineSDK`, `NativeIpcSDK` and `FrameBridgeSDK` components. The FrameBridge
package checks physical prefix and matching linkage for its native
dependencies. It does not install the private FramePlane or Broker headers.

Changes to SDK install targets or components follow the
[merge route](../workflow/publication.md#merge) with exact-head review and the
applicable official build and package validation. Release metadata, ownership
and trusted policy changes also need explicit owner approval.

```cmake
find_package(GraphicsEngineFrameBridge 2.0.0 EXACT CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE GraphicsEngine::FrameBridge)
```

Include `framebridge/GraphicsFrameBridge.h`. A Qt UI can coexist with a native
FrameBridge application. Do not put old Qt-backed GE binaries in the same process. For a relocated package test with no source include paths:

```text
cmake -Dproducer=/absolute/path/to/build -Dwork=/absolute/path/to/fresh-probe -P tests/InstalledFrameBridgeConsumer/run.cmake
```

The probe stages the components, relocates them to a path with a space, builds
an external application from its own source, and exchanges actual frames with
a child using only the installed target. Platform results must be reported
separately.

The current annotated `v2.0.0` tag points to
`fdaea0ea0bb964a53e35234e709ca4339999c2b7`, which includes NativeIpc and the
opt-in FrameBridge SDK. The original revision tagged as `v2.0.0`,
`4a767c0b0d4710301cd1d4b19f2644932d771ac0`, includes neither package. Both
revisions report CMake version `2.0.0`: use the exact source commit rather
than a cached tag, and install all FrameBridge components from the same build
into a fresh prefix.
