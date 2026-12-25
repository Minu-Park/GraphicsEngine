include_guard(GLOBAL)

# Consumers can build the actual Qt presentation without configuring a renderer.
function(graphicsengine_add_presentation)
    if(TARGET GraphicsEngine::Presentation)
        return()
    endif()
    find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets)
    set(presentation_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    # Runtime builds place these objects in the existing engine library. Standalone
    # consumers get an ordinary archive without adding another runtime package.
    if(ARGV0 STREQUAL "MODULE")
        set(presentation_type OBJECT)
    else()
        set(presentation_type STATIC)
    endif()
    add_library(GraphicsEnginePresentation ${presentation_type}
        "${presentation_root}/src/engine/analysis/AnalysisPanelComposition.cpp"
        "${presentation_root}/src/engine/analysis/AnalysisPanelComposition.h"
        "${presentation_root}/src/engine/chrome/GraphicsEngineChrome.cpp"
        "${presentation_root}/src/engine/chrome/GraphicsEngineChrome.h"
        "${presentation_root}/src/engine/chrome/GraphicsEngineFrame.cpp"
        "${presentation_root}/src/engine/chrome/GraphicsEngineFrame.h"
        "${presentation_root}/src/engine/GraphicsMessageBox.cpp"
        "${presentation_root}/src/engine/GraphicsMessageBox.h"
        "${presentation_root}/src/engine/color/ColorLayerCatalog.cpp"
        "${presentation_root}/src/engine/color/ColorLayerCatalog.h"
        "${presentation_root}/src/graphics/ViewportOverlay.cpp"
        "${presentation_root}/src/graphics/ViewportOverlay.h"
        "${presentation_root}/src/graphics/image/ImageViewWidget.cpp"
        "${presentation_root}/src/graphics/image/ImageViewWidget.h"
        "${presentation_root}/src/graphics/image/ImageOverlayScrollBarController.cpp"
        "${presentation_root}/src/graphics/image/ImageOverlayScrollBarController.h"
        "${presentation_root}/src/graphics/image/LineProfileOverlayController.cpp"
        "${presentation_root}/src/graphics/image/LineProfileOverlayController.h"
        "${presentation_root}/src/engine/settings/GraphicsFrameBufferBar.cpp"
        "${presentation_root}/src/engine/settings/GraphicsFrameBufferBar.h"
        "${presentation_root}/src/engine/settings/GraphicsSettingsPanel.cpp"
        "${presentation_root}/src/engine/settings/GraphicsSettingsPanel.h"
        "${presentation_root}/src/engine/settings/GraphicsSettingsDialog.cpp"
        "${presentation_root}/src/engine/settings/GraphicsSettingsDialog.h"
        "${presentation_root}/src/graphics/plot/PlotViewWidget.cpp"
        "${presentation_root}/src/graphics/plot/PlotViewWidget.h"
        "${presentation_root}/src/graphics/plot/PlotReadoutWidget.cpp"
        "${presentation_root}/src/graphics/plot/PlotReadoutWidget.h"
        "${presentation_root}/src/graphics/plot/PlotSeriesSummary.cpp"
        "${presentation_root}/src/graphics/plot/StatisticsTableWidget.cpp"
        "${presentation_root}/src/graphics/plot/StatisticsTableWidget.h")
    add_library(GraphicsEngine::Presentation ALIAS GraphicsEnginePresentation)
    set_target_properties(GraphicsEnginePresentation PROPERTIES AUTOMOC ON
        POSITION_INDEPENDENT_CODE ON)
    include(GenerateExportHeader)
    generate_export_header(GraphicsEnginePresentation
        EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/presentation/GraphicsEnginePresentationExport.h")
    target_include_directories(GraphicsEnginePresentation PUBLIC
        "${presentation_root}/src" "${CMAKE_CURRENT_BINARY_DIR}/presentation")
    if(presentation_type STREQUAL "OBJECT" AND GRAPHICSENGINE_BUILD_SHARED)
        target_compile_definitions(GraphicsEnginePresentation PRIVATE GraphicsEnginePresentation_EXPORTS)
    else()
        target_compile_definitions(GraphicsEnginePresentation PUBLIC GRAPHICSENGINEPRESENTATION_STATIC_DEFINE)
    endif()
    target_compile_features(GraphicsEnginePresentation PUBLIC cxx_std_17)
    target_compile_options(GraphicsEnginePresentation PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(GraphicsEnginePresentation PUBLIC GraphicsEngine::Contracts Qt6::Widgets)
endfunction()
