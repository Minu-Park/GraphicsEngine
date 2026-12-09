#include "AnalysisPanelManager.h"

#include "engine/analysis/AnalysisPanelComposition.h"
#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"
#include "engine/analysis/AnalysisResultFactory.h"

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
[[nodiscard]] QString analysisTabTitle(const AnalysisDataset& data)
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

/**
 * @brief Returns the canonical source token used by region keys.
 * @param sourceId Raw source ID recorded for a result or view.
 * @return The trimmed source ID, or `__default__` for the untagged/default source.
 */
[[nodiscard]] QString canonicalSourceId(const QString& sourceId)
{
    const QString trimmed = sourceId.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("__default__") : trimmed;
}

/**
 * @brief Parses the result ID stored in a status-tab property.
 * @param value Stored ID text, with or without braces.
 * @return The parsed ID, or a null ID when the text is not a UUID.
 */
[[nodiscard]] QUuid resultIdFromText(const QString& value)
{
    QUuid resultId = QUuid::fromString(value);
    if (resultId.isNull() && !value.isEmpty())
    {
        resultId = QUuid::fromString(QStringLiteral("{%1}").arg(value));
    }
    return resultId;
}
}

AnalysisPanelManager::AnalysisPanelManager(QWidget* panelParent, QObject* parent)
    : QObject(parent)
{
    const AnalysisPanelComposition composition = composeAnalysisPanel(panelParent);
    m_panel = composition.panel;
    m_tabs = composition.tabs;
    m_panel->setVisible(false);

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

QUuid AnalysisPanelManager::statisticsEntryIdAt(const int row) const
{
    return row >= 0 && row < m_statisticsEntries.size() ? m_statisticsEntries[row].entryId : QUuid{};
}

bool AnalysisPanelManager::updateStatisticsEntryAt(
    const int row, const QUuid& entryId, const AnalysisDataset& data)
{
    if (row < 0 || row >= m_statisticsEntries.size() || data.statistics.size() != 1)
    {
        return false;
    }
    auto& entry = m_statisticsEntries[row];
    if (entryId.isNull() || entry.entryId != entryId || entry.data.region.key() != data.region.key()
        || entry.data.statistics.front().field.id != data.statistics.front().field.id
        || data.mode != AnalysisMode::Measure)
    {
        return false;
    }
    entry.data = data;
    // The row keeps the name its page had when it was presented, even after the page is gone.
    if (m_sourceLabelResolver) entry.data.sourceLabel = m_sourceLabelResolver(data.region.sourceId);
    refreshStatisticsWidget(entry.data.region.key());
    return true;
}

void AnalysisPanelManager::show(const AnalysisDataset& data)
{
    AnalysisRequest request;
    request.mode = data.mode;
    request.region = data.region;
    MeasurementSnapshot snapshot;
    AnalysisResult result = AnalysisResultFactory::fromDataset(
        data,
        request,
        snapshot);
    show(std::make_shared<const AnalysisResult>(std::move(result)));
}

QString AnalysisPanelManager::effectiveSourceId(const AnalysisResult& result)
{
    if (!result.source.sourceId.trimmed().isEmpty())
    {
        return result.source.sourceId.trimmed();
    }
    if (!result.region.sourceId.trimmed().isEmpty())
    {
        return result.region.sourceId.trimmed();
    }
    if (result.dataset != nullptr && !result.dataset->region.sourceId.trimmed().isEmpty())
    {
        return result.dataset->region.sourceId.trimmed();
    }
    return result.request.region.sourceId.trimmed();
}

void AnalysisPanelManager::show(const AnalysisResultPtr& result)
{
    if (result == nullptr)
    {
        return;
    }

    const QString sourceId = effectiveSourceId(*result);
    if (!result->resultId.isNull())
    {
        m_resultSourceIds.insert(result->resultId, sourceId);
    }
    if (auto* tab = tabForResult(result->resultId)) {
        m_tabs->setCurrentWidget(tab); setPanelVisible(true); return;
    }
    const bool isReadyMeasurement = result->isReady()
        && isMeasurementMode(result->mode)
        && !result->dataset->statistics.isEmpty();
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
                ? result->dataset->statistics.isEmpty()
                : result->dataset->series.isEmpty());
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
        showReadyData(*result->dataset,
                      result->resultId,
                      result->request,
                      result->parentResultId,
                      sourceId);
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

void AnalysisPanelManager::showReadyData(const AnalysisDataset& data,
                                         const QUuid& resultId,
                                         const AnalysisRequest& request,
                                         const std::optional<QUuid>& parentResultId,
                                         const QString& sourceId)
{
    qInfo().nospace() << "[AnalysisPanelManager] Applying analysis result: mode="
                      << static_cast<int>(data.mode)
                      << ", series=" << data.series.size()
                      << ", statistics=" << data.statistics.size();
    if (isMeasurementMode(data.mode))
    {
        appendStatisticsEntry(data, resultId, sourceId);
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
                plot->setAnalysisDataset(data);
                plot->setAnalysisRequest(request);
                plot->setAnalysisResultId(resultId);
                plot->setProperty("analysisSourceId", sourceId);
                m_tabs->setCurrentIndex(index);
                return;
            }
        }
        addPlotTab(data, resultId, request, sourceId);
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

void AnalysisPanelManager::updateLineProfile(PlotViewWidget* const target, const AnalysisDataset& data)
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
    QVector<int> rows;
    for (int row = 0; row < m_statisticsEntries.size(); ++row)
        if (m_statisticsEntries[row].resultId == resultId) rows.append(row);
    if (!rows.isEmpty()) {
        removeStatisticsRows(rows);
        closed = true;
    }
    if (closed && !hasResultView(resultId))
    {
        m_resultSourceIds.remove(resultId);
    }
    return closed;
}

bool AnalysisPanelManager::hasResultView(const QUuid& resultId) const
{
    if (resultId.isNull()) return false;
    if (plotForResult(resultId) != nullptr) return true;
    const QString storedId = resultId.toString(QUuid::WithoutBraces);
    for (int index = 0; index < m_tabs->count(); ++index) {
        if (m_tabs->widget(index)->property("analysisResultId").toString() == storedId) return true;
    }
    for (const auto& entry : m_statisticsEntries)
    {
        if (entry.resultId == resultId) return true;
    }
    return false;
}

QVector<QUuid> AnalysisPanelManager::presentedResultIds() const
{
    QVector<QUuid> resultIds;
    const auto appendUnique = [&resultIds](const QUuid& resultId)
    {
        if (!resultId.isNull() && !resultIds.contains(resultId))
        {
            resultIds.append(resultId);
        }
    };
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* const tab = m_tabs->widget(index);
        if (const auto* const plot = qobject_cast<PlotViewWidget*>(tab))
        {
            appendUnique(plot->analysisResultId());
        }
        else
        {
            appendUnique(resultIdFromText(tab->property("analysisResultId").toString()));
        }
    }
    for (const auto& entry : m_statisticsEntries)
    {
        appendUnique(entry.resultId);
    }
    return resultIds;
}

QVector<QString> AnalysisPanelManager::sourceIdsForResult(const QUuid& resultId) const
{
    QVector<QString> sourceIds;
    if (m_resultSourceIds.contains(resultId))
    {
        sourceIds.append(m_resultSourceIds.value(resultId));
    }
    const QString storedId = resultId.toString(QUuid::WithoutBraces);
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* const tab = m_tabs->widget(index);
        if (const auto* const plot = qobject_cast<PlotViewWidget*>(tab))
        {
            if (plot->analysisResultId() == resultId)
            {
                sourceIds.append(plot->property("analysisSourceId").toString());
                sourceIds.append(plot->analysisRegionKey().sourceId);
            }
        }
        else if (tab->property("analysisResultId").toString() == storedId)
        {
            sourceIds.append(tab->property("analysisSourceId").toString());
        }
    }
    for (const auto& entry : m_statisticsEntries)
    {
        if (entry.resultId == resultId)
        {
            sourceIds.append(entry.sourceId);
            sourceIds.append(entry.data.region.sourceId);
        }
    }
    return sourceIds;
}

bool AnalysisPanelManager::resultMatchesSource(const QUuid& resultId, const QString& sourceId) const
{
    const QString wanted = canonicalSourceId(sourceId);
    const QVector<QString> candidates = sourceIdsForResult(resultId);
    if (wanted == QStringLiteral("__default__"))
    {
        return std::all_of(candidates.cbegin(), candidates.cend(),
                           [](const QString& candidate) { return canonicalSourceId(candidate) == QStringLiteral("__default__"); });
    }
    return std::any_of(candidates.cbegin(), candidates.cend(),
                       [&wanted](const QString& candidate) { return canonicalSourceId(candidate) == wanted; });
}

QVector<QUuid> AnalysisPanelManager::closeResultsForSource(const QString& sourceId)
{
    QVector<QUuid> closingIds;
    for (const QUuid& resultId : presentedResultIds())
    {
        if (resultMatchesSource(resultId, sourceId))
        {
            closingIds.append(resultId);
        }
    }
    if (closingIds.isEmpty())
    {
        return {};
    }

    // Same teardown path as closeResultViews(), with Measure rows removed in
    // one batch so statisticsRowsReindexed is published only once.
    for (int index = m_tabs->count() - 1; index >= 0; --index) {
        auto* const tab = m_tabs->widget(index);
        auto* const plot = qobject_cast<PlotViewWidget*>(tab);
        const QUuid tabResultId = plot != nullptr
            ? plot->analysisResultId()
            : resultIdFromText(tab->property("analysisResultId").toString());
        if (!tabResultId.isNull() && closingIds.contains(tabResultId))
        {
            closeTab(index);
        }
    }
    QVector<int> rows;
    for (int row = 0; row < m_statisticsEntries.size(); ++row)
    {
        if (closingIds.contains(m_statisticsEntries[row].resultId)) rows.append(row);
    }
    if (!rows.isEmpty())
    {
        removeStatisticsRows(rows);
    }
    for (const QUuid& resultId : closingIds)
    {
        m_resultSourceIds.remove(resultId);
    }
    return closingIds;
}

void AnalysisPanelManager::presentResults(const QVector<AnalysisResultPtr>& results)
{
    for (const AnalysisResultPtr& result : results)
    {
        if (result == nullptr || result->resultId.isNull()) continue;
        if (hasResultView(result->resultId)) continue;
        show(result);
    }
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
    m_resultSourceIds.clear();
    clearStatisticsEntries();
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
    // isVisible() follows ancestors; use explicit hide state so suppression
    // applied while a parent is hidden still sticks after the parent is shown.
    if (m_panel->isHidden() == !visible)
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
        clearStatisticsEntries();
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

void AnalysisPanelManager::addPlotTab(const AnalysisDataset& data,
                                      const QUuid& resultId,
                                      const AnalysisRequest& request,
                                      const QString& sourceId)
{
    auto* plot = new PlotViewWidget(m_tabs);
    plot->setAnalysisDataset(data);
    plot->setAnalysisRequest(request);
    plot->setAnalysisResultId(resultId);
    plot->setProperty("analysisSourceId",
                      sourceId.trimmed().isEmpty() ? data.region.sourceId : sourceId);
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
    status->setProperty("analysisSourceId", effectiveSourceId(result));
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

    AnalysisDataset titleData;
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

QVector<AnalysisDataset> AnalysisPanelManager::statisticsEntries() const
{
    QVector<AnalysisDataset> copied; copied.reserve(m_statisticsEntries.size());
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
            });
    connect(statistics,
            &StatisticsTableWidget::entryRemoved,
            this,
            [this](const int row)
            {
                removeStatisticsEntryAt(row);
            });
    connect(statistics,
            &StatisticsTableWidget::liveModeRequested,
            this,
            &AnalysisPanelManager::statisticsLiveModeRequested);
    m_statisticsWidget = statistics;
}

void AnalysisPanelManager::appendStatisticsEntry(const AnalysisDataset& data, const QUuid& resultId, const QString& sourceId)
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
    for (auto& row : measurementRows(data, resultTime))
    {
        // The row keeps the name its page had when it was presented, even after the page is gone.
        if (m_sourceLabelResolver) row.sourceLabel = m_sourceLabelResolver(row.region.sourceId);
        const QString entrySourceId = sourceId.trimmed().isEmpty() ? row.region.sourceId : sourceId;
        m_statisticsEntries.push_back({std::move(row), resultId, QUuid::createUuid(), entrySourceId});
    }
    ensureStatisticsTab();
    refreshStatisticsWidget(data.region.key());
}

void AnalysisPanelManager::setSourceLabelResolver(std::function<QString(const QString&)> resolver)
{
    m_sourceLabelResolver = std::move(resolver);
}

void AnalysisPanelManager::refreshStatisticsWidget(const AnalysisRegionKey& preferredRegionKey)
{
    if (m_statisticsEntries.isEmpty())
    {
        closeStatisticsTab();
        return;
    }

    ensureStatisticsTab();
    const QVector<AnalysisDataset> entries = statisticsEntries();
    AnalysisRegionKey activeRegionKey = preferredRegionKey;
    const auto activeEntry = std::find_if(
        entries.cbegin(),
        entries.cend(),
        [&activeRegionKey](const AnalysisDataset& data)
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
    QVector<int> rows;
    for (int row = 0; row < m_statisticsEntries.size(); ++row)
        if (m_statisticsEntries[row].data.region.key() == regionKey) rows.append(row);
    removeStatisticsRows(rows);
}

void AnalysisPanelManager::publishStatisticsRows()
{
    QHash<QUuid, int> rows;
    rows.reserve(m_statisticsEntries.size());
    for (int row = 0; row < m_statisticsEntries.size(); ++row)
        rows.insert(m_statisticsEntries[row].entryId, row);
    emit statisticsRowsReindexed(rows);
}

void AnalysisPanelManager::clearStatisticsEntries()
{
    if (m_statisticsEntries.isEmpty()) return;
    m_statisticsEntries.clear();
    publishStatisticsRows();
    emitActiveRegion();
}

void AnalysisPanelManager::removeStatisticsRows(QVector<int> rows, const bool closeEmptyTab)
{
    if (rows.isEmpty()) return;
    // Normalize original indexes before mutation; callers need not impose order or uniqueness.
    std::sort(rows.rbegin(), rows.rend());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    for (const int row : rows) m_statisticsEntries.removeAt(row);
    if (m_statisticsEntries.isEmpty())
    {
        if (closeEmptyTab) closeStatisticsTab();
    }
    else
    {
        refreshStatisticsWidget({});
    }
    publishStatisticsRows();
    emitActiveRegion();
}

void AnalysisPanelManager::removeStatisticsEntryAt(const int row)
{
    if (row < 0 || row >= m_statisticsEntries.size()) return;
    removeStatisticsRows({row}, false);
}

void AnalysisPanelManager::closeStatisticsTab()
{
    if (m_statisticsWidget.isNull())
    {
        clearStatisticsEntries();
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
        clearStatisticsEntries();
    }
}
