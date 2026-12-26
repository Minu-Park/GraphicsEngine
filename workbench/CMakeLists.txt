include("${CMAKE_CURRENT_LIST_DIR}/fixtures.cmake")

find_package(Qt6 6.12 REQUIRED COMPONENTS GuiPrivate)

add_executable(GeWorkbench
    main.cpp
    WorkbenchWindow.cpp WorkbenchWindow.h
    WorkbenchAdapter.cpp WorkbenchAdapter.h
    tests/WorkbenchExercise.h tests/WorkbenchPixels.h
    tests/WorkbenchRhiChecks.cpp tests/WorkbenchRhiChecks.h
)
target_link_libraries(GeWorkbench PRIVATE
    GeWorkbenchFixtures GraphicsEngine::Cpu GraphicsEngine::RenderInput GraphicsEngine::Viewer GraphicsEngine::Engine
    Qt6::Widgets Qt6::GuiPrivate
)

add_executable(GeWorkbenchFixtureTests tests/WorkbenchFixtureTests.cpp)
set_target_properties(GeWorkbenchFixtureTests PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_link_libraries(GeWorkbenchFixtureTests PRIVATE GeWorkbenchFixtures)
add_test(NAME GeWorkbenchFixtureTests COMMAND GeWorkbenchFixtureTests)

# The default fixture preset is display-free. Native widget checks run in
# non-activating windows; the 2D raster oracle also runs on Qt offscreen.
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
# Match the main CMake test runtime: on Windows the Viewer also needs the VTK
# file-codec runtime beside Qt, or its tests fail to load with 0xc0000135.
if(WIN32)
    set(_workbench_runtime_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    if(_ge_vtk_components)
        list(APPEND _workbench_runtime_paths "PATH=path_list_prepend:$<TARGET_FILE_DIR:VTK::CommonCore>")
    endif()
    set_tests_properties(${_workbench_native_tests} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=windows"
        ENVIRONMENT_MODIFICATION "${_workbench_runtime_paths}")
endif()
if(WIN32)
    set_tests_properties(GeWorkbenchImagePixels PROPERTIES
        ENVIRONMENT_MODIFICATION "${_workbench_runtime_paths}")
endif()

# Native RHI checks merged from the former standalone RHI workbench. These
# require a desktop/window-system display (Cocoa, Windows D3D11 or Xcb/Vulkan).
add_test(NAME GeWorkbenchRhiNative COMMAND GeWorkbench --verify-rhi-native)
add_test(NAME GeWorkbenchPointPick COMMAND GeWorkbench --verify-point-pick)
add_test(NAME GeWorkbenchPointSizeUploadReuse COMMAND GeWorkbench --verify-point-size-uploads)
add_test(NAME GeWorkbenchSurfacePick COMMAND GeWorkbench --verify-surface-pick)
add_test(NAME GeWorkbenchPixelGridPick COMMAND GeWorkbench --verify-pixelgrid-pick)
add_test(NAME GeWorkbenchUnsignedScalarPick COMMAND GeWorkbench --verify-scalar-image-pick unsigned)
add_test(NAME GeWorkbenchSignedScalarPick COMMAND GeWorkbench --verify-scalar-image-pick signed)
set(_workbench_rhi_tests GeWorkbenchRhiNative GeWorkbenchPointPick GeWorkbenchPointSizeUploadReuse
    GeWorkbenchSurfacePick GeWorkbenchPixelGridPick GeWorkbenchUnsignedScalarPick GeWorkbenchSignedScalarPick)
set_tests_properties(${_workbench_rhi_tests} PROPERTIES LABELS native RUN_SERIAL TRUE TIMEOUT 16)
if(APPLE)
    set_tests_properties(${_workbench_rhi_tests} PROPERTIES ENVIRONMENT
        "QT_QPA_PLATFORM=cocoa;QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM=1")
endif()
if(WIN32)
    set_tests_properties(${_workbench_rhi_tests} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=windows"
        ENVIRONMENT_MODIFICATION "${_workbench_runtime_paths}")
endif()
