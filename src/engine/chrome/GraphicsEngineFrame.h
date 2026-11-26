#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file GraphicsEngineFrame.h
 * @brief Structural composition of a GraphicsViewer view around its chrome.
 *
 * Shared by the runtime engine and renderer-free presentation consumers so both
 * build the same widget tree. Compositions declare semantic layout roles and
 * take spacing and insets from the installed theme; the single-backend stack is
 * a zero-margin wrapper so viewport geometry never depends on a theme.
 */

class GraphicsEngineChrome;
class QString;
class QSplitter;
class QSize;
class QStackedLayout;
class QVBoxLayout;
class QWidget;

/**
 * @brief Widgets created by composeGraphicsEngineFrame().
 *
 * @details The caller adds its view backends to @ref backendStack and may parent
 *          viewport overlays to @ref backendHost.
 */
struct GraphicsEngineFrame
{
    QVBoxLayout* rootLayout = nullptr;
    QWidget* backendHost = nullptr;
    QStackedLayout* backendStack = nullptr;
    QSplitter* viewSplitter = nullptr;
    QSplitter* contentSplitter = nullptr;
};

/**
 * @brief Composes toolbar, view area, source controls and status bar on @p host.
 *
 * @details The view area stacks the backends above the optional analysis panel
 *          and places the optional settings panel to its right. The root layout
 *          declares `layoutRole="flush"` and keeps Qt defaults without a theme; the
 *          backend stack is a transparent wrapper with zero margins.
 * @param host Widget that receives the root layout; must not have a layout.
 * @param chrome Chrome whose toolbar and status bar frame the view.
 * @param analysisPanel Optional panel below the backends, or nullptr.
 * @param settingsPanel Optional collapsible panel beside the view, or nullptr.
 * @param sourceControls Optional source controls above the status bar, or nullptr.
 */
GRAPHICSENGINEPRESENTATION_EXPORT GraphicsEngineFrame composeGraphicsEngineFrame(
    QWidget* host,
    GraphicsEngineChrome* chrome,
    QWidget* analysisPanel,
    QWidget* settingsPanel,
    QWidget* sourceControls);

/**
 * @brief Shows or hides the toolbar and status bar that frame the view.
 *
 * @details Viewport-only presentation hides both; the call is unconditional so a
 *          hidden ancestor does not skip the change.
 */
GRAPHICSENGINEPRESENTATION_EXPORT void setGraphicsEngineChromeVisible(GraphicsEngineChrome* chrome,
                                                                      bool visible);

/**
 * @brief Formats an image size for the status summary chip.
 *
 * @details The runtime image backend and renderer-free consumers call this so
 *          the chip never receives fixture-local text.
 */
GRAPHICSENGINEPRESENTATION_EXPORT QString graphicsEngineImageSizeSummary(const QSize& size);
