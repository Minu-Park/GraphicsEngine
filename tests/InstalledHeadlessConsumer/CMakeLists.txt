cmake_minimum_required(VERSION 3.21)
project(InstalledHeadlessConsumer LANGUAGES CXX)

# Discover the transitive Contracts dependency through FrameWire, not the source tree.
set(CMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH OFF)
set(CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH OFF)
set(CMAKE_FIND_USE_CMAKE_SYSTEM_PATH OFF)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_PACKAGE_ROOT_PATH OFF)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt5 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt6 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_VTK ON)
find_package(GraphicsEngineFrameWire CONFIG REQUIRED)
add_executable(wire wire.cpp)
target_link_libraries(wire PRIVATE GraphicsEngine::FrameWire)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/paths-$<CONFIG>.cmake" CONTENT
    "set(program [[$<TARGET_FILE:wire>]])\nset(archive [[$<TARGET_FILE:GraphicsEngine::FrameWire>]])\n")
