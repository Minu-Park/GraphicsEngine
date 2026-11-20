#include "engine/chrome/GraphicsEngineFrame.h"

#include "engine/chrome/GraphicsEngineChrome.h"

#include <QCoreApplication>
#include <QSplitter>
#include <QSize>
#include <QStackedLayout>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWidget>

namespace
{
// The splitter keeps its primary pane; the optional secondary pane is fixed-size.
void addSecondaryPane(QSplitter* splitter, QWidget* pane, const bool collapsible)
{
    splitter->setStretchFactor(0, 1);
    splitter->setCollapsible(0, false);
    if (!pane)
    {
        return;
    }
    splitter->addWidget(pane);
    splitter->setStretchFactor(1, 0);
    splitter->setCollapsible(1, collapsible);
}
}

GraphicsEngineFrame composeGraphicsEngineFrame(QWidget* host,
                                               GraphicsEngineChrome* chrome,
                                               QWidget* analysisPanel,
                                               QWidget* settingsPanel,
                                               QWidget* sourceControls)
{
    GraphicsEngineFrame frame;
    frame.rootLayout = new QVBoxLayout(host);
    frame.rootLayout->setObjectName(QStringLiteral("GraphicsEngineRootLayout"));
    frame.rootLayout->setProperty("layoutRole", "flush");

    frame.backendHost = new QWidget(host);
    frame.backendHost->setObjectName(QStringLiteral("GraphicsEngineBackendHost"));
    frame.backendStack = new QStackedLayout(frame.backendHost);
    frame.backendStack->setObjectName(QStringLiteral("GraphicsEngineBackendStack"));
    // Transparent wrapper around one visible backend, not a themed composition.
    frame.backendStack->setContentsMargins(0, 0, 0, 0);

    // Chrome widgets are composed outside the backends so 2D/3D view modules
    // stay focused on payload rendering and interaction only.
    frame.viewSplitter = new QSplitter(Qt::Vertical, host);
    frame.viewSplitter->setObjectName(QStringLiteral("GraphicsEngineViewSplitter"));
    frame.viewSplitter->addWidget(frame.backendHost);
    addSecondaryPane(frame.viewSplitter, analysisPanel, false);

    frame.contentSplitter = new QSplitter(Qt::Horizontal, host);
    frame.contentSplitter->setObjectName(QStringLiteral("GraphicsEngineContentSplitter"));
    frame.contentSplitter->addWidget(frame.viewSplitter);
    addSecondaryPane(frame.contentSplitter, settingsPanel, true);

    frame.rootLayout->addWidget(chrome->toolBar());
    frame.rootLayout->addWidget(frame.contentSplitter, 1);
    if (sourceControls)
    {
        frame.rootLayout->addWidget(sourceControls);
    }
    frame.rootLayout->addWidget(chrome->statusBar());
    return frame;
}

void setGraphicsEngineChromeVisible(GraphicsEngineChrome* chrome, const bool visible)
{
    chrome->toolBar()->setVisible(visible);
    chrome->statusBar()->setVisible(visible);
}

QString graphicsEngineImageSizeSummary(const QSize& size)
{
    return QCoreApplication::translate("GraphicsEngineFrame", "%1x%2")
        .arg(size.width())
        .arg(size.height());
}
