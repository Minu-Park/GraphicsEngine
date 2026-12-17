# Geometry writes into the caller's Contracts-only frame builder. The normal
# renderer preserves its existing OpenMP execution; HEADLESS needs no runtime.
add_library(GraphicsEngineRangeGeometry STATIC
    src/data/GraphicsRangeGeometry.cpp src/data/GraphicsRangeGeometry.h)
add_library(GraphicsEngine::RangeGeometry ALIAS GraphicsEngineRangeGeometry)
set_target_properties(GraphicsEngineRangeGeometry PROPERTIES
    EXPORT_NAME RangeGeometry
    POSITION_INDEPENDENT_CODE ON
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GraphicsEngineRangeGeometry PUBLIC GraphicsEngine::Contracts)
if(NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    target_link_libraries(GraphicsEngineRangeGeometry PRIVATE OpenMP::OpenMP_CXX)
endif()
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineRangeGeometry)

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineRangeGeometryTests tests/GraphicsRangeGeometryTests.cpp)
    set_target_properties(GraphicsEngineRangeGeometryTests PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(GraphicsEngineRangeGeometryTests PRIVATE GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY)
    target_link_libraries(GraphicsEngineRangeGeometryTests PRIVATE GraphicsEngine::RangeGeometry)
    add_test(NAME GraphicsEngineRangeGeometryTests COMMAND GraphicsEngineRangeGeometryTests)
endif()

if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    install(FILES src/data/GraphicsRangeGeometry.h
        DESTINATION include/GraphicsEngine/data COMPONENT RangeGeometrySDK)
    install(TARGETS GraphicsEngineRangeGeometry EXPORT GraphicsEngineRangeGeometryTargets
        ARCHIVE DESTINATION lib COMPONENT RangeGeometrySDK)
    install(EXPORT GraphicsEngineRangeGeometryTargets NAMESPACE GraphicsEngine::
        DESTINATION lib/cmake/GraphicsEngineRangeGeometry COMPONENT RangeGeometrySDK)
    configure_package_config_file(cmake/GraphicsEngineRangeGeometryConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRangeGeometryConfig.cmake"
        INSTALL_DESTINATION lib/cmake/GraphicsEngineRangeGeometry)
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRangeGeometryConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRangeGeometryConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GraphicsEngineRangeGeometryConfigVersion.cmake"
        DESTINATION lib/cmake/GraphicsEngineRangeGeometry COMPONENT RangeGeometrySDK)
endif()
