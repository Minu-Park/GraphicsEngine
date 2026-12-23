# The GraphicsEngine package. It holds the frame types only; every other part comes as source.
include(CMakePackageConfigHelpers)

# A host that adds GraphicsEngine to its build requests the component by name for its own SDK.
set(_ge_install COMPONENT PluginSDK)
if(NOT PROJECT_IS_TOP_LEVEL)
    list(APPEND _ge_install EXCLUDE_FROM_ALL)
endif()

foreach(header IN LISTS GRAPHICSENGINE_CONTRACT_HEADERS)
    get_filename_component(directory "${header}" DIRECTORY)
    install(FILES "${header}" DESTINATION "${directory}" ${_ge_install})
endforeach()
install(TARGETS GraphicsEngineContracts EXPORT GraphicsEngineTargets ${_ge_install})
install(EXPORT GraphicsEngineTargets NAMESPACE GraphicsEngine::
    DESTINATION lib/cmake/GraphicsEngine ${_ge_install})
configure_package_config_file(cmake/GraphicsEngineConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineConfig.cmake"
    INSTALL_DESTINATION lib/cmake/GraphicsEngine)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineConfigVersion.cmake"
    DESTINATION lib/cmake/GraphicsEngine ${_ge_install})
unset(_ge_install)
