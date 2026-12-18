# Transport-only installed boundary. FramePlane, its Broker, and the shared
# region allocator are not installed by this component.
install(FILES
    src/ipc/NativeIpcChannel.h
    src/ipc/IpcTransportTypes.h
    src/ipc/RegionDescriptor.h
    "${CMAKE_CURRENT_BINARY_DIR}/native-ipc/GraphicsEngineNativeIpcExport.h"
    DESTINATION include/GraphicsEngine/ipc COMPONENT NativeIpcSDK)
install(TARGETS GraphicsEngineNativeIpc EXPORT GraphicsEngineNativeIpcTargets
    ARCHIVE DESTINATION lib COMPONENT NativeIpcSDK
    LIBRARY DESTINATION lib COMPONENT NativeIpcSDK
    RUNTIME DESTINATION bin COMPONENT NativeIpcSDK)
install(EXPORT GraphicsEngineNativeIpcTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngineNativeIpc COMPONENT NativeIpcSDK)
configure_package_config_file(cmake/GraphicsEngineNativeIpcConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineNativeIpcConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngineNativeIpc)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineNativeIpcConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineNativeIpcConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineNativeIpcConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngineNativeIpc COMPONENT NativeIpcSDK)
