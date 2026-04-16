cmake_minimum_required(VERSION 3.21)

project(GraphicsEngine
    VERSION 0.1.0
    DESCRIPTION "Qt + VTK based graphics engine for generic 2D/3D range visualization."
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)
find_package(VTK REQUIRED COMPONENTS
    CommonCore
    CommonDataModel
    FiltersCore
    ImagingCore
    IOGeometry
    IOPLY
    IOXML
    InteractionStyle
    RenderingCore
    RenderingOpenGL2
    RenderingAnnotation
    RenderingContextOpenGL2
    GUISupportQt
)

qt_add_executable(GraphicsEngine
    src/main.cpp
    src/app/MainWindow.cpp
    src/app/MainWindow.h
    src/engine/GraphicsEngine.cpp
    src/engine/GraphicsEngine.h
    src/engine/GraphicsEngineTypes.h
    src/engine/backends/ImageViewBackend.cpp
    src/engine/backends/ImageViewBackend.h
    src/engine/backends/VtkViewBackend.cpp
    src/engine/backends/VtkViewBackend.h
    src/engine/io/SceneFileLoader.cpp
    src/engine/io/SceneFileLoader.h
    src/mqit/Modules/CrosshairWidget.cpp
    src/mqit/Modules/CrosshairWidget.h
    src/mqit/Modules/Graph.cpp
    src/mqit/Modules/Graph.h
    src/mqit/Modules/GraphicsItem.h
    src/mqit/Modules/GraphicsScene.cpp
    src/mqit/Modules/GraphicsScene.h
    src/mqit/Modules/GraphicsSetting.cpp
    src/mqit/Modules/GraphicsSetting.h
    src/mqit/Modules/GraphicsView.cpp
    src/mqit/Modules/GraphicsView.h
    src/mqit/Modules/GraphicsWidget.cpp
    src/mqit/Modules/GraphicsWidget.h
    src/mqit/Modules/HandlerItem.cpp
    src/mqit/Modules/HandlerItem.h
    src/mqit/Modules/HistogramWidget.cpp
    src/mqit/Modules/HistogramWidget.h
    src/mqit/Modules/ImageTools.cpp
    src/mqit/Modules/ImageTools.h
    src/mqit/Modules/LineProfileItem.cpp
    src/mqit/Modules/LineProfileItem.h
    src/mqit/Modules/TiffReader.h
    src/mqit/Resources/Resources.qrc
    src/graphics/GraphicsWidget.cpp
    src/graphics/GraphicsWidget.h
    src/graphics/GraphicsData.h
    src/graphics/GraphicsViewMode.h
)

find_package(TIFF QUIET)
if(TIFF_FOUND)
    target_compile_definitions(GraphicsEngine PRIVATE TIFF_ENABLED)
    target_link_libraries(GraphicsEngine PRIVATE TIFF::TIFF)
endif()

target_include_directories(GraphicsEngine
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/mqit
)

target_link_libraries(GraphicsEngine
    PRIVATE
        Qt6::Widgets
        VTK::CommonCore
        VTK::CommonDataModel
        VTK::FiltersCore
        VTK::ImagingCore
        VTK::IOGeometry
        VTK::IOPLY
        VTK::IOXML
        VTK::InteractionStyle
        VTK::RenderingCore
        VTK::RenderingOpenGL2
        VTK::RenderingAnnotation
        VTK::RenderingContextOpenGL2
        VTK::GUISupportQt
)

if(TARGET VTK::GUISupportQt)
    vtk_module_autoinit(
        TARGETS GraphicsEngine
        MODULES
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::FiltersCore
            VTK::ImagingCore
            VTK::IOGeometry
            VTK::IOPLY
            VTK::IOXML
            VTK::InteractionStyle
            VTK::RenderingCore
            VTK::RenderingOpenGL2
            VTK::RenderingAnnotation
            VTK::RenderingContextOpenGL2
            VTK::GUISupportQt
    )
endif()
