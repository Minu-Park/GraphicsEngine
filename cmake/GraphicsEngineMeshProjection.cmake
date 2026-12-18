# Concrete VTK data-model objects only; no GUI/OpenGL object-factory autoinit.
# Both the existing Viewer and the optional standalone SDK use this body.
add_library(GraphicsEngineMeshProjection STATIC
    src/data/GraphicsMeshProjection.cpp src/data/GraphicsMeshProjection.h)
add_library(GraphicsEngine::MeshProjection ALIAS GraphicsEngineMeshProjection)
set_target_properties(GraphicsEngineMeshProjection PROPERTIES
    EXPORT_NAME MeshProjection
    POSITION_INDEPENDENT_CODE ON
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
if(WIN32)
    # Preserve the former Viewer source's Windows-header macro settings.
    target_compile_definitions(GraphicsEngineMeshProjection PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_link_libraries(GraphicsEngineMeshProjection
    PUBLIC GraphicsEngine::RangeGeometry
    PRIVATE VTK::CommonCore VTK::CommonDataModel)
graphicsengine_assert_target_dependencies(GraphicsEngineMeshProjection FALSE TRUE)

if(TARGET GraphicsEngineRangeGeometryCancellationTests)
    # Add the real mesh projection to the existing test-only copy of the
    # geometry code when VTK compute is present; pure HEADLESS stays VTK-free.
    target_sources(GraphicsEngineRangeGeometryCancellationTests PRIVATE src/data/GraphicsMeshProjection.cpp)
    target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests
        PRIVATE GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL)
    if(WIN32)
        target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    target_link_libraries(GraphicsEngineRangeGeometryCancellationTests PRIVATE VTK::CommonCore VTK::CommonDataModel)
    graphicsengine_assert_target_dependencies(GraphicsEngineRangeGeometryCancellationTests FALSE TRUE)
endif()

if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    install(FILES src/data/GraphicsMeshProjection.h
        DESTINATION include/GraphicsEngine/data COMPONENT MeshProjectionSDK)
    install(TARGETS GraphicsEngineMeshProjection EXPORT GraphicsEngineMeshProjectionTargets
        ARCHIVE DESTINATION lib COMPONENT MeshProjectionSDK)
    install(EXPORT GraphicsEngineMeshProjectionTargets NAMESPACE GraphicsEngine::
        DESTINATION lib/cmake/GraphicsEngineMeshProjection COMPONENT MeshProjectionSDK)
    configure_package_config_file(cmake/GraphicsEngineMeshProjectionConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineMeshProjectionConfig.cmake"
        INSTALL_DESTINATION lib/cmake/GraphicsEngineMeshProjection)
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineMeshProjectionConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineMeshProjectionConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineMeshProjectionConfigVersion.cmake"
        DESTINATION lib/cmake/GraphicsEngineMeshProjection COMPONENT MeshProjectionSDK)
endif()
