#include "AnalysisPanelManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QTabWidget>
#include <QTabBar>
#include <QPointer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
class AnalysisTabBar final : public QTabBar
{
public:
    using QTabBar::QTabBar;

    [[nodiscard]] QSize tabSizeHint(const int index) const override
    {
        const QSize defaultSize = QTabBar::tabSizeHint(index);
        const QWidget* const closeButton = tabButton(index, QTabBar::RightSide);
        const int closeWidth = closeButton == nullptr ? 0 : closeButton->sizeHint().width();
        const int contentWidth = fontMetrics().horizontalAdvance(tabText(index)) + closeWidth + 8;
        return QSize(std::min(defaultSize.width(), contentWidth), defaultSize.height());
    }
};

class AnalysisTabWidget final : public QTabWidget
{
public:
    explicit AnalysisTabWidget(QWidget* const parent)
        : QTabWidget(parent)
    {
        setTabBar(new AnalysisTabBar(this));
    }
};
}

AnalysisPanelManager::AnalysisPanelManager(QWidget* panelParent, QObject* parent)
    : QObject(parent)
    , m_panel(new QWidget(panelParent))
    , m_tabs(new AnalysisTabWidget(m_panel))
{
    m_panel->setObjectName(QStringLiteral("AnalysisPanel"));
    m_panel->setMinimumHeight(120);
    m_panel->setVisible(false);

    auto* rootLayout = new QVBoxLayout(m_panel);
    rootLayout->setObjectName(QStringLiteral("AnalysisPanelRootLayout"));

    m_tabs->setObjectName(QStringLiteral("AnalysisPanelTabs"));
    m_tabs->setMovable(true);
    m_tabs->tabBar()->setExpanding(false);
    rootLayout->addWidget(m_tabs);
}

QWidget* AnalysisPanelManager::widget() const noexcept
{
    return m_panel;
}

bool AnalysisPanelManager::isPanelVisible() const noexcept
{
    return m_panel->isVisible();
}

void AnalysisPanelManager::show(const AnalysisData& data)
{
    if (data.mode == AnalysisMode::Statistics)
    {
        addStatisticsTab(data);
    }
    else
    {
        addPlotTab(data);
    }

    if (!m_hasAnalysis)
    {
        m_hasAnalysis = true;
        emit hasAnalysisChanged(true);
    }
    m_requestedVisible = true;
    applyVisibility();
}

void AnalysisPanelManager::updateLineProfile(PlotViewWidget* const target, const AnalysisData& data)
{
    if (target == nullptr || m_tabs->indexOf(target) < 0)
    {
        show(data);
        return;
    }

    target->setAnalysisData(data);
    m_tabs->setCurrentWidget(target);
    m_requestedVisible = true;
    applyVisibility();
}

void AnalysisPanelManager::setPanelVisible(const bool visible)
{
    if (visible && !m_hasAnalysis)
    {
        return;
    }
    m_requestedVisible = visible;
    applyVisibility();
}

void AnalysisPanelManager::setVisibilitySuppressed(const bool suppressed)
{
    if (m_visibilitySuppressed == suppressed)
    {
        return;
    }

    m_visibilitySuppressed = suppressed;
    applyVisibility();
}

void AnalysisPanelManager::closeAll()
{
    m_requestedVisible = false;
    applyVisibility();
    if (!m_hasAnalysis)
    {
        return;
    }

    while (m_tabs->count() > 0)
    {
        QWidget* const tab = m_tabs->widget(0);
        m_tabs->removeTab(0);
        delete tab;
    }
    m_hasAnalysis = false;
    emit hasAnalysisChanged(false);
}

void AnalysisPanelManager::applyVisibility()
{
    const bool visible = m_requestedVisible && !m_visibilitySuppressed;
    if (m_panel->isVisible() == visible)
    {
        return;
    }

    m_panel->setVisible(visible);
    emit visibilityChanged(visible);
}

QString AnalysisPanelManager::uniqueTabTitle(const QString& baseTitle) const
{
    const QString title = baseTitle.isEmpty() ? tr("Analysis") : baseTitle;
    const auto hasTitle = [this](const QString& candidate)
    {
        for (int index = 0; index < m_tabs->count(); ++index)
        {
            if (m_tabs->tabText(index) == candidate)
            {
                return true;
            }
        }
        return false;
    };

    if (!hasTitle(title))
    {
        return title;
    }

    for (int suffix = 2;; ++suffix)
    {
        const QString candidate = QStringLiteral("%1 (%2)").arg(title).arg(suffix);
        if (!hasTitle(candidate))
        {
            return candidate;
        }
    }
}

void AnalysisPanelManager::addTabCloseButton(const int index, QWidget* const tab)
{
    auto* closeButton = new QToolButton(m_tabs->tabBar());
    closeButton->setObjectName(QStringLiteral("AnalysisTabCloseButton"));
    closeButton->setText(QStringLiteral("×"));
    closeButton->setToolTip(tr("Close analysis"));
    closeButton->setAutoRaise(true);
    closeButton->setFocusPolicy(Qt::NoFocus);
    connect(closeButton, &QToolButton::clicked, this, [this, tabPage = QPointer<QWidget>(tab)]
    {
        const int tabIndex = m_tabs->indexOf(tabPage);
        if (tabIndex >= 0)
        {
            closeTab(tabIndex);
        }
    });
    m_tabs->tabBar()->setTabButton(index, QTabBar::RightSide, closeButton);
}

void AnalysisPanelManager::closeTab(const int index)
{
    QWidget* const tab = m_tabs->widget(index);
    if (tab == nullptr)
    {
        return;
    }

    m_tabs->removeTab(index);
    delete tab;
    if (m_tabs->count() == 0 && m_hasAnalysis)
    {
        m_hasAnalysis = false;
        m_requestedVisible = false;
        applyVisibility();
        emit hasAnalysisChanged(false);
    }
}

void AnalysisPanelManager::addPlotTab(const AnalysisData& data)
{
    auto* plot = new PlotViewWidget(m_tabs);
    plot->setAnalysisData(data);
    const int index = m_tabs->addTab(plot, uniqueTabTitle(data.title));
    addTabCloseButton(index, plot);
    m_tabs->setCurrentIndex(index);

    if (data.mode == AnalysisMode::LineProfile)
    {
        connect(plot, &PlotViewWidget::lineProfileLineEdited, this, [this, plot](const QLine line)
        {
            emit lineProfileLineEdited(plot, line);
        });
    }
}

void AnalysisPanelManager::addStatisticsTab(const AnalysisData& data)
{
    auto* statistics = new StatisticsTableWidget(m_tabs);
    statistics->setAnalysisData(data);
    const int index = m_tabs->addTab(statistics, uniqueTabTitle(data.title));
    addTabCloseButton(index, statistics);
    m_tabs->setCurrentIndex(index);
}
