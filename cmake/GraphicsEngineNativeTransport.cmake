# Exactly one source-built native transport, shared by the headless and renderer graphs.
function(graphicsengine_add_native_transport)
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
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_BINARY_DIR}/native-ipc")
    set_target_properties(GraphicsEngineNativeIpc PROPERTIES
        VERSION ${PROJECT_VERSION}
        POSITION_INDEPENDENT_CODE ON
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_features(GraphicsEngineNativeIpc PUBLIC cxx_std_17)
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
    graphicsengine_add_frame_plane()
    if(GRAPHICSENGINE_BUILD_TESTS)
        include(cmake/GraphicsEngineFrameBridge.cmake)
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
            GraphicsEngineNativeFramePlaneReadWriteTest PROPERTIES TIMEOUT 180)

        add_executable(GraphicsEngineFrameBridgeTests tests/GraphicsFrameBridgeTests.cpp)
        target_link_libraries(GraphicsEngineFrameBridgeTests PRIVATE GraphicsEngine::FrameBridge)
        graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameBridgeTests)
        add_test(NAME GraphicsEngineFrameBridgeTests COMMAND GraphicsEngineFrameBridgeTests)
        add_test(NAME GraphicsEngineFrameBridgeTransactionTest
            COMMAND GraphicsEngineFrameBridgeTests --transaction)
        set_tests_properties(GraphicsEngineFrameBridgeTests GraphicsEngineFrameBridgeTransactionTest
            PROPERTIES TIMEOUT 180)
    endif()
endfunction()


# These executable-only probes interpose operator new across the actual
# implementation. Production consumers link the one native library graph.
function(graphicsengine_embed_native_transport_for_allocation_probe target)
    target_sources(${target} PRIVATE ${_ge_frame_plane_sources} ${_ge_backend_sources}
        src/ipc/NativeIpcChannel.cpp)
    target_compile_definitions(${target} PRIVATE GRAPHICSENGINE_NATIVE_BACKING GRAPHICSENGINE_NATIVE_FRAMEPLANE
        GRAPHICSENGINE_NATIVE_IPC_TARGET GRAPHICSENGINENATIVEIPC_STATIC_DEFINE
        GRAPHICSENGINEFRAMEPLANE_STATIC_DEFINE GRAPHICSENGINEBACKEND_STATIC_DEFINE)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/backend ${CMAKE_CURRENT_BINARY_DIR}/frameplane
        ${CMAKE_CURRENT_BINARY_DIR}/native-ipc)
    target_link_libraries(${target} PRIVATE GraphicsEngine::Contracts GraphicsEngine::FrameRecord Threads::Threads)
    if(WIN32)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(${target} PRIVATE advapi32 bcrypt)
    elseif(UNIX AND NOT APPLE)
        target_link_libraries(${target} PRIVATE rt)
    endif()
endfunction()
