#include "engine/analysis/AnalysisComparison.h"

#include <cmath>

namespace
{
/** @brief Treats two non-finite request numbers as the same unset value. */
bool sameNumber(const double left, const double right) noexcept
{
    if (!std::isfinite(left) || !std::isfinite(right)) return !std::isfinite(left) && !std::isfinite(right);
    return left == right;
}

/** @brief Compares only the geometry that defines the sampled area of the shape. */
bool sameGeometry(const AnalysisRegion& left, const AnalysisRegion& right)
{
    if (left.shape != right.shape) return false;
    switch (left.shape)
    {
    case AnalysisRegionShape::Line:
        return left.line == right.line;
    case AnalysisRegionShape::Polygon:
        return left.vertices == right.vertices;
    case AnalysisRegionShape::Rectangle:
    case AnalysisRegionShape::Ellipse:
        break;
    }
    // QPointF equality is fuzzy; geometry identity is exact source-pixel values.
    return sameNumber(left.center.x(), right.center.x()) && sameNumber(left.center.y(), right.center.y())
        && sameNumber(left.width, right.width)
        && sameNumber(left.height, right.height) && sameNumber(left.angle, right.angle);
}

bool sameRequest(const AnalysisRequest& left, const AnalysisRequest& right)
{
    return left.bins == right.bins && left.histogramBinMode == right.histogramBinMode
        && sameNumber(left.histogramBinWidth, right.histogramBinWidth)
        && left.histogramBinUnit == right.histogramBinUnit;
}

bool sameField(const MeasurementFieldDescriptor& left, const MeasurementFieldDescriptor& right)
{
    return left.id == right.id && left.displayName == right.displayName && left.unitSymbol == right.unitSymbol
        && left.domain == right.domain && left.sampleKind == right.sampleKind && left.bitsPerSample == right.bitsPerSample;
}

bool sameIdentity(const AnalysisStatistics& left, const AnalysisStatistics& right)
{
    return left.name == right.name && sameField(left.field, right.field);
}

const QVector<AnalysisStatistics>& rowsOf(const AnalysisResult& result)
{
    static const QVector<AnalysisStatistics> empty;
    return result.dataset ? result.dataset->statistics : empty;
}

/** @brief Returns the index of the after row with the same identity, or -1. */
qsizetype findIdentity(const QVector<AnalysisStatistics>& rows, const AnalysisStatistics& row)
{
    for (qsizetype index = 0; index < rows.size(); ++index)
        if (sameIdentity(rows[index], row)) return index;
    return -1;
}

bool hasRepeatedIdentity(const QVector<AnalysisStatistics>& rows)
{
    for (qsizetype index = 0; index < rows.size(); ++index)
        for (qsizetype other = index + 1; other < rows.size(); ++other)
            if (sameIdentity(rows[index], rows[other])) return true;
    return false;
}

/** @brief Requires both row sets to contain exactly the same unique identities. */
bool sameRowIdentities(const QVector<AnalysisStatistics>& left, const QVector<AnalysisStatistics>& right)
{
    if (left.size() != right.size() || hasRepeatedIdentity(left) || hasRepeatedIdentity(right)) return false;
    for (const auto& row : left)
        if (findIdentity(right, row) < 0) return false;
    return true;
}

AnalysisMetricDelta metric(const double before, const double after) noexcept
{
    AnalysisMetricDelta value{before, after, std::nullopt};
    if (std::isfinite(before) && std::isfinite(after))
    {
        const double difference = after - before;
        if (std::isfinite(difference)) value.delta = difference;
    }
    return value;
}
}

AnalysisComparison compareAnalysisStatistics(const AnalysisResult& before, const AnalysisResult& after)
{
    AnalysisComparison comparison;
    auto& mismatches = comparison.mismatches;
    if (before.mode != after.mode) mismatches.push_back(AnalysisComparisonMismatch::Mode);
    if (before.source.kind != after.source.kind) mismatches.push_back(AnalysisComparisonMismatch::SourceKind);
    if (before.source.rangeChannel != after.source.rangeChannel) mismatches.push_back(AnalysisComparisonMismatch::RangeChannel);
    if (before.source.sourceFormat != after.source.sourceFormat) mismatches.push_back(AnalysisComparisonMismatch::SourceFormat);
    if (before.algorithmVersion != after.algorithmVersion) mismatches.push_back(AnalysisComparisonMismatch::AlgorithmVersion);
    if (!sameGeometry(before.region, after.region)) mismatches.push_back(AnalysisComparisonMismatch::Geometry);
    if (!sameRequest(before.request, after.request)) mismatches.push_back(AnalysisComparisonMismatch::Request);
    if (!before.isReady() || !after.isReady()) mismatches.push_back(AnalysisComparisonMismatch::State);

    const auto& beforeRows = rowsOf(before);
    const auto& afterRows = rowsOf(after);
    const auto beforeUnit = before.dataset ? before.dataset->statisticsUnit : std::nullopt;
    const auto afterUnit = after.dataset ? after.dataset->statisticsUnit : std::nullopt;
    if (beforeUnit != afterUnit || !sameRowIdentities(beforeRows, afterRows))
        mismatches.push_back(AnalysisComparisonMismatch::QuantityOrUnit);
    if (!mismatches.empty()) return comparison;

    comparison.statisticsUnit = beforeUnit;
    comparison.deltas.reserve(beforeRows.size());
    for (const auto& row : beforeRows)
    {
        const auto& changed = afterRows[findIdentity(afterRows, row)];
        AnalysisStatisticsDelta delta;
        delta.name = row.name;
        delta.field = row.field;
        delta.beforeCount = row.count;
        delta.afterCount = changed.count;
        delta.beforeTotal = row.total;
        delta.afterTotal = changed.total;
        delta.minimum = metric(row.minimum, changed.minimum);
        delta.maximum = metric(row.maximum, changed.maximum);
        delta.mean = metric(row.mean, changed.mean);
        delta.stddev = metric(row.stddev, changed.stddev);
        comparison.deltas.push_back(std::move(delta));
    }
    return comparison;
}

const char* analysisComparisonMismatchName(const AnalysisComparisonMismatch mismatch) noexcept
{
    switch (mismatch)
    {
    case AnalysisComparisonMismatch::Mode: return "mode";
    case AnalysisComparisonMismatch::SourceKind: return "source-kind";
    case AnalysisComparisonMismatch::RangeChannel: return "range-channel";
    case AnalysisComparisonMismatch::SourceFormat: return "source-format";
    case AnalysisComparisonMismatch::AlgorithmVersion: return "algorithm-version";
    case AnalysisComparisonMismatch::Geometry: return "geometry";
    case AnalysisComparisonMismatch::Request: return "request";
    case AnalysisComparisonMismatch::State: return "state";
    case AnalysisComparisonMismatch::QuantityOrUnit: return "quantity-or-unit";
    }
    return "unknown";
}
