add_library(GeWorkbenchPortableBackend STATIC PortableRender.cpp Raster.cpp ../WorkbenchFixtures.cpp)
target_include_directories(GeWorkbenchPortableBackend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(GeWorkbenchPortableBackend PUBLIC GraphicsEngine::RenderInput)

add_executable(GraphicsEngineWorkbenchPortable main.cpp)
target_link_libraries(GraphicsEngineWorkbenchPortable PRIVATE GeWorkbenchPortableBackend GraphicsEngine::Cpu)

if(GRAPHICSENGINE_BUILD_TESTS)
    add_executable(GraphicsEngineWorkbenchPortableTests PortableRenderTests.cpp)
    target_link_libraries(GraphicsEngineWorkbenchPortableTests PRIVATE GeWorkbenchPortableBackend GraphicsEngine::Cpu)
    add_test(NAME GraphicsEngineWorkbenchPortableTests COMMAND GraphicsEngineWorkbenchPortableTests)
endif()
