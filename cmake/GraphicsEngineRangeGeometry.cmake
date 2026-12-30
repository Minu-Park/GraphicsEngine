# Geometry writes into the caller's Contracts-only frame builder. Large grids
# use the worker pool of the CPU library in every profile.
add_library(GraphicsEngineRangeGeometry STATIC
    src/data/GraphicsRangeGeometry.cpp src/data/GraphicsRangeGeometry.h)
add_library(GraphicsEngine::RangeGeometry ALIAS GraphicsEngineRangeGeometry)
set_target_properties(GraphicsEngineRangeGeometry PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_include_directories(GraphicsEngineRangeGeometry PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(GraphicsEngineRangeGeometry PUBLIC GraphicsEngine::Contracts GraphicsEngine::Cpu)
graphicsengine_assert_no_qt_or_vtk(GraphicsEngineRangeGeometry)

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineRangeGeometryTests tests/GraphicsRangeGeometryTests.cpp)
    set_target_properties(GraphicsEngineRangeGeometryTests PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(GraphicsEngineRangeGeometryTests PRIVATE GRAPHICSENGINE_TEST_PRIVATE_RANGE_GEOMETRY)
    target_link_libraries(GraphicsEngineRangeGeometryTests PRIVATE GraphicsEngine::RangeGeometry)
    add_test(NAME GraphicsEngineRangeGeometryTests COMMAND GraphicsEngineRangeGeometryTests)

    # Exercise the real write loops with a deterministic cancellation pulse.
    # Compile the injection only here, never in the library.
    add_executable(GraphicsEngineRangeGeometryCancellationTests
        tests/GraphicsRangeGeometryCancellationTests.cpp src/data/GraphicsRangeGeometry.cpp)
    set_target_properties(GraphicsEngineRangeGeometryCancellationTests PROPERTIES
        AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    target_compile_definitions(GraphicsEngineRangeGeometryCancellationTests PRIVATE
        GRAPHICSENGINE_TEST_POINT_CLOUD_WRITE_CANCEL GRAPHICSENGINE_TEST_PROJECTION_CANCEL)
    target_include_directories(GraphicsEngineRangeGeometryCancellationTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(GraphicsEngineRangeGeometryCancellationTests PRIVATE GraphicsEngine::Contracts GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineRangeGeometryCancellationTests
        COMMAND GraphicsEngineRangeGeometryCancellationTests)
    # The test waits for a second writer, so a write phase on one thread never ends.
    set_tests_properties(GraphicsEngineRangeGeometryCancellationTests PROPERTIES TIMEOUT 180)
endif()
