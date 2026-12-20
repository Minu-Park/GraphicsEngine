cmake_minimum_required(VERSION 3.21)

if(NOT config)
    set(config Release)
endif()

set(fixture "${CMAKE_CURRENT_LIST_DIR}")
set(build "${work}/build")
set(prefix "${work}/prefix")
file(MAKE_DIRECTORY "${work}")
# Use a new prefix so previous install results cannot satisfy the assertions.
file(REMOVE_RECURSE "${prefix}")
set(configure "${CMAKE_COMMAND}" -G "${generator}" -S "${fixture}" -B "${build}"
    "-Dge_source=${fixture}/../.." "-DCMAKE_BUILD_TYPE=${config}")
if(generator_platform)
    list(APPEND configure -A "${generator_platform}")
endif()
if(generator_toolset)
    list(APPEND configure -T "${generator_toolset}")
endif()
execute_process(COMMAND ${configure} COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${build}" --config "${config}"
    --component PluginSDK --prefix "${prefix}" COMMAND_ERROR_IS_FATAL ANY)
if(NOT EXISTS "${prefix}/lib/cmake/GraphicsEngineContracts/GraphicsEngineContractsConfig.cmake")
    message(FATAL_ERROR "Embedded PluginSDK did not install GraphicsEngine Contracts")
endif()
if(EXISTS "${prefix}/include/GraphicsEngine/data/GraphicsRenderSource.h" OR
   EXISTS "${prefix}/lib/cmake/GraphicsEngineRenderInput")
    message(FATAL_ERROR "Standalone RenderInput was installed into the embedded PluginSDK")
endif()

# An explicit embedded Engine SDK must be independently consumable once its
# existing sibling components are installed. Exercise actual exported targets
# from a relocated prefix, not from the producer's in-tree aliases.
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${build}" --config "${config}"
    --target GraphicsEngineBackend GraphicsEngineCpu --parallel 2 COMMAND_ERROR_IS_FATAL ANY)
foreach(component IN ITEMS CpuSDK EngineSDK)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${build}" --config "${config}"
        --component "${component}" --prefix "${prefix}" COMMAND_ERROR_IS_FATAL ANY)
endforeach()
set(relocated "${work}/relocated")
file(REMOVE_RECURSE "${relocated}" "${work}/consumer")
file(RENAME "${prefix}" "${relocated}")
set(consumer "${CMAKE_COMMAND}" -G "${generator}" -S "${fixture}/consumer"
    -B "${work}/consumer" "-Dprefix=${relocated}" "-DCMAKE_BUILD_TYPE=${config}")
if(generator_platform)
    list(APPEND consumer -A "${generator_platform}")
endif()
if(generator_toolset)
    list(APPEND consumer -T "${generator_toolset}")
endif()
execute_process(COMMAND ${consumer} COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/consumer" --config "${config}"
    --parallel 1 COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${work}/consumer"
    -C "${config}" --no-tests=error --output-on-failure COMMAND_ERROR_IS_FATAL ANY)
