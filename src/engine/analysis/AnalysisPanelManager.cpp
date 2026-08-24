#include "AnalysisPanelManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QDateTime>
#include <QTabWidget>
#include <QTabBar>
#include <QDebug>
#include <QPointer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
constexpr int kAnalysisPanelMinimumHeight = 240;

/**
 * @brief Formats the stable ID suffix used by analysis result tabs.
 * @param region Region represented by the result.
 * @return A shape-prefixed label such as `L1` or `R2`, or an empty string for full-image results.
 */
[[nodiscard]] QString analysisRegionLabel(const AnalysisRegion& region)
{
    if (region.id == 0)
    {
        return {};
    }

    const QChar prefix = region.shape == AnalysisRegionShape::Line
        ? QLatin1Char('L')
        : QLatin1Char('R');
    return QStringLiteral("%1%2").arg(prefix).arg(static_cast<qulonglong>(region.id));
}

/**
 * @brief Adds the source-region ID to a retained analysis result title.
 * @param data Analysis result whose title is displayed in the tab bar.
 * @return Base title followed by the region ID when the result is region-scoped.
 */
[[nodiscard]] QString analysisTabTitle(const AnalysisData& data)
{
    const QString regionLabel = analysisRegionLabel(data.region);
    if (regionLabel.isEmpty())
    {
        return data.title;
    }
    return QStringLiteral("%1 (%2)").arg(data.title, regionLabel);
}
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

bool AnalysisPanelManager::hasAnalysis() const noexcept
{
    return m_hasAnalysis;
}

void AnalysisPanelManager::show(const AnalysisData& data)
{
    qInfo().nospace() << "[AnalysisPanelManager] Applying analysis result: mode="
                      << static_cast<int>(data.mode)
                      << ", series=" << data.series.size()
                      << ", statistics=" << data.statistics.size();
    if (data.mode == AnalysisMode::Statistics)
    {
        if (data.statistics.isEmpty())
        {
            return;
        }
        appendStatisticsEntry(data);
    }

    const bool tracksRegion = data.region.id != 0;
    if (data.mode == AnalysisMode::Statistics)
    {
        if (!m_statisticsWidget.isNull())
        {
            m_tabs->setCurrentWidget(m_statisticsWidget);
        }
    }
    else if (tracksRegion)
    {
        const QPointer<QWidget> existing = m_regionTabs.value(regionTabKey(data.mode, data.region.key()));
        if (!existing.isNull() && m_tabs->indexOf(existing) >= 0)
        {
            if (auto* const plot = qobject_cast<PlotViewWidget*>(existing.data()))
            {
                plot->setAnalysisData(data);
            }
            else if (auto* const statistics = qobject_cast<StatisticsTableWidget*>(existing.data()))
            {
                statistics->setAnalysisData(data);
            }
            m_tabs->setCurrentWidget(existing);
        }
        else
        {
            addPlotTab(data);
        }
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

void AnalysisPanelManager::closeRegion(const AnalysisRegionKey& regionKey)
{
    removeStatisticsEntries(regionKey);

    QVector<QWidget*> tabs;
    for (auto it = m_regionTabs.cbegin(); it != m_regionTabs.cend(); ++it)
    {
        if (it.key().region == regionKey && !it.value().isNull())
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
    const bool hadAnalysis = m_hasAnalysis;
    m_requestedVisible = false;
    applyVisibility();

    m_regionTabs.clear();
    m_statisticsEntries.clear();
    m_statisticsWidget.clear();
    while (m_tabs->count() > 0)
    {
        QWidget* const tab = m_tabs->widget(0);
        m_tabs->removeTab(0);
        delete tab;
    }
    if (!hadAnalysis)
    {
        return;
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
    if (!m_panel->isVisible())
    {
        emit activeRegionChanged(AnalysisRegionKey{});
        return;
    }

    if (const auto* const plot = qobject_cast<PlotViewWidget*>(m_tabs->currentWidget()))
    {
        emit activeRegionChanged(plot->analysisRegionKey());
        return;
    }

    if (const auto* const statistics = qobject_cast<StatisticsTableWidget*>(m_tabs->currentWidget()))
    {
        emit activeRegionChanged(statistics->analysisRegionKey());
        return;
    }

    emit activeRegionChanged(AnalysisRegionKey{});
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

    if (m_statisticsWidget.data() == tab)
    {
        m_statisticsWidget.clear();
        m_statisticsEntries.clear();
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
    const int index = m_tabs->addTab(plot, uniqueTabTitle(analysisTabTitle(data)));
    addTabCloseButton(index, plot);
    m_tabs->setCurrentIndex(index);

    if (data.region.id != 0)
    {
        m_regionTabs.insert(regionTabKey(data.mode, data.region.key()), plot);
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

AnalysisTabKey AnalysisPanelManager::regionTabKey(const AnalysisMode mode,
                                                  const AnalysisRegionKey& regionKey) noexcept
{
    return {mode, regionKey};
}

QVector<AnalysisData> AnalysisPanelManager::statisticsEntries() const
{
    return m_statisticsEntries;
}

void AnalysisPanelManager::ensureStatisticsTab()
{
    if (!m_statisticsWidget.isNull())
    {
        return;
    }

    auto* statistics = new StatisticsTableWidget(m_tabs);
    const int index = m_tabs->addTab(statistics, uniqueTabTitle(tr("Statistics")));
    addTabCloseButton(index, statistics);
    connect(statistics,
            &StatisticsTableWidget::clearRequested,
            this,
            &AnalysisPanelManager::clearStatisticsEntries);
    connect(statistics,
            &StatisticsTableWidget::entryRemoved,
            this,
            &AnalysisPanelManager::removeStatisticsEntryAt);
    m_statisticsWidget = statistics;
}

void AnalysisPanelManager::appendStatisticsEntry(const AnalysisData& data)
{
    if (data.mode != AnalysisMode::Statistics)
    {
        return;
    }

    if (data.statistics.isEmpty())
    {
        return;
    }

    const QDateTime resultTime = QDateTime::currentDateTime();
    for (const AnalysisStatistics& statistic : data.statistics)
    {
        AnalysisData retainedData = data;
        retainedData.resultTime = resultTime;
        retainedData.statistics.clear();
        retainedData.statistics.push_back(statistic);
        m_statisticsEntries.push_back(retainedData);
    }
    ensureStatisticsTab();
    refreshStatisticsWidget(data.region.key());
}

void AnalysisPanelManager::refreshStatisticsWidget(const AnalysisRegionKey& preferredRegionKey)
{
    if (m_statisticsEntries.isEmpty())
    {
        closeStatisticsTab();
        return;
    }

    ensureStatisticsTab();
    const QVector<AnalysisData> entries = statisticsEntries();
    AnalysisRegionKey activeRegionKey = preferredRegionKey;
    const auto activeEntry = std::find_if(
        entries.cbegin(),
        entries.cend(),
        [&activeRegionKey](const AnalysisData& data)
        {
            return data.region.key() == activeRegionKey;
        });
    if (activeEntry == entries.cend())
    {
        activeRegionKey = entries.front().region.key();
    }
    m_statisticsWidget->setEntries(entries, activeRegionKey);
}

void AnalysisPanelManager::removeStatisticsEntries(const AnalysisRegionKey& regionKey)
{
    for (auto it = m_statisticsEntries.begin(); it != m_statisticsEntries.end();)
    {
        if (it->region.key() == regionKey)
        {
            it = m_statisticsEntries.erase(it);
        }
        else
        {
            ++it;
        }
    }

    if (m_statisticsEntries.isEmpty())
    {
        closeStatisticsTab();
    }
    else
    {
        refreshStatisticsWidget({});
    }
}

void AnalysisPanelManager::clearStatisticsEntries()
{
    m_statisticsEntries.clear();
    emitActiveRegion();
}

void AnalysisPanelManager::removeStatisticsEntryAt(const int row)
{
    if (row < 0 || row >= static_cast<int>(m_statisticsEntries.size()))
    {
        return;
    }

    m_statisticsEntries.removeAt(row);
    if (m_statisticsEntries.isEmpty())
    {
        emitActiveRegion();
        return;
    }

    refreshStatisticsWidget({});
}

void AnalysisPanelManager::closeStatisticsTab()
{
    if (m_statisticsWidget.isNull())
    {
        m_statisticsEntries.clear();
        return;
    }

    const int index = m_tabs->indexOf(m_statisticsWidget);
    if (index >= 0)
    {
        closeTab(index);
    }
    else
    {
        m_statisticsWidget.clear();
        m_statisticsEntries.clear();
    }
}
