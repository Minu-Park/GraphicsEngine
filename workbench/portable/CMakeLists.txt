include("${CMAKE_CURRENT_LIST_DIR}/../fixtures.cmake")

add_library(GeWorkbenchPortableBackend STATIC PortableRender.cpp Raster.cpp)
target_link_libraries(GeWorkbenchPortableBackend PUBLIC GraphicsEngine::RenderInput)

add_executable(GraphicsEngineWorkbenchPortable main.cpp)
target_link_libraries(GraphicsEngineWorkbenchPortable PRIVATE GeWorkbenchPortableBackend GeWorkbenchFixtures GraphicsEngine::Engine GraphicsEngine::Cpu)

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineWorkbenchPortableTests PortableRenderTests.cpp)
    target_link_libraries(GraphicsEngineWorkbenchPortableTests PRIVATE GeWorkbenchPortableBackend GeWorkbenchFixtures GraphicsEngine::Engine GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineWorkbenchPortableTests COMMAND GraphicsEngineWorkbenchPortableTests)
    add_test(NAME GraphicsEngineWorkbenchPortableCliTests COMMAND "${CMAKE_COMMAND}"
        -DWORKBENCH=$<TARGET_FILE:GraphicsEngineWorkbenchPortable>
        -DPROOF_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-proof
        -P "${CMAKE_CURRENT_SOURCE_DIR}/PortableCliTests.cmake")
endif()
