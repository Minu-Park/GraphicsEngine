# Run after creating independent static and shared HEADLESS SDK installations:
# cmake -Dstatic_prefix=... -Dshared_prefix=... -Dwork=... -P cmake/CheckFrameBridgeSdk.cmake
cmake_minimum_required(VERSION 3.21)

foreach(prefix IN ITEMS static_prefix shared_prefix)
    if(NOT EXISTS "${${prefix}}/lib/cmake/GraphicsEngineFrameBridge/GraphicsEngineFrameBridgeConfig.cmake")
        message(FATAL_ERROR "Pass -D${prefix}=<an installed FrameBridge SDK>.")
    endif()
    file(REAL_PATH "${${prefix}}" "${prefix}")
endforeach()
if(static_prefix STREQUAL shared_prefix OR NOT IS_ABSOLUTE "${work}" OR EXISTS "${work}")
    message(FATAL_ERROR "Use distinct static/shared installations and a fresh absolute work directory.")
endif()
if(NOT generator)
    set(generator Ninja)
endif()

file(MAKE_DIRECTORY "${work}/source")
file(WRITE "${work}/source/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.21)
project(FrameBridgeBindingCheck LANGUAGES CXX)

if(preload)
    find_package(${preload} CONFIG REQUIRED PATHS
        "${preload_prefix}/lib/cmake/${preload}" NO_DEFAULT_PATH)
endif()
find_package(GraphicsEngineFrameBridge CONFIG REQUIRED PATHS
    "${bridge_prefix}/lib/cmake/GraphicsEngineFrameBridge" NO_DEFAULT_PATH)
# A same-prefix repeated find must also be coherent.
find_package(GraphicsEngineFrameBridge CONFIG REQUIRED)
if(TARGET GraphicsEngine::FramePlane OR TARGET GraphicsEngine::LocalIpc OR TARGET Qt6::Core OR TARGET VTK::CommonCore)
    message(FATAL_ERROR "The native FrameBridge package exposed a separate FramePlane or GUI/Qt target.")
endif()
get_target_property(kind GraphicsEngine::FrameBridge TYPE)
if(NOT kind STREQUAL expected_type)
    message(FATAL_ERROR "Unexpected FrameBridge library type: ${kind}.")
endif()
get_target_property(native_links GraphicsEngine::FrameBridge INTERFACE_LINK_LIBRARIES)
set(expected_links GraphicsEngine::Contracts)
if(kind STREQUAL "STATIC_LIBRARY")
    list(APPEND expected_links "$<LINK_ONLY:GraphicsEngineFrameBridgeInternal::FramePlane>")
endif()
if(NOT native_links STREQUAL expected_links)
    message(FATAL_ERROR "Unexpected FrameBridge link interface: ${native_links}.")
endif()
add_executable(consumer empty.cpp)
target_link_libraries(consumer PRIVATE GraphicsEngine::FrameBridge)
if(check_legacy_ipc)
    # Model the already-installed legacy Qt transport's compatibility marker
    # without requiring Qt or trying to link Win32/Unix runtime artifacts.
    add_library(legacy_ipc INTERFACE)
    set_target_properties(legacy_ipc PROPERTIES INTERFACE_GRAPHICSENGINE_IPC_ABI qt)
    set_property(TARGET legacy_ipc APPEND PROPERTY COMPATIBLE_INTERFACE_STRING GRAPHICSENGINE_IPC_ABI)
    target_link_libraries(consumer PRIVATE legacy_ipc)
endif()
]=])
file(WRITE "${work}/source/empty.cpp" "int main() { return 0; }\n")
file(COPY "${static_prefix}/" DESTINATION "${work}/separate-static")

function(check_binding name bridge expected_type preload other expected)
    set(extra)
    if(name STREQUAL "cached-foreign-framewire")
        list(APPEND extra "-DGraphicsEngineFrameWire_DIR=${other}/lib/cmake/GraphicsEngineFrameWire")
    elseif(name STREQUAL "shared-with-legacy-ipc")
        list(APPEND extra -Dcheck_legacy_ipc=ON)
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/${name}"
        -G "${generator}" -DCMAKE_BUILD_TYPE=Release
        "-Dbridge_prefix=${bridge}" "-Dexpected_type=${expected_type}"
        "-Dpreload=${preload}" "-Dpreload_prefix=${other}"
        -DCMAKE_DISABLE_FIND_PACKAGE_Qt5=ON -DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON
        -DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
        ${extra} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    file(WRITE "${work}/${name}.log" "${output}${errors}")
    if(expected STREQUAL "success")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "${name}: same-installation configuration failed:\n${output}${errors}")
        endif()
    elseif(result EQUAL 0 OR NOT errors MATCHES "${expected}")
        message(FATAL_ERROR "${name}: expected '${expected}':\n${output}${errors}")
    endif()
    message(STATUS "${name}: ${expected}")
endfunction()

check_binding(static-sdk "${static_prefix}" STATIC_LIBRARY GraphicsEngineNativeIpc "${static_prefix}" success)
check_binding(shared-sdk "${shared_prefix}" SHARED_LIBRARY GraphicsEngineNativeIpc "${shared_prefix}" success)
check_binding(shared-with-preloaded-static "${shared_prefix}" SHARED_LIBRARY GraphicsEngineNativeIpc
    "${static_prefix}" "library type mismatch")
check_binding(static-with-preloaded-shared "${static_prefix}" STATIC_LIBRARY GraphicsEngineNativeIpc
    "${shared_prefix}" "library type mismatch")
check_binding(static-with-foreign-static "${static_prefix}" STATIC_LIBRARY GraphicsEngineNativeIpc
    "${work}/separate-static" "prefix mismatch")
check_binding(static-with-foreign-contracts "${static_prefix}" STATIC_LIBRARY GraphicsEngineContracts
    "${work}/separate-static" "prefix mismatch")
check_binding(cached-foreign-framewire "${static_prefix}" STATIC_LIBRARY ""
    "${work}/separate-static" "prefix mismatch")
check_binding(shared-with-legacy-ipc "${shared_prefix}" SHARED_LIBRARY ""
    "${shared_prefix}" "INTERFACE_GRAPHICSENGINE_IPC_ABI")
