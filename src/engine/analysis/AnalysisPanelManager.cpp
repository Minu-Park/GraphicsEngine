#include "AnalysisPanelManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QTabWidget>
#include <QTabBar>
#include <QDebug>
#include <QPointer>
#include <QToolButton>
#include <QVBoxLayout>

namespace
{
constexpr int kAnalysisPanelMinimumHeight = 240;
}

AnalysisPanelManager::AnalysisPanelManager(QWidget* panelParent, QObject* parent)
    : QObject(parent)
    , m_panel(new QWidget(panelParent))
    , m_tabs(new QTabWidget(m_panel))
{
    m_panel->setObjectName(QStringLiteral("AnalysisPanel"));
    // PlotViewWidget needs 210px for its plot surface. Keep enough room for
    // the result tab bar and its divider so the profiling UI remains usable.
    m_panel->setMinimumHeight(kAnalysisPanelMinimumHeight);
    m_panel->setVisible(false);

    auto* rootLayout = new QVBoxLayout(m_panel);
    rootLayout->setObjectName(QStringLiteral("AnalysisPanelRootLayout"));

    m_tabs->setObjectName(QStringLiteral("AnalysisPanelTabs"));
    m_tabs->setMovable(true);
    m_tabs->tabBar()->setExpanding(false);
    rootLayout->addWidget(m_tabs);

    connect(m_tabs, &QTabWidget::currentChanged, this, [this](const int)
    {
        if (m_panel->isVisible())
        {
            emitActiveRegion();
        }
    });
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
    qInfo().nospace() << "[AnalysisPanelManager] Applying analysis result: mode="
                      << static_cast<int>(data.mode)
                      << ", series=" << data.series.size()
                      << ", statistics=" << data.statistics.size();
    const bool tracksRegion = data.region.id != 0
        && (data.mode == AnalysisMode::LineProfile
            || data.mode == AnalysisMode::RoiHistogram
            || data.mode == AnalysisMode::RoiProjection);
    if (tracksRegion)
    {
        const QPointer<PlotViewWidget> existing = m_regionTabs.value(regionTabKey(data.mode, data.region.id));
        if (!existing.isNull() && m_tabs->indexOf(existing) >= 0)
        {
            existing->setAnalysisData(data);
            m_tabs->setCurrentWidget(existing);
        }
        else
        {
            addPlotTab(data);
        }
    }
    else if (data.mode == AnalysisMode::Statistics)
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
    qInfo() << "[AnalysisPanelManager] Analysis result applied.";
}

void AnalysisPanelManager::closeRegion(const std::uint64_t regionId)
{
    QVector<QWidget*> tabs;
    for (auto it = m_regionTabs.cbegin(); it != m_regionTabs.cend(); ++it)
    {
        if ((it.key() >> 8U) == regionId && !it.value().isNull())
        {
            tabs.push_back(it.value());
        }
    }
    for (QWidget* tab : tabs)
    {
        const int index = m_tabs->indexOf(tab);
        if (index >= 0) closeTab(index);
    }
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

void AnalysisPanelManager::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        QWidget* const tab = m_tabs->widget(index);
        if (auto* const plot = qobject_cast<PlotViewWidget*>(tab))
        {
            plot->setLengthDisplayUnit(unit);
        }
        else if (auto* const statistics = qobject_cast<StatisticsTableWidget*>(tab))
        {
            statistics->setLengthDisplayUnit(unit);
        }
    }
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

    m_regionTabs.clear();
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
    emitActiveRegion();
}

void AnalysisPanelManager::emitActiveRegion()
{
    const auto* const plot = qobject_cast<PlotViewWidget*>(m_tabs->currentWidget());
    emit activeRegionChanged(m_panel->isVisible() && plot != nullptr ? plot->analysisRegionId() : 0);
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

    removeRegionTabReference(tab);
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

    if (data.region.id != 0)
    {
        m_regionTabs.insert(regionTabKey(data.mode, data.region.id), plot);
    }
    if (data.mode == AnalysisMode::LineProfile)
    {
        connect(plot, &PlotViewWidget::lineProfileLineEdited, this, [this, plot](const QLine line)
        {
            emit lineProfileLineEdited(plot, line);
        });
    }
}

void AnalysisPanelManager::removeRegionTabReference(QWidget* const tab)
{
    for (auto it = m_regionTabs.begin(); it != m_regionTabs.end();)
    {
        if (it.value() == tab)
        {
            it = m_regionTabs.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

std::uint64_t AnalysisPanelManager::regionTabKey(const AnalysisMode mode, const std::uint64_t regionId) noexcept
{
    return (regionId << 8U) | static_cast<std::uint64_t>(mode);
}

void AnalysisPanelManager::addStatisticsTab(const AnalysisData& data)
{
    auto* statistics = new StatisticsTableWidget(m_tabs);
    statistics->setAnalysisData(data);
    const int index = m_tabs->addTab(statistics, uniqueTabTitle(data.title));
    addTabCloseButton(index, statistics);
    m_tabs->setCurrentIndex(index);
}
