cmake_minimum_required(VERSION 3.21)
project(GraphicsEngineRhiWorkbench LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Windows|Linux)$")
    message(FATAL_ERROR "The RHI workbench requires desktop macOS, Windows or Linux.")
endif()

# This separate, explicitly configured workbench does not change any DEFAULT
# Viewer or HEADLESS consumer dependency. Qt belongs to the tool, not GE's
# geometry targets; make any accidental VTK lookup a configure error.
set(GRAPHICSENGINE_PROFILE HEADLESS)
set(GRAPHICSENGINE_BUILD_RENDERER OFF)
set(GRAPHICSENGINE_BUILD_NATIVE_FRAMEPLANE OFF)
set(CMAKE_DISABLE_FIND_PACKAGE_VTK ON)
get_filename_component(ge_source "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_subdirectory("${ge_source}" "${CMAKE_CURRENT_BINARY_DIR}/engine" EXCLUDE_FROM_ALL)
include(../fixtures.cmake)

# Qt's QRhi/QShader private ABI is version-sensitive. Use the compiler, qsb,
# headers and runtime from the same Qt kit; this constraint is local to the tool.
find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets GuiPrivate ShaderTools)
qt_add_executable(GeRhiWorkbench
    main.cpp
    "${ge_source}/src/graphics/rhi/RhiDrawCore.cpp"
    "${ge_source}/src/graphics/rhi/RhiDrawCore.h")
set_target_properties(GeRhiWorkbench PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_link_libraries(GeRhiWorkbench PRIVATE
    GeWorkbenchFixtures GraphicsEngine::RangeGeometry Qt6::Widgets Qt6::GuiPrivate)

set(shader_dir "${ge_source}/src/graphics/rhi/shaders")
qt_add_shaders(GeRhiWorkbench ge_rhi_shaders
    PREFIX "/ge/rhi" BASE "${shader_dir}"
    GLSL "100 es,120,150" HLSL "50" MSL "12"
    FILES "${shader_dir}/rhi3d.vert" "${shader_dir}/rhi3d.frag")

enable_testing()
add_test(NAME GeRhiWorkbenchNative COMMAND GeRhiWorkbench --verify-native)
add_test(NAME GeRhiWorkbenchPointPick COMMAND GeRhiWorkbench --verify-point-pick)
add_test(NAME GeRhiWorkbenchPointSizeUploadReuse COMMAND GeRhiWorkbench --verify-point-size-uploads)
add_test(NAME GeRhiWorkbenchSurfacePick COMMAND GeRhiWorkbench --verify-surface-pick)
add_test(NAME GeRhiWorkbenchPixelGridPick COMMAND GeRhiWorkbench --verify-pixelgrid-pick)
add_test(NAME GeRhiWorkbenchUnsignedScalarPick COMMAND GeRhiWorkbench --verify-scalar-image-pick unsigned)
add_test(NAME GeRhiWorkbenchSignedScalarPick COMMAND GeRhiWorkbench --verify-scalar-image-pick signed)
set(native_cases GeRhiWorkbenchNative GeRhiWorkbenchPointPick GeRhiWorkbenchPointSizeUploadReuse
    GeRhiWorkbenchSurfacePick
    GeRhiWorkbenchPixelGridPick GeRhiWorkbenchUnsignedScalarPick GeRhiWorkbenchSignedScalarPick)
set_tests_properties(${native_cases} PROPERTIES LABELS native RUN_SERIAL TRUE TIMEOUT 16)
if(APPLE)
    set_tests_properties(${native_cases} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=cocoa")
endif()
