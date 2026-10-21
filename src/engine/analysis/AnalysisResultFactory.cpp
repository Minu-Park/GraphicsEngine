#include "AnalysisResultFactory.h"

#include <QDateTime>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
constexpr auto kAlgorithmVersion = "analysis-core-1";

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
 * @brief Checks whether analysis output contains at least one valid result value.
 * @param data Canonical analysis output to inspect.
 * @return True when a scalar row or finite plotted pair is available.
 */
[[nodiscard]] bool hasRequiredPayload(const AnalysisDataset& data) noexcept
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

AnalysisResult AnalysisResultFactory::fromDataset(
    AnalysisDataset data,
    const AnalysisRequest& request,
    const MeasurementSnapshot& snapshot,
    const std::optional<QUuid>& parentResultId)
{
    AnalysisResult result = baseResult(request, snapshot);
    result.parentResultId = parentResultId;
    result.title = data.title;
    result.mode = data.mode;
    result.region = data.region;
    if (!data.resultTime.isValid()) data.resultTime = QDateTime::currentDateTime();
    result.dataset = std::make_shared<const AnalysisDataset>(std::move(data));
    result.source.fieldIds = analysisFieldIds(*result.dataset);

    populateSampleCounts(*result.dataset, result.sampleCounts);

    if (!hasRequiredPayload(*result.dataset))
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

AnalysisResult AnalysisResultFactory::empty(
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

AnalysisResult AnalysisResultFactory::error(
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

AnalysisResult AnalysisResultFactory::cancelled(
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

AnalysisResult AnalysisResultFactory::baseResult(
    const AnalysisRequest& request,
    const std::optional<MeasurementSnapshot>& snapshot)
{
    AnalysisResult result;
    result.resultId = QUuid::createUuid();
    result.mode = request.mode;
    result.request = request;
    result.region = request.region;
    result.title = QStringLiteral("Analysis");
    result.algorithmVersion = QString::fromLatin1(kAlgorithmVersion);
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

void AnalysisResultFactory::populateSampleCounts(
    const AnalysisDataset& data,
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

}
