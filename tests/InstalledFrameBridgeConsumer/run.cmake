cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED producer OR NOT DEFINED work OR NOT IS_ABSOLUTE "${producer}" OR NOT IS_ABSOLUTE "${work}")
    message(FATAL_ERROR "Supply absolute -Dproducer=<configured build> and -Dwork=<empty proof directory>")
endif()
if(NOT DEFINED config)
    set(config Release)
endif()
if(EXISTS "${work}/stage" OR EXISTS "${work}/relocated SDK" OR EXISTS "${work}/consumer-build" OR EXISTS "${work}/consumer-src")
    message(FATAL_ERROR "Use a fresh proof directory; an SDK or consumer stage already exists")
endif()

file(STRINGS "${producer}/CMakeCache.txt" _version REGEX "^CMAKE_PROJECT_VERSION:STATIC=" LIMIT_COUNT 1)
string(REPLACE "CMAKE_PROJECT_VERSION:STATIC=" "" _version "${_version}")
if(NOT _version)
    message(FATAL_ERROR "The producer cache has no exact project version")
endif()
set(stage "${work}/stage")
set(relocated "${work}/relocated SDK")
foreach(component IN ITEMS WireSDK CpuSDK EngineSDK NativeIpcSDK FrameBridgeSDK)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${producer}"
        --config "${config}" --prefix "${stage}" --component "${component}"
        COMMAND_ERROR_IS_FATAL ANY)
endforeach()
file(RENAME "${stage}" "${relocated}")
if(EXISTS "${relocated}/include/GraphicsEngine/framebridge/FrameBridgeComposition_p.h"
    OR EXISTS "${relocated}/include/GraphicsEngine/frameplane/GraphicsFramePlaneHost.h"
    OR EXISTS "${relocated}/include/GraphicsEngine/backend/GraphicsSharedBroker.h")
    message(FATAL_ERROR "An internal composition header escaped the SDK")
endif()
file(MAKE_DIRECTORY "${work}/consumer-src")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    DESTINATION "${work}/consumer-src")
set(generator_args)
if(DEFINED generator)
    list(APPEND generator_args -G "${generator}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" ${generator_args}
    -S "${work}/consumer-src" -B "${work}/consumer-build"
    "-DCMAKE_BUILD_TYPE=${config}" "-DframebridgePrefix=${relocated}" "-DframebridgeVersion=${_version}"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/consumer-build" --config "${config}"
    COMMAND_ERROR_IS_FATAL ANY)
get_filename_component(cmake_bin "${CMAKE_COMMAND}" DIRECTORY)
execute_process(COMMAND "${cmake_bin}/ctest" --test-dir "${work}/consumer-build" -C "${config}"
    --no-tests=error --output-on-failure --output-junit "${work}/consumer.xml" -V
    COMMAND_ERROR_IS_FATAL ANY)
