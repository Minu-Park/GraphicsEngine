# cmake -Dproducer=<headless build> -Dwork=<unused absolute path> -P tests/InstalledRangeGeometryConsumer/run.cmake
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
endif()

foreach(component IN ITEMS WireSDK RangeGeometrySDK)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}" --config Release
        --component "${component}" --prefix "${work}/stage" COMMAND_ERROR_IS_FATAL ANY)
endforeach()
set(prefix "${work}/relocated")
file(RENAME "${work}/stage" "${prefix}")
file(REAL_PATH "${prefix}" prefix)
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${work}/src/client")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/../GraphicsRangeGeometryTests.cpp" DESTINATION "${work}/src")

execute_process(COMMAND "${CMAKE_COMMAND}" -G Ninja -S "${work}/src/client" -B "${work}/build"
    -DCMAKE_BUILD_TYPE=Release "-Dstaged_prefix=${prefix}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/build" --parallel 1 COMMAND_ERROR_IS_FATAL ANY)
include("${work}/build/paths-Release.cmake")
file(REAL_PATH "${archive}" resolved_archive)
cmake_path(IS_PREFIX prefix "${resolved_archive}" NORMALIZE staged)
if(NOT staged)
    message(FATAL_ERROR "RangeGeometry archive is outside the relocated prefix: ${archive}")
endif()

execute_process(COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${work}/build"
    --no-tests=error --output-on-failure COMMAND_ERROR_IS_FATAL ANY)
file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${program}" RESOLVED_DEPENDENCIES_VAR dependencies
    PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
    POST_INCLUDE_REGEXES "/[Vv][Cc][Oo][Mm][Pp]"
    POST_EXCLUDE_REGEXES "/[Ss][Yy][Ss][Tt][Ee][Mm]32/")
foreach(dep IN LISTS dependencies)
    get_filename_component(name "${dep}" NAME)
    string(TOLOWER "${name}" name)
    if(name MATCHES "^(lib)?(qt[56]?|vtk|omp|gomp|iomp|vcomp|graphicsengine)")
        message(FATAL_ERROR "Unexpected RangeGeometry runtime dependency: ${dep}")
    endif()
endforeach()
message(STATUS "Relocated RangeGeometry: ${resolved_archive}; runtime: ${dependencies}")
