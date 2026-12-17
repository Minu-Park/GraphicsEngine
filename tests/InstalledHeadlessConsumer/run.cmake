# In a configured compiler environment, after building the producer:
# The consumer defaults to Ninja. Override with e.g. "-Dgenerator=Unix Makefiles".
# For the HEADLESS package, pass -Dheadless=ON to also exercise the Engine.
# cmake -Dproducer=... -Dwork=<new absolute path> -P tests/InstalledHeadlessConsumer/run.cmake
cmake_minimum_required(VERSION 3.21)
if(NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}" OR NOT EXISTS "${producer}/cmake_install.cmake")
    message(FATAL_ERROR "Supply -Dproducer=<build directory> and -Dwork=<unused absolute path>")
endif()
if(NOT generator)
    set(generator Ninja)
endif()
if(NOT config)
    set(config Release)
endif()
# Accept an explicit release-mode expectation, and keep one authoritative
# version in the producer for routine locally built SDKs.
file(STRINGS "${producer}/CMakeCache.txt" version_entry
     REGEX "^CMAKE_PROJECT_VERSION:STATIC=" LIMIT_COUNT 1)
if(NOT version_entry MATCHES "^CMAKE_PROJECT_VERSION:STATIC=([0-9]+[.][0-9]+[.][0-9]+)$")
    message(FATAL_ERROR "Could not read a standalone GraphicsEngine project version from the producer cache")
endif()
set(producer_version "${CMAKE_MATCH_1}")
if(DEFINED sdk_version AND NOT "${sdk_version}" STREQUAL "${producer_version}")
    message(FATAL_ERROR "Expected GraphicsEngine SDK ${sdk_version}, producer is ${producer_version}")
endif()
set(sdk_version "${producer_version}")
set(prefix "${work}/relocated")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}" --config "${config}"
                --prefix "${work}/stage" COMMAND_ERROR_IS_FATAL ANY)
file(RENAME "${work}/stage" "${prefix}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/wire.cpp"
     DESTINATION "${work}/client")
if(headless)
    set(workbench "${CMAKE_CURRENT_LIST_DIR}/../../workbench")
    file(COPY "${workbench}/tests/WorkbenchFixtureContract.h"
         DESTINATION "${work}/client/tests")
    file(COPY "${CMAKE_CURRENT_LIST_DIR}/engine.cpp" "${CMAKE_CURRENT_LIST_DIR}/processing.cpp"
         "${CMAKE_CURRENT_LIST_DIR}/render_contract.cpp"
         "${workbench}/WorkbenchFixtures.cpp" "${workbench}/WorkbenchFixtures.h"
         "${workbench}/portable/PortableRender.cpp" "${workbench}/portable/PortableRender.h"
         "${workbench}/portable/Raster.cpp" "${workbench}/portable/Raster.h"
         DESTINATION "${work}/client")
    if(WIN32)
        set(ENV{PATH} "${prefix}/bin;$ENV{PATH}")
    endif()
endif()
set(configure "${CMAKE_COMMAND}" "-Dheadless=${headless}" "-Dsdk_version=${sdk_version}" -G "${generator}" -S "${work}/client" "-DCMAKE_BUILD_TYPE=${config}"
              "-DCMAKE_PREFIX_PATH=${prefix}")
execute_process(COMMAND ${configure} -B "${work}/positive" COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "Relocated SDK consumer found GraphicsEngine ${sdk_version} EXACT")
if(sdk_version VERSION_GREATER_EQUAL "2.0.0")
    execute_process(COMMAND ${configure} -Dlegacy_sdk_probe=ON -B "${work}/legacy-major"
                    COMMAND_ERROR_IS_FATAL ANY)
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/positive" --parallel 1 --verbose COMMAND_ERROR_IS_FATAL ANY)
include("${work}/positive/paths-${config}.cmake")
execute_process(COMMAND "${program}" COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "FrameWire: padded Mono8 + range, backing identity, truncated input passed")
set(programs "${program}")
if(headless)
    message(STATUS "Engine: publish, import without recharge, retirement, budget refusal, recovery, shutdown passed")
    execute_process(COMMAND ${configure} -Dprocessing=ON -B "${work}/processing" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/processing" --parallel 1 --verbose
                    COMMAND_ERROR_IS_FATAL ANY)
    include("${work}/processing/paths-${config}.cmake")
    foreach(engine_path IN ITEMS "${engine_file}" "${engine_link_file}")
        cmake_path(IS_PREFIX prefix "${engine_path}" NORMALIZE staged_engine)
        if(NOT staged_engine)
            message(FATAL_ERROR "Engine artifact is outside the relocated prefix: ${engine_path}")
        endif()
    endforeach()
    execute_process(COMMAND "${processing_program}" COMMAND_ERROR_IS_FATAL ANY)
    message(STATUS "Managed Engine with installed CPU and retained RenderInput passed")
    list(APPEND programs "${processing_program}")
    execute_process(COMMAND ${configure} -Drenderer_boundary=ON -B "${work}/renderer"
                    COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/renderer" --parallel 1 --verbose
                    COMMAND_ERROR_IS_FATAL ANY)
    include("${work}/renderer/paths-${config}.cmake")
    execute_process(COMMAND "${renderer_program}" COMMAND_ERROR_IS_FATAL ANY)
    message(STATUS "Public RenderInput: external portable renderer and retained managed fixture passed")
    list(APPEND programs "${renderer_program}")
endif()
function(check_runtime consumer_programs cpu_only)
    file(GET_RUNTIME_DEPENDENCIES EXECUTABLES ${consumer_programs} RESOLVED_DEPENDENCIES_VAR dependencies
         DIRECTORIES "${prefix}/bin"
         PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
         POST_INCLUDE_REGEXES "/[Qq][Tt]" "/[Vv][Tt][Kk]"
         POST_EXCLUDE_REGEXES "/[Ss][Yy][Ss][Tt][Ee][Mm]32/")
    foreach(dep IN LISTS dependencies)
        get_filename_component(name "${dep}" NAME)
        string(TOLOWER "${name}" name)
        if(name MATCHES "^(lib)?(qt[56]?|vtk)" OR (cpu_only AND name MATCHES "^(lib)?graphicsengine(backend|engine)"))
            message(FATAL_ERROR "Unexpected runtime dependency: ${dep}")
        endif()
    endforeach()
endfunction()
check_runtime("${programs}" FALSE)

if(headless)
    execute_process(COMMAND ${configure} -Dcpu_only=ON -B "${work}/cpu-only" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/cpu-only" --parallel 1 --verbose
                    COMMAND_ERROR_IS_FATAL ANY)
    include("${work}/cpu-only/paths-${config}.cmake")
    foreach(cpu_path IN ITEMS "${cpu_file}" "${cpu_link_file}")
        cmake_path(IS_PREFIX prefix "${cpu_path}" NORMALIZE staged_cpu)
        if(NOT staged_cpu)
            message(FATAL_ERROR "CPU artifact is outside the relocated prefix: ${cpu_path}")
        endif()
    endforeach()
    execute_process(COMMAND "${cpu_program}" COMMAND_ERROR_IS_FATAL ANY)
    check_runtime("${cpu_program}" TRUE)
    message(STATUS "CPU-only: standalone installed analysis and composition passed without Engine")
endif()

# Each broken package must fail for the expected reason in a fresh CMake cache.
function(reject name pattern)
    execute_process(COMMAND ${configure} -B "${work}/${name}" RESULT_VARIABLE status
                    OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(status EQUAL 0 OR NOT error MATCHES "${pattern}")
        message(FATAL_ERROR "${name}: unexpected configure result ${status}: ${output}\n${error}")
    endif()
    message(STATUS "Rejected ${name}")
endfunction()
cmake_path(IS_PREFIX prefix "${archive}" NORMALIZE staged)
if(NOT staged)
    message(FATAL_ERROR "FrameWire archive is outside the relocated prefix: ${archive}")
endif()
file(RENAME "${archive}" "${work}/held")
reject(missing-archive "references the file")
file(RENAME "${work}/held" "${archive}")
set(contracts "${prefix}/lib/cmake/GraphicsEngineContracts")
file(RENAME "${contracts}" "${work}/held")
reject(missing-contracts "GraphicsEngineContracts")
file(RENAME "${work}/held" "${contracts}")
set(version "${contracts}/GraphicsEngineContractsConfigVersion.cmake")
file(RENAME "${version}" "${work}/held")
file(WRITE "${version}" "set(PACKAGE_VERSION 999.0.0)\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\nset(PACKAGE_VERSION_EXACT FALSE)\n")
reject(wrong-version "999.0.0")
file(RENAME "${work}/held" "${version}")


if(headless)
    # The independent renderer cannot silently obtain a mismatched Cpu package
    # from the build tree or host package registry.
    set(cpu_version "${prefix}/lib/cmake/GraphicsEngineCpu/GraphicsEngineCpuConfigVersion.cmake")
    file(RENAME "${cpu_version}" "${work}/held")
    file(WRITE "${cpu_version}" "set(PACKAGE_VERSION 999.0.0)\nset(PACKAGE_VERSION_EXACT FALSE)\n")
    execute_process(COMMAND ${configure} -Drenderer_boundary=ON -B "${work}/wrong-renderer-cpu"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    file(REMOVE "${cpu_version}")
    file(RENAME "${work}/held" "${cpu_version}")
    if(status EQUAL 0 OR NOT error MATCHES "GraphicsEngineCpu" OR NOT error MATCHES "999.0.0")
        message(FATAL_ERROR "Unexpected wrong-renderer-cpu result ${status}: ${output}\n${error}")
    endif()
    message(STATUS "Rejected wrong-renderer-cpu")
endif()

if(headless)
    set(render_input "${prefix}/lib/cmake/GraphicsEngineRenderInput")
    file(RENAME "${render_input}" "${work}/held")
    execute_process(COMMAND ${configure} -Dprocessing=ON -B "${work}/missing-render-input"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    file(RENAME "${work}/held" "${render_input}")
    if(status EQUAL 0 OR NOT error MATCHES "GraphicsEngineRenderInput")
        message(FATAL_ERROR "Unexpected missing RenderInput result ${status}: ${output}\n${error}")
    endif()
    message(STATUS "Legacy Engine discovery rejected missing RenderInput")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-Dproducer=${producer}" "-Dwork=${work}/render-input-only"
        "-Dgenerator=${generator}" "-Dconfig=${config}"
        -P "${CMAKE_CURRENT_LIST_DIR}/../InstalledRenderInputConsumer/run.cmake" COMMAND_ERROR_IS_FATAL ANY)
endif()
