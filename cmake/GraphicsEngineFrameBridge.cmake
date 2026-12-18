# Reuse the single native FramePlane implementation. The installed interface
# needs the inline frame contract, not the native channel, leases or Broker.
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
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/framebridge>
    $<INSTALL_INTERFACE:include/GraphicsEngine>)
target_compile_features(GraphicsEngineFrameBridge PUBLIC cxx_std_17)
target_link_libraries(GraphicsEngineFrameBridge
    PUBLIC GraphicsEngine::Contracts
    PRIVATE GraphicsEngine::FramePlane)
set_target_properties(GraphicsEngineFrameBridge PROPERTIES
    EXPORT_NAME FrameBridge VERSION ${PROJECT_VERSION}
    INTERFACE_GRAPHICSENGINE_IPC_ABI native
    INTERFACE_GRAPHICSENGINE_ENGINE_BACKING native
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
# Keep native/Qt variant conflicts detectable even for shared FrameBridge,
# where the private link to FramePlane does not propagate its own markers.
set_property(TARGET GraphicsEngineFrameBridge APPEND PROPERTY COMPATIBLE_INTERFACE_STRING
    GRAPHICSENGINE_IPC_ABI GRAPHICSENGINE_ENGINE_BACKING)
if(NOT GRAPHICSENGINE_BUILD_SHARED)
    target_compile_definitions(GraphicsEngineFrameBridge PUBLIC GRAPHICSENGINEFRAMEBRIDGE_STATIC_DEFINE)
endif()
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineFrameBridge)

if(GRAPHICSENGINE_BUILD_FRAMEBRIDGE_SDK)
    # Refer to sibling shared libraries after relocation. Windows uses the
    # installed bin directory for all of these DLLs and lib for import libs.
    if(APPLE)
        set_target_properties(GraphicsEngineFrameBridge GraphicsEngineFramePlane PROPERTIES
            INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(GraphicsEngineFrameBridge GraphicsEngineFramePlane PROPERTIES
            INSTALL_RPATH "$ORIGIN")
    endif()
    install(FILES src/framebridge/GraphicsFrameBridge.h
        "${CMAKE_CURRENT_BINARY_DIR}/framebridge/GraphicsEngineFrameBridgeExport.h"
        DESTINATION include/GraphicsEngine/framebridge COMPONENT FrameBridgeSDK)
    install(TARGETS GraphicsEngineFrameBridge EXPORT GraphicsEngineFrameBridgeTargets
        ARCHIVE DESTINATION lib COMPONENT FrameBridgeSDK
        LIBRARY DESTINATION lib COMPONENT FrameBridgeSDK
        RUNTIME DESTINATION bin COMPONENT FrameBridgeSDK)
    # A static FrameBridge needs FramePlane at final link, and shared builds
    # need its runtime. Neither a separate public package nor headers expose it.
    install(TARGETS GraphicsEngineFramePlane EXPORT GraphicsEngineFrameBridgeInternalTargets
        ARCHIVE DESTINATION lib COMPONENT FrameBridgeSDK
        LIBRARY DESTINATION lib COMPONENT FrameBridgeSDK
        RUNTIME DESTINATION bin COMPONENT FrameBridgeSDK)
    install(EXPORT GraphicsEngineFrameBridgeInternalTargets NAMESPACE GraphicsEngineFrameBridgeInternal::
        DESTINATION lib/cmake/GraphicsEngineFrameBridge COMPONENT FrameBridgeSDK)
    install(EXPORT GraphicsEngineFrameBridgeTargets NAMESPACE GraphicsEngine::
        DESTINATION lib/cmake/GraphicsEngineFrameBridge COMPONENT FrameBridgeSDK)
    configure_package_config_file(cmake/GraphicsEngineFrameBridgeConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameBridgeConfig.cmake"
        INSTALL_DESTINATION lib/cmake/GraphicsEngineFrameBridge)
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameBridgeConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameBridgeConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineFrameBridgeConfigVersion.cmake"
        DESTINATION lib/cmake/GraphicsEngineFrameBridge COMPONENT FrameBridgeSDK)
endif()
