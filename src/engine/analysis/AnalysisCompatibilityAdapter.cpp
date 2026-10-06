#include "AnalysisCompatibilityAdapter.h"

#include <QDateTime>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
constexpr auto kLegacyAdapterVersion = "legacy-analysis-adapter-1";

/** @brief Collects the descriptor IDs represented by one compatibility result. */
[[nodiscard]] QVector<QString> fieldIdsFor(const AnalysisData& data)
{
    QVector<QString> ids;
    const auto append = [&ids](const MeasurementFieldDescriptor& field)
    {
        if (!field.id.empty())
        {
            ids.push_back(QString::fromStdString(field.id));
        }
    };
    append(data.xField);
    append(data.projectionYField);
    append(data.yField);
    for (const AnalysisSeries& series : data.series)
    {
        append(series.field);
    }
    for (const AnalysisStatistics& statistic : data.statistics)
    {
        append(statistic.field);
    }
    return ids;
}

/** @brief Adds two sample counts without wrapping at the unsigned limit. */
[[nodiscard]] std::uint64_t saturatingAdd(const std::uint64_t left, const std::uint64_t right)
{
    if (right > std::numeric_limits<std::uint64_t>::max() - left)
    {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return left + right;
}

/**
 * @brief Checks whether legacy output contains at least one valid result value.
 * @param data Legacy analysis output to inspect.
 * @return True when a scalar row or finite plotted pair is available.
 */
[[nodiscard]] bool hasRequiredPayload(const AnalysisData& data) noexcept
{
    if (isMeasurementMode(data.mode))
    {
        return std::any_of(data.statistics.cbegin(),
                           data.statistics.cend(),
                           [](const AnalysisStatistics& statistic)
                           {
                               return statistic.count > 0U;
                           });
    }

    return std::any_of(data.series.cbegin(),
                       data.series.cend(),
                       [](const AnalysisSeries& series)
                       {
                           if (series.hasExactBins
                               && !series.binCounts.isEmpty()
                               && series.x.size() == series.binCounts.size()
                               && series.binEdges.size() == series.binCounts.size() + 1)
                           {
                               return true;
                           }
                           const int count = std::min(series.x.size(), series.y.size());
                           for (int index = 0; index < count; ++index)
                           {
                               if (std::isfinite(series.x[index])
                                   && std::isfinite(series.y[index]))
                               {
                                   return true;
                               }
                           }
                           return false;
                       });
}
}

AnalysisResult AnalysisCompatibilityAdapter::fromLegacy(
    AnalysisData data,
    const AnalysisRequest& request,
    const MeasurementSnapshot& snapshot,
    const std::optional<QUuid>& parentResultId)
{
    AnalysisResult result = baseResult(request, snapshot);
    result.parentResultId = parentResultId;
    result.title = data.title;
    result.mode = data.mode;
    result.region = data.region;
    result.compatibilityData = std::make_shared<const AnalysisData>(std::move(data));
    result.source.fieldIds = fieldIdsFor(*result.compatibilityData);
    result.plotDataset = toPlotDataset(*result.compatibilityData);
    populateSampleCounts(*result.compatibilityData, result.sampleCounts);

    if (!hasRequiredPayload(*result.compatibilityData))
    {
        result.state = AnalysisResultState::Empty;
        result.errorCode = AnalysisErrorCode::NoValidSamples;
        const bool rejectedByValidityRule = result.sampleCounts.exact
            && result.sampleCounts.total > 0U
            && result.sampleCounts.valid == 0U;
        if (rejectedByValidityRule)
        {
            result.diagnostic = isMeasurementMode(result.mode)
                ? QStringLiteral("The selected field has no valid measurement samples under its validity/null rule.")
                : QStringLiteral("The selected field has no plottable samples under its validity/null rule.");
        }
        else
        {
            result.diagnostic = isMeasurementMode(result.mode)
                ? QStringLiteral("The selected field has no valid measurement samples.")
                : QStringLiteral("The selected field produced no plottable samples.");
        }
    }

    return result;
}

AnalysisResult AnalysisCompatibilityAdapter::empty(
    const AnalysisRequest& request,
    const std::optional<MeasurementSnapshot>& snapshot,
    const QString& diagnostic)
{
    AnalysisResult result = baseResult(request, snapshot);
    result.state = AnalysisResultState::Empty;
    result.errorCode = AnalysisErrorCode::NoValidSamples;
    result.diagnostic = diagnostic;
    return result;
}

AnalysisResult AnalysisCompatibilityAdapter::error(
    const AnalysisRequest& request,
    const std::optional<MeasurementSnapshot>& snapshot,
    const AnalysisErrorCode errorCode,
    const QString& diagnostic)
{
    AnalysisResult result = baseResult(request, snapshot);
    result.state = AnalysisResultState::Error;
    result.errorCode = errorCode;
    result.diagnostic = diagnostic;
    return result;
}

AnalysisResult AnalysisCompatibilityAdapter::cancelled(
    const AnalysisRequest& request,
    const std::optional<MeasurementSnapshot>& snapshot,
    const QString& diagnostic)
{
    AnalysisResult result = baseResult(request, snapshot);
    result.state = AnalysisResultState::Cancelled;
    result.errorCode = AnalysisErrorCode::Cancelled;
    result.diagnostic = diagnostic;
    return result;
}

std::shared_ptr<const PlotDataset> AnalysisCompatibilityAdapter::toPlotDataset(
    const AnalysisData& data)
{
    auto dataset = std::make_shared<PlotDataset>();
    dataset->mode = data.mode;
    dataset->xLabel = data.xLabel;
    dataset->yLabel = data.yLabel;
    dataset->xField = data.xField;
    dataset->projectionYField = data.projectionYField;
    dataset->yField = data.yField;
    dataset->kind = data.mode == AnalysisMode::Histogram
        ? PlotDatasetKind::Histogram
        : (isMeasurementMode(data.mode) ? PlotDatasetKind::Statistics : PlotDatasetKind::XY);

    for (int index = 0; index < data.series.size(); ++index)
    {
        const AnalysisSeries& sourceSeries = data.series[index];
        PlotDatasetSeries series;
        series.id = QStringLiteral("series-%1").arg(index + 1);
        series.label = sourceSeries.name;
        series.field = sourceSeries.field;
        series.role = sourceSeries.role;
        series.x = sourceSeries.x;
        series.y = sourceSeries.y;
        series.binEdges = sourceSeries.binEdges;
        series.binCounts = sourceSeries.binCounts;
        series.sampleCounts = sourceSeries.sampleCounts;
        series.totalSampleCounts = sourceSeries.totalSampleCounts;
        series.hasExactBins = sourceSeries.hasExactBins;
        series.hasIntegralSourceValues = sourceSeries.hasIntegralSourceValues;
        series.hasDiscreteUnitBins = sourceSeries.hasDiscreteUnitBins;
        series.hasObservedDomain = sourceSeries.hasObservedDomain;
        dataset->series.push_back(std::move(series));
    }

    return dataset;
}

AnalysisResult AnalysisCompatibilityAdapter::baseResult(
    const AnalysisRequest& request,
    const std::optional<MeasurementSnapshot>& snapshot)
{
    AnalysisResult result;
    result.resultId = QUuid::createUuid();
    result.mode = request.mode;
    result.request = request;
    result.region = request.region;
    result.title = QStringLiteral("Analysis");
    result.algorithmVersion = QString::fromLatin1(kLegacyAdapterVersion);
    if (snapshot.has_value())
    {
        result.source.sourceId = snapshot->sourceId;
        result.source.inputId = snapshot->inputId;
        result.source.resourceId = snapshot->resourceId;
        result.source.kind = snapshot->kind;
        result.source.rangeChannel = snapshot->rangeChannel;
        result.source.generation = snapshot->generation;
        result.source.producerFrameId = snapshot->producerFrameId;
        result.source.capturedAtUtc = snapshot->capturedAtUtc;
        result.source.sourceFormat = snapshot->sourceFormat;
    }
    return result;
}

void AnalysisCompatibilityAdapter::populateSampleCounts(
    const AnalysisData& data,
    AnalysisSampleCounts& counts)
{
    if (data.hasExactSourceSampleCounts)
    {
        counts.exact = true;
        counts.total = data.sourceSampleTotal;
        counts.valid = std::min(data.sourceSampleValid, data.sourceSampleTotal);
        counts.invalid = counts.total - counts.valid;
        return;
    }

    if (!data.statistics.isEmpty())
    {
        counts.exact = true;
        for (const AnalysisStatistics& statistic : data.statistics)
        {
            const std::uint64_t total = statistic.total == 0U
                ? statistic.count
                : std::max(statistic.total, statistic.count);
            counts.total = saturatingAdd(counts.total, total);
            counts.valid = saturatingAdd(counts.valid, statistic.count);
            counts.invalid = saturatingAdd(
                counts.invalid,
                total - std::min(total, statistic.count));
        }
        return;
    }

    // Legacy series do not carry source validity masks. Preserve explicit
    // projection/bin weights when available and classify finite pairs rather
    // than counting NaN gaps as valid measurements.
    for (const AnalysisSeries& series : data.series)
    {
        const int pairCount = std::min(series.x.size(), series.y.size());
        const bool hasSampleWeights = series.sampleCounts.size() == pairCount;
        const bool hasBinCounts = series.hasExactBins
            && series.binCounts.size() == pairCount;
        for (int index = 0; index < pairCount; ++index)
        {
            const std::uint64_t weight = hasSampleWeights
                ? series.sampleCounts[index]
                : (hasBinCounts ? series.binCounts[index] : 1U);
            if (weight == 0U)
            {
                continue;
            }

            counts.total = saturatingAdd(counts.total, weight);
            if (std::isfinite(series.x[index]) && std::isfinite(series.y[index]))
            {
                counts.valid = saturatingAdd(counts.valid, weight);
            }
            else
            {
                counts.invalid = saturatingAdd(counts.invalid, weight);
            }
        }
    }
}
