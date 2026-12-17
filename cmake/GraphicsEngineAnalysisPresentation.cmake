include_guard(GLOBAL)

# Renderer-free analysis presentation. The harness uses the production panel
# manager and calculator through this archive without configuring VTK. Runtime
# builds keep these sources in GraphicsEngine and GraphicsEngineAnalysisCore.
function(graphicsengine_add_analysis_presentation)
    if(TARGET GraphicsEngine::AnalysisPresentation)
        return()
    endif()
    find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Gui)
    if(NOT TARGET GraphicsEngine::Cpu)
        find_package(GraphicsEngineCpu CONFIG REQUIRED)
    endif()
    set(analysis_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    set(shim_dir "${CMAKE_CURRENT_BINARY_DIR}/analysis-presentation")
    file(MAKE_DIRECTORY "${shim_dir}")
    file(WRITE "${shim_dir}/GraphicsEngineExport.h"
        "#pragma once\n#define GRAPHICSENGINE_EXPORT\n#define GRAPHICSENGINE_NO_EXPORT\n")
    add_library(GraphicsEngineAnalysisPresentation STATIC
        "${analysis_root}/src/engine/analysis/AnalysisPanelManager.cpp"
        "${analysis_root}/src/engine/analysis/AnalysisPanelManager.h"
        "${analysis_root}/src/engine/analysis/AnalysisPanelComposition.h"
        "${analysis_root}/src/engine/analysis/AnalysisCalculator.cpp"
        "${analysis_root}/src/engine/analysis/AnalysisCalculator.h"
        "${analysis_root}/src/engine/analysis/AnalysisResultFactory.cpp"
        "${analysis_root}/src/engine/analysis/AnalysisResultFactory.h"
        "${analysis_root}/src/engine/analysis/HistogramBinPlanner.cpp"
        "${analysis_root}/src/engine/analysis/HistogramBinPlanner.h"
        "${analysis_root}/src/engine/analysis/MeasurementSnapshot.cpp"
        "${analysis_root}/src/engine/analysis/MeasurementSnapshot.h")
    add_library(GraphicsEngine::AnalysisPresentation ALIAS GraphicsEngineAnalysisPresentation)
    set_target_properties(GraphicsEngineAnalysisPresentation PROPERTIES AUTOMOC ON
        POSITION_INDEPENDENT_CODE ON)
    target_include_directories(GraphicsEngineAnalysisPresentation PUBLIC
        "${shim_dir}" "${analysis_root}/src")
    target_compile_features(GraphicsEngineAnalysisPresentation PUBLIC cxx_std_17)
    target_link_libraries(GraphicsEngineAnalysisPresentation PUBLIC
        GraphicsEngine::Presentation Qt6::Widgets Qt6::Gui
        PRIVATE GraphicsEngine::Cpu)
endfunction()
