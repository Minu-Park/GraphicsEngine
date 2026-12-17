# cmake -Dproducer=<optional mesh build> -Dwork=<unused absolute path>
#       -DVTK_DIR=<trusted VTK root> -P tests/InstalledMeshProjectionConsumer/run.cmake
# On Windows also pass the locked VTK provider root and DLL directory via
# -Dvtk_dependency_prefix=<absolute Library dir> -Dvtk_runtime_directory=<absolute bin dir>.
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
endif()
set(vtk_option)
if(DEFINED VTK_DIR)
    list(APPEND vtk_option "-DVTK_DIR=${VTK_DIR}")
endif()
if(WIN32 OR DEFINED vtk_dependency_prefix)
    if(NOT IS_ABSOLUTE "${vtk_dependency_prefix}" OR NOT IS_DIRECTORY "${vtk_dependency_prefix}"
        OR NOT IS_ABSOLUTE "${VTK_DIR}" OR NOT IS_DIRECTORY "${VTK_DIR}")
        message(FATAL_ERROR "Supply absolute vtk_dependency_prefix and VTK_DIR directories from the locked VTK provider")
    endif()
    file(REAL_PATH "${vtk_dependency_prefix}" vtk_dependency_root)
    file(REAL_PATH "${VTK_DIR}" vtk_config_dir)
    if(WIN32)
        string(TOLOWER "${vtk_dependency_root}" vtk_dependency_root_check)
        string(TOLOWER "${vtk_config_dir}" vtk_config_dir_check)
    else()
        set(vtk_dependency_root_check "${vtk_dependency_root}")
        set(vtk_config_dir_check "${vtk_config_dir}")
    endif()
    cmake_path(IS_PREFIX vtk_dependency_root_check "${vtk_config_dir_check}" NORMALIZE vtk_config_is_locked)
    if(NOT vtk_config_is_locked)
        message(FATAL_ERROR "VTK_DIR must be inside vtk_dependency_prefix")
    endif()
    # The VTK config locates additional locked packages (e.g. TBB and fmt).
    # GE is still found only in the relocated prefix with NO_DEFAULT_PATH.
    list(APPEND vtk_option "-DCMAKE_PREFIX_PATH=${vtk_dependency_root}")
endif()
foreach(component IN ITEMS WireSDK RangeGeometrySDK MeshProjectionSDK)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}" --config Release
        --component "${component}" --prefix "${work}/stage" COMMAND_ERROR_IS_FATAL ANY)
endforeach()
set(prefix "${work}/relocated")
file(RENAME "${work}/stage" "${prefix}")
file(REAL_PATH "${prefix}" prefix)
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/main.cpp" "${CMAKE_CURRENT_LIST_DIR}/legacy_ray.cpp"
    DESTINATION "${work}/src")
execute_process(COMMAND "${CMAKE_COMMAND}" -G Ninja -S "${work}/src" -B "${work}/build"
    -DCMAKE_BUILD_TYPE=Release "-Dstaged_prefix=${prefix}" ${vtk_option}
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/build" --parallel 1 COMMAND_ERROR_IS_FATAL ANY)
include("${work}/build/paths-Release.cmake")
file(REAL_PATH "${mesh_archive}" resolved_archive)
cmake_path(IS_PREFIX prefix "${resolved_archive}" NORMALIZE staged)
if(NOT staged)
    message(FATAL_ERROR "Mesh projection archive is outside the relocated prefix: ${resolved_archive}")
endif()
# CMake reports the recursive closure but not the PE import edge that
# caused a forbidden DLL to be included. Diagnose only on failure; these
# diagnostics must never permit a dependency rejected by the audit.
function(report_windows_direct_importers blocked_name executable)
    find_program(mesh_dumpbin NAMES dumpbin)
    if(NOT mesh_dumpbin)
        message(STATUS "Direct import audit unavailable: dumpbin not found")
        return()
    endif()
    set(candidates "${executable}" ${ARGN})
    list(REMOVE_DUPLICATES candidates)
    set(matches 0)
    set(unreadable 0)
    foreach(candidate IN LISTS candidates)
        execute_process(COMMAND "${mesh_dumpbin}" /NOLOGO /DEPENDENTS "${candidate}"
            RESULT_VARIABLE status OUTPUT_VARIABLE imports ERROR_QUIET TIMEOUT 5)
        if(NOT status STREQUAL "0")
            math(EXPR unreadable "${unreadable} + 1")
            continue()
        endif()
        string(TOLOWER "${imports}" imports)
        string(REGEX REPLACE "\r?\n" ";" lines "${imports}")
        foreach(line IN LISTS lines)
            string(STRIP "${line}" line)
            if(line STREQUAL blocked_name)
                message(STATUS "PE import edge: ${candidate} -> ${blocked_name}")
                math(EXPR matches "${matches} + 1")
                break()
            endif()
        endforeach()
    endforeach()
    message(STATUS "PE import audit for ${blocked_name}: ${matches} direct importers; ${unreadable} unreadable files")
endfunction()

# Audit the link closure before starting the process. On Windows, copy
# only the dependencies chosen by that audit from the explicit provider to
# the fresh executable directory. Keep dumpbin on the invoking VS PATH, but
# do not let the CTest child discover any arbitrary provider or Qt DLLs.
function(scan_mesh_runtime)
    file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${mesh_program}" RESOLVED_DEPENDENCIES_VAR resolved
        UNRESOLVED_DEPENDENCIES_VAR unresolved CONFLICTING_DEPENDENCIES_PREFIX conflicts
        PRE_EXCLUDE_REGEXES "^[Aa][Pp][Ii]-[Mm][Ss]-" "^[Ee][Xx][Tt]-[Mm][Ss]-" ${ARGN})
    foreach(dep IN LISTS resolved unresolved)
        get_filename_component(name "${dep}" NAME)
        string(TOLOWER "${name}" name)
        if(name MATCHES "^(lib)?(qt[56]?|vtkrendering|vtkinteraction|vtkviews|vtkguisupport|opengl|glx|egl|gl[.]|gles|gldispatch|x11|xcb|wayland|d3d|dxgi|dcomp|dwmapi)"
            OR dep MATCHES "/(OpenGL|Metal|Cocoa|AppKit|QuartzCore)\\.framework/")
            if(WIN32)
                report_windows_direct_importers("${name}" "${mesh_program}" ${resolved})
            endif()
            message(FATAL_ERROR "Mesh projection unexpectedly requires graphics runtime ${dep}")
        endif()
    endforeach()
    if(unresolved OR conflicts_FILENAMES)
        message(FATAL_ERROR "Unresolved or conflicting mesh runtime: ${unresolved}; ${conflicts_FILENAMES}")
    endif()
    set(dependencies "${resolved}" PARENT_SCOPE)
endfunction()

get_filename_component(program_dir "${mesh_program}" DIRECTORY)
if(WIN32)
    if(NOT IS_ABSOLUTE "${vtk_runtime_directory}" OR NOT IS_DIRECTORY "${vtk_runtime_directory}")
        message(FATAL_ERROR "vtk_runtime_directory must name the trusted absolute VTK DLL directory")
    endif()
    file(REAL_PATH "${vtk_runtime_directory}" provider_root)
    file(REAL_PATH "$ENV{SystemRoot}" system_root)
    foreach(root IN ITEMS provider_root system_root)
        string(TOLOWER "${${root}}" "${root}_folded")
    endforeach()
    file(GLOB existing_dlls LIST_DIRECTORIES FALSE "${program_dir}/*.dll" "${program_dir}/*.DLL")
    if(existing_dlls)
        message(FATAL_ERROR "Unexpected app-local DLLs before the mesh runtime audit: ${existing_dlls}")
    endif()
    scan_mesh_runtime(DIRECTORIES "${provider_root}")
    foreach(dep IN LISTS dependencies)
        file(REAL_PATH "${dep}" dep_real)
        string(TOLOWER "${dep_real}" dep_folded)
        cmake_path(IS_PREFIX system_root_folded "${dep_folded}" NORMALIZE from_system)
        if(from_system)
            continue()
        endif()
        cmake_path(IS_PREFIX provider_root_folded "${dep_folded}" NORMALIZE from_provider)
        if(NOT from_provider)
            message(FATAL_ERROR "Mesh runtime resolved outside the locked VTK or Windows system root: ${dep}")
        endif()
        get_filename_component(dll_name "${dep}" NAME)
        file(COPY_FILE "${dep_real}" "${program_dir}/${dll_name}")
    endforeach()
    # The installed executable must now resolve with no provider search path.
    scan_mesh_runtime()
    set(test_launcher "${CMAKE_COMMAND}" -E env --unset=QT_PLUGIN_PATH --unset=QT_QPA_PLATFORM_PLUGIN_PATH)
    # Keep PATH one argument although its value contains a semicolon.
    set(system_path "${system_root}/System32\;${system_root}")
    list(APPEND test_launcher "PATH=${system_path}")
else()
    scan_mesh_runtime()
    set(test_launcher)
endif()
message(STATUS "Relocated MeshProjection: ${resolved_archive}; runtime: ${dependencies}")

set(test_xml "${work}/mesh-ctest.xml")
execute_process(COMMAND ${test_launcher} "${CMAKE_CTEST_COMMAND}" --test-dir "${work}/build"
    --no-tests=error --output-on-failure -V -R "^InstalledMeshProjectionConsumer$" --output-junit "${test_xml}"
    WORKING_DIRECTORY "${program_dir}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${test_xml}" result_xml)
string(REGEX MATCHALL "<testcase[ \t\r\n][^>]*>" test_rows "${result_xml}")
list(LENGTH test_rows test_count)
if(NOT test_count EQUAL 1 OR NOT test_rows MATCHES "name=\"InstalledMeshProjectionConsumer\""
    OR result_xml MATCHES "<(skipped|failure|error)([ />])")
    message(FATAL_ERROR "The relocated mesh SDK must execute one named test with no skips or failures")
endif()

# Validate that this same fresh v2 prefix cannot satisfy old-major requests,
# even when a caller deliberately omits EXACT. Do not accept a failure caused
# by a missing prefix or unavailable VTK instead of the version boundary.
foreach(compatible IN ITEMS OFF ON)
    execute_process(COMMAND "${CMAKE_COMMAND}" -G Ninja -S "${work}/src" -B "${work}/v1-${compatible}"
        -DCMAKE_BUILD_TYPE=Release "-Dstaged_prefix=${prefix}" ${vtk_option}
        -Dmesh_request=1.10.0 "-Dmesh_allow_compatible=${compatible}"
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(status EQUAL 0 OR NOT errors MATCHES "requested version[ \t\r\n]*\"1\\.10\\.0\""
        OR NOT errors MATCHES "GraphicsEngineMeshProjectionConfig\\.cmake, version: 2\\.0\\.0")
        message(FATAL_ERROR "Expected a v1 mesh SDK version refusal (compatible=${compatible}): ${output} ${errors}")
    endif()
endforeach()
message(STATUS "MeshProjection 2.0.0 exact installed; 1.10.0 exact and compatible requests rejected")
if(WIN32 AND NOT result_xml MATCHES "Verified [1-9][0-9]* loaded Windows modules after mesh projection")
    message(FATAL_ERROR "The Windows mesh consumer did not report its loaded module audit")
endif()
