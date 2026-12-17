add_library(GeWorkbenchFixtures STATIC WorkbenchFixtures.cpp WorkbenchFixtures.h)
set_target_properties(GeWorkbenchFixtures PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GeWorkbenchFixtures PUBLIC GraphicsEngine::Contracts)
target_include_directories(GeWorkbenchFixtures PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(GeWorkbench
    main.cpp
    WorkbenchWindow.cpp WorkbenchWindow.h
    WorkbenchAdapter.cpp WorkbenchAdapter.h
)
target_link_libraries(GeWorkbench PRIVATE
    GeWorkbenchFixtures GraphicsEngine::Cpu GraphicsEngine::RenderInput GraphicsEngine::Viewer Qt6::Widgets
)

add_executable(GeWorkbenchFixtureTests tests/WorkbenchFixtureTests.cpp)
set_target_properties(GeWorkbenchFixtureTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GeWorkbenchFixtureTests PRIVATE GeWorkbenchFixtures)
add_test(NAME GeWorkbenchFixtureTests COMMAND GeWorkbenchFixtureTests)
