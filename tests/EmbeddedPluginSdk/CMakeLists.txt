cmake_minimum_required(VERSION 3.21)
project(EmbeddedPluginSdk LANGUAGES C CXX)

set(GRAPHICSENGINE_PROFILE DEFAULT)
set(GRAPHICSENGINE_BUILD_RENDERER OFF)
add_subdirectory("${ge_source}" graphicsengine)
if(NOT TARGET GraphicsEngine::Contracts OR NOT TARGET GraphicsEngine::RenderInput)
    message(FATAL_ERROR "Embedded GE must still provide the in-tree Contracts and RenderInput targets")
endif()
