#include "engine/analysis/AnalysisComparison.h"

#include <cmath>

namespace
{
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
    return left.center.x() == right.center.x() && left.center.y() == right.center.y()
        && left.width == right.width && left.height == right.height && left.angle == right.angle;
}

/** @brief Mirrors HistogramBinPlanner: a width applies only to Width mode with a finite positive value. */
bool requestsBinWidth(const AnalysisRequest& request) noexcept
{
    return request.histogramBinMode == HistogramBinMode::Width
        && std::isfinite(request.histogramBinWidth) && request.histogramBinWidth > 0.0;
}

/**
 * @brief Compares only the request fields the Histogram calculation reads.
 *
 * Other modes do not read bin settings, so residual values cannot refuse them;
 * a mode difference is reported separately. The bin count is the fallback of
 * every bin mode. Width and unit count only when a width is requested, so
 * 0.0 and non-finite "unset" widths are equivalent.
 */
bool sameRequest(const AnalysisResult& left, const AnalysisResult& right)
{
    if (left.mode != AnalysisMode::Histogram || right.mode != AnalysisMode::Histogram) return true;
    const auto& a = left.request;
    const auto& b = right.request;
    if (a.histogramBinMode != b.histogramBinMode || a.bins != b.bins) return false;
    const bool widthA = requestsBinWidth(a);
    if (widthA != requestsBinWidth(b)) return false;
    return !widthA || (a.histogramBinWidth == b.histogramBinWidth && a.histogramBinUnit == b.histogramBinUnit);
}

// A value-converted field (calibrated or with a declared unit) keeps its
// numeric meaning when only the declared precision changes, for example a PGM
// maxval or PNG sBIT change. A native/decoded code field uses bitsPerSample as
// its code scale, so different precision is a different quantity there.
bool sameField(const MeasurementFieldDescriptor& left, const MeasurementFieldDescriptor& right)
{
    if (left.id != right.id || left.displayName != right.displayName
        || left.unitSymbol != right.unitSymbol || left.domain != right.domain
        || left.sampleKind != right.sampleKind)
    {
        return false;
    }
    const bool convertedValue = left.domain == MeasurementValueDomain::Calibrated
        || !left.unitSymbol.empty();
    return convertedValue || left.bitsPerSample == right.bitsPerSample;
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
    if (!sameRequest(before, after)) mismatches.push_back(AnalysisComparisonMismatch::Request);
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
