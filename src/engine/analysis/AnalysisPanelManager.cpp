#include "AnalysisPanelManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"
#include "engine/analysis/AnalysisCompatibilityAdapter.h"

#include <QDateTime>
#include <QLabel>
#include <QTabWidget>
#include <QTabBar>
#include <QDebug>
#include <QPointer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <utility>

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
 * @brief Builds the profile result title from the analysis function and region ID.
 * @param data Analysis result whose title is displayed in the tab bar.
 * @return A title such as `Histogram (R1)` before duplicate numbering.
 */
[[nodiscard]] QString analysisTabTitle(const AnalysisData& data)
{
    const QString functionName = data.title.trimmed().isEmpty()
        ? QStringLiteral("Analysis")
        : data.title.trimmed();
    QString title = functionName;
    const QString regionLabel = analysisRegionLabel(data.region);
    if (!regionLabel.isEmpty())
    {
        title += QStringLiteral(" (%1)").arg(regionLabel);
    }
    return title;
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

void AnalysisPanelManager::setStatisticsLiveControlsVisible(const bool visible)
{
    if (!m_statisticsWidget.isNull())
    {
        m_statisticsWidget->setLiveControlsVisible(visible);
    }
}

void AnalysisPanelManager::setStatisticsLiveModeState(
    const int row,
    const bool live,
    const bool available)
{
    if (!m_statisticsWidget.isNull())
    {
        m_statisticsWidget->setLiveModeState(row, live, available);
    }
}

void AnalysisPanelManager::updateStatisticsEntryAt(const int row, const AnalysisData& data)
{
    if (row < 0 || row >= m_statisticsEntries.size() || data.statistics.size() != 1)
    {
        return;
    }
    m_statisticsEntries[row].data = data;
    refreshStatisticsWidget(m_statisticsEntries[row].data.region.key());
}

void AnalysisPanelManager::show(const AnalysisData& data)
{
    AnalysisRequest request;
    request.mode = data.mode;
    request.region = data.region;
    MeasurementSnapshot snapshot;
    AnalysisResult result = AnalysisCompatibilityAdapter::fromLegacy(
        data,
        request,
        snapshot);
    show(std::make_shared<const AnalysisResult>(std::move(result)));
}

void AnalysisPanelManager::show(const AnalysisResultPtr& result)
{
    if (result == nullptr)
    {
        return;
    }

    if (auto* tab = tabForResult(result->resultId)) {
        m_tabs->setCurrentWidget(tab); setPanelVisible(true); return;
    }
    const bool isReadyMeasurement = result->isReady()
        && isMeasurementMode(result->mode)
        && !result->compatibilityData->statistics.isEmpty();
    int firstMeasureRow = -1;
    if (isReadyMeasurement)
    {
        firstMeasureRow = 0;
        for (const MeasureEntry& entry : m_statisticsEntries)
        {
            firstMeasureRow += entry.data.statistics.size();
        }
    }

    const bool lacksRequiredPayload = !result->isReady()
        || (isMeasurementMode(result->mode)
                ? result->compatibilityData->statistics.isEmpty()
                : result->compatibilityData->series.isEmpty());
    if (!result->isReady() || lacksRequiredPayload)
    {
        qWarning().nospace() << "[AnalysisPanelManager] Presenting non-ready analysis result: state="
                             << static_cast<int>(result->state)
                             << ", code=" << static_cast<int>(result->errorCode)
                             << ", diagnostic=" << result->diagnostic;
        addStatusTab(*result);
    }
    else
    {
        showReadyData(*result->compatibilityData,
                      result->resultId,
                      result->request,
                      result->parentResultId);
    }

    if (!m_hasAnalysis)
    {
        m_hasAnalysis = true;
        emit hasAnalysisChanged(true);
    }
    m_requestedVisible = true;
    applyVisibility();
    qInfo() << "[AnalysisPanelManager] Analysis result applied.";
    emit resultPresented(result, m_tabs->currentWidget());
    if (firstMeasureRow >= 0)
    {
        emit statisticsResultAppended(firstMeasureRow, result);
    }
}

void AnalysisPanelManager::showReadyData(const AnalysisData& data,
                                         const QUuid& resultId,
                                         const AnalysisRequest& request,
                                         const std::optional<QUuid>& parentResultId)
{
    qInfo().nospace() << "[AnalysisPanelManager] Applying analysis result: mode="
                      << static_cast<int>(data.mode)
                      << ", series=" << data.series.size()
                      << ", statistics=" << data.statistics.size();
    if (isMeasurementMode(data.mode))
    {
        appendStatisticsEntry(data, resultId);
    }

    if (isMeasurementMode(data.mode))
    {
        if (!m_statisticsWidget.isNull())
        {
            m_tabs->setCurrentWidget(m_statisticsWidget);
        }
    }
    else
    {
        if (data.mode == AnalysisMode::Histogram && parentResultId.has_value())
        {
            for (int index = 0; index < m_tabs->count(); ++index)
            {
                auto* const plot = qobject_cast<PlotViewWidget*>(m_tabs->widget(index));
                if (plot == nullptr || plot->analysisResultId() != *parentResultId)
                {
                    continue;
                }

                // The result record stays immutable, but a linked Histogram
                // recalculation is a display-setting change for this visible view.
                plot->setAnalysisData(data);
                plot->setAnalysisRequest(request);
                plot->setAnalysisResultId(resultId);
                m_tabs->setCurrentIndex(index);
                return;
            }
        }
        addPlotTab(data, resultId, request);
    }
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
    Q_UNUSED(target);
    // A retained result is an audit record. Recalculation publishes another
    // record instead of mutating the plot that represented the old sample.
    show(data);
}

QWidget* AnalysisPanelManager::tabForResult(const QUuid& resultId) const
{
    if (resultId.isNull()) return nullptr;
    if (auto* plot = plotForResult(resultId)) return plot;
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* tab = m_tabs->widget(index);
        if (tab->property("analysisResultId").toString() == resultId.toString(QUuid::WithoutBraces)) return tab;
    }
    for (const auto& entry : m_statisticsEntries) if (entry.resultId == resultId) return m_statisticsWidget.data();
    return nullptr;
}

bool AnalysisPanelManager::closeResultViews(const QUuid& resultId)
{
    if (resultId.isNull()) return false;
    bool closed = false;
    for (int index = m_tabs->count() - 1; index >= 0; --index) {
        auto* tab = m_tabs->widget(index); auto* plot = qobject_cast<PlotViewWidget*>(tab);
        if ((plot && plot->analysisResultId() == resultId)
            || tab->property("analysisResultId").toString() == resultId.toString(QUuid::WithoutBraces)) {
            closeTab(index); closed = true;
        }
    }
    const auto before = m_statisticsEntries.size();
    m_statisticsEntries.erase(std::remove_if(m_statisticsEntries.begin(), m_statisticsEntries.end(),
        [&](const MeasureEntry& entry) { return entry.resultId == resultId; }), m_statisticsEntries.end());
    if (m_statisticsEntries.size() != before) {
        if (m_statisticsEntries.isEmpty()) closeStatisticsTab(); else refreshStatisticsWidget({});
        emitActiveRegion(); closed = true;
    }
    return closed;
}

PlotViewWidget* AnalysisPanelManager::plotForResult(const QUuid& resultId) const
{
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* plot = qobject_cast<PlotViewWidget*>(m_tabs->widget(index));
        if (plot && plot->analysisResultId() == resultId) return plot;
    }
    return nullptr;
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
        const QString candidate = QStringLiteral("%1 - %2").arg(title).arg(suffix);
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
        emit statisticsClearRequested();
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

void AnalysisPanelManager::addPlotTab(const AnalysisData& data,
                                      const QUuid& resultId,
                                      const AnalysisRequest& request)
{
    auto* plot = new PlotViewWidget(m_tabs);
    plot->setAnalysisData(data);
    plot->setAnalysisRequest(request);
    plot->setAnalysisResultId(resultId);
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
    if (data.mode == AnalysisMode::Histogram)
    {
        connect(plot,
                &PlotViewWidget::histogramBinSettingsRequested,
                this,
                [this, plot](const AnalysisRequest& updatedRequest)
                {
                    // A linked recalculation replaces the view's represented result ID.
                    // Resolve it at emission time so a second bin edit still targets the
                    // latest visible result instead of opening a duplicate tab.
                    emit histogramBinSettingsRequested(plot, plot->analysisResultId(), updatedRequest);
                });
    }
    connect(plot,
            &PlotViewWidget::liveModeRequested,
            this,
            [this, plot](const bool live) { emit plotLiveModeRequested(plot, live); });
}

void AnalysisPanelManager::addStatusTab(const AnalysisResult& result)
{
    auto* status = new QWidget(m_tabs);
    status->setObjectName(QStringLiteral("AnalysisResultStatus"));
    status->setProperty("analysisResultId", result.resultId.toString(QUuid::WithoutBraces));
    status->setProperty("messageState", result.state == AnalysisResultState::Error
            ? QStringLiteral("error")
            : QStringLiteral("empty"));

    auto* layout = new QVBoxLayout(status);
    auto* label = new QLabel(status);
    label->setObjectName(QStringLiteral("AnalysisResultStatusLabel"));
    label->setWordWrap(true);

    QString stateText;
    switch (result.state)
    {
    case AnalysisResultState::Empty:
        stateText = tr("No measurable samples");
        break;
    case AnalysisResultState::Error:
        stateText = tr("Analysis failed");
        break;
    case AnalysisResultState::Cancelled:
        stateText = tr("Analysis cancelled");
        break;
    case AnalysisResultState::Ready:
        stateText = tr("Analysis result");
        break;
    }

    const QString reason = result.diagnostic.trimmed().isEmpty()
        ? tr("The operation did not produce a result.")
        : result.diagnostic.trimmed();
    const QString source = result.source.sourceId.trimmed().isEmpty()
        ? tr("Default")
        : result.source.sourceId;
    const QString sampleText = tr("Valid / total samples: %1 / %2")
        .arg(QString::number(static_cast<qulonglong>(result.sampleCounts.valid)),
             QString::number(static_cast<qulonglong>(result.sampleCounts.total)));
    label->setText(QStringLiteral("%1\n%2\n%3\n%4")
                       .arg(stateText, reason, tr("Source: %1").arg(source), sampleText));
    layout->addWidget(label);
    layout->addStretch(1);

    AnalysisData titleData;
    titleData.mode = result.mode;
    titleData.title = result.title.isEmpty() ? tr("Analysis") : result.title;
    titleData.region = result.region;
    const int index = m_tabs->addTab(status, uniqueTabTitle(analysisTabTitle(titleData)));
    addTabCloseButton(index, status);
    m_tabs->setCurrentIndex(index);
    if (result.region.id != 0)
    {
        m_regionTabs.insert(regionTabKey(result.mode, result.region.key()), status);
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
    QVector<AnalysisData> copied; copied.reserve(m_statisticsEntries.size());
    for (const auto& entry : m_statisticsEntries) copied.append(entry.data);
    return copied;
}

void AnalysisPanelManager::ensureStatisticsTab()
{
    if (!m_statisticsWidget.isNull())
    {
        return;
    }

    auto* statistics = new StatisticsTableWidget(m_tabs);
    const int index = m_tabs->addTab(statistics, uniqueTabTitle(tr("Measure")));
    addTabCloseButton(index, statistics);
    connect(statistics,
            &StatisticsTableWidget::clearRequested,
            this,
            [this]()
            {
                clearStatisticsEntries();
                emit statisticsClearRequested();
            });
    connect(statistics,
            &StatisticsTableWidget::entryRemoved,
            this,
            [this](const int row)
            {
                removeStatisticsEntryAt(row);
                emit statisticsEntryRemoved(row);
            });
    connect(statistics,
            &StatisticsTableWidget::liveModeRequested,
            this,
            &AnalysisPanelManager::statisticsLiveModeRequested);
    m_statisticsWidget = statistics;
}

void AnalysisPanelManager::appendStatisticsEntry(const AnalysisData& data, const QUuid& resultId)
{
    if (!isMeasurementMode(data.mode))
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
        m_statisticsEntries.push_back({std::move(retainedData), resultId});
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
        if (it->data.region.key() == regionKey)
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
