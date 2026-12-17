cmake_minimum_required(VERSION 3.21)
project(InstalledRangeGeometryConsumer LANGUAGES CXX)

set(CMAKE_DISABLE_FIND_PACKAGE_Qt5 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt6 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_VTK ON)
set(CMAKE_DISABLE_FIND_PACKAGE_OpenMP ON)
if(staged_prefix)
    find_package(GraphicsEngineRangeGeometry CONFIG REQUIRED PATHS "${staged_prefix}" NO_DEFAULT_PATH)
else()
    find_package(GraphicsEngineRangeGeometry CONFIG REQUIRED)
endif()

get_target_property(geometry_requires GraphicsEngine::RangeGeometry INTERFACE_LINK_LIBRARIES)
get_target_property(contracts_requires GraphicsEngine::Contracts INTERFACE_LINK_LIBRARIES)
if(NOT geometry_requires STREQUAL "GraphicsEngine::Contracts" OR contracts_requires
   OR TARGET GraphicsEngine::Engine OR TARGET GraphicsEngine::FrameWire)
    message(FATAL_ERROR "RangeGeometry must link only the installed Contracts target")
endif()

add_executable(range_geometry_consumer ../GraphicsRangeGeometryTests.cpp)
target_link_libraries(range_geometry_consumer PRIVATE GraphicsEngine::RangeGeometry)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/paths-$<CONFIG>.cmake" CONTENT
    "set(archive [[$<TARGET_FILE:GraphicsEngine::RangeGeometry>]])\nset(program [[$<TARGET_FILE:range_geometry_consumer>]])\n")

enable_testing()
add_test(NAME InstalledRangeGeometryConsumer COMMAND range_geometry_consumer)
