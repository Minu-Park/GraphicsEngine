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

    # Exercise the real write loops with a deterministic cancellation pulse.
    # Compile the injection only here, never in the library or installed SDK.
    add_executable(GraphicsEngineRangeGeometryCancellationTests
        tests/GraphicsRangeGeometryCancellationTests.cpp src/data/GraphicsRangeGeometry.cpp)
    set_target_properties(GraphicsEngineRangeGeometryCancellationTests PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests PRIVATE
        GRAPHICSENGINE_TEST_POINT_CLOUD_WRITE_CANCEL GRAPHICSENGINE_TEST_PROJECTION_CANCEL)
    target_link_libraries(GraphicsEngineRangeGeometryCancellationTests PRIVATE GraphicsEngine::Contracts)
    if(NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
        target_link_libraries(GraphicsEngineRangeGeometryCancellationTests PRIVATE OpenMP::OpenMP_CXX)
    endif()
    add_test(NAME GraphicsEngineRangeGeometryCancellationTests
        COMMAND GraphicsEngineRangeGeometryCancellationTests)
    if(NOT GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
        # This oracle requires a real two-worker team, even in a shell that
        # constrains unrelated OpenMP workloads to one worker.
        set_tests_properties(GraphicsEngineRangeGeometryCancellationTests PROPERTIES
            ENVIRONMENT "OMP_THREAD_LIMIT=2")
    endif()
endif()

if(GRAPHICSENGINE_PROFILE STREQUAL "HEADLESS")
    install(FILES src/data/GraphicsRangeGeometry.h src/data/GraphicsReferencePlane.h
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
