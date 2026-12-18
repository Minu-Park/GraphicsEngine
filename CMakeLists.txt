cmake_minimum_required(VERSION 3.21)

project(GraphicsEngine
    VERSION 2.0.0
    DESCRIPTION "Qt + VTK based graphics engine for generic 2D/3D range visualization."
    LANGUAGES C CXX
)

include(CheckCXXSourceCompiles)

option(GRAPHICSENGINE_BUILD_SHARED "Build GraphicsEngine as a shared runtime library." ON)
option(GRAPHICSENGINE_BUILD_TESTS "Build GraphicsEngine contract tests." OFF)
option(GRAPHICSENGINE_BUILD_PERF_TESTS "Build private performance workloads (Release recommended; includes a CTest smoke when tests are enabled)." OFF)
option(GRAPHICSENGINE_BUILD_RENDERER "Build the Qt Widgets/VTK/OpenGL GraphicsEngine target." ON)
option(GRAPHICSENGINE_BUILD_WORKBENCH "Build the standalone GE development Workbench." OFF)
option(GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE "Build the Qt/VTK-free Workbench reference consumer." OFF)
option(GRAPHICSENGINE_BUILD_MESH_PROJECTION "Build the optional VTK compute-only MeshProjection SDK in HEADLESS." OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(UNIX AND NOT APPLE)
    # Force DT_RPATH instead of DT_RUNPATH to resolve transitive dependencies (e.g. VTK -> Qt)
    add_link_options("-Wl,--disable-new-dtags")
    set(GRAPHICSENGINE_NO_AS_NEEDED "-Wl,--no-as-needed")
    set(GRAPHICSENGINE_AS_NEEDED "-Wl,--as-needed")
endif()

set(GRAPHICSENGINE_PROFILE "DEFAULT" CACHE STRING "GraphicsEngine dependency profile")
set_property(CACHE GRAPHICSENGINE_PROFILE PROPERTY STRINGS DEFAULT WIRE HEADLESS)
# Default to native for new HEADLESS builds on the supported process transports.
# Keep the existing DEFAULT profile and any explicit ON/OFF cache or parent value.
set(_ge_native_frameplane_default OFF)
if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS" AND
   CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux|Darwin)$")
    set(_ge_native_frameplane_default ON)
endif()
option(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE "Build the Qt-free local process transport in HEADLESS."
    ${_ge_native_frameplane_default})
unset(_ge_native_frameplane_default)
if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE AND NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    message(FATAL_ERROR "The native FramePlane target requires the HEADLESS profile")
endif()
option(GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK "Install the native FrameBridge SDK in HEADLESS." OFF)
if(GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK AND NOT GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
    message(FATAL_ERROR "The FrameBridge SDK requires HEADLESS with native FramePlane enabled")
endif()
if(GRAPHICSENGINE_BUILD_MESH_PROJECTION AND NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    message(FATAL_ERROR
        "GRAPHICSENGINE_BUILD_MESH_PROJECTION is a HEADLESS-only SDK option; the DEFAULT Viewer already includes mesh projection")
endif()
if(GRAPHICSENGINE_BUILD_WORKBENCH AND
   (NOT PROJECT_IS_TOP_LEVEL OR NOT GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT" OR NOT GRAPHICSENGINE_BUILD_RENDERER
    OR GRAPHICSENGINE_BUILD_PERF_TESTS))
    message(FATAL_ERROR "GeWorkbench requires standalone DEFAULT with the renderer enabled and private performance workloads disabled")
endif()
if(GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE AND
   (NOT PROJECT_IS_TOP_LEVEL OR NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS"))
    message(FATAL_ERROR "The portable Workbench consumer requires a standalone HEADLESS build")
endif()

# HEADLESS consumers and the standalone Workbench use the native Engine.
# The standard DEFAULT composition keeps its Qt IPC, including when embedded.
set(_ge_native_engine OFF)
if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS" OR GRAPHICSENGINE_BUILD_WORKBENCH)
    set(_ge_native_engine ON)
endif()
if(GRAPHICSENGINE_PROFILE STREQUAL "WIRE" OR GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    if(GRAPHICSENGINE_PROFILE STREQUAL "WIRE" AND NOT PROJECT_IS_TOP_LEVEL)
        message(FATAL_ERROR "WIRE requires a standalone build")
    endif()
    if(GRAPHICSENGINE_BUILD_RENDERER OR GRAPHICSENGINE_BUILD_PERF_TESTS)
        message(FATAL_ERROR "${GRAPHICSENGINE_PROFILE} requires renderer and performance tests OFF")
    endif()
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTORCC OFF)
    set(CMAKE_AUTOUIC OFF)
    set(_ge_contract_install COMPONENT WireSDK)
elseif(GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT")
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
    if(GRAPHICSENGINE_BUILD_WORKBENCH)
        # The standalone native Engine package requires its sibling Contracts.
        set(_ge_contract_install COMPONENT PluginSDK)
    else()
        set(_ge_contract_install COMPONENT PluginSDK EXCLUDE_FROM_ALL)
    endif()
else()
    message(FATAL_ERROR "Unknown GRAPHICSENGINE_PROFILE: '${GRAPHICSENGINE_PROFILE}'")
endif()

set(GRAPHICSENGINE_CONTRACT_HEADERS
    src/engine/GraphicsAllocation.h
    src/engine/GraphicsSpan.h
    src/engine/GraphicsWriteRegion.h
    src/engine/GraphicsFrameContext.h
    src/engine/GraphicsFrameContentPool.h
    src/engine/GraphicsFrameBuilder.h
    src/engine/GraphicsFrameImport.h
    src/engine/GraphicsImage.h
    src/engine/GraphicsImageWriter.h
    src/engine/GraphicsFrame.h
    src/engine/GraphicsFrameAccounting.h
    src/engine/GraphicsFrameAdapter.h
    src/engine/GraphicsPresentation.h
    src/engine/GraphicsPresentationConfig.h
    src/engine/detail/GraphicsWriteLayout.h
    src/graphics/data/GraphicsData.h
    src/graphics/data/GraphicsRangeFrameWriter.h
    src/graphics/data/MeasurementField.h
    src/graphics/data/GraphicsRainbowRange.h
)

find_package(Threads REQUIRED)

function(graphicsengine_assert_target_dependencies target_name allow_qt_core allow_vtk_compute)
    set(_visited "")
    set(_queue "${target_name}")
    while(_queue)
        list(POP_FRONT _queue _current)
        if(_current IN_LIST _visited)
            continue()
        endif()
        list(APPEND _visited "${_current}")
        if(NOT TARGET "${_current}")
            continue()
        endif()
        set(_deps "")
        get_target_property(_libs "${_current}" LINK_LIBRARIES)
        if(_libs)
            list(APPEND _deps ${_libs})
        endif()
        get_target_property(_iface_libs "${_current}" INTERFACE_LINK_LIBRARIES)
        if(_iface_libs)
            list(APPEND _deps ${_iface_libs})
        endif()
        foreach(_dep IN LISTS _deps)
            string(REGEX REPLACE "\\$<[^:>]+:([^>]+)>" "\\1" _dep_clean "${_dep}")
            if(allow_qt_core AND _dep_clean MATCHES "^Qt[0-9]*::Core$")
                continue()
            endif()
            if(allow_vtk_compute)
                if(_dep_clean MATCHES "(^|::)(Qt[0-9]*|X11|OpenGL|GLX|EGL|GLUT|GLES)" OR
                   _dep_clean MATCHES "(QT[0-9]+|Qt[0-9]+|vtk(Rendering|GUISupport|Interaction|Views|glew|glad))" OR
                   _dep_clean MATCHES "^VTK::(Rendering|GUISupport|Interaction|Views|glew|glad)")
                    message(FATAL_ERROR
                        "[GraphicsEngine] Boundary violation: ${target_name} depends on a GUI or graphics API via ${_dep} (from ${_current}).")
                endif()
            elseif(_dep_clean MATCHES "(^|::)(Qt[0-9]*|VTK)" OR _dep_clean MATCHES "(Qt[0-9]+|vtk[A-Za-z0-9_]+)")
                message(FATAL_ERROR
                    "[GraphicsEngine] Boundary violation: ${target_name} depends on Qt or VTK via ${_dep} (from ${_current}).")
            endif()
            if(TARGET "${_dep_clean}")
                list(APPEND _queue "${_dep_clean}")
            endif()
        endforeach()
    endwhile()
endfunction()

function(graphicsengine_assert_no_qt_or_vtk target_name)
    graphicsengine_assert_target_dependencies("${target_name}" FALSE FALSE)
endfunction()

function(graphicsengine_assert_qt_core_only target_name)
    graphicsengine_assert_target_dependencies("${target_name}" TRUE FALSE)
endfunction()

add_library(GraphicsEngineContracts INTERFACE)
add_library(GraphicsEngine::Contracts ALIAS GraphicsEngineContracts)
target_compile_features(GraphicsEngineContracts INTERFACE cxx_std_17)
target_include_directories(GraphicsEngineContracts
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<INSTALL_INTERFACE:include/GraphicsEngine>
)
foreach(contract_header IN LISTS GRAPHICSENGINE_CONTRACT_HEADERS)
    target_sources(GraphicsEngineContracts INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/${contract_header}>)
    get_filename_component(contract_directory "${contract_header}" DIRECTORY)
    string(REGEX REPLACE "^src/" "" contract_directory "${contract_directory}")
    install(FILES "${contract_header}"
        DESTINATION "include/GraphicsEngine/${contract_directory}" ${_ge_contract_install})
endforeach()
set_target_properties(GraphicsEngineContracts PROPERTIES EXPORT_NAME Contracts VERSION ${PROJECT_VERSION})
install(TARGETS GraphicsEngineContracts EXPORT GraphicsEngineContractsTargets ${_ge_contract_install})
install(EXPORT GraphicsEngineContractsTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineContracts ${_ge_contract_install})
include(CMakePackageConfigHelpers)
configure_package_config_file(cmake/GraphicsEngineContractsConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineContractsConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineContracts)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineContractsConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineContractsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineContractsConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineContracts ${_ge_contract_install})

add_library(GraphicsEngineFrameWire STATIC src/frameplane/GraphicsFrameWire.cpp src/frameplane/GraphicsFrameWire.h)
add_library(GraphicsEngine::FrameWire ALIAS GraphicsEngineFrameWire)
if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE)
    set_target_properties(GraphicsEngineFrameWire PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
target_link_libraries(GraphicsEngineFrameWire PUBLIC GraphicsEngine::Contracts)
set_target_properties(GraphicsEngineFrameWire PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameWire)

add_library(GraphicsEngineRenderInput INTERFACE)
add_library(GraphicsEngine::RenderInput ALIAS GraphicsEngineRenderInput)
set_target_properties(GraphicsEngineRenderInput PROPERTIES EXPORT_NAME RenderInput)
target_link_libraries(GraphicsEngineRenderInput INTERFACE GraphicsEngine::Contracts)
target_sources(GraphicsEngineRenderInput INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/data/GraphicsRenderSource.h>)

# The standalone packet and Contracts may be consumed without the Engine/Cpu
# packages. Keep them in the same already-required install component.
if(_ge_native_engine)
    install(FILES src/data/GraphicsRenderSource.h
        DESTINATION include/GraphicsEngine/data ${_ge_contract_install})
    install(TARGETS GraphicsEngineRenderInput EXPORT GraphicsEngineRenderInputTargets ${_ge_contract_install})
    install(EXPORT GraphicsEngineRenderInputTargets NAMESPACE GraphicsEngine::
        DESTINATION lib/cmake/GraphicsEngineRenderInput ${_ge_contract_install})
    configure_package_config_file(cmake/GraphicsEngineRenderInputConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfig.cmake"
        INSTALL_DESTINATION lib/cmake/GraphicsEngineRenderInput)
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRenderInputConfigVersion.cmake"
        DESTINATION lib/cmake/GraphicsEngineRenderInput ${_ge_contract_install})
endif()

if(GRAPHICSENGINE_BUILD_TESTS)
    enable_testing()
    add_executable(GraphicsEngineFrameWireTests tests/GraphicsFrameWireTests.cpp)
    set_target_properties(GraphicsEngineFrameWireTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineFrameWireTests PRIVATE GraphicsEngine::FrameWire)
    add_test(NAME GraphicsEngineFrameWireTests COMMAND GraphicsEngineFrameWireTests)
    add_executable(GraphicsEngineFrameContractCompileTests
        tests/GraphicsFrameContractCompileTests.cpp
    )
    target_include_directories(GraphicsEngineFrameContractCompileTests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineFrameContractCompileTests
        PRIVATE GraphicsEngine::Contracts Threads::Threads)
    target_compile_features(GraphicsEngineFrameContractCompileTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineFrameContractCompileTests
        COMMAND GraphicsEngineFrameContractCompileTests)
    add_executable(GraphicsEngineFrameBuilderContractTests
        tests/GraphicsFrameBuilderContractTests.cpp
    )
    target_link_libraries(GraphicsEngineFrameBuilderContractTests PRIVATE GraphicsEngine::Contracts)
    target_compile_features(GraphicsEngineFrameBuilderContractTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineFrameBuilderContractTests
        COMMAND GraphicsEngineFrameBuilderContractTests)
    set_target_properties(GraphicsEngineFrameContractCompileTests GraphicsEngineFrameBuilderContractTests
        PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
endif()

function(graphicsengine_add_frame_plane ipc_target)
    if(GRAPHICSENGINE_BUILD_SHARED)
        set(GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE SHARED)
    else()
        set(GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE STATIC)
    endif()

    add_library(GraphicsEngineFramePlane ${GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE}
        src/frameplane/FramePlaneValues.h
        src/frameplane/GraphicsFramePlaneHost.cpp
        src/frameplane/GraphicsFramePlaneHost.h
        src/frameplane/GraphicsFramePlaneOutbox.h
        src/frameplane/GraphicsFramePlanePeer.cpp
        src/frameplane/GraphicsFramePlanePeer.h
        src/frameplane/GraphicsFramePlaneProtocol.cpp
        src/frameplane/GraphicsFramePlaneProtocol.h
        src/frameplane/GraphicsFramePlaneStorage.h
        src/frameplane/GraphicsFramePlaneTypes.cpp
        src/frameplane/GraphicsFramePlaneTypes.h
        src/frameplane/GraphicsPeerProcess.cpp
        src/frameplane/GraphicsPeerProcess.h
    )
    add_library(GraphicsEngine::FramePlane ALIAS GraphicsEngineFramePlane)
    generate_export_header(GraphicsEngineFramePlane
        EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/frameplane/GraphicsEngineFramePlaneExport.h")
    target_sources(GraphicsEngineFramePlane PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/frameplane/GraphicsEngineFramePlaneExport.h")
    if(NOT GRAPHICSENGINE_BUILD_SHARED)
        target_compile_definitions(GraphicsEngineFramePlane PUBLIC GRAPHICSENGINEFRAMEPLANE_STATIC_DEFINE)
    endif()
    if(WIN32)
        target_compile_definitions(GraphicsEngineFramePlane PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    set_target_properties(GraphicsEngineFramePlane PROPERTIES
        EXPORT_NAME FramePlane
        VERSION ${PROJECT_VERSION}
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_compile_features(GraphicsEngineFramePlane PUBLIC cxx_std_17)
    target_include_directories(GraphicsEngineFramePlane
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/frameplane>
    )
    target_link_libraries(GraphicsEngineFramePlane
        PUBLIC
            GraphicsEngine::Engine
            ${ipc_target}
            GraphicsEngine::FrameWire
            Threads::Threads
    )
    if(WIN32)
        target_link_libraries(GraphicsEngineFramePlane PRIVATE bcrypt)
    endif()
    if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
        target_compile_definitions(GraphicsEngineFramePlane PUBLIC GRAPHICSENGINE_NATIVE_FRAMEPLANE)
        graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFramePlane)
    else()
        graphicsengine_assert_qt_core_only(GraphicsEngineFramePlane)
    endif()
endfunction()

if(NOT GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT")
    set_target_properties(GraphicsEngineFrameWire PROPERTIES EXPORT_NAME FrameWire)
    install(TARGETS GraphicsEngineFrameWire EXPORT GraphicsEngineFrameWireTargets
        ARCHIVE DESTINATION lib COMPONENT WireSDK)
    install(FILES src/frameplane/GraphicsFrameWire.h
        DESTINATION include/GraphicsEngine/frameplane COMPONENT WireSDK)
    install(EXPORT GraphicsEngineFrameWireTargets NAMESPACE GraphicsEngine::
        DESTINATION lib/cmake/GraphicsEngineFrameWire COMPONENT WireSDK)
    configure_package_config_file(cmake/GraphicsEngineFrameWireConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameWireConfig.cmake"
        INSTALL_DESTINATION lib/cmake/GraphicsEngineFrameWire)
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameWireConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameWireConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameWireConfigVersion.cmake"
        DESTINATION lib/cmake/GraphicsEngineFrameWire COMPONENT WireSDK)
    if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
        include(cmake/GraphicsEngineBackend.cmake)
        include(cmake/GraphicsEngineRangeGeometry.cmake)
        if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
            include(GenerateExportHeader)
            if(GRAPHICSENGINE_BUILD_SHARED)
                set(_ge_native_ipc_library_type SHARED)
            else()
                set(_ge_native_ipc_library_type STATIC)
            endif()
            add_library(GraphicsEngineNativeIpc ${_ge_native_ipc_library_type}
                src/ipc/IpcEnvelope.h
                src/ipc/IpcTransportTypes.h
                src/ipc/NativeIpcChannel.cpp
                src/ipc/NativeIpcChannel.h
                src/ipc/NativeMessageFramer.h
            )
            add_library(GraphicsEngine::NativeIpc ALIAS GraphicsEngineNativeIpc)
            # Keep the channel implementation and its process registry in one
            # library when FramePlane and its caller are separate DLLs.
            generate_export_header(GraphicsEngineNativeIpc
                EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/native-ipc/GraphicsEngineNativeIpcExport.h")
            target_include_directories(GraphicsEngineNativeIpc PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
                $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/native-ipc>
                $<INSTALL_INTERFACE:include/GraphicsEngine>)
            set_target_properties(GraphicsEngineNativeIpc PROPERTIES
                EXPORT_NAME NativeIpc VERSION ${PROJECT_VERSION}
                POSITION_INDEPENDENT_CODE ON
                INTERFACE_GRAPHICSENGINE_IPC_ABI native)
            set_property(TARGET GraphicsEngineNativeIpc APPEND PROPERTY
                COMPATIBLE_INTERFACE_STRING GRAPHICSENGINE_IPC_ABI)
            target_compile_features(GraphicsEngineNativeIpc PUBLIC cxx_std_17)
            if(APPLE)
                set_property(TARGET GraphicsEngineNativeIpc PROPERTY INSTALL_RPATH "@loader_path")
            elseif(UNIX)
                set_property(TARGET GraphicsEngineNativeIpc PROPERTY INSTALL_RPATH "$ORIGIN")
            endif()
            target_compile_definitions(GraphicsEngineNativeIpc PUBLIC
                GRAPHICSENGINE_NATIVE_BACKING GRAPHICSENGINE_NATIVE_IPC_TARGET)
            if(NOT GRAPHICSENGINE_BUILD_SHARED)
                target_compile_definitions(GraphicsEngineNativeIpc PUBLIC GRAPHICSENGINENATIVEIPC_STATIC_DEFINE)
            endif()
            target_link_libraries(GraphicsEngineNativeIpc PUBLIC GraphicsEngine::Engine Threads::Threads)
            if(WIN32)
                target_compile_definitions(GraphicsEngineNativeIpc PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
                target_link_libraries(GraphicsEngineNativeIpc PRIVATE advapi32 bcrypt)
            endif()
            graphicsengine_assert_no_qt_or_vtk(GraphicsEngineNativeIpc)
            include(cmake/GraphicsEngineInstallNativeIpc.cmake)
            graphicsengine_add_frame_plane(GraphicsEngineNativeIpc)
            if(GRAPHICSENGINE_BUILD_TESTS OR GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK)
                include(cmake/GraphicsEngineFrameBridge.cmake)
            endif()
            if(GRAPHICSENGINE_BUILD_TESTS)
                add_executable(GraphicsEngineNativeFramePlaneProcessTests
                    tests/GraphicsNativeFramePlaneProcessTests.cpp)
                target_link_libraries(GraphicsEngineNativeFramePlaneProcessTests
                    PRIVATE GraphicsEngine::FrameBridge GraphicsEngine::FramePlane)
                graphicsengine_assert_no_qt_or_vtk(GraphicsEngineNativeFramePlaneProcessTests)
                add_test(NAME GraphicsEngineNativeFramePlaneProcessTests
                    COMMAND GraphicsEngineNativeFramePlaneProcessTests)
                add_test(NAME GraphicsEngineNativeFramePlaneReadWriteTest
                    COMMAND GraphicsEngineNativeFramePlaneProcessTests --read-write)
                set_tests_properties(GraphicsEngineNativeFramePlaneProcessTests
                    GraphicsEngineNativeFramePlaneReadWriteTest PROPERTIES TIMEOUT 35)
            endif()
        endif()

        if(GRAPHICSENGINE_BUILD_MESH_PROJECTION)
            if(CMAKE_DISABLE_FIND_PACKAGE_VTK)
                message(FATAL_ERROR "MeshProjectionSDK requires VTK CommonCore and CommonDataModel; enable VTK discovery or disable GRAPHICSENGINE_BUILD_MESH_PROJECTION")
            endif()
            find_package(VTK CONFIG REQUIRED COMPONENTS CommonCore CommonDataModel)
            include(cmake/GraphicsEngineMeshProjection.cmake)
        endif()
    endif()
    if(GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE)
        enable_testing()
        add_subdirectory(workbench/portable)
    endif()
    return()
endif()

include(GenerateExportHeader)
find_package(Qt6 6.4 REQUIRED COMPONENTS Core)
if(GRAPHICSENGINE_BUILD_WORKBENCH)
    include(cmake/GraphicsEngineBackend.cmake)
    if(GRAPHICSENGINE_BUILD_TESTS)
        find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    endif()
else()

if(GRAPHICSENGINE_BUILD_SHARED)
    set(GRAPHICSENGINE_LOCALIPC_LIBRARY_TYPE SHARED)
else()
    set(GRAPHICSENGINE_LOCALIPC_LIBRARY_TYPE STATIC)
endif()

add_library(GraphicsEngineLocalIpc ${GRAPHICSENGINE_LOCALIPC_LIBRARY_TYPE}
    src/ipc/IpcChannel.cpp
    src/ipc/IpcChannel.h
    src/ipc/IpcEnvelope.h
    src/ipc/IpcTransportTypes.h
    src/ipc/NativeIpcChannel.cpp
    src/ipc/NativeIpcChannel.h
    src/ipc/NativeMessageFramer.h
    src/ipc/MessageFramer.cpp
    src/ipc/MessageFramer.h
    src/ipc/RegionDescriptor.cpp
    src/ipc/RegionDescriptor.h
    src/ipc/NativeSharedRegion.cpp
    src/ipc/SharedRegion.cpp
    src/ipc/SharedRegion.h
)
add_library(GraphicsEngine::LocalIpc ALIAS GraphicsEngineLocalIpc)
generate_export_header(GraphicsEngineLocalIpc
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/ipc/GraphicsEngineLocalIpcExport.h")
target_sources(GraphicsEngineLocalIpc PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/ipc/GraphicsEngineLocalIpcExport.h")
if(NOT GRAPHICSENGINE_BUILD_SHARED)
    target_compile_definitions(GraphicsEngineLocalIpc PUBLIC GRAPHICSENGINELOCALIPC_STATIC_DEFINE)
endif()
if(WIN32)
    target_compile_definitions(GraphicsEngineLocalIpc PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
set_target_properties(GraphicsEngineLocalIpc PROPERTIES
    EXPORT_NAME LocalIpc
    VERSION ${PROJECT_VERSION}
    INTERFACE_GRAPHICSENGINE_IPC_ABI qt
    AUTOMOC OFF
    AUTORCC OFF
    AUTOUIC OFF
)
set_property(TARGET GraphicsEngineLocalIpc APPEND PROPERTY
    COMPATIBLE_INTERFACE_STRING GRAPHICSENGINE_IPC_ABI)
target_compile_features(GraphicsEngineLocalIpc PUBLIC cxx_std_17)
target_include_directories(GraphicsEngineLocalIpc
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/ipc>
        $<INSTALL_INTERFACE:include/GraphicsEngine>
        $<INSTALL_INTERFACE:include/GraphicsEngine/ipc>
)
target_link_libraries(GraphicsEngineLocalIpc
    PUBLIC
        Qt6::Core
)
if(WIN32)
    target_link_libraries(GraphicsEngineLocalIpc PRIVATE advapi32 bcrypt)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(GraphicsEngineLocalIpc PRIVATE rt)
endif()
graphicsengine_assert_qt_core_only(GraphicsEngineLocalIpc)
install(FILES
    src/ipc/IpcChannel.h
    src/ipc/IpcTransportTypes.h
    src/ipc/MessageFramer.h
    src/ipc/RegionDescriptor.h
    src/ipc/SharedRegion.h
    "${CMAKE_CURRENT_BINARY_DIR}/ipc/GraphicsEngineLocalIpcExport.h"
    DESTINATION "include/GraphicsEngine/ipc" COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL)
install(TARGETS GraphicsEngineLocalIpc EXPORT GraphicsEngineLocalIpcTargets
    ARCHIVE DESTINATION lib COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL
    LIBRARY DESTINATION lib COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL
    RUNTIME DESTINATION bin COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL)
install(EXPORT GraphicsEngineLocalIpcTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineLocalIpc COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL)
configure_package_config_file(cmake/GraphicsEngineLocalIpcConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineLocalIpcConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineLocalIpc)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineLocalIpcConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineLocalIpcConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineLocalIpcConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineLocalIpc COMPONENT LocalIpcSDK EXCLUDE_FROM_ALL)

include(cmake/GraphicsEngineBackend.cmake)

graphicsengine_add_frame_plane(GraphicsEngine::LocalIpc)

if(GRAPHICSENGINE_BUILD_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    qt_add_executable(IpcChannelTestChild
        tests/ipc/IpcChannelTestChild.cpp
        tests/ipc/IpcTestSupport.h
    )
    set_target_properties(IpcChannelTestChild PROPERTIES
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_include_directories(IpcChannelTestChild PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(IpcChannelTestChild PRIVATE GraphicsEngine::LocalIpc)
    target_compile_features(IpcChannelTestChild PRIVATE cxx_std_17)
    graphicsengine_assert_qt_core_only(IpcChannelTestChild)

    qt_add_executable(IpcChannelTests
        tests/ipc/IpcChannelTests.cpp
        tests/ipc/IpcTestSupport.h
    )
    add_dependencies(IpcChannelTests IpcChannelTestChild)
    target_compile_definitions(IpcChannelTests PRIVATE
        IPC_CHANNEL_TEST_CHILD_PATH="$<TARGET_FILE:IpcChannelTestChild>"
    )
    target_include_directories(IpcChannelTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(IpcChannelTests PRIVATE GraphicsEngine::LocalIpc Qt6::Test)
    target_compile_features(IpcChannelTests PRIVATE cxx_std_17)
    set(_graphicsengine_ipc_qtest_report_dir "${CMAKE_BINARY_DIR}/Testing/QtTest")
    file(MAKE_DIRECTORY "${_graphicsengine_ipc_qtest_report_dir}")
    add_test(NAME IpcChannelTests
        COMMAND IpcChannelTests
            -v1 -o "${_graphicsengine_ipc_qtest_report_dir}/IpcChannelTests.txt,txt" -o -,txt)

    qt_add_executable(GraphicsEngineSharedBrokerTests
        tests/GraphicsSharedBrokerTests.cpp
    )
    set_target_properties(GraphicsEngineSharedBrokerTests PROPERTIES
        AUTOMOC ON
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_include_directories(GraphicsEngineSharedBrokerTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineSharedBrokerTests
        PRIVATE GraphicsEngine::Engine GraphicsEngine::LocalIpc Qt6::Test Threads::Threads
    )
    target_compile_features(GraphicsEngineSharedBrokerTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineSharedBrokerTests
        COMMAND GraphicsEngineSharedBrokerTests
            -v1 -o "${_graphicsengine_ipc_qtest_report_dir}/GraphicsEngineSharedBrokerTests.txt,txt" -o -,txt)

    add_executable(GraphicsPeerProcessTestHelper
        tests/GraphicsPeerProcessTestHelper.cpp
    )
    set_target_properties(GraphicsPeerProcessTestHelper PROPERTIES
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_compile_features(GraphicsPeerProcessTestHelper PRIVATE cxx_std_17)
    graphicsengine_assert_no_qt_or_vtk(GraphicsPeerProcessTestHelper)

    add_executable(GraphicsFramePlaneTestPeer
        tests/GraphicsFramePlaneTestPeer.cpp
        tests/FramePlaneTestSupport.h
        tests/FramePlaneProcessResources.h
    )
    set_target_properties(GraphicsFramePlaneTestPeer PROPERTIES
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_include_directories(GraphicsFramePlaneTestPeer PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(GraphicsFramePlaneTestPeer PRIVATE GraphicsEngine::FramePlane Threads::Threads)
    target_compile_features(GraphicsFramePlaneTestPeer PRIVATE cxx_std_17)

    qt_add_executable(GraphicsEngineFramePlaneTests
        tests/GraphicsFramePlaneTests.cpp
        tests/FramePlaneTestSupport.h
    )
    set_target_properties(GraphicsEngineFramePlaneTests PROPERTIES
        AUTOMOC ON
        AUTORCC OFF
        AUTOUIC OFF
    )
    add_dependencies(GraphicsEngineFramePlaneTests GraphicsPeerProcessTestHelper GraphicsFramePlaneTestPeer)
    target_compile_definitions(GraphicsEngineFramePlaneTests PRIVATE
        GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
        GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH="$<TARGET_FILE:GraphicsPeerProcessTestHelper>"
        GRAPHICS_FRAMEPLANE_TEST_PEER_PATH="$<TARGET_FILE:GraphicsFramePlaneTestPeer>"
    )
    target_include_directories(GraphicsEngineFramePlaneTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(GraphicsEngineFramePlaneTests
        PRIVATE GraphicsEngine::FramePlane Qt6::Test Threads::Threads
    )
    target_compile_features(GraphicsEngineFramePlaneTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineFramePlaneTests
        COMMAND GraphicsEngineFramePlaneTests
            -v1 -o "${_graphicsengine_ipc_qtest_report_dir}/GraphicsEngineFramePlaneTests.txt,txt" -o -,txt)

    # Compile frame-plane and backend implementations into the test executable so
    # operator new interposition sees their allocations on Windows and macOS.
    # LocalIpc remains linked: its duplex pump has a separate no-allocation contract.
    qt_add_executable(GraphicsEngineFramePlaneZeroAllocTests
        tests/GraphicsFramePlaneTests.cpp
        tests/FramePlaneTestSupport.h
        src/frameplane/GraphicsFramePlaneHost.cpp
        src/frameplane/GraphicsFramePlanePeer.cpp
        src/frameplane/GraphicsFramePlaneProtocol.cpp
        src/frameplane/GraphicsFramePlaneTypes.cpp
        src/frameplane/GraphicsPeerProcess.cpp
        src/backend/GraphicsEngine.cpp
        src/backend/GraphicsMemoryBudget.cpp
        src/backend/GraphicsSharedAllocation.cpp
        src/backend/GraphicsSharedBroker.cpp
    )
    target_compile_definitions(GraphicsEngineFramePlaneZeroAllocTests PRIVATE
        GRAPHICSENGINEFRAMEPLANE_STATIC_DEFINE GRAPHICSENGINEBACKEND_STATIC_DEFINE
        GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
        GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH="$<TARGET_FILE:GraphicsPeerProcessTestHelper>"
        GRAPHICS_FRAMEPLANE_TEST_PEER_PATH="$<TARGET_FILE:GraphicsFramePlaneTestPeer>"
    )
    target_include_directories(GraphicsEngineFramePlaneZeroAllocTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_BINARY_DIR}/backend ${CMAKE_CURRENT_BINARY_DIR}/frameplane)
    target_link_libraries(GraphicsEngineFramePlaneZeroAllocTests PRIVATE
        GraphicsEngine::Contracts GraphicsEngine::LocalIpc GraphicsEngine::FrameWire Qt6::Test Threads::Threads)
    if(WIN32)
        target_compile_definitions(GraphicsEngineFramePlaneZeroAllocTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(GraphicsEngineFramePlaneZeroAllocTests PRIVATE bcrypt)
    endif()
    target_compile_features(GraphicsEngineFramePlaneZeroAllocTests PRIVATE cxx_std_17)
    add_dependencies(GraphicsEngineFramePlaneZeroAllocTests GraphicsPeerProcessTestHelper GraphicsFramePlaneTestPeer)
    add_test(NAME GraphicsEngineFramePlaneZeroAllocTests
        COMMAND GraphicsEngineFramePlaneZeroAllocTests -v1
            -o "${_graphicsengine_ipc_qtest_report_dir}/GraphicsEngineFramePlaneZeroAllocTests.txt,txt" -o -,txt)

    qt_add_executable(GraphicsEngineFramePlaneProcessTests
        tests/GraphicsFramePlaneProcessTests.cpp
        tests/FramePlaneProtocolDriver.h
        tests/FramePlaneTestSupport.h
        tests/FramePlaneProcessResources.h
    )
    set_target_properties(GraphicsEngineFramePlaneProcessTests PROPERTIES AUTOMOC ON AUTORCC OFF AUTOUIC OFF)
    add_dependencies(GraphicsEngineFramePlaneProcessTests GraphicsFramePlaneTestPeer)
    target_compile_definitions(GraphicsEngineFramePlaneProcessTests PRIVATE
        GRAPHICS_FRAMEPLANE_TEST_PEER_PATH="$<TARGET_FILE:GraphicsFramePlaneTestPeer>")
    if(PROJECT_IS_TOP_LEVEL)
        target_compile_definitions(GraphicsEngineFramePlaneProcessTests PRIVATE GRAPHICSENGINE_STANDALONE_LARGE_FRAME_TEST)
    endif()
    target_include_directories(GraphicsEngineFramePlaneProcessTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(GraphicsEngineFramePlaneProcessTests PRIVATE GraphicsEngine::FramePlane Qt6::Test Threads::Threads)
    target_compile_features(GraphicsEngineFramePlaneProcessTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineFramePlaneProcessTests COMMAND GraphicsEngineFramePlaneProcessTests -v1 -o "${_graphicsengine_ipc_qtest_report_dir}/GraphicsEngineFramePlaneProcessTests.txt,txt" -o -,txt)

    # The backend, IPC, and FramePlane tests load Qt Core through GraphicsEngine::LocalIpc; resolve the configured Qt and
    # GraphicsEngine runtimes before any other copy on PATH.
    set_tests_properties(
        GraphicsFrameSliceTests GraphicsEngineBackendTests GraphicsEngineBackendZeroAllocTests IpcChannelTests
        GraphicsEngineSharedBrokerTests GraphicsEngineFramePlaneTests GraphicsEngineFramePlaneZeroAllocTests GraphicsEngineFramePlaneProcessTests
        PROPERTIES
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::LocalIpc>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::Engine>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::FramePlane>"
    )
endif()

endif() # Qt transport is not a Workbench dependency.

include(tests/bench/BenchTargets.cmake)

if(NOT GRAPHICSENGINE_BUILD_RENDERER)
    message(STATUS "[GraphicsEngine] Renderer target disabled; configuring GraphicsEngine::Contracts, GraphicsEngine::Engine, and GraphicsEngine::LocalIpc only.")
    return()
endif()

include(cmake/GraphicsEnginePresentation.cmake)
graphicsengine_add_presentation(MODULE)

find_package(Qt6 6.4 REQUIRED COMPONENTS Gui)

add_library(GraphicsEngineAnalysisCore STATIC
    src/engine/analysis/AnalysisComparison.cpp
    src/engine/analysis/AnalysisComparison.h
    src/engine/analysis/AnalysisResultFactory.cpp
    src/engine/analysis/AnalysisResultFactory.h
    src/engine/analysis/AnalysisResult.h
    src/engine/analysis/AnalysisResultStore.cpp
    src/engine/analysis/AnalysisResultStore.h
    src/engine/analysis/AnalysisTypes.h
    src/engine/analysis/RoiRepository.h
    src/engine/analysis/HistogramBinPlanner.cpp
    src/engine/analysis/HistogramBinPlanner.h
    src/engine/analysis/MeasurementSnapshot.cpp
    src/engine/analysis/MeasurementSnapshot.h
)
add_library(GraphicsEngine::AnalysisCore ALIAS GraphicsEngineAnalysisCore)
# This static archive is linked into the shared GraphicsEngine library.
# ELF shared objects reject non-PIC archives (R_X86_64_PC32). Limited to
# the shared Linux build so Windows and macOS flags stay as they were.
if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE)
    set_target_properties(GraphicsEngineAnalysisCore PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
target_compile_features(GraphicsEngineAnalysisCore PUBLIC cxx_std_17)
target_include_directories(GraphicsEngineAnalysisCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(GraphicsEngineAnalysisCore
    PUBLIC GraphicsEngine::Contracts Qt6::Gui
    PRIVATE GraphicsEngine::Cpu)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Xml Concurrent OpenGL OpenGLWidgets)

if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "AppleClang")
    # Apple Clang has no bundled OpenMP runtime, so point FindOpenMP at a
    # Homebrew libomp. Each hint that the caller passed or a previous configure
    # cached is kept; only a missing or NOTFOUND hint is filled in (FORCE
    # replaces a NOTFOUND left by a failed detection).
    foreach(_graphicsengine_omp_prefix IN ITEMS /opt/homebrew/opt/libomp /usr/local/opt/libomp)
        if(EXISTS "${_graphicsengine_omp_prefix}/include/omp.h"
            AND EXISTS "${_graphicsengine_omp_prefix}/lib/libomp.dylib")
            if(NOT OpenMP_CXX_FLAGS)
                set(OpenMP_CXX_FLAGS "-Xpreprocessor -fopenmp -I${_graphicsengine_omp_prefix}/include" CACHE STRING "" FORCE)
            endif()
            if(NOT OpenMP_CXX_LIB_NAMES)
                set(OpenMP_CXX_LIB_NAMES "libomp" CACHE STRING "" FORCE)
            endif()
            if(NOT OpenMP_libomp_LIBRARY AND OpenMP_CXX_LIB_NAMES STREQUAL "libomp")
                set(OpenMP_libomp_LIBRARY "${_graphicsengine_omp_prefix}/lib/libomp.dylib" CACHE FILEPATH "" FORCE)
            endif()
            break()
        endif()
    endforeach()
endif()
find_package(OpenMP REQUIRED COMPONENTS CXX)
include(cmake/GraphicsEngineRangeGeometry.cmake)

find_package(VTK REQUIRED COMPONENTS
    CommonCore
    CommonDataModel
    FiltersCore
    IOGeometry
    IOImage
    IOPLY
    IOXML
    InteractionStyle
    RenderingCore
    RenderingOpenGL2
    RenderingAnnotation
    RenderingContextOpenGL2
    GUISupportQt
)
include(cmake/GraphicsEngineMeshProjection.cmake)

if(GRAPHICSENGINE_BUILD_SHARED)
    set(GRAPHICSENGINE_LIBRARY_TYPE SHARED)
else()
    set(GRAPHICSENGINE_LIBRARY_TYPE STATIC)
endif()

qt_add_library(GraphicsViewer ${GRAPHICSENGINE_LIBRARY_TYPE}
    src/engine/GraphicsViewer.cpp
    src/engine/GraphicsViewerAttachDrag.cpp
    src/engine/GraphicsViewer.h
    src/engine/GraphicsDiagnostics.h
    src/engine/GraphicsDiagnosticBuffers.h
    src/engine/GraphicsFileDialog.cpp
    src/engine/GraphicsFileDialog.h
    src/engine/GraphicsImage.h
    src/engine/GraphicsImageWriter.h
    src/engine/GraphicsImageQtAdapter.cpp
    src/engine/GraphicsImageQtAdapter.h
    src/engine/GraphicsFrame.h
    src/engine/GraphicsFrameAdapter.h
    src/engine/GraphicsPresentation.h
    src/engine/GraphicsPresentationConfig.h
    src/engine/GraphicsViewerTypes.h
    src/graphics/PresentationPaintCounters.h
    src/engine/presentation/PresentationScheduler.cpp
    src/engine/presentation/PresentationScheduler.h
    src/engine/presentation/PresentationByteLedger.cpp
    src/engine/presentation/PresentationByteLedger.h
    src/engine/GraphicsSceneTypes.h
    src/engine/VtkOutputRouting.cpp
    src/engine/VtkOutputRouting.h
    src/engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.cpp
    src/engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h
    src/engine/io/GraphicsSceneFileLoader.cpp
    src/engine/io/GraphicsSceneFileLoader.h
    src/engine/io/GraphicsSceneFileIO.cpp
    src/engine/io/GraphicsSceneFileIO.h
    src/engine/io/GraphicsSaveFormatPlan.cpp
    src/engine/io/GraphicsSaveFormatPlan.h
    src/engine/io/GraphicsSaveCoordinator.cpp
    src/engine/io/GraphicsSaveCoordinator.h
    src/engine/io/GraphicsSaveSnapshot.cpp
    src/engine/io/GraphicsSaveSnapshot.h
    src/engine/io/GraphicsLoadFormatPlan.cpp
    src/engine/io/GraphicsLoadFormatPlan.h
    src/engine/io/VtkPolyDataGeometry.cpp
    src/engine/io/VtkPolyDataGeometry.h
    src/engine/io/GraphicsImageFileWriter.cpp
    src/engine/io/GraphicsImageFileWriter.h
    src/engine/io/GraphicsSaveProfiler.cpp
    src/engine/io/GraphicsSaveProfiler.h
    src/engine/backends/ImageViewBackend.cpp
    src/engine/backends/ImageViewBackend.h
    src/engine/backends/ImageHoverSampler.cpp
    src/engine/backends/ImageHoverSampler.h
    src/engine/backends/NativeImageConversion.cpp
    src/engine/GraphicsImagePreview.cpp
    src/engine/backends/NativeImageConversion.h
    src/engine/backends/NativePixelDecoding.h
    src/engine/backends/NativeTileScheduler.cpp
    src/engine/backends/NativeTileScheduler.h
    src/engine/backends/MultiSourceImageBackend.cpp
    src/engine/backends/MultiSourceImageBackend.h
    src/engine/backends/ImageBufferPair.h
    src/graphics/data/GraphicsFiniteRange.h
    src/graphics/vtk/VtkScalarColorMapping.h
    src/graphics/vtk/VtkCellStorage.h
    src/engine/backends/ImageDisplayPlan.cpp
    src/engine/backends/ImageDisplayPlan.h
    src/engine/backends/ImageDisplayTransform.cpp
    src/engine/backends/ImageDisplayTransform.h
    src/engine/range/RangeFrameImageConverter.cpp
    src/engine/range/RangeFrameImageConverter.h
    src/engine/range/RangeFrameGeometryBuilder.cpp
    src/engine/range/RangeFrameGeometryBuilder.h
    src/engine/range/GeometryRangeBuilder.cpp
    src/engine/range/GeometryRangeBuilder.h
    src/engine/backends/VtkViewBackend.cpp
    src/engine/backends/VtkViewBackend.h
    src/engine/io/GraphicsInputFileLoader.cpp
    src/engine/io/GraphicsFileSaveResult.h
    src/engine/io/GraphicsFileIOUtilities.h
    src/engine/io/GraphicsFileIOUtilities.cpp
    src/engine/io/GraphicsInputFileLoader.h
    src/engine/analysis/AnalysisCalculator.cpp
    src/engine/analysis/AnalysisCalculator.h
    src/engine/analysis/AnalysisSourceResolver.cpp
    src/engine/analysis/AnalysisSourceResolver.h
    src/engine/analysis/AnalysisResultFactory.h
    src/engine/analysis/AnalysisPanelManager.cpp
    src/engine/analysis/AnalysisPanelManager.h
    src/engine/analysis/AnalysisResult.h
    src/engine/analysis/AnalysisResultStore.h
    src/engine/analysis/AnalysisTypes.h
    src/engine/analysis/MeasurementSnapshot.h
    src/graphics/data/GraphicsData.h
    src/graphics/data/GraphicsRangeFrameWriter.h
    src/graphics/data/MeasurementField.h
    src/graphics/data/GraphicsRainbowRange.h
    src/graphics/data/GraphicsRenderOptions.h
    src/graphics/data/GraphicsViewportState.h
    src/graphics/plot/PlotInteractionState.h
    src/graphics/vtk/VtkViewWidget.cpp
    src/graphics/vtk/VtkViewWidget.h
    src/graphics/vtk/ScreenProjection.h
    src/graphics/vtk/ScreenProjectedInteractorStyle.h
    src/graphics/vtk/pointcloud/PointCloudRenderPath.cpp
    src/graphics/vtk/pointcloud/PointCloudRenderPath.h
    src/graphics/vtk/surface/RangeSurfaceGeometry.cpp
    src/graphics/vtk/surface/RangeSurfaceGeometry.h
    src/graphics/vtk/surface/SurfaceRenderPath.cpp
    src/graphics/vtk/surface/SurfaceRenderPath.h
)

add_library(GraphicsEngine::Viewer ALIAS GraphicsViewer)
if(GRAPHICSENGINE_BUILD_SHARED)
    # Presentation objects are part of this library, not imports from another DLL.
    target_compile_definitions(GraphicsViewer PRIVATE GraphicsEnginePresentation_EXPORTS)
endif()

include(GenerateExportHeader)
generate_export_header(GraphicsViewer
    BASE_NAME GraphicsEngine
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineExport.h")
target_sources(GraphicsViewer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineExport.h")

target_compile_features(GraphicsViewer PUBLIC cxx_std_17)

if(WIN32)
    target_compile_definitions(GraphicsViewer PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(GRAPHICSENGINE_BUILD_SHARED)
        set_target_properties(GraphicsViewer PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    endif()
endif()

set(GRAPHICSENGINE_TIFF_ROOT "" CACHE PATH
    "Root directory of the required libtiff installation.")
if(GRAPHICSENGINE_TIFF_ROOT)
    list(PREPEND CMAKE_PREFIX_PATH "${GRAPHICSENGINE_TIFF_ROOT}")
endif()

find_package(TIFF QUIET)
set(graphicsengine_tiff_fetched OFF)
if(NOT TARGET TIFF::TIFF)
    include(FetchContent)

    set(tiff-tools OFF CACHE BOOL "Build libtiff command-line tools." FORCE)
    set(tiff-tests OFF CACHE BOOL "Build libtiff tests." FORCE)
    set(tiff-contrib OFF CACHE BOOL "Build libtiff contributed utilities." FORCE)
    set(tiff-docs OFF CACHE BOOL "Build libtiff documentation." FORCE)
    # GraphicsEngine links only the C library (TIFF::TIFF); the C++ stream wrapper (tiffxx) is unused,
    # and its Windows resource compile fails without the TIFFLIB_*_VERSION macros.
    set(tiff-cxx OFF CACHE BOOL "Build the libtiff C++ stream wrapper." FORCE)
    FetchContent_Declare(libtiff
        GIT_REPOSITORY https://gitlab.com/libtiff/libtiff.git
        GIT_TAG v4.7.1
        GIT_SHALLOW TRUE
    )
    # As a subproject, libtiff leaves BUILD_SHARED_LIBS unset and builds a
    # static library. That archive is linked into shared GraphicsEngine, so
    # its objects (and any static libraries created with it) need PIC. The
    # caller's setting is restored so later GraphicsEngine targets are unchanged.
    set(graphicsengine_pic_was_defined FALSE)
    if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE)
        if(DEFINED CMAKE_POSITION_INDEPENDENT_CODE)
            set(graphicsengine_pic_was_defined TRUE)
            set(graphicsengine_pic_saved "${CMAKE_POSITION_INDEPENDENT_CODE}")
        endif()
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    endif()
    FetchContent_MakeAvailable(libtiff)
    if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE)
        if(graphicsengine_pic_was_defined)
            set(CMAKE_POSITION_INDEPENDENT_CODE "${graphicsengine_pic_saved}")
        else()
            unset(CMAKE_POSITION_INDEPENDENT_CODE)
        endif()
        unset(graphicsengine_pic_saved)
    endif()
    unset(graphicsengine_pic_was_defined)

    if(TARGET tiff AND NOT TARGET TIFF::TIFF)
        add_library(TIFF::TIFF ALIAS tiff)
        set(graphicsengine_tiff_fetched ON)
    endif()
    if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE AND TARGET tiff)
        set_target_properties(tiff PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()
endif()

if(NOT TARGET TIFF::TIFF)
    message(FATAL_ERROR
        "[GraphicsEngine] libtiff was not provided a usable TIFF::TIFF target, "
        "and the official source build did not create one.")
endif()
if(graphicsengine_tiff_fetched)
    set(GRAPHICSENGINE_TIFF_LINKS TRUE)
else()
    set(CMAKE_REQUIRED_LIBRARIES TIFF::TIFF)
    if(TIFF_INCLUDE_DIRS)
        set(CMAKE_REQUIRED_INCLUDES ${TIFF_INCLUDE_DIRS})
    elseif(TIFF_INCLUDE_DIR)
        set(CMAKE_REQUIRED_INCLUDES ${TIFF_INCLUDE_DIR})
    endif()
    check_cxx_source_compiles("
        #include <tiffio.h>
        int main()
        {
            TIFF* tiff = TIFFOpen(\"__graphicsengine_tiff_probe_missing__.tiff\", \"r\");
            if (tiff != nullptr)
            {
                TIFFClose(tiff);
            }
            return 0;
        }
    " GRAPHICSENGINE_TIFF_LINKS)
    unset(CMAKE_REQUIRED_LIBRARIES)
    unset(CMAKE_REQUIRED_INCLUDES)
endif()

if(NOT GRAPHICSENGINE_TIFF_LINKS)
    message(FATAL_ERROR
        "[GraphicsEngine] libtiff was found but could not be compiled and linked. "
        "Provide a compatible TIFF installation through GRAPHICSENGINE_TIFF_ROOT or CMAKE_PREFIX_PATH.")
endif()

target_compile_definitions(GraphicsViewer PRIVATE GRAPHICSENGINE_HAS_TIFF=1)
target_link_libraries(GraphicsViewer PRIVATE TIFF::TIFF)
message(STATUS "TIFF image loading enabled")

target_include_directories(GraphicsViewer
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>
)

target_link_libraries(GraphicsViewer
    PUBLIC
        GraphicsEngine::Contracts
        GraphicsEngine::AnalysisCore
        GraphicsEngine::Presentation
        Qt6::Widgets
    PRIVATE
        GraphicsEngine::Cpu # AnalysisCalculator.cpp consumes the native histogram API.
        GraphicsEngine::RangeGeometry
        GraphicsEngine::MeshProjection
        Threads::Threads
        Qt6::Concurrent
        ${GRAPHICSENGINE_NO_AS_NEEDED}
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        ${GRAPHICSENGINE_AS_NEEDED}
        VTK::CommonCore
        VTK::CommonDataModel
        VTK::FiltersCore
        VTK::IOGeometry
        VTK::IOImage
        VTK::IOPLY
        VTK::IOXML
        VTK::InteractionStyle
        VTK::RenderingCore
        VTK::RenderingOpenGL2
        VTK::RenderingAnnotation
        VTK::RenderingContextOpenGL2
        VTK::GUISupportQt
)

target_link_libraries(GraphicsViewer PRIVATE OpenMP::OpenMP_CXX)

if(TARGET VTK::GUISupportQt)
    vtk_module_autoinit(
        TARGETS GraphicsViewer
        MODULES
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::FiltersCore
            VTK::IOGeometry
            VTK::IOImage
            VTK::IOPLY
            VTK::IOXML
            VTK::InteractionStyle
            VTK::RenderingCore
            VTK::RenderingOpenGL2
            VTK::RenderingAnnotation
            VTK::RenderingContextOpenGL2
            VTK::GUISupportQt
    )
endif()

if(UNIX AND NOT APPLE)
    # Force DT_RPATH instead of DT_RUNPATH by placing disable-new-dtags at the very end of the link command.
    target_link_options(GraphicsViewer PRIVATE "-Wl,--disable-new-dtags")
endif()

if(GRAPHICSENGINE_BUILD_TESTS)
    enable_testing()
    # The scheduler's test-only lock observer and the viewer's projection test
    # hooks are compiled into the library and the owning test targets only.
    # PRIVATE keeps them out of production consumers; the class layout is macro-independent.
    target_compile_definitions(GraphicsViewer PRIVATE GRAPHICSENGINE_TESTING)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)

    function(graphicsengine_set_test_runtime test_name)
        set(test_environment "QT_QPA_PLATFORM=offscreen")
        # Qt's Windows offscreen plugin does not discover system fonts itself.
        # Preserve an explicit font directory present at configure time.
        if(WIN32 AND NOT DEFINED ENV{QT_QPA_FONTDIR} AND IS_DIRECTORY "$ENV{WINDIR}/Fonts")
            file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" test_font_directory)
            list(APPEND test_environment "QT_QPA_FONTDIR=${test_font_directory}")
        endif()
        set_tests_properties(${test_name}
            PROPERTIES
                ENVIRONMENT "${test_environment}"
                ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>"
        )
    endfunction()

    function(graphicsengine_add_qtest name)
        set(report_dir "${CMAKE_BINARY_DIR}/Testing/QtTest")
        file(MAKE_DIRECTORY "${report_dir}")
        add_test(NAME "${name}" COMMAND "${name}"
            -v1 -o "${report_dir}/${name}.txt,txt" -o -,txt)
    endfunction()

    qt_add_executable(GraphicsEngineImageValidationTests
        tests/GraphicsImageValidationTests.cpp
    )
    target_include_directories(GraphicsEngineImageValidationTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineImageValidationTests PRIVATE Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageValidationTests)

    qt_add_executable(GraphicsEngineImageWriterTests
        tests/GraphicsImageWriterTests.cpp
    )
    target_include_directories(GraphicsEngineImageWriterTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineImageWriterTests PRIVATE Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageWriterTests)

    qt_add_executable(GraphicsEngineRangeFrameWriterTests
        tests/GraphicsRangeFrameWriterTests.cpp
    )
    target_include_directories(GraphicsEngineRangeFrameWriterTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(GraphicsEngineRangeFrameWriterTests PRIVATE GOLDEN_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/writer-frames.gfd")
    target_link_libraries(GraphicsEngineRangeFrameWriterTests PRIVATE GraphicsEngine::Viewer Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineRangeFrameWriterTests)

    qt_add_executable(GraphicsEngineImageQtAdapterTests
        tests/GraphicsImageQtAdapterTests.cpp
    )
    target_include_directories(GraphicsEngineImageQtAdapterTests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineImageQtAdapterTests
        PRIVATE GraphicsEngine::Viewer Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineImageQtAdapterTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageValidationTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageWriterTests)
    graphicsengine_set_test_runtime(GraphicsEngineRangeFrameWriterTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageQtAdapterTests)

    qt_add_executable(GraphicsEngineImageFileWriterTests
        tests/GraphicsImageFileWriterTests.cpp
    )
    target_include_directories(GraphicsEngineImageFileWriterTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineImageFileWriterTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineImageFileWriterTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageFileWriterTests)

    qt_add_executable(GraphicsEngineGeometryPreviewTests
        tests/GraphicsGeometryPreviewTests.cpp
    )
    target_include_directories(GraphicsEngineGeometryPreviewTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineGeometryPreviewTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
            VTK::CommonCore
            VTK::CommonDataModel
    )
    graphicsengine_add_qtest(GraphicsEngineGeometryPreviewTests)
    graphicsengine_set_test_runtime(GraphicsEngineGeometryPreviewTests)

    qt_add_executable(GraphicsEngineFrameRoutingTests
        tests/GraphicsEngineFrameRoutingTests.cpp
    )
    target_include_directories(GraphicsEngineFrameRoutingTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(GraphicsEngineFrameRoutingTests PRIVATE GRAPHICSENGINE_TESTING)
    target_link_libraries(
        GraphicsEngineFrameRoutingTests
        PRIVATE
            GraphicsEngine::Viewer
            GraphicsEngine::Engine
            Qt6::Test
            Qt6::Concurrent
            Qt6::OpenGLWidgets
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::GUISupportQt
    )
    graphicsengine_add_qtest(GraphicsEngineFrameRoutingTests)
    graphicsengine_set_test_runtime(GraphicsEngineFrameRoutingTests)

    qt_add_executable(GraphicsEnginePresentationSchedulerTests
        tests/PresentationSchedulerTests.cpp
    )
    target_include_directories(GraphicsEnginePresentationSchedulerTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(GraphicsEnginePresentationSchedulerTests PRIVATE GRAPHICSENGINE_TESTING)
    target_link_libraries(
        GraphicsEnginePresentationSchedulerTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEnginePresentationSchedulerTests)
    graphicsengine_set_test_runtime(GraphicsEnginePresentationSchedulerTests)

    qt_add_executable(GraphicsEngineSceneFileLoaderTests
        tests/GraphicsSceneFileLoaderTests.cpp
    )
    target_include_directories(GraphicsEngineSceneFileLoaderTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSceneFileLoaderTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::IOXML
    )
    graphicsengine_add_qtest(GraphicsEngineSceneFileLoaderTests)
    graphicsengine_set_test_runtime(GraphicsEngineSceneFileLoaderTests)

    qt_add_executable(GraphicsEngineSaveFormatPlanTests
        tests/GraphicsSaveFormatPlanTests.cpp
    )
    target_include_directories(GraphicsEngineSaveFormatPlanTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSaveFormatPlanTests
        PRIVATE
            GraphicsEngine::Viewer
            GraphicsEngine::Engine
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineSaveFormatPlanTests)
    graphicsengine_set_test_runtime(GraphicsEngineSaveFormatPlanTests)

    qt_add_executable(GraphicsEngineSaveCoordinatorTests
        tests/GraphicsSaveCoordinatorTests.cpp
    )
    target_include_directories(GraphicsEngineSaveCoordinatorTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSaveCoordinatorTests
        PRIVATE
            GraphicsEngine::Viewer
            GraphicsEngine::Engine
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineSaveCoordinatorTests)
    graphicsengine_set_test_runtime(GraphicsEngineSaveCoordinatorTests)

    qt_add_executable(GraphicsEngineImageViewBackendRoiTests
        tests/ImageViewBackendRoiTests.cpp
    )
    # Keep QtTest diagnostics on stdout when the test runs under Windows CTest.
    set_target_properties(GraphicsEngineImageViewBackendRoiTests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(GraphicsEngineImageViewBackendRoiTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineImageViewBackendRoiTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineImageViewBackendRoiTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageViewBackendRoiTests)

    qt_add_executable(GraphicsEngineImageOverlayScrollBarControllerTests
        tests/ImageOverlayScrollBarControllerTests.cpp
    )
    set_target_properties(GraphicsEngineImageOverlayScrollBarControllerTests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(GraphicsEngineImageOverlayScrollBarControllerTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineImageOverlayScrollBarControllerTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineImageOverlayScrollBarControllerTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageOverlayScrollBarControllerTests)

    qt_add_executable(GraphicsEngineImageDisplayPlanTests tests/ImageDisplayPlanTests.cpp)
    set_target_properties(GraphicsEngineImageDisplayPlanTests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(GraphicsEngineImageDisplayPlanTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEngineImageDisplayPlanTests PRIVATE GraphicsEngine::Viewer Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageDisplayPlanTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageDisplayPlanTests)

    qt_add_executable(GraphicsEngineRenderOptionsTests
        tests/GraphicsRenderOptionsTests.cpp
    )
    target_include_directories(GraphicsEngineRenderOptionsTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineRenderOptionsTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineRenderOptionsTests)
    graphicsengine_set_test_runtime(GraphicsEngineRenderOptionsTests)
    qt_add_executable(GraphicsEngineHistogramBinPlannerTests
        tests/HistogramBinPlannerTests.cpp
    )
    target_include_directories(GraphicsEngineHistogramBinPlannerTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineHistogramBinPlannerTests
        PRIVATE
            GraphicsEngine::Viewer
            GraphicsEngine::Cpu
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineHistogramBinPlannerTests)
    graphicsengine_set_test_runtime(GraphicsEngineHistogramBinPlannerTests)

    qt_add_executable(GraphicsEngineSettingsPanelTests
        tests/GraphicsSettingsPanelTests.cpp
    )
    target_include_directories(GraphicsEngineSettingsPanelTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSettingsPanelTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineSettingsPanelTests)
    graphicsengine_set_test_runtime(GraphicsEngineSettingsPanelTests)

    qt_add_executable(GraphicsEngineChromeStatusTests
        tests/GraphicsEngineChromeStatusTests.cpp
    )
    target_include_directories(GraphicsEngineChromeStatusTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineChromeStatusTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineChromeStatusTests)
    graphicsengine_set_test_runtime(GraphicsEngineChromeStatusTests)

    qt_add_executable(GraphicsEnginePlotViewWidgetTests
        tests/PlotViewWidgetTests.cpp
    )
    target_include_directories(GraphicsEnginePlotViewWidgetTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEnginePlotViewWidgetTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEnginePlotViewWidgetTests)
    graphicsengine_set_test_runtime(GraphicsEnginePlotViewWidgetTests)

    qt_add_executable(GraphicsEngineVtkViewWidgetTests
        tests/VtkViewWidgetTests.cpp
    )
    target_include_directories(GraphicsEngineVtkViewWidgetTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineVtkViewWidgetTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
            VTK::CommonCore
            VTK::RenderingCore
            VTK::GUISupportQt
            VTK::InteractionStyle
    )
    graphicsengine_add_qtest(GraphicsEngineVtkViewWidgetTests)
    graphicsengine_set_test_runtime(GraphicsEngineVtkViewWidgetTests)

    qt_add_executable(GraphicsEngineSurfaceRenderPathTests
        tests/SurfaceRenderPathTests.cpp
        # Keep scalar vector allocations in this executable for deterministic
        # replacement-new fault injection, including Windows shared builds.
        src/graphics/vtk/surface/SurfaceRenderPath.cpp
    )
    target_include_directories(GraphicsEngineSurfaceRenderPathTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSurfaceRenderPathTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::RenderingCore
            VTK::RenderingOpenGL2
    )
    graphicsengine_add_qtest(GraphicsEngineSurfaceRenderPathTests)
    graphicsengine_set_test_runtime(GraphicsEngineSurfaceRenderPathTests)

    qt_add_executable(GraphicsEngineAnalysisIdentityTests
        tests/AnalysisIdentityTests.cpp
    )
    target_include_directories(GraphicsEngineAnalysisIdentityTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineAnalysisIdentityTests PRIVATE Qt6::Test Qt6::Gui)
    graphicsengine_add_qtest(GraphicsEngineAnalysisIdentityTests)
    graphicsengine_set_test_runtime(GraphicsEngineAnalysisIdentityTests)

    qt_add_executable(GraphicsEngineAnalysisPanelManagerTests
        tests/AnalysisPanelManagerTests.cpp
    )
    target_include_directories(GraphicsEngineAnalysisPanelManagerTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineAnalysisPanelManagerTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineAnalysisPanelManagerTests)
    graphicsengine_set_test_runtime(GraphicsEngineAnalysisPanelManagerTests)

    qt_add_executable(GraphicsEngineAnalysisResultTests
        tests/AnalysisResultTests.cpp
    )
    target_include_directories(GraphicsEngineAnalysisResultTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineAnalysisResultTests
        PRIVATE
            GraphicsEngine::AnalysisCore
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineAnalysisResultTests)
    graphicsengine_set_test_runtime(GraphicsEngineAnalysisResultTests)

    qt_add_executable(GraphicsEngineSnapshotAnalysisTests
        tests/SnapshotAnalysisTests.cpp
    )
    target_include_directories(GraphicsEngineSnapshotAnalysisTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        GraphicsEngineSnapshotAnalysisTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineSnapshotAnalysisTests)
    graphicsengine_set_test_runtime(GraphicsEngineSnapshotAnalysisTests)

    qt_add_executable(GraphicsEngineAnalysisComparisonTests
        tests/AnalysisComparisonTests.cpp
    )
    target_link_libraries(
        GraphicsEngineAnalysisComparisonTests
        PRIVATE
            GraphicsEngine::AnalysisCore
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEngineAnalysisComparisonTests)
    graphicsengine_set_test_runtime(GraphicsEngineAnalysisComparisonTests)

    # Manual live-frame window. Not registered with ctest.
    qt_add_executable(GraphicsEngineLiveHarness
        tests/GraphicsEngineLiveHarness.cpp
        tests/LiveMeasurementScenario.cpp
        tests/LiveMeasurementScenario.h
    )
    target_link_libraries(GraphicsEngineLiveHarness PRIVATE GraphicsEngine::Viewer Qt6::Widgets OpenMP::OpenMP_CXX)
    # The embedding host may supply its design target before adding this module.
    # Standalone tests and harnesses keep the plain Qt presentation.
    if(TARGET Playground::UI)
        target_compile_definitions(GraphicsEngineLiveHarness PRIVATE GRAPHICSENGINE_LIVE_HARNESS_HAS_DESIGNSYSTEM=1)
        target_link_libraries(GraphicsEngineLiveHarness PRIVATE Playground::UI)
        # The #844 tab-button tests assert the shared DesignSystem icon pixmaps.
        target_compile_definitions(GraphicsEngineFrameRoutingTests PRIVATE GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM=1)
        target_link_libraries(GraphicsEngineFrameRoutingTests PRIVATE Playground::UI)
    endif()
endif()

# Private performance workloads (hardening plan, performance protocol). The
# target measures real engine paths from outside; product code has no probes.
# It is intentionally not registered with ctest.
if(GRAPHICSENGINE_BUILD_PERF_TESTS)
    get_property(_graphicsengine_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(NOT _graphicsengine_multi_config AND NOT CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo)$")
        message(WARNING "[GraphicsEngine] GraphicsEnginePerfTests results are only comparable in Release builds (CMAKE_BUILD_TYPE='${CMAKE_BUILD_TYPE}').")
    endif()
    find_package(Git QUIET)
    set(_graphicsengine_git_describe "unknown")
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" describe --tags --always --dirty
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            OUTPUT_VARIABLE _graphicsengine_git_describe
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
    endif()
    qt_add_executable(GraphicsEngineIngressPerfTests tests/perf/GraphicsEngineIngressPerfTests.cpp)
    target_include_directories(GraphicsEngineIngressPerfTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEngineIngressPerfTests PRIVATE GraphicsEngine::Viewer Qt6::Widgets OpenMP::OpenMP_CXX)
    target_compile_definitions(GraphicsEngineIngressPerfTests PRIVATE
        GRAPHICSENGINE_PERF_GIT_DESCRIBE="${_graphicsengine_git_describe}"
        GRAPHICSENGINE_PERF_BUILD_TYPE="$<CONFIG>")
    qt_add_executable(GraphicsEnginePerfTests tests/perf/GraphicsEnginePerfTests.cpp)
    qt_add_executable(GraphicsEnginePresentationPerfTests tests/perf/GraphicsEnginePresentationPerfTests.cpp)
    target_include_directories(GraphicsEnginePresentationPerfTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEnginePresentationPerfTests PRIVATE GraphicsEngine::Viewer
        Qt6::Widgets Qt6::OpenGLWidgets VTK::GUISupportQt VTK::RenderingOpenGL2 OpenMP::OpenMP_CXX)
    target_compile_definitions(GraphicsEnginePresentationPerfTests PRIVATE
        GRAPHICSENGINE_PERF_GIT_DESCRIBE="${_graphicsengine_git_describe}"
        GRAPHICSENGINE_PERF_BUILD_TYPE="$<CONFIG>")
    target_include_directories(GraphicsEnginePerfTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEnginePerfTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Widgets
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::RenderingCore
            OpenMP::OpenMP_CXX)
    target_compile_definitions(GraphicsEnginePerfTests
        PRIVATE
            GRAPHICSENGINE_PERF_GIT_DESCRIBE="${_graphicsengine_git_describe}"
            GRAPHICSENGINE_PERF_BUILD_TYPE="$<CONFIG>")
    if(WIN32)
        target_link_libraries(GraphicsEnginePerfTests PRIVATE psapi)
    else()
        # dladdr() locates the loaded OpenMP runtime for the report metadata.
        target_link_libraries(GraphicsEnginePerfTests PRIVATE ${CMAKE_DL_LIBS})
    endif()
endif()

if(GRAPHICSENGINE_BUILD_WORKBENCH)
    # The app is a consumer of GE and never a dependency of any GE target.
    enable_testing()
    add_subdirectory(workbench)
endif()
