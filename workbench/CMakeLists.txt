include("${CMAKE_CURRENT_LIST_DIR}/fixtures.cmake")

add_executable(GeWorkbench
    main.cpp
    WorkbenchWindow.cpp WorkbenchWindow.h
    WorkbenchAdapter.cpp WorkbenchAdapter.h
    tests/WorkbenchExercise.h tests/WorkbenchPixels.h
)
target_link_libraries(GeWorkbench PRIVATE
    GeWorkbenchFixtures GraphicsEngine::Cpu GraphicsEngine::RenderInput GraphicsEngine::Viewer GraphicsEngine::Engine
    Qt6::Widgets Qt6::OpenGLWidgets VTK::CommonDataModel
)

add_executable(GeWorkbenchFixtureTests tests/WorkbenchFixtureTests.cpp)
set_target_properties(GeWorkbenchFixtureTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GeWorkbenchFixtureTests PRIVATE GeWorkbenchFixtures)
add_test(NAME GeWorkbenchFixtureTests COMMAND GeWorkbenchFixtureTests)

# The default fixture preset is display-free. Native widget checks run in
# non-activating hidden windows; the raster oracle also runs on Qt offscreen.
add_test(NAME GeWorkbenchLaunchSmoke COMMAND GeWorkbench --smoke --quit-after-ms 25000)
add_test(NAME GeWorkbenchSurfaceSmoke COMMAND GeWorkbench --smoke --range --quit-after-ms 45000)
add_test(NAME GeWorkbenchExercise COMMAND GeWorkbench --exercise --quit-after-ms 25000)
set(_workbench_native_tests GeWorkbenchLaunchSmoke GeWorkbenchSurfaceSmoke GeWorkbenchExercise)
if(APPLE)
    add_test(NAME GeWorkbenchSurfacePixels COMMAND GeWorkbench --verify-pixels surface --quit-after-ms 25000)
    list(APPEND _workbench_native_tests GeWorkbenchSurfacePixels)
    set_tests_properties(${_workbench_native_tests} PROPERTIES ENVIRONMENT
        "QT_QPA_PLATFORM=cocoa;QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM=1")
endif()
add_test(NAME GeWorkbenchImagePixels COMMAND GeWorkbench --verify-pixels image --quit-after-ms 15000)
set_tests_properties(GeWorkbenchImagePixels PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 25)
set_tests_properties(${_workbench_native_tests} PROPERTIES RUN_SERIAL TRUE TIMEOUT 55)
if(WIN32)
    set_tests_properties(${_workbench_native_tests} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=windows"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>")
endif()
if(WIN32)
    set_tests_properties(GeWorkbenchImagePixels PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>")
endif()
