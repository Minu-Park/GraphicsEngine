# Shared demo inputs, not a dependency of either renderer implementation.
add_library(GeWorkbenchFixtures STATIC
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchFixtures.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchFixtures.h")
set_target_properties(GeWorkbenchFixtures PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GeWorkbenchFixtures PUBLIC GraphicsEngine::RenderInput)
target_include_directories(GeWorkbenchFixtures PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
