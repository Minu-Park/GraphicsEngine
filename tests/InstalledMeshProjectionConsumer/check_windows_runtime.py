"""Exercise the real CMake PE resolver with synthetic dumpbin import tables."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


if len(sys.argv) >= 3 and sys.argv[-2].lower() == "/dependents":
    # This script doubles as the deterministic fixture decoder used by CMake.
    import_table = json.loads(Path(sys.argv[-1]).read_text())
    lines = []
    for heading, imports in import_table:
        lines.extend(("", f"  Image has the following {heading}:", "", *("    " + name for name in imports)))
    sys.stdout.buffer.write(("\r\n".join(lines) + "\r\n").encode("ascii"))
    raise SystemExit


with tempfile.TemporaryDirectory(prefix="mesh-pe-") as temp:
    tmp = Path(os.path.realpath(temp, strict=True))
    system = tmp / "Win[OS]+"
    provider = tmp / "Win[OS]+-provider"
    for path in (system / "System32", provider, tmp / "app"):
        path.mkdir(parents=True)

    def binary(path, imports, delay=()):
        path.write_text(json.dumps((("dependencies", imports), ("delay load dependencies", delay))))
        return path.as_posix()

    exe = tmp / "app" / "mesh_fixture.exe"
    vk = provider / "vtkcommonmeshfixture.dll"
    binary(system / "System32" / "geplatformfixture.dll", (), ("d3d-ge-corefixture.dll",))
    binary(system / "System32" / "d3d-ge-corefixture.dll", ("d3d-ge-cachefixture.dll",))
    binary(system / "System32" / "d3d-ge-cachefixture.dll", ())
    for name in ("qt6gui-ge-fixture.dll", "opengl-ge-fixture.dll", "vtkrendering-ge-fixture.dll"):
        binary(provider / name, ())

    # Native CMake uses GetSystemDirectoryA and may append "/dll" to a
    # Windows backslash path. The graph below uses portable fixture paths;
    # verify the exact include/exclude patterns against native path spelling too.
    native_paths = r"""
mesh_windows_runtime_filters([=[C:/Windows]=] native_filters)
list(GET native_filters 1 graphics_pattern)
list(GET native_filters 3 system_pattern)
foreach(path IN ITEMS [=[C:\Windows\System32/USER32.dll]=]
                      [=[c:/WiNdOwS/System32/USER32.dll]=]
                      [=[C:\Windows\System32\USER32.dll]=]
                      [=[C:\Windows/USER32.dll]=])
    if(NOT "${path}" MATCHES "${system_pattern}" OR "${path}" MATCHES "${graphics_pattern}")
        message(FATAL_ERROR "Expected OS boundary without graphics basename: ${path}")
    endif()
endforeach()
foreach(path IN ITEMS [=[C:\Windows\System32/D3D11.DLL]=]
                      [=[C:/WINDOWS/system32\Qt6Gui.dll]=]
                      [=[c:\Windows/System32\OPENGL32.dll]=])
    if(NOT "${path}" MATCHES "${system_pattern}" OR NOT "${path}" MATCHES "${graphics_pattern}")
        message(FATAL_ERROR "Expected graphics include to take precedence: ${path}")
    endif()
endforeach()
foreach(path IN ITEMS [=[C:\Windows2\System32/USER32.dll]=]
                      [=[E:/Windows/System32/USER32.dll]=]
                      [=[C:/Windows/Temp/USER32.dll]=]
                      [=[C:\Windows/System32\D3D11\USER32.dll]=])
    if("${path}" MATCHES "${system_pattern}" OR "${path}" MATCHES "${graphics_pattern}")
        message(FATAL_ERROR "Expected non-OS path to be audited, with non-graphics basename: ${path}")
    endif()
endforeach()
"""
    script = tmp / "audit.cmake"
    script.write_text(f"""cmake_minimum_required(VERSION 3.21)
set(WIN32 ON)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_PLATFORM windows+pe)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_TOOL dumpbin)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND [[{Path(sys.executable).as_posix()};{Path(__file__).resolve().as_posix()}]])
include([[{(Path(__file__).parent / 'windows_runtime.cmake').resolve().as_posix()}]])
{native_paths}
set(mesh_program [[{exe.as_posix()}]])
mesh_windows_runtime_filters([[{system.as_posix()}]] filters)
scan_mesh_runtime(DIRECTORIES [[{provider.as_posix()}]] [[{(system / 'System32').as_posix()}]] ${{filters}})
if(NOT dependencies MATCHES "vtkcommonmeshfixture[.]dll")
    message(FATAL_ERROR "The provider sharing the SystemRoot prefix was not audited")
endif()
mesh_windows_trace_system_graphics("${{mesh_program}}" DIRECTORIES [[{provider.as_posix()}]] [[{(system / 'System32').as_posix()}]])
""")

    def run(exe_deps, vtk_deps, blocked=None, missing=False):
        binary(exe, exe_deps)
        binary(vk, vtk_deps)
        out = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
        log = out.stdout + out.stderr
        if missing:
            assert out.returncode != 0 and "Unresolved or conflicting mesh runtime" in log, log
            assert "ge-missing-runtimefixture.dll" in log, log
        elif blocked:
            assert out.returncode != 0 and "unexpectedly requires graphics runtime" in log, log
            assert f"PE import path to {blocked}:" in log, log
            if blocked in vtk_deps:
                assert "vtkcommonmeshfixture.dll" in log, log
        else:
            assert out.returncode == 0, log
            assert "PE import path to d3d-ge-cachefixture.dll:" in log, log
            assert "geplatformfixture.dll --[delay import]-->" in log, log
            assert "d3d-ge-corefixture.dll --[import]-->" in log, log

    run((vk.name,), ("geplatformfixture.dll",))
    run((vk.name, "d3d-ge-corefixture.dll"), ("geplatformfixture.dll",), "d3d-ge-corefixture.dll")
    for module in ("d3d-ge-corefixture.dll", "qt6gui-ge-fixture.dll", "opengl-ge-fixture.dll", "vtkrendering-ge-fixture.dll"):
        run((vk.name,), ("geplatformfixture.dll", module), module)
    run((vk.name,), ("ge-missing-runtimefixture.dll",), missing=True)
    run((vk.name,), ("opengl-ge-unresolvedfixture.dll",), "opengl-ge-unresolvedfixture.dll")
    print("Windows PE boundary fixtures: OS-only valid; direct, provider and unresolved imports refused")
