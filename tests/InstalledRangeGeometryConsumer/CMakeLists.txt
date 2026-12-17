cmake_minimum_required(VERSION 3.21)
project(InstalledRangeGeometryConsumer LANGUAGES CXX)

find_package(GraphicsEngineRangeGeometry CONFIG REQUIRED)
add_executable(range_geometry_consumer ../GraphicsRangeGeometryTests.cpp)
target_link_libraries(range_geometry_consumer PRIVATE GraphicsEngine::RangeGeometry)

enable_testing()
add_test(NAME InstalledRangeGeometryConsumer COMMAND range_geometry_consumer)
