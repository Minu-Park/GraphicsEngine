# Pure C++ 2D orthographic triangle rasterization; no Qt or VTK dependencies.
# The Viewer and HEADLESS consumers use this body.
add_library(GraphicsEngineMeshProjection STATIC
    src/data/GraphicsMeshProjection.cpp src/data/GraphicsMeshProjection.h)
add_library(GraphicsEngine::MeshProjection ALIAS GraphicsEngineMeshProjection)
set_target_properties(GraphicsEngineMeshProjection PROPERTIES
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
