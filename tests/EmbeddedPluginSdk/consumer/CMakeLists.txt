cmake_minimum_required(VERSION 3.21)
project(GraphicsFrameConsumer LANGUAGES CXX)

find_package(GraphicsEngine CONFIG REQUIRED PATHS "${prefix}" NO_DEFAULT_PATH)
get_property(imported DIRECTORY PROPERTY IMPORTED_TARGETS)
if(NOT imported STREQUAL "GraphicsEngine::Contracts")
    message(FATAL_ERROR "Unexpected targets in the GraphicsEngine package: ${imported}")
endif()

# Two translation units: the headers must not define a symbol twice.
add_executable(graphics_frame_consumer main.cpp producer.cpp)
target_link_libraries(graphics_frame_consumer PRIVATE GraphicsEngine::Contracts)
enable_testing()
add_test(NAME GraphicsFrameConsumer COMMAND graphics_frame_consumer)
