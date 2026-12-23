# FrameBridge reuses the single native FramePlane implementation. Its interface needs the
# frame types, not the native channel, leases or Broker.
if(GRAPHICSENGINE_BUILD_SHARED)
    set(_ge_framebridge_library_type SHARED)
else()
    set(_ge_framebridge_library_type STATIC)
endif()
add_library(GraphicsEngineFrameBridge ${_ge_framebridge_library_type}
    src/framebridge/FrameBridge.cpp
    src/framebridge/GraphicsFrameBridge.h
    src/framebridge/FrameBridgeComposition_p.h)
add_library(GraphicsEngine::FrameBridge ALIAS GraphicsEngineFrameBridge)
generate_export_header(GraphicsEngineFrameBridge
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/framebridge/GraphicsEngineFrameBridgeExport.h")
target_include_directories(GraphicsEngineFrameBridge PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/framebridge")
target_compile_features(GraphicsEngineFrameBridge PUBLIC cxx_std_17)
target_link_libraries(GraphicsEngineFrameBridge
    PUBLIC GraphicsEngine::Contracts
    PRIVATE GraphicsEngine::FramePlane)
set_target_properties(GraphicsEngineFrameBridge PROPERTIES
    VERSION ${PROJECT_VERSION}
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
if(NOT GRAPHICSENGINE_BUILD_SHARED)
    target_compile_definitions(GraphicsEngineFrameBridge PUBLIC GRAPHICSENGINEFRAMEBRIDGE_STATIC_DEFINE)
endif()
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameBridge)
