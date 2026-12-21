# Pure C++ 2D orthographic triangle rasterization; no Qt or VTK dependencies.
# Both the existing Viewer and the standalone HEADLESS SDK use this body.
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
    PUBLIC GraphicsEngine::RangeGeometry)
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineMeshProjection)

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineMeshProjectionTests tests/GraphicsMeshProjectionTests.cpp)
    set_target_properties(GraphicsEngineMeshProjectionTests PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_link_libraries(GraphicsEngineMeshProjectionTests PRIVATE GraphicsEngine::MeshProjection)
    graphicsengine_assert_no_qt_or_vtk(GraphicsEngineMeshProjectionTests)
    add_test(NAME GraphicsEngineMeshProjectionTests COMMAND GraphicsEngineMeshProjectionTests)
endif()

if(TARGET GraphicsEngineRangeGeometryCancellationTests)
    target_sources(GraphicsEngineRangeGeometryCancellationTests PRIVATE src/data/GraphicsMeshProjection.cpp)
    target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests
        PRIVATE GRAPHICSENGINE_TEST_MESH_PROJECTION_CANCEL)
    if(WIN32)
        target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    graphicsengine_assert_no_qt_or_vtk(GraphicsEngineRangeGeometryCancellationTests)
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
