cmake_minimum_required(VERSION 3.21)
project(InstalledMeshProjectionConsumer LANGUAGES CXX)

set(CMAKE_DISABLE_FIND_PACKAGE_Qt5 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt6 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_OpenGL ON)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)

if(NOT DEFINED mesh_request)
    set(mesh_request 2.0.0)
endif()
set(version_mode EXACT)
if(mesh_allow_compatible)
    set(version_mode)
endif()
find_package(GraphicsEngineMeshProjection ${mesh_request} ${version_mode} CONFIG REQUIRED
    PATHS "${staged_prefix}" NO_DEFAULT_PATH)
if(TARGET GraphicsEngine::Viewer OR TARGET GraphicsEngine::Engine OR TARGET GraphicsEngine::FrameWire OR TARGET Qt6::Core)
    message(FATAL_ERROR "The mesh SDK unexpectedly discovered Engine, FrameWire or Qt")
endif()
# A full VTK installation may define imported rendering targets even when
# only Common modules are requested. Reject actual dependency edges, not
# dormant imports; run.cmake also checks the complete runtime closure.
get_target_property(mesh_dependencies GraphicsEngine::MeshProjection INTERFACE_LINK_LIBRARIES)
if(mesh_dependencies MATCHES "(Qt[56]?::|VTK::(Rendering|Interaction|Views|GUISupport)|OpenGL::)")
    message(FATAL_ERROR "Unexpected mesh target dependencies: ${mesh_dependencies}")
endif()
# Compile a reference ray with only VTK Common headers. The executable
# still links the installed MeshProjection target as its sole direct SDK
# dependency; the object itself contributes no extra link interface.
add_library(legacy_ray OBJECT legacy_ray.cpp)
target_link_libraries(legacy_ray PRIVATE GraphicsEngine::Contracts VTK::CommonCore VTK::CommonDataModel)
add_executable(mesh_projection main.cpp $<TARGET_OBJECTS:legacy_ray>)
target_link_libraries(mesh_projection PRIVATE GraphicsEngine::MeshProjection)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/paths-$<CONFIG>.cmake" CONTENT
    "set(mesh_archive [[$<TARGET_FILE:GraphicsEngine::MeshProjection>]])\nset(mesh_program [[$<TARGET_FILE:mesh_projection>]])\n")
enable_testing()
add_test(NAME InstalledMeshProjectionConsumer COMMAND mesh_projection)
