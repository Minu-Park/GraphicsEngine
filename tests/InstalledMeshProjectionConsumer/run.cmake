# cmake -Dproducer=<optional mesh build> -Dwork=<unused absolute path>
#       -DVTK_DIR=<trusted VTK root> -P tests/InstalledMeshProjectionConsumer/run.cmake
# Windows only: pass -Dvtk_runtime_directory=<absolute VTK DLL bin directory>
# when those DLLs are not app-local.
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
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
set(vtk_option)
if(DEFINED VTK_DIR)
    list(APPEND vtk_option "-DVTK_DIR=${VTK_DIR}")
endif()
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
set(runtime_search)
if(WIN32 AND DEFINED vtk_runtime_directory)
    if(NOT IS_ABSOLUTE "${vtk_runtime_directory}" OR NOT IS_DIRECTORY "${vtk_runtime_directory}")
        message(FATAL_ERROR "vtk_runtime_directory must name an existing absolute VTK DLL directory")
    endif()
    list(APPEND runtime_search DIRECTORIES "${vtk_runtime_directory}")
    set(ENV{PATH} "${vtk_runtime_directory};$ENV{PATH}")
endif()
execute_process(COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${work}/build"
    --no-tests=error --output-on-failure -V COMMAND_ERROR_IS_FATAL ANY)
file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${mesh_program}" RESOLVED_DEPENDENCIES_VAR dependencies
    UNRESOLVED_DEPENDENCIES_VAR unresolved PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-" ${runtime_search})
foreach(dep IN LISTS dependencies unresolved)
    get_filename_component(name "${dep}" NAME)
    string(TOLOWER "${name}" name)
    if(name MATCHES "^(lib)?(qt[56]?|vtkrendering|vtkinteraction|vtkviews|vtkguisupport|opengl|glx|egl|gl[.]|gles|gldispatch|x11|xcb|wayland)"
        OR dep MATCHES "/(OpenGL|Metal|Cocoa|AppKit|QuartzCore)\\.framework/")
        message(FATAL_ERROR "Mesh projection unexpectedly requires graphics runtime ${dep}")
    endif()
endforeach()
if(unresolved)
    message(FATAL_ERROR "Unresolved mesh runtime dependencies: ${unresolved}")
endif()
message(STATUS "Relocated MeshProjection: ${resolved_archive}; runtime: ${dependencies}")
