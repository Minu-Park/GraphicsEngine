cmake_minimum_required(VERSION 3.21)

project(GraphicsEngine
    VERSION 1.0.0
    DESCRIPTION "Qt and RHI based graphics engine for generic 2D/3D range visualization."
    LANGUAGES C CXX
)

include(CheckCXXSourceCompiles)

option(GRAPHICSENGINE_BUILD_SHARED "Build GraphicsEngine as a shared runtime library." ON)
option(GRAPHICSENGINE_BUILD_TESTS "Build GraphicsEngine contract tests." OFF)
option(GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY
    "Register the RHI Viewer contract test (requires a working native desktop and GPU API)." OFF)
option(GRAPHICSENGINE_BUILD_PERF_TESTS "Build private performance workloads (Release recommended; includes a CTest smoke when tests are enabled)." OFF)
option(GRAPHICSENGINE_BUILD_RENDERER "Build the Qt Widgets/RHI GraphicsEngine target." ON)
option(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS "Enable the VTK file I/O add-on for GraphicsViewer." ON)
option(GRAPHICSENGINE_BUILD_WORKBENCH "Build the standalone GE development Workbench." OFF)
option(GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE "Build the Qt/VTK-free Workbench reference consumer." OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(UNIX AND NOT APPLE)
    # Force DT_RPATH instead of DT_RUNPATH to resolve transitive dependencies (e.g. VTK -> Qt)
    add_link_options("-Wl,--disable-new-dtags")
endif()

set(GRAPHICSENGINE_PROFILE "DEFAULT" CACHE STRING "GraphicsEngine dependency profile")
set_property(CACHE GRAPHICSENGINE_PROFILE PROPERTY STRINGS DEFAULT HEADLESS)
if(GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY AND
   (NOT GRAPHICSENGINE_BUILD_TESTS OR NOT GRAPHICSENGINE_BUILD_RENDERER
        OR NOT GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT"))
    message(FATAL_ERROR "The native Viewer display test needs tests and the renderer in the DEFAULT profile")
endif()
# Frame IPC has one implementation. Engine-only consumers may omit it.
set(_ge_native_frameplane_default OFF)
if(CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux|Darwin)$")
    set(_ge_native_frameplane_default ON)
endif()
option(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE "Build the Qt-free local process transport."
    ${_ge_native_frameplane_default})
unset(_ge_native_frameplane_default)
if(GRAPHICSENGINE_BUILD_PERF_TESTS AND NOT GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
    message(FATAL_ERROR "FramePlane performance tests require native FramePlane")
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

if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    if(GRAPHICSENGINE_BUILD_RENDERER OR GRAPHICSENGINE_BUILD_PERF_TESTS)
        message(FATAL_ERROR "HEADLESS requires renderer and performance tests OFF")
    endif()
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTORCC OFF)
    set(CMAKE_AUTOUIC OFF)
elseif(GRAPHICSENGINE_PROFILE STREQUAL "DEFAULT")
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
else()
    message(FATAL_ERROR "Unknown GRAPHICSENGINE_PROFILE: '${GRAPHICSENGINE_PROFILE}'")
endif()

# Every header of the frame types. A consumer includes GraphicsFrame.h, which reaches the others.
set(GRAPHICSENGINE_CONTRACT_HEADERS
    include/GraphicsEngine/GraphicsFrame.h
    include/GraphicsEngine/frame/GraphicsAddedSamples.h
    include/GraphicsEngine/frame/GraphicsAllocation.h
    include/GraphicsEngine/frame/GraphicsCaptureInfo.h
    include/GraphicsEngine/frame/GraphicsChannelReader.h
    include/GraphicsEngine/frame/GraphicsData.h
    include/GraphicsEngine/frame/GraphicsField.h
    include/GraphicsEngine/frame/GraphicsFieldReader.h
    include/GraphicsEngine/frame/GraphicsFormatRegistry.h
    include/GraphicsEngine/frame/GraphicsFrameAssembler.h
    include/GraphicsEngine/frame/GraphicsFrameBuilder.h
    include/GraphicsEngine/frame/GraphicsFrameContentPool.h
    include/GraphicsEngine/frame/GraphicsFrameContext.h
    include/GraphicsEngine/frame/GraphicsFrameTypes.h
    include/GraphicsEngine/frame/GraphicsImage.h
    include/GraphicsEngine/frame/GraphicsPixelFormat.h
    include/GraphicsEngine/frame/GraphicsImageSource.h
    include/GraphicsEngine/frame/GraphicsNumber.h
    include/GraphicsEngine/frame/GraphicsSampleChannels.h
    include/GraphicsEngine/frame/GraphicsSampleComponent.h
    include/GraphicsEngine/frame/GraphicsRasterCoverage.h
    include/GraphicsEngine/frame/GraphicsSampleLayout.h
    include/GraphicsEngine/frame/GraphicsSourceDescriptor.h
    include/GraphicsEngine/frame/GraphicsSourceFormat.h
    include/GraphicsEngine/frame/GraphicsSpan.h
    include/GraphicsEngine/frame/GraphicsStandardChannels.h
    include/GraphicsEngine/frame/GraphicsText.h
    include/GraphicsEngine/frame/GraphicsWriteLayout.h
    include/GraphicsEngine/frame/GraphicsWriteRegion.h
    include/GraphicsEngine/frame/MeasurementField.h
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

# Renderer-neutral sources must not include VTK/QVTK headers. The
# engine/backends 3D adapter is the seam that may name the concrete RHI
# renderer; these owners stay renderer-neutral.
function(graphicsengine_assert_neutral_includes_no_vtk)
    set(_guarded_files "")
    file(GLOB_RECURSE _rhi_files LIST_DIRECTORIES FALSE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/rhi/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/rhi/*.cpp")
    file(GLOB_RECURSE _data_files LIST_DIRECTORIES FALSE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/data/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/data/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
    list(APPEND _guarded_files ${_rhi_files} ${_data_files}
        "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/GraphicsViewer.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/GraphicsViewer.cpp")
    foreach(_file IN LISTS _guarded_files)
        file(STRINGS "${_file}" _includes REGEX "^[ \t]*#[ \t]*include")
        foreach(_include IN LISTS _includes)
            string(TOLOWER "${_include}" _lower_include)
            if(_lower_include MATCHES "vtk")
                message(FATAL_ERROR
                    "[GraphicsEngine] Boundary violation: renderer-neutral file ${_file} includes a VTK header: ${_include}")
            endif()
        endforeach()
    endforeach()
endfunction()
graphicsengine_assert_neutral_includes_no_vtk()

add_library(GraphicsEngineContracts INTERFACE)
add_library(GraphicsEngine::Contracts ALIAS GraphicsEngineContracts)
target_compile_features(GraphicsEngineContracts INTERFACE cxx_std_17)
target_include_directories(GraphicsEngineContracts INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
list(TRANSFORM GRAPHICSENGINE_CONTRACT_HEADERS PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" OUTPUT_VARIABLE _ge_contract_sources)
target_sources(GraphicsEngineContracts INTERFACE "$<BUILD_INTERFACE:${_ge_contract_sources}>")
unset(_ge_contract_sources)
set_target_properties(GraphicsEngineContracts PROPERTIES EXPORT_NAME Contracts VERSION ${PROJECT_VERSION})
include(cmake/GraphicsEngineInstall.cmake)

add_library(GraphicsEngineFrameRecord STATIC
    src/framerecord/GraphicsFrameRecord.cpp
    src/framerecord/GraphicsFrameRecord.h
    src/framerecord/GraphicsSampleBlock.h
    src/framerecord/TaggedRecord.h)
add_library(GraphicsEngine::FrameRecord ALIAS GraphicsEngineFrameRecord)
if(GRAPHICSENGINE_BUILD_SHARED AND UNIX AND NOT APPLE)
    set_target_properties(GraphicsEngineFrameRecord PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
target_include_directories(GraphicsEngineFrameRecord PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(GraphicsEngineFrameRecord PUBLIC GraphicsEngine::Contracts)
set_target_properties(GraphicsEngineFrameRecord PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameRecord)

add_library(GraphicsEngineRenderInput INTERFACE)
add_library(GraphicsEngine::RenderInput ALIAS GraphicsEngineRenderInput)
target_include_directories(GraphicsEngineRenderInput INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(GraphicsEngineRenderInput INTERFACE GraphicsEngine::Contracts)
target_sources(GraphicsEngineRenderInput INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/data/GraphicsRenderSource.h")

if(GRAPHICSENGINE_BUILD_TESTS)
    enable_testing()
    if(PROJECT_IS_TOP_LEVEL)
        add_test(NAME GraphicsEngineEmbeddedPluginSdkTest
            COMMAND "${CMAKE_COMMAND}"
                "-Dwork=${CMAKE_CURRENT_BINARY_DIR}/tests/EmbeddedPluginSdk"
                "-Dstandalone=${CMAKE_CURRENT_BINARY_DIR}"
                "-Dgenerator=${CMAKE_GENERATOR}"
                "-Dgenerator_platform=${CMAKE_GENERATOR_PLATFORM}"
                "-Dgenerator_toolset=${CMAKE_GENERATOR_TOOLSET}"
                "-Dconfig=$<CONFIG>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/EmbeddedPluginSdk/run.cmake")
    endif()
    add_executable(GraphicsEngineFrameWireTests tests/GraphicsFrameWireTests.cpp)
    set_target_properties(GraphicsEngineFrameWireTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_include_directories(GraphicsEngineFrameWireTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(GraphicsEngineFrameWireTests PRIVATE cxx_std_17)
    target_link_libraries(GraphicsEngineFrameWireTests PRIVATE GraphicsEngine::Contracts)
    add_test(NAME GraphicsEngineFrameWireTests COMMAND GraphicsEngineFrameWireTests)
    add_executable(GraphicsEngineTaggedRecordTests tests/TaggedRecordTests.cpp)
    set_target_properties(GraphicsEngineTaggedRecordTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_include_directories(GraphicsEngineTaggedRecordTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(GraphicsEngineTaggedRecordTests PRIVATE cxx_std_17)
    target_link_libraries(GraphicsEngineTaggedRecordTests PRIVATE GraphicsEngine::Contracts)
    add_test(NAME GraphicsEngineTaggedRecordTests COMMAND GraphicsEngineTaggedRecordTests)
    add_executable(GraphicsEngineFrameRecordTests
        tests/GraphicsFrameRecordTests.cpp tests/GraphicsCaptureFixture.h tests/GraphicsJpegSourceFixture.h)
    set_target_properties(GraphicsEngineFrameRecordTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineFrameRecordTests PRIVATE GraphicsEngine::FrameRecord)
    add_test(NAME GraphicsEngineFrameRecordTests COMMAND GraphicsEngineFrameRecordTests)
    add_executable(GraphicsEngineCaptureInfoTests
        tests/GraphicsCaptureInfoTests.cpp tests/GraphicsCaptureFixture.h)
    set_target_properties(GraphicsEngineCaptureInfoTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_include_directories(GraphicsEngineCaptureInfoTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(GraphicsEngineCaptureInfoTests PRIVATE GraphicsEngine::Contracts)
    add_test(NAME GraphicsEngineCaptureInfoTests COMMAND GraphicsEngineCaptureInfoTests)
    add_executable(GraphicsEngineFrameContractCompileTests
        tests/GraphicsFrameContractCompileTests.cpp
        tests/GraphicsPlatformMacroCompileTests.cpp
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
    target_include_directories(GraphicsEngineFrameBuilderContractTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(GraphicsEngineFrameBuilderContractTests PRIVATE GraphicsEngine::Contracts)
    target_compile_features(GraphicsEngineFrameBuilderContractTests PRIVATE cxx_std_17)
    add_test(NAME GraphicsEngineFrameBuilderContractTests
        COMMAND GraphicsEngineFrameBuilderContractTests)
    # Links only the installed frame types, so it also proves that those headers are complete.
    add_executable(GraphicsEngineFrameCreationTests tests/GraphicsFrameCreationTests.cpp)
    target_link_libraries(GraphicsEngineFrameCreationTests PRIVATE GraphicsEngine::Contracts Threads::Threads)
    add_test(NAME GraphicsEngineFrameCreationTests COMMAND GraphicsEngineFrameCreationTests)
    add_executable(GraphicsEngineFrameEditingTests tests/GraphicsFrameEditingTests.cpp)
    target_link_libraries(GraphicsEngineFrameEditingTests PRIVATE GraphicsEngine::Contracts)
    set_target_properties(GraphicsEngineFrameEditingTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    add_test(NAME GraphicsEngineFrameEditingTests COMMAND GraphicsEngineFrameEditingTests)
    add_executable(GraphicsEngineSampleChannelTests tests/GraphicsSampleChannelTests.cpp)
    target_link_libraries(GraphicsEngineSampleChannelTests PRIVATE GraphicsEngine::Contracts)
    set_target_properties(GraphicsEngineSampleChannelTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    add_test(NAME GraphicsEngineSampleChannelTests COMMAND GraphicsEngineSampleChannelTests)
    add_executable(GraphicsEngineFieldTests tests/GraphicsFieldTests.cpp)
    target_link_libraries(GraphicsEngineFieldTests PRIVATE GraphicsEngine::Contracts)
    set_target_properties(GraphicsEngineFieldTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    add_test(NAME GraphicsEngineFieldTests COMMAND GraphicsEngineFieldTests)
    add_executable(GraphicsEngineRangeReaderTests tests/GraphicsRangeReaderTests.cpp)
    target_include_directories(GraphicsEngineRangeReaderTests PRIVATE src)
    target_link_libraries(GraphicsEngineRangeReaderTests PRIVATE GraphicsEngine::Contracts)
    set_target_properties(GraphicsEngineRangeReaderTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    add_test(NAME GraphicsEngineRangeReaderTests COMMAND GraphicsEngineRangeReaderTests)
    foreach(mode 17 20)
        add_library(GraphicsEngineFrameLanguageMode${mode} OBJECT tests/GraphicsFrameLanguageModeTests.cpp)
        target_link_libraries(GraphicsEngineFrameLanguageMode${mode} PRIVATE GraphicsEngine::Contracts)
        target_compile_definitions(GraphicsEngineFrameLanguageMode${mode}
            PRIVATE GRAPHICS_FRAME_LANGUAGE_MODE_FUNCTION=runFrames${mode})
        set_target_properties(GraphicsEngineFrameLanguageMode${mode} PROPERTIES
            CXX_STANDARD ${mode} CXX_STANDARD_REQUIRED ON AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    endforeach()
    # The linker keeps the first copy that it sees, so each mode comes first once.
    foreach(order "17;20" "20;17")
        list(GET order 0 first)
        list(GET order 1 second)
        set(name GraphicsEngineFrameLanguageMode${first}FirstTests)
        add_executable(${name}
            $<TARGET_OBJECTS:GraphicsEngineFrameLanguageMode${first}>
            $<TARGET_OBJECTS:GraphicsEngineFrameLanguageMode${second}>
            tests/GraphicsFrameLanguageModeMain.cpp)
        target_link_libraries(${name} PRIVATE GraphicsEngine::Contracts Threads::Threads)
        set_target_properties(${name} PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
        add_test(NAME ${name} COMMAND ${name})
    endforeach()
    set_target_properties(GraphicsEngineFrameContractCompileTests GraphicsEngineFrameBuilderContractTests
        GraphicsEngineFrameCreationTests
        PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
endif()

set(_ge_frame_plane_sources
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
    src/frameplane/GraphicsFrameWire.h
    src/frameplane/GraphicsPeerProcess.cpp
    src/frameplane/GraphicsPeerProcess.h
)

function(graphicsengine_add_frame_plane)
    if(GRAPHICSENGINE_BUILD_SHARED)
        set(GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE SHARED)
    else()
        set(GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE STATIC)
    endif()

    add_library(GraphicsEngineFramePlane ${GRAPHICSENGINE_FRAMEPLANE_LIBRARY_TYPE} ${_ge_frame_plane_sources})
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
        VERSION ${PROJECT_VERSION}
        AUTOMOC OFF
        AUTORCC OFF
        AUTOUIC OFF
    )
    target_compile_features(GraphicsEngineFramePlane PUBLIC cxx_std_17)
    target_include_directories(GraphicsEngineFramePlane
        PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_BINARY_DIR}/frameplane"
    )
    target_link_libraries(GraphicsEngineFramePlane
        PUBLIC
            GraphicsEngine::Engine
            GraphicsEngine::NativeIpc
            GraphicsEngine::FrameRecord
            Threads::Threads
    )
    if(WIN32)
        target_link_libraries(GraphicsEngineFramePlane PRIVATE bcrypt)
    endif()
    target_compile_definitions(GraphicsEngineFramePlane PUBLIC GRAPHICSENGINE_NATIVE_FRAMEPLANE)
    graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFramePlane)
endfunction()

include(cmake/GraphicsEngineNativeTransport.cmake)

if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    include(cmake/GraphicsEngineBackend.cmake)
    include(cmake/GraphicsEngineRangeGeometry.cmake)
    include(cmake/GraphicsEngineMeshProjection.cmake)
    if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
        graphicsengine_add_native_transport()
    endif()
    if(GRAPHICSENGINE_BUILD_WORKBENCH_PORTABLE)
        enable_testing()
        add_subdirectory(workbench/portable)
    endif()
    return()
endif()

include(cmake/GraphicsEngineBackend.cmake)
if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
    graphicsengine_add_native_transport()
endif()
if(GRAPHICSENGINE_BUILD_RENDERER OR GRAPHICSENGINE_BUILD_TESTS OR GRAPHICSENGINE_BUILD_PERF_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Core)
endif()
if(GRAPHICSENGINE_BUILD_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
endif()

if(GRAPHICSENGINE_BUILD_TESTS AND GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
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
    target_link_libraries(IpcChannelTestChild PRIVATE GraphicsEngine::NativeIpc Qt6::Core)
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
    target_link_libraries(IpcChannelTests PRIVATE GraphicsEngine::NativeIpc Qt6::Test)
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
    target_compile_definitions(GraphicsEngineSharedBrokerTests PRIVATE GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS)
    target_link_libraries(GraphicsEngineSharedBrokerTests
        PRIVATE GraphicsEngine::Engine Qt6::Test Threads::Threads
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
    graphicsengine_assert_no_qt_or_vtk(GraphicsFramePlaneTestPeer)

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

    # The real native implementation is compiled directly into this harness
    # so operator new interposition covers its allocations on every platform.
    qt_add_executable(GraphicsEngineFramePlaneZeroAllocTests
        tests/GraphicsFramePlaneTests.cpp tests/FramePlaneTestSupport.h)
    graphicsengine_embed_native_transport_for_allocation_probe(GraphicsEngineFramePlaneZeroAllocTests)
    target_compile_definitions(GraphicsEngineFramePlaneZeroAllocTests PRIVATE
        GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES GRAPHICSENGINE_BACKEND_ENABLE_TEST_HOOKS
        GRAPHICS_PEER_PROCESS_TEST_HELPER_PATH="$<TARGET_FILE:GraphicsPeerProcessTestHelper>"
        GRAPHICS_FRAMEPLANE_TEST_PEER_PATH="$<TARGET_FILE:GraphicsFramePlaneTestPeer>"
    )
    target_include_directories(GraphicsEngineFramePlaneZeroAllocTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(GraphicsEngineFramePlaneZeroAllocTests PRIVATE Qt6::Test)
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

    # Qt is the test/process harness only. Resolve its library and the
    # native libraries before any other installed copy on PATH.
    set_tests_properties(
        GraphicsFrameSliceTests GraphicsEngineBackendTests GraphicsEngineBackendZeroAllocTests IpcChannelTests
        GraphicsEngineSharedBrokerTests GraphicsEngineFramePlaneTests GraphicsEngineFramePlaneZeroAllocTests GraphicsEngineFramePlaneProcessTests
        PROPERTIES
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::NativeIpc>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::Engine>;PATH=path_list_prepend:$<TARGET_FILE_DIR:GraphicsEngine::FramePlane>"
    )
endif()

include(tests/bench/BenchTargets.cmake)

if(NOT GRAPHICSENGINE_BUILD_RENDERER)
    message(STATUS "[GraphicsEngine] Renderer target disabled; configuring the selected Engine and IPC composition only.")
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

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Xml Concurrent)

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

# The real 2D image raster and source-value sampling can link without the 3D
# backend. Keep these objects in the existing Viewer runtime, not a new SDK.
add_library(GraphicsEngineImageRaster OBJECT
    src/engine/backends/ImageDisplayPlan.cpp
    src/engine/backends/ImageDisplayPlan.h
    src/engine/backends/ImageDisplayTransform.cpp
    src/engine/backends/ImageDisplayTransform.h
    src/engine/backends/ImageChannelConversion.cpp
    src/engine/backends/ImageChannelConversion.h
    src/engine/backends/NativeImageConversion.cpp
    src/engine/backends/NativeImageConversion.h
    src/engine/backends/ImageHoverSampler.cpp
    src/engine/backends/ImageHoverSampler.h
)
set_target_properties(GraphicsEngineImageRaster PROPERTIES
    POSITION_INDEPENDENT_CODE ON AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_compile_features(GraphicsEngineImageRaster PRIVATE cxx_std_17)
target_link_libraries(GraphicsEngineImageRaster
    PRIVATE GraphicsEngine::Contracts GraphicsEngine::Presentation Qt6::Gui OpenMP::OpenMP_CXX)
if(WIN32)
    target_compile_definitions(GraphicsEngineImageRaster PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

set(_ge_vtk_file_components CommonCore CommonDataModel FiltersCore IOGeometry IOImage IOPLY IOXML)
set(_ge_vtk_components)
if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
    list(APPEND _ge_vtk_components ${_ge_vtk_file_components})
    find_package(VTK REQUIRED COMPONENTS ${_ge_vtk_components})
    list(TRANSFORM _ge_vtk_file_components PREPEND "VTK::")
endif()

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
    src/engine/GraphicsViewerFileOperations.cpp
    src/engine/GraphicsViewerFileOperations.h
    src/engine/GraphicsViewerFileService.cpp
    src/engine/GraphicsViewerFileService.h
    src/engine/GraphicsDiagnostics.h
    src/engine/GraphicsDiagnosticBuffers.h
    src/engine/GraphicsFileDialog.cpp
    src/engine/GraphicsFileDialog.h
    src/engine/GraphicsImageQtAdapter.cpp
    src/engine/GraphicsImageQtAdapter.h
    src/engine/GraphicsPresentation.h
    src/engine/GraphicsPresentationConfig.h
    src/engine/GraphicsViewerTypes.h
    src/graphics/PresentationPaintCounters.h
    src/engine/presentation/PresentationScheduler.cpp
    src/engine/presentation/PresentationScheduler.h
    src/engine/presentation/PresentationByteLedger.cpp
    src/engine/presentation/PresentationByteLedger.h
    src/engine/presentation/LivePresentationCycle.cpp
    src/engine/presentation/LivePresentationCycle.h
    src/engine/presentation/DerivedBuildPipeline.cpp
    src/engine/presentation/DerivedBuildPipeline.h
    src/engine/GraphicsSceneTypes.h
    src/engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.cpp
    src/engine/thirdparty/GraphicsThirdPartyRangeCsvAdapter.h
    src/engine/io/GraphicsSceneFileIO.cpp
    src/engine/io/GraphicsSceneFileLoader.cpp
    src/engine/io/GraphicsSceneFileLoaderDetail.h
    src/engine/io/GraphicsSaveFormatPlan.cpp
    src/engine/io/GraphicsSaveFormatPlan.h
    src/engine/io/GraphicsSaveCoordinator.cpp
    src/engine/io/GraphicsSaveCoordinator.h
    src/engine/io/GraphicsSaveSnapshot.cpp
    src/engine/io/GraphicsSaveSnapshot.h
    src/engine/io/GraphicsFixedFrameDetach.cpp
    src/engine/io/GraphicsFixedFrameDetach.h
    src/engine/io/GraphicsLoadFormatPlan.cpp
    src/engine/io/GraphicsLoadFormatPlan.h
    src/engine/io/GraphicsImageFileWriter.cpp
    src/engine/io/GraphicsImageFileWriter.h
    src/engine/io/GraphicsSaveProfiler.cpp
    src/engine/io/GraphicsSaveProfiler.h
    src/engine/backends/ImageViewBackend.cpp
    src/engine/backends/ImageViewBackend.h
    src/engine/GraphicsImagePreview.cpp
    src/engine/backends/NativePixelDecoding.h
    src/engine/backends/NativeTileScheduler.cpp
    src/engine/backends/NativeTileScheduler.h
    src/engine/backends/MultiSourceImageBackend.cpp
    src/engine/backends/MultiSourceImageBackend.h
    src/engine/backends/ImageBufferPair.h
    src/graphics/data/GraphicsFiniteRange.h
    src/engine/range/RangeFrameImageConverter.cpp
    src/engine/range/RangeFrameImageConverter.h
    src/engine/range/RangeFrameGeometryBuilder.cpp
    src/engine/range/RangeFrameGeometryBuilder.h
    src/engine/range/GeometryRangeBuilder.cpp
    src/engine/range/GeometryRangeBuilder.h
    src/engine/backends/View3DBackend.cpp
    src/engine/backends/View3DBackend.h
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
    src/engine/source/DetachedTabs.cpp
    src/engine/source/DetachedTabs.h
    src/engine/source/SourceTabs.cpp
    src/engine/source/SourceTabs.h
    src/engine/source/TabLayout.cpp
    src/engine/source/TabLayout.h
    src/engine/analysis/LiveAnalysisBindings.cpp
    src/engine/analysis/LiveAnalysisBindings.h
    src/engine/analysis/AnalysisResult.h
    src/engine/analysis/AnalysisResultStore.h
    src/engine/analysis/AnalysisTypes.h
    src/engine/analysis/MeasurementSnapshot.h
    src/graphics/data/GraphicsLengthDisplayUnit.h
    src/graphics/data/FirstRanges.h
    src/graphics/data/GraphicsRainbowRange.h
    src/graphics/data/GraphicsRenderOptions.h
    src/graphics/data/GraphicsViewportState.h
    src/graphics/data/MeasurementIdentity.h
    src/graphics/plot/PlotInteractionState.h
    src/graphics/data/ScreenProjection.h
    src/graphics/LengthReadout.h
    src/graphics/StoredValueText.h
)

add_library(GraphicsEngine::Viewer ALIAS GraphicsViewer)
target_compile_definitions(GraphicsViewer PRIVATE
    GRAPHICSENGINE_FILE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    GRAPHICSENGINE_FILE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    GRAPHICSENGINE_FILE_VERSION_PATCH=${PROJECT_VERSION_PATCH})
# These private components contribute objects to the existing Viewer binary.
# They are not separate runtime packages or new SDKs.
function(graphicsengine_viewer_object target)
    add_library(${target} OBJECT ${ARGN})
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON AUTORCC OFF AUTOUIC OFF)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_features(${target} PRIVATE cxx_std_17)
    if(GRAPHICSENGINE_BUILD_SHARED)
        target_compile_definitions(${target} PRIVATE GraphicsViewer_EXPORTS GraphicsEnginePresentation_EXPORTS)
    endif()
    if(WIN32)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    target_link_libraries(GraphicsViewer PRIVATE ${target})
endfunction()

if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
    target_compile_definitions(GraphicsViewer PRIVATE GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    graphicsengine_viewer_object(GraphicsEngineVtkFileCodecs
        src/engine/io/GraphicsSceneVtkLoader.cpp src/engine/io/GraphicsSceneVtkFileIO.cpp
        src/engine/io/PlyGeometryReader.cpp src/engine/io/PlyGeometryReader.h
        src/engine/io/VtkPolyDataGeometry.cpp src/engine/io/VtkPolyDataGeometry.h
        src/engine/io/VtkXmlValidator.cpp src/engine/io/VtkXmlValidator.h)
    set_target_properties(GraphicsEngineVtkFileCodecs PROPERTIES AUTOMOC OFF)
    target_link_libraries(GraphicsEngineVtkFileCodecs PRIVATE
        GraphicsEngine::Contracts GraphicsEngine::Presentation Qt6::Gui ${_ge_vtk_file_components})
    vtk_module_autoinit(TARGETS GraphicsEngineVtkFileCodecs MODULES ${_ge_vtk_file_components})
endif()

if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
    # VTK file codecs route their diagnostics through Qt logging.
    graphicsengine_viewer_object(GraphicsEngineVtkDiagnostics
        src/engine/VtkOutputRouting.cpp src/engine/VtkOutputRouting.h)
    set_target_properties(GraphicsEngineVtkDiagnostics PROPERTIES AUTOMOC OFF)
    target_link_libraries(GraphicsEngineVtkDiagnostics PRIVATE Qt6::Core VTK::CommonCore)
endif()
find_package(Qt6 6.12 REQUIRED COMPONENTS GuiPrivate ShaderTools)
graphicsengine_viewer_object(GraphicsEngineRhiBackend
    src/graphics/rhi/RhiDrawCore.cpp src/graphics/rhi/RhiDrawCore.h
    src/graphics/rhi/RhiViewerWidget.cpp src/graphics/rhi/RhiViewerWidget.h)
set_target_properties(GraphicsEngineRhiBackend PROPERTIES AUTOMOC ON)
target_link_libraries(GraphicsEngineRhiBackend PRIVATE
    GraphicsEngine::Contracts GraphicsEngine::Presentation Qt6::Widgets Qt6::GuiPrivate)
set(native_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/rhi/shaders")
qt_add_shaders(GraphicsViewer ge_rhi_shaders PREFIX "/ge/rhi" BASE "${native_shader_dir}"
    GLSL "100 es,120,150" HLSL "50" MSL "12"
    FILES "${native_shader_dir}/rhi3d.vert" "${native_shader_dir}/rhi3d.frag")
# The same fragment shader for round points.
qt_add_shaders(GraphicsViewer ge_rhi_round_shaders PREFIX "/ge/rhi" BASE "${native_shader_dir}"
    GLSL "100 es,120,150" HLSL "50" MSL "12" DEFINES ROUND_POINTS
    FILES "${native_shader_dir}/rhi3d.frag" OUTPUTS rhi3d_round.frag.qsb)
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
        GraphicsEngineImageRaster
        GraphicsEngine::FrameRecord
        GraphicsEngine::Cpu # AnalysisCalculator.cpp consumes the native histogram API.
        GraphicsEngine::RangeGeometry
        GraphicsEngine::MeshProjection
        Threads::Threads
        Qt6::Concurrent
        OpenMP::OpenMP_CXX
)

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
        cmake_parse_arguments(test_runtime "NO_VTK" "" "" ${ARGN})
        set(test_environment "QT_QPA_PLATFORM=offscreen")
        set(test_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        if(_ge_vtk_components AND NOT test_runtime_NO_VTK)
            list(APPEND test_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>")
        endif()
        # Qt's Windows offscreen plugin does not discover system fonts itself.
        # Preserve an explicit font directory present at configure time.
        if(WIN32 AND NOT DEFINED ENV{QT_QPA_FONTDIR} AND IS_DIRECTORY "$ENV{WINDIR}/Fonts")
            file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" test_font_directory)
            list(APPEND test_environment "QT_QPA_FONTDIR=${test_font_directory}")
        endif()
        set_tests_properties(${test_name}
            PROPERTIES
                ENVIRONMENT "${test_environment}"
                ENVIRONMENT_MODIFICATION "${test_paths}"
        )
    endfunction()

    function(graphicsengine_add_qtest name)
        set(report_dir "${CMAKE_BINARY_DIR}/Testing/QtTest")
        file(MAKE_DIRECTORY "${report_dir}")
        add_test(NAME "${name}" COMMAND "${name}"
            -v1 -o "${report_dir}/${name}.txt,txt" -o -,txt)
    endfunction()

    qt_add_executable(GeNativeViewerValueProbe tests/ExperimentalNativeViewerValueProbe.cpp)
    target_compile_definitions(GeNativeViewerValueProbe PRIVATE
        GRAPHICSENGINE_FILE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        GRAPHICSENGINE_FILE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        GRAPHICSENGINE_FILE_VERSION_PATCH=${PROJECT_VERSION_PATCH})
    target_link_libraries(GeNativeViewerValueProbe PRIVATE GraphicsEngine::Viewer Qt6::Test)
    if(WIN32)
        target_sources(GeNativeViewerValueProbe PRIVATE tests/StallStacks.cpp)
        target_link_libraries(GeNativeViewerValueProbe PRIVATE dbghelp)
        if(MSVC)
            # Function names for the stacks of a stalled Release run.
            target_link_options(GeNativeViewerValueProbe PRIVATE /DEBUG /OPT:REF)
            if(GRAPHICSENGINE_BUILD_SHARED)
                target_link_options(GraphicsViewer PRIVATE /DEBUG /OPT:REF)
            endif()
        endif()
    endif()
    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        target_compile_definitions(GeNativeViewerValueProbe PRIVATE GRAPHICSENGINE_TEST_VTK_FILE_ADDON)
    endif()
    qt_add_executable(GraphicsRhiDrawCoreTests tests/GraphicsRhiDrawCoreTests.cpp)
    # The test calls the private range geometry directly; the shared Viewer
    # does not export static-library symbols.
    target_link_libraries(GraphicsRhiDrawCoreTests PRIVATE
        GraphicsEngine::Viewer GraphicsEngine::RangeGeometry Qt6::Test Qt6::GuiPrivate)
    graphicsengine_add_qtest(GraphicsRhiDrawCoreTests)
    graphicsengine_set_test_runtime(GraphicsRhiDrawCoreTests)
    set_tests_properties(GraphicsRhiDrawCoreTests PROPERTIES TIMEOUT 180)
    if(GRAPHICSENGINE_TEST_NATIVE_VIEWER_DISPLAY)
        graphicsengine_add_qtest(GeNativeViewerValueProbe)
        graphicsengine_set_test_runtime(GeNativeViewerValueProbe)
        set(native_test_environment "")
        if(APPLE)
            list(APPEND native_test_environment "QT_QPA_PLATFORM=cocoa")
        elseif(WIN32)
            # The stacks must be written before TIMEOUT ends the process.
            list(APPEND native_test_environment "QT_QPA_PLATFORM=windows" "GE_TEST_STALL_SECONDS=150")
        endif()
        set_tests_properties(GeNativeViewerValueProbe PROPERTIES
            ENVIRONMENT "${native_test_environment}" LABELS "native-display" RUN_SERIAL TRUE TIMEOUT 180)
    endif()

    if(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE)
        add_executable(GraphicsEngineNativeRendererCompositionTest tests/GraphicsNativeRendererCompositionTest.cpp)
        target_link_libraries(GraphicsEngineNativeRendererCompositionTest
            PRIVATE GraphicsEngine::Viewer GraphicsEngine::FramePlane)
        add_test(NAME GraphicsEngineNativeRendererCompositionTest COMMAND GraphicsEngineNativeRendererCompositionTest)
        graphicsengine_set_test_runtime(GraphicsEngineNativeRendererCompositionTest)
    endif()

    qt_add_executable(GraphicsEngineImageValidationTests
        tests/GraphicsImageValidationTests.cpp
    )
    target_include_directories(GraphicsEngineImageValidationTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineImageValidationTests PRIVATE GraphicsEngine::Contracts Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageValidationTests)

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
    )
    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        target_link_libraries(GraphicsEngineGeometryPreviewTests PRIVATE VTK::CommonCore VTK::CommonDataModel)
    endif()
    graphicsengine_add_qtest(GraphicsEngineGeometryPreviewTests)
    graphicsengine_set_test_runtime(GraphicsEngineGeometryPreviewTests)

    qt_add_executable(GraphicsEngineFrameRoutingTests
        tests/GraphicsEngineFrameRoutingTests.cpp
    )
    if(MSVC)
        # This consolidated QtTest translation unit exceeds the default COFF
        # section count on MSVC. Keep all routing cases in the same target.
        target_compile_options(GraphicsEngineFrameRoutingTests PRIVATE /bigobj)
    endif()
    target_include_directories(GraphicsEngineFrameRoutingTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(GraphicsEngineFrameRoutingTests PRIVATE GRAPHICSENGINE_TESTING
        GRAPHICSENGINE_FILE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        GRAPHICSENGINE_FILE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        GRAPHICSENGINE_FILE_VERSION_PATCH=${PROJECT_VERSION_PATCH})
    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        target_compile_definitions(GraphicsEngineFrameRoutingTests PRIVATE GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    endif()
    target_link_libraries(
        GraphicsEngineFrameRoutingTests
        PRIVATE
            GraphicsEngine::Viewer
            GraphicsEngine::Engine
            Qt6::Test
            Qt6::Concurrent
    )
    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        target_link_libraries(GraphicsEngineFrameRoutingTests PRIVATE VTK::CommonCore)
    endif()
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
            GraphicsEngine::Engine # native broker fixture only
            Qt6::Test
    )
    graphicsengine_add_qtest(GraphicsEnginePresentationSchedulerTests)
    graphicsengine_set_test_runtime(GraphicsEnginePresentationSchedulerTests)

    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        qt_add_executable(GraphicsEngineSceneFileLoaderTests
            tests/GraphicsSceneFileLoaderTests.cpp
            tests/GraphicsJpegSourceFixture.h
        )
        target_include_directories(GraphicsEngineSceneFileLoaderTests
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_compile_definitions(GraphicsEngineSceneFileLoaderTests PRIVATE
            GRAPHICSENGINE_FILE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
            GRAPHICSENGINE_FILE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
            GRAPHICSENGINE_FILE_VERSION_PATCH=${PROJECT_VERSION_PATCH}
            GFD_GOLDEN_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/gfd-scene.gfd")
        target_link_libraries(
            GraphicsEngineSceneFileLoaderTests
            PRIVATE
                GraphicsEngine::Viewer
                GraphicsEngine::Cpu
                GraphicsEngine::FrameRecord
                # The test calls the private Cartesian ABC derivation directly;
                # the shared Viewer does not export static-library symbols.
                GraphicsEngine::RangeGeometry
                Qt6::Test
                TIFF::TIFF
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
    endif()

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
            GraphicsEngine::Cpu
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
    target_link_libraries(GraphicsEngineImageDisplayPlanTests
        PRIVATE GraphicsEngineImageRaster GraphicsEngine::Presentation GraphicsEngine::Cpu Qt6::Gui Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageDisplayPlanTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageDisplayPlanTests NO_VTK)

    qt_add_executable(GraphicsEngineImageChannelConversionTests tests/ImageChannelConversionTests.cpp)
    set_target_properties(GraphicsEngineImageChannelConversionTests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(GraphicsEngineImageChannelConversionTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEngineImageChannelConversionTests
        PRIVATE GraphicsEngineImageRaster GraphicsEngine::Presentation GraphicsEngine::Cpu Qt6::Gui Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineImageChannelConversionTests)
    graphicsengine_set_test_runtime(GraphicsEngineImageChannelConversionTests NO_VTK)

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

    qt_add_executable(GraphicsEngineSourceTabsTests tests/SourceTabsTests.cpp)
    target_include_directories(GraphicsEngineSourceTabsTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEngineSourceTabsTests PRIVATE GraphicsEngine::Viewer Qt6::Test)
    graphicsengine_add_qtest(GraphicsEngineSourceTabsTests)
    graphicsengine_set_test_runtime(GraphicsEngineSourceTabsTests)

    qt_add_executable(GraphicsEngineAnalysisIdentityTests
        tests/AnalysisIdentityTests.cpp
    )
    target_include_directories(GraphicsEngineAnalysisIdentityTests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(GraphicsEngineAnalysisIdentityTests PRIVATE GraphicsEngine::Contracts Qt6::Test Qt6::Gui)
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
        if(TARGET GraphicsEngineFrameRoutingTests)
            # The #844 tab-button tests assert the shared DesignSystem icon pixmaps.
            target_compile_definitions(GraphicsEngineFrameRoutingTests PRIVATE GRAPHICSENGINE_FRAME_ROUTING_HAS_DESIGNSYSTEM=1)
            target_link_libraries(GraphicsEngineFrameRoutingTests PRIVATE Playground::UI)
        endif()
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
        Qt6::Widgets OpenMP::OpenMP_CXX)
    target_compile_definitions(GraphicsEnginePresentationPerfTests PRIVATE
        GRAPHICSENGINE_PERF_GIT_DESCRIBE="${_graphicsengine_git_describe}"
        GRAPHICSENGINE_PERF_BUILD_TYPE="$<CONFIG>")
    target_include_directories(GraphicsEnginePerfTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(GraphicsEnginePerfTests
        PRIVATE
            GraphicsEngine::Viewer
            Qt6::Widgets
            OpenMP::OpenMP_CXX)
    if(GRAPHICSENGINE_BUILD_VIEWER_FILE_CODECS)
        target_link_libraries(GraphicsEnginePerfTests PRIVATE VTK::CommonCore VTK::CommonDataModel)
    endif()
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
