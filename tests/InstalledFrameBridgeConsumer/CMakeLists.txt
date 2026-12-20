cmake_minimum_required(VERSION 3.24)
project(InstalledFrameBridgeConsumer LANGUAGES CXX)

set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt5 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_Qt6 ON)
set(CMAKE_DISABLE_FIND_PACKAGE_VTK ON)

find_package(GraphicsEngineFrameBridge "${framebridgeVersion}" EXACT CONFIG REQUIRED
    PATHS "${framebridgePrefix}" NO_DEFAULT_PATH)
add_executable(InstalledFrameBridgeConsumer main.cpp)
target_compile_features(InstalledFrameBridgeConsumer PRIVATE cxx_std_17)
target_link_libraries(InstalledFrameBridgeConsumer PRIVATE GraphicsEngine::FrameBridge)

enable_testing()
add_test(NAME InstalledFrameBridgeConsumer COMMAND InstalledFrameBridgeConsumer)
add_test(NAME InstalledFrameBridgeTransaction COMMAND InstalledFrameBridgeConsumer --transaction)
set_tests_properties(InstalledFrameBridgeConsumer InstalledFrameBridgeTransaction PROPERTIES TIMEOUT 35)
if(WIN32)
    set_property(TEST InstalledFrameBridgeConsumer InstalledFrameBridgeTransaction PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${framebridgePrefix}/bin")
endif()
