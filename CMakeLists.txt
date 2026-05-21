cmake_minimum_required(VERSION 3.21)

project(GraphicsEngine
    VERSION 0.1.0
    DESCRIPTION "Qt + VTK based graphics engine for generic 2D/3D range visualization."
    LANGUAGES CXX
)

include(CheckCXXSourceCompiles)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Force DT_RPATH instead of DT_RUNPATH to resolve transitive dependencies (e.g. VTK -> Qt)
add_link_options("-Wl,--disable-new-dtags")

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Xml Concurrent OpenGL)

if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "AppleClang")
    foreach(_graphicsengine_omp_prefix IN ITEMS /opt/homebrew/opt/libomp /usr/local/opt/libomp)
        if(EXISTS "${_graphicsengine_omp_prefix}/include/omp.h"
            AND EXISTS "${_graphicsengine_omp_prefix}/lib/libomp.dylib")
            set(OpenMP_CXX_FLAGS "-Xpreprocessor -fopenmp -I${_graphicsengine_omp_prefix}/include" CACHE STRING "" FORCE)
            set(OpenMP_CXX_LIB_NAMES "libomp" CACHE STRING "" FORCE)
            set(OpenMP_libomp_LIBRARY "${_graphicsengine_omp_prefix}/lib/libomp.dylib" CACHE FILEPATH "" FORCE)
            break()
        endif()
    endforeach()
endif()
find_package(OpenMP REQUIRED COMPONENTS CXX)

find_package(VTK REQUIRED COMPONENTS
    CommonCore
    CommonDataModel
    FiltersCore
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
    src/engine/GraphicsEngine.cpp
    src/engine/GraphicsEngine.h
    src/engine/GraphicsSceneTypes.h
    src/engine/adapters/Basler/Blaze/BlazeScene3DAdapter.cpp
    src/engine/adapters/Basler/Blaze/BlazeScene3DAdapter.h
    src/engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.cpp
    src/engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.h
    src/engine/chrome/GraphicsEngineChrome.cpp
    src/engine/chrome/GraphicsEngineChrome.h
    src/engine/color/ColorLayerCatalog.cpp
    src/engine/color/ColorLayerCatalog.h
    src/engine/backends/ImageViewBackend.cpp
    src/engine/backends/ImageViewBackend.h
    src/engine/backends/ImageDisplayTransform.cpp
    src/engine/backends/ImageDisplayTransform.h
    src/engine/range/RangeFrameImageConverter.cpp
    src/engine/range/RangeFrameImageConverter.h
    src/engine/range/RangeFramePointCloudBuilder.cpp
    src/engine/range/RangeFramePointCloudBuilder.h
    src/engine/backends/VtkViewBackend.cpp
    src/engine/backends/VtkViewBackend.h
    src/engine/io/GraphicsInputFileLoader.cpp
    src/engine/io/GraphicsInputFileLoader.h
    src/engine/analysis/AnalysisDataBuilder.cpp
    src/engine/analysis/AnalysisDataBuilder.h
    src/engine/analysis/AnalysisDialogManager.cpp
    src/engine/analysis/AnalysisDialogManager.h
    src/engine/analysis/AnalysisTypes.h
    src/graphics/data/GraphicsData.h
    src/graphics/data/GraphicsRenderOptions.h
    src/graphics/plot/PlotViewWidget.cpp
    src/graphics/plot/PlotViewWidget.h
    src/graphics/plot/StatisticsTableWidget.cpp
    src/graphics/plot/StatisticsTableWidget.h
    src/graphics/image/ImageOverlayScrollBarController.cpp
    src/graphics/image/ImageOverlayScrollBarController.h
    src/graphics/image/ImageViewWidget.cpp
    src/graphics/image/ImageViewWidget.h
    src/graphics/image/LineProfileOverlayController.cpp
    src/graphics/image/LineProfileOverlayController.h
    src/graphics/vtk/VtkViewWidget.cpp
    src/graphics/vtk/VtkViewWidget.h
    src/graphics/vtk/pointcloud/PointCloudRenderPath.cpp
    src/graphics/vtk/pointcloud/PointCloudRenderPath.h
    src/graphics/vtk/surface/SurfaceRenderPath.cpp
    src/graphics/vtk/surface/SurfaceRenderPath.h
    resources/Resources.qrc
)

find_package(TIFF QUIET)
if(TIFF_FOUND)
    set(CMAKE_REQUIRED_LIBRARIES TIFF::TIFF)
    set(CMAKE_REQUIRED_INCLUDES ${TIFF_INCLUDE_DIRS})
    check_cxx_source_compiles("
        #include <tiffio.h>
        int main()
        {
            TIFF* tiff = TIFFOpen(\"__graphicsengine_tiff_probe_missing__.tiff\", \"r\");
            if (tiff != nullptr)
            {
                TIFFClose(tiff);
            }
            return 0;
        }
    " GRAPHICSENGINE_TIFF_LINKS)
    unset(CMAKE_REQUIRED_LIBRARIES)
    unset(CMAKE_REQUIRED_INCLUDES)

    if(GRAPHICSENGINE_TIFF_LINKS)
        target_compile_definitions(GraphicsEngine PRIVATE GRAPHICSENGINE_HAS_TIFF=1)
        target_link_libraries(GraphicsEngine PRIVATE TIFF::TIFF)
        message(STATUS "TIFF image loading enabled")
    else()
        message(WARNING "TIFF found but link probe failed; TIFF image loading disabled")
    endif()
else()
    message(STATUS "TIFF not found; TIFF image loading disabled")
endif()

target_include_directories(GraphicsEngine
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

set(GRAPHICSENGINE_GOPXL_SDK_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/Gocator/GoPxL-SDK"
    CACHE PATH
    "Path to GoPxL SDK."
)

if(EXISTS "${GRAPHICSENGINE_GOPXL_SDK_DIR}/include" AND EXISTS "${GRAPHICSENGINE_GOPXL_SDK_DIR}/lib")
    find_library(GRAPHICSENGINE_GOPXL_KAPI_LIBRARY
        NAMES kApi
        PATHS "${GRAPHICSENGINE_GOPXL_SDK_DIR}/lib"
        NO_DEFAULT_PATH
    )
    find_library(GRAPHICSENGINE_GOPXL_GOAPI_LIBRARY
        NAMES GoApi
        PATHS "${GRAPHICSENGINE_GOPXL_SDK_DIR}/lib"
        NO_DEFAULT_PATH
    )
    find_library(GRAPHICSENGINE_GOPXL_SDK_LIBRARY
        NAMES GoPxLSdk
        PATHS "${GRAPHICSENGINE_GOPXL_SDK_DIR}/lib"
        NO_DEFAULT_PATH
    )

    if(GRAPHICSENGINE_GOPXL_KAPI_LIBRARY
        AND GRAPHICSENGINE_GOPXL_GOAPI_LIBRARY
        AND GRAPHICSENGINE_GOPXL_SDK_LIBRARY)
        target_sources(GraphicsEngine PRIVATE
            src/engine/adapters/LMI/Gocator/GocatorDataSetScene3DAdapter.cpp
            src/engine/adapters/LMI/Gocator/GocatorDataSetScene3DAdapter.h
        )
        target_compile_definitions(GraphicsEngine PRIVATE GRAPHICSENGINE_HAS_GOPXL=1)
        target_include_directories(GraphicsEngine SYSTEM PRIVATE
            "${GRAPHICSENGINE_GOPXL_SDK_DIR}/include/kApi"
            "${GRAPHICSENGINE_GOPXL_SDK_DIR}/include/GoApi"
            "${GRAPHICSENGINE_GOPXL_SDK_DIR}/include/GoPxLSdk"
        )
        target_link_libraries(GraphicsEngine PRIVATE
            "${GRAPHICSENGINE_GOPXL_KAPI_LIBRARY}"
            "${GRAPHICSENGINE_GOPXL_GOAPI_LIBRARY}"
            "${GRAPHICSENGINE_GOPXL_SDK_LIBRARY}"
        )
        set_property(TARGET GraphicsEngine APPEND PROPERTY BUILD_RPATH "${GRAPHICSENGINE_GOPXL_SDK_DIR}/lib")
        message(STATUS "GoPxL Gocator adapter support enabled: ${GRAPHICSENGINE_GOPXL_SDK_DIR}")
    else()
        message(WARNING "GoPxL SDK headers found but libraries missing; Gocator live input support disabled")
    endif()
else()
    message(STATUS "GoPxL SDK not found; Gocator live input support disabled")
endif()

target_link_libraries(GraphicsEngine
    PRIVATE
        Qt6::Widgets
        Qt6::Concurrent
        -Wl,--no-as-needed
        Qt6::OpenGL
        -Wl,--as-needed
        VTK::CommonCore
        VTK::CommonDataModel
        VTK::FiltersCore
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

target_link_libraries(GraphicsEngine PRIVATE OpenMP::OpenMP_CXX)
target_compile_definitions(GraphicsEngine PRIVATE GRAPHICSENGINE_HAS_OPENMP=1)

if(TARGET VTK::GUISupportQt)
    vtk_module_autoinit(
        TARGETS GraphicsEngine
        MODULES
            VTK::CommonCore
            VTK::CommonDataModel
            VTK::FiltersCore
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

add_subdirectory(Camera/C++)
target_link_libraries(${PROJECT_NAME} PRIVATE Camera)

add_subdirectory(Gocator)
target_link_libraries(${PROJECT_NAME} PRIVATE gocator_core)

# Force DT_RPATH instead of DT_RUNPATH by placing disable-new-dtags at the very end of the link command
target_link_libraries(${PROJECT_NAME} PRIVATE "-Wl,--disable-new-dtags")
