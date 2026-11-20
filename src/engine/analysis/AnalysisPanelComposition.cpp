#include "engine/analysis/AnalysisPanelComposition.h"

#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

namespace
{
// A plot surface needs 210px; keep room for the result tab bar and its divider.
constexpr int kAnalysisPanelMinimumHeight = 240;
}

AnalysisPanelComposition composeAnalysisPanel(QWidget* parent)
{
    AnalysisPanelComposition composition;
    composition.panel = new QWidget(parent);
    composition.panel->setObjectName(QStringLiteral("AnalysisPanel"));
    composition.panel->setMinimumHeight(kAnalysisPanelMinimumHeight);

    composition.rootLayout = new QVBoxLayout(composition.panel);
    composition.rootLayout->setObjectName(QStringLiteral("AnalysisPanelRootLayout"));
    composition.rootLayout->setProperty("layoutRole", "flush");

    composition.tabs = new QTabWidget(composition.panel);
    composition.tabs->setObjectName(QStringLiteral("AnalysisPanelTabs"));
    composition.tabs->setMovable(true);
    composition.tabs->tabBar()->setExpanding(false);
    composition.rootLayout->addWidget(composition.tabs);
    return composition;
}
