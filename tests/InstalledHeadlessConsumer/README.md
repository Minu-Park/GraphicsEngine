# Public RenderInput boundary proof

Run against each exact revision with a fresh producer build and unique scratch
prefix. Use the same compiler, Qt/VTK packages for the optional native run, and
CMake configuration on A and B. The HEADLESS probe itself must not discover
Qt or VTK.

```sh
cmake --preset ge-portable
cmake --build --preset ge-portable
cmake -Dproducer="$PWD/build/portable" -Dwork="<new absolute scratch path>" \
  -Dheadless=ON -P tests/InstalledHeadlessConsumer/run.cmake
```

The harness moves the install prefix, then builds the actual portable renderer
from copied consumer sources against only the public installed RenderInput
target. The executable is a separate host linking Engine and Cpu. It checks
package closure, image padding/format and Range calibration/mask, packet
identity/revisions, original backing surviving producer and Engine teardown,
and actual raster output. A mismatched installed Cpu version must fail a
fresh configure. This proves the SDK consumer, not delivery via a native Viewer.

For the Qt side, configure and build `ge-workbench` with the same provided
Qt6/VTK packages for each revision and run the registered `GeWorkbenchExercise`
on a supported native display backend. The exercise checks the actual committed
Qt snapshot against the same neutral image-layout/provenance oracle and
independently checks Qt's own source revision, replay backing and stale-work
fence. The renderer-neutral packet revision is a different namespace from the
Viewer's commit revision and must not be compared numerically. Treat a skipped
or unrun native exercise as no native evidence.
