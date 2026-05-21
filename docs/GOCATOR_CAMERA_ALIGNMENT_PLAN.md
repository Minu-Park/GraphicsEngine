# Gocator Camera-Style Cleanup Plan

## Goal
Align the Gocator side project with the Camera side project shape without changing runtime behavior.

Cause: Camera keeps core SDK code in `Camera/C++` and Qt UI under `Camera/C++/Utility/Qt`, while the old Gocator tree mixed core SDK, acquisition, REST/settings, CLI helpers, and Qt UI under `Gocator/src/gocator`.

Effect: Gocator has the same outer layout and clearer ownership, while preserving `gocator_core`, `Gocator`, `QGocatorWidget`, and GraphicsEngine integration behavior.

## Previous Shape
- `Camera/C++/Camera.*`: single-device connection, callbacks, grab loop.
- `Camera/C++/CameraSystem.*`: SDK runtime/device listing/factory.
- `Camera/C++/Utility/Qt/QCameraWidget.*`: Qt control panel only.
- `Gocator/src/gocator/Gocator.*`: public facade plus duplicated connect/configure/grab internals.
- `Gocator/src/gocator/GocatorConnection.*`: connection lifecycle boundary.
- `Gocator/src/gocator/GocatorAcquisition.*`: GDP receive and message parsing.
- `Gocator/src/gocator/GocatorSettingsManager.*`: REST resource/configuration boundary.
- `Gocator/src/gocator/QGocatorWidget.*`: Qt control panel mixed with core files.

## Target Shape
Use the Camera-like outer tree:

```text
Gocator/
  C++/
    Gocator.h
    Gocator.cpp
    GocatorTypes.h
    Internal/
      GocatorAcquisition.*
      GocatorConnection.*
      GocatorDiscovery.*
      GocatorParameterSet.*
      GocatorResourceClient.*
      GocatorSdkRuntime.*
      GocatorSettingsManager.*
    Utility/
      Qt/
        QGocatorWidget.h
        QGocatorWidget.cpp
  src/
    main.cpp
    cli_main.cpp
    ui_main.cpp
```

Do not add a Camera-style `GocatorSystem` class in the first cleanup pass. Camera needs `CameraSystem` because pylon exposes a transport-layer device factory and multiple independent camera wrappers. GoPxL already uses "system" for a sensor or sensor group endpoint, so adding `GocatorSystem` would blur SDK terminology with application ownership.

## Multi-Sensor / Buddy Model
- `Gocator` represents one GoPxL system endpoint, not one physical sensor.
- In Buddy/multi-sensor operation, connect to the controlling host sensor, GoMax, or PC GoPxL instance.
- The grouped/remote sensors are controlled by that endpoint and the scan data is combined into a single frame by GoPxL.
- Do not create one `Gocator` object per Buddy sensor for the normal grouped mode.
- Multiple `Gocator` objects are only for multiple independent, ungrouped GoPxL endpoints.
- Discovery can still report remote/grouped sensors; UI should prefer locally connectable host endpoints and avoid opening remote-controlled sensors directly.

## Refactor Phases
1. Move only files and CMake paths.
   - Create `Gocator/C++` and `Gocator/C++/Utility/Qt`.
   - Move `QGocatorWidget.*` to `Utility/Qt`.
   - Move core Gocator files to `C++`, with lower-level helpers under `C++/Internal`.
   - Keep include compatibility during the move.

2. Normalize public include surface.
   - Use direct includes from `C++`, `C++/Internal`, and `C++/Utility/Qt`.
   - Avoid exposing GoPxL types beyond the existing callback contract.

3. Tighten facade responsibility.
   - Keep `Gocator` as the Camera-like single-device facade.
   - Reuse `GocatorDiscovery`, `GocatorConnection`, and `GocatorSettingsManager` instead of adding a new system-level public class.
   - If a higher-level owner becomes necessary later, name it around endpoint management, not `GocatorSystem`.
   - Do not change acquisition threading or callback timing in this phase.

4. Remove duplication after build parity.
   - Replace duplicate target parsing/discovery/configure helpers inside `Gocator.cpp` with `Internal` helpers.
   - Keep `GocatorConnection` as the authoritative connect/start/stop path.
   - Keep `GocatorSettingsManager` as the authoritative REST read/update/call path.

5. Sync docs.
   - Update `Gocator/README.md` with the new tree.
   - Update GraphicsEngine docs only if public integration paths change.
   - Add one archive line after implementation.

## Risk Boundaries
- File moves are low risk if include compatibility is preserved.
- Adding a new endpoint manager API is a public boundary change; confirm before implementation if it replaces existing public calls.
- Acquisition/callback threading is performance-sensitive; do not alter without explicit approval.
- REST parameter tree behavior is hardware-sensitive; preserve current request payloads until hardware repeat tests pass.

## Verification
- `git -C Gocator diff --check`
- `cmake --build cmake-build-debug --target GraphicsEngine -j 8`
- `cmake --build Gocator/cmake-build-debug --target gocator -j 8` if that build tree exists.
- No-hardware check: compile and CLI help path only.
- Hardware check later: discover, connect, grab one, live start/stop, disconnect/reconnect.

## Checklist
- [x] Create Camera-like `Gocator/C++` layout.
- [x] Move Qt widget to `Gocator/C++/Utility/Qt`.
- [x] Move lower-level SDK helpers to `Gocator/C++/Internal`.
- [x] Update `Gocator/CMakeLists.txt`.
- [x] Use direct includes from the new layout.
- [x] Keep `Gocator` as one GoPxL system endpoint; no `GocatorSystem` class in the first pass.
- [x] Build GraphicsEngine.
- [x] Build standalone Gocator when local build tree is available.
- [x] Update `Gocator/README.md`.
- [x] Archive implementation result.
