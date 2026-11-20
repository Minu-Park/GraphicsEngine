#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file AnalysisPanelComposition.h
 * @brief Structural composition of the analysis results panel.
 *
 * Shared by the runtime engine and renderer-free presentation consumers so both
 * build the same panel widget tree. The composition declares semantic layout
 * roles; the installed theme owns its metrics.
 */

class QTabWidget;
class QVBoxLayout;
class QWidget;

/**
 * @brief Widgets created by composeAnalysisPanel().
 *
 * @details The caller adds result tabs to @ref tabs and keeps its own result and
 *          visibility lifecycle. The builder does not show the panel.
 */
struct AnalysisPanelComposition
{
    QWidget* panel = nullptr;
    QVBoxLayout* rootLayout = nullptr;
    QTabWidget* tabs = nullptr;
};

/**
 * @brief Composes the analysis panel and its movable result tabs on @p parent.
 *
 * @details The root layout declares `layoutRole="flush"` and keeps Qt defaults
 *          without a theme. Minimum height and tab bar behavior are structural
 *          settings rather than theme metrics.
 * @param parent Widget that receives the panel; may be nullptr.
 */
GRAPHICSENGINEPRESENTATION_EXPORT AnalysisPanelComposition composeAnalysisPanel(QWidget* parent);
