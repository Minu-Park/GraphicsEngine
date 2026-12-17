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

# The default fixture preset is display-free; these are opt-in native window
# smokes for source admission, Surface3D mode and the data/lifetime exercise.
add_test(NAME GeWorkbenchLaunchSmoke COMMAND GeWorkbench --smoke --quit-after-ms 25000)
add_test(NAME GeWorkbenchSurfaceSmoke COMMAND GeWorkbench --smoke --range --quit-after-ms 45000)
add_test(NAME GeWorkbenchExercise COMMAND GeWorkbench --exercise --quit-after-ms 25000)
set(_workbench_native_tests GeWorkbenchLaunchSmoke GeWorkbenchSurfaceSmoke GeWorkbenchExercise)
set_tests_properties(${_workbench_native_tests} PROPERTIES RUN_SERIAL TRUE TIMEOUT 55)
if(WIN32)
    set_tests_properties(${_workbench_native_tests} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=windows"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>")
endif()
