#include "engine/analysis/LiveAnalysisBindings.h"

#include <GraphicsEngine/GraphicsFrame.h>
#include "engine/analysis/AnalysisPanelManager.h"
#include "engine/analysis/AnalysisSourceResolver.h"
#include "graphics/plot/PlotViewWidget.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QPointF>
#include <QScopeGuard>

#include <algorithm>
#include <exception>
#include <limits>
#include <utility>
#include <vector>

namespace
{
void advance(std::uint64_t& epoch)
{
    if (epoch < (std::numeric_limits<std::uint64_t>::max)()) ++epoch;
}
}

LiveAnalysisBindings::LiveAnalysisBindings(Callbacks callbacks, AnalysisPanelManager& panel)
    : m_callbacks(std::move(callbacks))
    , m_panel(panel)
{
}

LiveAnalysisBinding* LiveAnalysisBindings::find(const QUuid& bindingId)
{
    const auto found = std::find_if(m_bindings.begin(), m_bindings.end(),
                                    [&bindingId](const LiveAnalysisBinding& binding)
                                    { return binding.bindingId == bindingId; });
    return found != m_bindings.end() ? &*found : nullptr;
}

LiveAnalysisBinding* LiveAnalysisBindings::findPlot(const PlotViewWidget* const plot)
{
    const auto found = std::find_if(m_bindings.begin(), m_bindings.end(),
                                    [plot](const LiveAnalysisBinding& binding) { return binding.plot == plot; });
    return found != m_bindings.end() ? &*found : nullptr;
}

LiveAnalysisBinding* LiveAnalysisBindings::findStatisticsRow(const int row)
{
    const auto found = std::find_if(m_bindings.begin(), m_bindings.end(),
                                    [row](const LiveAnalysisBinding& binding)
                                    { return binding.statisticsRow == row; });
    return found != m_bindings.end() ? &*found : nullptr;
}

bool LiveAnalysisBindings::anyLive() const
{
    return std::any_of(m_bindings.cbegin(), m_bindings.cend(),
                       [](const LiveAnalysisBinding& binding) { return binding.live; });
}

int LiveAnalysisBindings::pendingCount() const
{
    return static_cast<int>(std::count_if(m_bindings.cbegin(), m_bindings.cend(),
                                          [](const LiveAnalysisBinding& binding) { return binding.refreshPending; }));
}

LiveAnalysisBindings::Epochs LiveAnalysisBindings::currentEpochs(const QString& sourceId,
                                                                const AnalysisRegionKey& regionKey) const
{
    return {m_sourceEpochs.value(sourceId, 0), m_regionEpochs.value(regionKey, 0), m_registrationEpoch};
}

LiveAnalysisBindings::Epochs LiveAnalysisBindings::takeResultEpochs(const AnalysisResult& result,
                                                                   const QString& sourceId)
{
    const auto recorded = m_resultEpochs.find(result.resultId);
    if (recorded == m_resultEpochs.end()) return currentEpochs(sourceId, result.region.key());
    const Epochs epochs = recorded.value().epochs;
    m_resultEpochs.erase(recorded);
    return epochs;
}

void LiveAnalysisBindings::setEpochs(LiveAnalysisBinding& binding, const Epochs& epochs)
{
    binding.sourceEpoch = epochs.source;
    binding.regionEpoch = epochs.region;
    binding.sourceRegistryEpoch = epochs.registration;
}

void LiveAnalysisBindings::recordResult(const AnalysisResult& result)
{
    const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result.source.sourceId);
    m_resultEpochs.insert(result.resultId,
                          RecordedEpochs{sourceId, result.region.key(),
                                         currentEpochs(sourceId, result.region.key())});
}

void LiveAnalysisBindings::forgetResult(const QUuid& resultId)
{
    if (m_resultEpochs.remove(resultId))
    {
        pruneEpochs();
    }
}

void LiveAnalysisBindings::pruneEpochs()
{
    QSet<QString> usedSources;
    QSet<AnalysisRegionKey> usedRegions;
    for (const LiveAnalysisBinding& binding : std::as_const(m_bindings))
    {
        usedSources.insert(binding.sourceId);
        usedRegions.insert(binding.request.region.key());
    }
    for (const RecordedEpochs& recorded : std::as_const(m_resultEpochs))
    {
        usedSources.insert(recorded.sourceId);
        usedRegions.insert(recorded.regionKey);
    }
    for (auto it = m_sourceEpochs.begin(); it != m_sourceEpochs.end();)
    {
        if (usedSources.contains(it.key())) ++it;
        else it = m_sourceEpochs.erase(it);
    }
    for (auto it = m_regionEpochs.begin(); it != m_regionEpochs.end();)
    {
        if (usedRegions.contains(it.key())) ++it;
        else it = m_regionEpochs.erase(it);
    }
}

void LiveAnalysisBindings::bindPlot(PlotViewWidget& plot, const AnalysisResult& result)
{
    LiveAnalysisBinding* binding = findPlot(&plot);
    if (binding == nullptr)
    {
        LiveAnalysisBinding added;
        added.plot = &plot;
        m_bindings.push_back(std::move(added));
        binding = &m_bindings.back();
        connect(&plot, &QObject::destroyed, this, [this, closed = &plot]()
        {
            m_bindings.erase(
                std::remove_if(m_bindings.begin(), m_bindings.end(),
                               [closed](const LiveAnalysisBinding& candidate)
                               {
                                   return candidate.statisticsRow < 0
                                       && (candidate.plot.isNull() || candidate.plot.data() == closed);
                               }),
                m_bindings.end());
            pruneEpochs();
        });
    }
    binding->plotResultId = result.resultId;
    binding->request = result.request;
    binding->displayedRequest = result.request;
    binding->sourceId = AnalysisSourceResolver::canonicalSourceId(result.source.sourceId);
    binding->sourceKind = result.source.kind;
    binding->rangeChannel = result.source.rangeChannel;
    binding->fieldIds = result.dataset != nullptr ? analysisFieldIds(*result.dataset) : QVector<QString>{};
    binding->statisticsRow = -1;
    setEpochs(*binding, takeResultEpochs(result, binding->sourceId));
    binding->displayedGeneration = result.source.generation;
    binding->fieldUnavailable = false;
    ++binding->requestGeneration;
    plot.setLiveControlVisible(true);
    plot.setLiveControlState(binding->live, isAvailable(*binding));
}

void LiveAnalysisBindings::bindStatistics(const int firstRow, const AnalysisResult& result)
{
    const AnalysisDataset& data = *result.dataset;
    const QString sourceId = AnalysisSourceResolver::canonicalSourceId(result.source.sourceId);
    const Epochs epochs = takeResultEpochs(result, sourceId);
    for (int index = 0; index < data.statistics.size(); ++index)
    {
        LiveAnalysisBinding binding;
        binding.request = result.request;
        binding.displayedRequest = result.request;
        binding.sourceId = sourceId;
        binding.sourceKind = result.source.kind;
        binding.rangeChannel = result.source.rangeChannel;
        binding.fieldId = QString::fromStdString(data.statistics[index].field.id);
        binding.fieldIds = result.source.fieldIds;
        binding.statisticsRow = firstRow + index;
        binding.statisticsEntryId = m_panel.statisticsEntryIdAt(binding.statisticsRow);
        binding.displayedGeneration = result.source.generation;
        setEpochs(binding, epochs);
        m_bindings.push_back(std::move(binding));
    }
    m_panel.setStatisticsLiveControlsVisible(true);
    pruneEpochs();
    refreshAvailability();
}

void LiveAnalysisBindings::reindexStatistics(const QHash<QUuid, int>& rows)
{
    for (auto it = m_bindings.begin(); it != m_bindings.end();)
    {
        if (it->statisticsRow < 0) { ++it; continue; }
        const auto row = rows.constFind(it->statisticsEntryId);
        if (row == rows.cend()) it = m_bindings.erase(it);
        else { it->statisticsRow = row.value(); ++it; }
    }
    pruneEpochs();
    refreshAvailability();
}

void LiveAnalysisBindings::clear()
{
    m_bindings.clear();
    m_regionEpochs.clear();
    m_sourceEpochs.clear();
    m_resultEpochs.clear();
    m_panel.setStatisticsLiveControlsVisible(false);
}

bool LiveAnalysisBindings::isCurrent(const LiveAnalysisBinding& binding) const
{
    const Epochs epochs = currentEpochs(binding.sourceId, binding.request.region.key());
    return binding.sourceRegistryEpoch == epochs.registration && binding.sourceEpoch == epochs.source
        && binding.regionEpoch == epochs.region;
}

bool LiveAnalysisBindings::isAvailable(const LiveAnalysisBinding& binding) const
{
    if (binding.fieldUnavailable || !isCurrent(binding)) return false;
    if (binding.request.region.id != 0)
    {
        const QVector<AnalysisRegion> regions = m_callbacks.regions(binding.sourceId);
        if (std::none_of(regions.cbegin(), regions.cend(), [&binding](const AnalysisRegion& region)
                         { return region.id == binding.request.region.id; }))
        {
            return false;
        }
    }
    QString resourceId;
    const std::shared_ptr<const GraphicsFrame> frame = m_callbacks.sourceFrame(binding.sourceId, &resourceId);
    if (frame == nullptr) return false;
    const auto matches = [&binding, &resourceId](const std::string& id, const std::size_t count)
    {
        return (!resourceId.isEmpty() && QString::fromStdString(id) == resourceId)
            || (binding.sourceId == QStringLiteral("__default__") && count == 1);
    };
    if (binding.sourceKind == AnalysisSourceKind::Image)
    {
        return std::any_of(frame->images().cbegin(), frame->images().cend(),
                           [&matches, &frame](const GraphicsImageResource& resource)
        {
            return resource.payload.isValid() && matches(resource.descriptor.id, frame->images().size());
        });
    }
    return binding.rangeChannel.has_value()
        && std::any_of(frame->ranges().cbegin(), frame->ranges().cend(),
                       [&matches, &frame, &binding](const GraphicsRangeResource& resource)
        {
            return matches(resource.descriptor.id, frame->ranges().size())
                && rangeFrameHasChannel(resource.payload, *binding.rangeChannel);
        });
}

void LiveAnalysisBindings::showState(const LiveAnalysisBinding& binding, const bool live, const bool available)
{
    if (binding.plot != nullptr) binding.plot->setLiveControlState(live, available);
    else if (binding.statisticsRow >= 0) m_panel.setStatisticsLiveModeState(binding.statisticsRow, live, available);
}

void LiveAnalysisBindings::refreshAvailability()
{
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        const bool available = isAvailable(binding);
        if (!available) binding.live = false;
        showState(binding, binding.live, available);
    }
}

void LiveAnalysisBindings::invalidateSource(const QString& sourceId)
{
    advance(m_sourceEpochs[AnalysisSourceResolver::canonicalSourceId(sourceId)]);
    refreshAvailability();
    pruneEpochs();
}

void LiveAnalysisBindings::invalidateRegistration()
{
    advance(m_registrationEpoch);
    QSet<QString> advanced;
    for (const LiveAnalysisBinding& binding : std::as_const(m_bindings))
    {
        if (advanced.contains(binding.sourceId)) continue;
        advanced.insert(binding.sourceId);
        advance(m_sourceEpochs[binding.sourceId]);
    }
    refreshAvailability();
}

void LiveAnalysisBindings::setLive(LiveAnalysisBinding& binding, const bool live)
{
    ++binding.requestGeneration;
    binding.live = live;
    showState(binding, live, true);
    if (live) recalculate(binding);
}

void LiveAnalysisBindings::changeRegion(const AnalysisRegion& region)
{
    const AnalysisRegionKey key = region.key();
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (binding.request.region.key() != key || binding.regionEpoch != m_regionEpochs.value(key, 0)) continue;
        binding.request.region = region;
        ++binding.requestGeneration;
        if (binding.live) recalculate(binding);
        else showState(binding, false, isAvailable(binding));
    }
}

void LiveAnalysisBindings::removeRegion(const AnalysisRegionKey& regionKey)
{
    advance(m_regionEpochs[regionKey]);
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (binding.request.region.key() != regionKey) continue;
        binding.live = false;
        ++binding.requestGeneration;
        showState(binding, false, false);
    }
    pruneEpochs();
}

void LiveAnalysisBindings::requestRefresh(const QString& sourceId)
{
    const QString canonicalSource = AnalysisSourceResolver::canonicalSourceId(sourceId);
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (binding.sourceId != canonicalSource || !binding.live) continue;
        record(Diagnostic::Requested);
        binding.refreshPending = true;
    }
    refreshAvailability();
}

void LiveAnalysisBindings::flushPending()
{
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (!binding.refreshPending) continue;
        binding.refreshPending = false;
        if (binding.live && isAvailable(binding)) recalculate(binding);
        else record(Diagnostic::Skipped);
    }
    refreshAvailability();
}

void LiveAnalysisBindings::recalculate(LiveAnalysisBinding& binding)
{
    if (!binding.live || !isAvailable(binding))
    {
        refreshAvailability();
        return;
    }
    QElapsedTimer timer;
    if (m_callbacks.diagnosticsEnabled()) timer.start();
    const auto recordTiming = qScopeGuard([this, &timer]()
    {
        if (timer.isValid()) m_callbacks.recordDiagnostic(Diagnostic::Calculated, timer.nsecsElapsed() / 1000);
    });
    const auto snapshot = m_callbacks.captureSnapshot(binding.sourceId, binding.sourceKind, binding.rangeChannel);
    if (!snapshot.has_value())
    {
        refreshAvailability();
        return;
    }
    AnalysisRequest request = binding.request;
    request.sourceKind = binding.sourceKind;
    request.rangeChannel = binding.rangeChannel;
    request.region.sourceId = binding.sourceId;
    if (request.region.id == 0 && request.region.shape == AnalysisRegionShape::Rectangle)
    {
        const int width = snapshot->nativeImage ? snapshot->nativeImage->width
            : (snapshot->rangeFrame ? snapshot->rangeFrame->width : 0);
        const int height = snapshot->nativeImage ? snapshot->nativeImage->height
            : (snapshot->rangeFrame ? snapshot->rangeFrame->height : 0);
        if (width > 0 && height > 0)
        {
            request.region.center = QPointF((static_cast<double>(width) - 1.0) / 2.0,
                                            (static_cast<double>(height) - 1.0) / 2.0);
            request.region.width = static_cast<double>(width);
            request.region.height = static_cast<double>(height);
            request.region.angle = 0.0;
        }
    }
    if (request.region.id != 0)
    {
        const QVector<AnalysisRegion> regions = m_callbacks.regions(binding.sourceId);
        const auto region = std::find_if(regions.cbegin(), regions.cend(), [&request](const AnalysisRegion& candidate)
                                         { return candidate.id == request.region.id; });
        if (region == regions.cend())
        {
            refreshAvailability();
            return;
        }
        request.region = *region;
        request.region.sourceId = binding.sourceId;
    }
    try
    {
        AnalysisDataset data = m_callbacks.calculate(*snapshot, request);
        if (timer.isValid())
        {
            m_callbacks.recordDiagnostic(Diagnostic::Calculated, timer.nsecsElapsed() / 1000);
            timer.invalidate();
        }
        apply(binding, std::move(request), std::move(data), snapshot->generation);
    }
    catch (const std::exception&)
    {
        // A live view keeps its last valid data until its source can be measured again.
    }
    catch (...)
    {
        // Keep accepted-frame presentation free of per-frame error tabs and log spam.
    }
}

void LiveAnalysisBindings::apply(LiveAnalysisBinding& binding, AnalysisRequest request, AnalysisDataset data,
                                 const std::uint64_t generation)
{
    QElapsedTimer elapsed;
    if (m_callbacks.diagnosticsEnabled()) elapsed.start();
    const auto timing = qScopeGuard([this, &elapsed]()
    { if (elapsed.isValid()) m_callbacks.recordDiagnostic(Diagnostic::Applied, elapsed.nsecsElapsed() / 1000); });
    if (binding.statisticsRow >= 0)
    {
        if (m_panel.statisticsEntryIdAt(binding.statisticsRow) != binding.statisticsEntryId) return;
        const auto statistic = std::find_if(data.statistics.cbegin(), data.statistics.cend(),
                                            [&binding](const AnalysisStatistics& value)
                                            { return QString::fromStdString(value.field.id) == binding.fieldId; });
        if (statistic == data.statistics.cend())
        {
            if (analysisFieldIds(data).isEmpty()) return;
            binding.fieldUnavailable = true;
            binding.live = false;
            m_panel.setStatisticsLiveModeState(binding.statisticsRow, false, false);
            refreshAvailability();
            return;
        }
        data.statistics = {*statistic};
        data.resultTime = QDateTime::currentDateTime();
        if (!m_panel.updateStatisticsEntryAt(binding.statisticsRow, binding.statisticsEntryId, data)) return;
        binding.request = request;
        binding.displayedRequest = request;
        binding.displayedGeneration = generation;
    }
    else if (binding.plot != nullptr)
    {
        const QVector<QString> currentFieldIds = analysisFieldIds(data);
        QVector<QString> expectedFieldIds = binding.fieldIds;
        std::sort(expectedFieldIds.begin(), expectedFieldIds.end());
        if (!currentFieldIds.isEmpty() && !expectedFieldIds.isEmpty() && currentFieldIds != expectedFieldIds)
        {
            binding.fieldUnavailable = true;
            binding.live = false;
            binding.plot->setLiveControlState(false, false);
            refreshAvailability();
            return;
        }
        binding.plot->refreshAnalysisDataset(data);
        binding.plot->setAnalysisRequest(request);
        binding.plot->setAnalysisResultId({});
        if (expectedFieldIds.isEmpty() && !currentFieldIds.isEmpty()) binding.fieldIds = currentFieldIds;
        binding.request = request;
        binding.displayedRequest = request;
        binding.displayedGeneration = generation;
    }
}

QVector<LiveAnalysisBindings::Transferred> LiveAnalysisBindings::capture(const QString& tabId) const
{
    QVector<Transferred> captured;
    for (const LiveAnalysisBinding& binding : m_bindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId) continue;
        Transferred transferred;
        transferred.bindingId = binding.bindingId;
        transferred.plotResultId = binding.plotResultId;
        transferred.live = binding.live;
        transferred.statistics = binding.statisticsRow >= 0;
        transferred.mode = binding.request.mode;
        transferred.regionKey = binding.request.region.key();
        transferred.fieldId = binding.fieldId;
        transferred.fieldIds = binding.fieldIds;
        transferred.requestGeneration = binding.requestGeneration;
        captured.push_back(std::move(transferred));
    }
    return captured;
}

void LiveAnalysisBindings::restore(const QString& tabId, const QVector<Transferred>& captured)
{
    if (captured.isEmpty()) return;
    const QPointer<LiveAnalysisBindings> self(this);
    std::vector<bool> used(static_cast<std::size_t>(captured.size()), false);
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId) continue;
        const bool statistics = binding.statisticsRow >= 0;
        for (qsizetype index = 0; index < captured.size(); ++index)
        {
            const Transferred& candidate = captured[index];
            if (used[static_cast<std::size_t>(index)] || candidate.statistics != statistics
                || (!statistics && candidate.plotResultId != binding.plotResultId)
                || (statistics && (candidate.mode != binding.request.mode
                    || !(candidate.regionKey == binding.request.region.key())
                    || (!candidate.fieldId.isEmpty() && candidate.fieldId != binding.fieldId))))
            {
                continue;
            }
            used[static_cast<std::size_t>(index)] = true;
            binding.bindingId = candidate.bindingId;
            binding.live = candidate.live;
            binding.requestGeneration = candidate.requestGeneration;
            setEpochs(binding, currentEpochs(tabId, binding.request.region.key()));
            break;
        }
    }
    refreshAvailability();
    if (!self) return;
    for (LiveAnalysisBinding& binding : m_bindings)
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId || !binding.live
            || !isAvailable(binding))
        {
            continue;
        }
        recalculate(binding);
        if (!self) return;
    }
}

void LiveAnalysisBindings::restorePlotResultIds(const QString& tabId, const QVector<AnalysisResultPtr>& results)
{
    for (const LiveAnalysisBinding& binding : std::as_const(m_bindings))
    {
        if (AnalysisSourceResolver::canonicalSourceId(binding.sourceId) != tabId
            || binding.statisticsRow >= 0 || binding.plot == nullptr)
        {
            continue;
        }
        // Live refresh intentionally clears the public result ID: its current numeric data is
        // not a retained immutable result. For transfer only, restore its exact retained record,
        // not a newer independent plot of the same region, and leave valid exposed IDs alone.
        if (!binding.plot->analysisResultId().isNull() || binding.plotResultId.isNull()) continue;
        const auto match = std::find_if(results.cbegin(), results.cend(), [&](const AnalysisResultPtr& candidate)
        {
            return candidate != nullptr
                && candidate->resultId == binding.plotResultId
                && AnalysisSourceResolver::canonicalSourceId(candidate->source.sourceId) == tabId;
        });
        if (match != results.cend()) binding.plot->setAnalysisResultId((*match)->resultId);
    }
}

void LiveAnalysisBindings::appendJson(QJsonArray& target, const QSet<QString>* const pages) const
{
    for (const LiveAnalysisBinding& binding : m_bindings)
    {
        if (binding.statisticsRow < 0 && binding.plot.isNull()) continue;
        if (pages != nullptr && !pages->contains(AnalysisSourceResolver::canonicalSourceId(binding.sourceId))) continue;
        target.append(toJson(binding));
    }
}

void LiveAnalysisBindings::record(const Diagnostic event, const quint64 wallUs) const
{
    if (m_callbacks.diagnosticsEnabled()) m_callbacks.recordDiagnostic(event, wallUs);
}

QJsonObject LiveAnalysisBindings::toJson(const LiveAnalysisBinding& binding) const
{
    const auto mode = binding.statisticsRow >= 0 ? QStringLiteral("measure")
        : binding.request.mode == AnalysisMode::Histogram ? QStringLiteral("histogram")
        : binding.request.mode == AnalysisMode::ProjectionProfile ? QStringLiteral("projection") : QStringLiteral("line-profile");
    QJsonArray fields;
    if (binding.statisticsRow >= 0) fields.append(binding.fieldId);
    else for (const auto& field : binding.fieldIds) fields.append(field);
    const bool available = isAvailable(binding);
    return QJsonObject{{"bindingId", binding.bindingId.toString(QUuid::WithoutBraces)},
        {"kind", binding.statisticsRow >= 0 ? "measure-row" : "plot"}, {"mode", mode},
        {"sourceId", binding.sourceId}, {"sourceKind", binding.sourceKind == AnalysisSourceKind::Image ? "image" : "range"},
        {"rangeChannel", binding.rangeChannel ? QJsonValue(QString::fromStdString(binding.rangeChannel->text()))
                                              : QJsonValue(QJsonValue::Null)},
        {"roiId", QString::number(binding.request.region.id)}, {"fieldIds", fields},
        {"live", binding.live && available}, {"available", available},
        {"displayedGeneration", QString::number(binding.displayedGeneration)}, {"refreshPending", binding.refreshPending}};
}
