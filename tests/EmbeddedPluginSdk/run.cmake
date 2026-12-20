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
