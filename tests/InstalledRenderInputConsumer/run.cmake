# cmake -Dproducer=<build> -Dwork=<unused absolute path> -P tests/InstalledRenderInputConsumer/run.cmake
# Use -Dcomponent=PluginSDK for the standalone Qt Workbench producer.
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
endif()
if(NOT component)
    set(component WireSDK)
endif()
if(NOT generator)
    set(generator Ninja)
endif()
if(NOT config)
    set(config Release)
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}" --config "${config}"
    --component "${component}" --prefix "${work}/stage" COMMAND_ERROR_IS_FATAL ANY)
set(prefix "${work}/relocated")
file(RENAME "${work}/stage" "${prefix}")
# WireSDK also delivers FrameWire. Remove its known files, then refuse any
# remaining binaries or package configs beyond the two header-only packages.
file(REMOVE_RECURSE "${prefix}/lib/cmake/GraphicsEngineFrameWire" "${prefix}/include/GraphicsEngine/frameplane")
file(GLOB wire_archives "${prefix}/lib/libGraphicsEngineFrameWire.a" "${prefix}/lib/GraphicsEngineFrameWire.lib")
if(wire_archives)
    file(REMOVE ${wire_archives})
endif()
file(GLOB binaries LIST_DIRECTORIES FALSE "${prefix}/lib/*" "${prefix}/bin/*")
file(GLOB packages RELATIVE "${prefix}/lib/cmake" "${prefix}/lib/cmake/*")
list(SORT packages)
if(binaries OR NOT packages STREQUAL "GraphicsEngineContracts;GraphicsEngineRenderInput")
    message(FATAL_ERROR "Unexpected binaries or packages in standalone RenderInput prefix: ${binaries}; ${packages}")
endif()
set(portable "${CMAKE_CURRENT_LIST_DIR}/../../workbench/portable")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    "${portable}/PortableRender.cpp" "${portable}/PortableRender.h" "${portable}/Raster.cpp" "${portable}/Raster.h"
    DESTINATION "${work}/client")
set(configure "${CMAKE_COMMAND}" -G "${generator}" -S "${work}/client"
    "-Dprefix=${prefix}" "-DCMAKE_BUILD_TYPE=${config}")
execute_process(COMMAND ${configure} -B "${work}/positive" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/positive" --parallel 1 COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${work}/positive"
    --no-tests=error --output-on-failure COMMAND_ERROR_IS_FATAL ANY)
include("${work}/positive/program-${config}.cmake")
file(GET_RUNTIME_DEPENDENCIES EXECUTABLES "${program}" RESOLVED_DEPENDENCIES_VAR dependencies
    PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
    POST_EXCLUDE_REGEXES "/[Ss][Yy][Ss][Tt][Ee][Mm]32/")
foreach(dependency IN LISTS dependencies)
    get_filename_component(name "${dependency}" NAME)
    string(TOLOWER "${name}" name)
    if(name MATCHES "^(lib)?(qt[56]?|vtk|graphicsengine)")
        message(FATAL_ERROR "Unexpected standalone RenderInput runtime dependency: ${dependency}")
    endif()
endforeach()

set(contracts "${prefix}/lib/cmake/GraphicsEngineContracts")
file(RENAME "${contracts}" "${work}/held-contracts")
execute_process(COMMAND ${configure} -B "${work}/missing-contracts"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(RENAME "${work}/held-contracts" "${contracts}")
if(status EQUAL 0 OR NOT error MATCHES "GraphicsEngineContracts")
    message(FATAL_ERROR "Unexpected missing Contracts result ${status}: ${output}\n${error}")
endif()
message(STATUS "Standalone RenderInput: relocated Contracts-only renderer passed; missing Contracts rejected")
