#pragma once

/**
 * @file AnalysisTypes.h
 * @brief Defines analysis request, plot series, statistics, and render data structures.
 *
 * This is the analysis data contract between ImageViewWidget, AnalysisCalculator,
 * PlotViewWidget, StatisticsTableWidget, and AnalysisPanelManager.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/MeasurementField.h"

#include <QColor>
#include <QDateTime>
#include <QLine>
#include <QMetaType>
#include <QPoint>
#include <QPointF>
#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>
#include <algorithm>

/**
 * @brief Identifies the operation used to produce canonical analysis data.
 *
 * The long-term metrology contract will separate field, target, operation, and
 * result presentation. These values define the shared reducer operation boundary.
 */
enum class AnalysisMode
{
    LineProfile = 0,
    Histogram = 1,
    ProjectionProfile = 2,
    /** @brief Computes scalar measurements for the selected field and target. */
    Measure = 4
};

/**
 * @brief Returns whether an analysis mode produces scalar measurement rows.
 * @param mode Mode to classify.
 * @return True for the Measure operation.
 */
[[nodiscard]] inline bool isMeasurementMode(const AnalysisMode mode) noexcept
{
    return mode == AnalysisMode::Measure;
}

/**
 * One analysis geometry contract.  New shapes retain the same stable region
 * ID, so overlays, result tabs, and later mask-based samplers do not need a
 * second lifecycle path.
 */
enum class AnalysisRegionShape
{
    Line,
    Rectangle,
    Polygon,
    Ellipse
};

/**
 * @brief Identifies the accepted payload kind bound to an analysis request.
 *
 * The kind is part of source identity: an image and an organized RangeFrame
 * may coexist in one scene but must never be interchangeable analysis inputs.
 */
enum class AnalysisSourceKind : std::uint8_t
{
    Image,
    RangeFrame
};

/**
 * @brief Selects how Histogram bins are constructed from the source values.
 *
 * Automatic selects one source-code bin for representable integer image fields
 * and keeps the requested count for continuous fields. Exact is an explicit
 * one-source-code request, Width uses histogramBinWidth, and FixedCount keeps
 * the legacy fixed-bin-count behavior.
 */
enum class HistogramBinMode : std::uint8_t
{
    Automatic,
    Exact,
    Width,
    FixedCount
};

Q_DECLARE_METATYPE(HistogramBinMode)

/**
 * Identifies an analysis overlay without assuming that region IDs are global.
 * Each image source owns its own overlay ID sequence, so the source identity
 * must travel with lifecycle, panel, and edit callbacks.
 */
struct AnalysisRegionKey
{
    QString sourceId;
    std::uint64_t regionId = 0;

    /** Normalize blank and padded IDs for both result matching and overlay keys. */
    [[nodiscard]] static QString canonicalSourceId(const QString& source)
    {
        const QString trimmed = source.trimmed();
        return trimmed.isEmpty() ? QStringLiteral("__default__") : trimmed;
    }
};

inline bool operator==(const AnalysisRegionKey& left, const AnalysisRegionKey& right) noexcept
{
    return left.regionId == right.regionId && left.sourceId == right.sourceId;
}

inline bool operator!=(const AnalysisRegionKey& left, const AnalysisRegionKey& right) noexcept
{
    return !(left == right);
}

inline size_t qHash(const AnalysisRegionKey& key, const size_t seed = 0) noexcept
{
    return qHash(key.sourceId, seed)
        ^ qHash(QString::number(static_cast<qulonglong>(key.regionId)), seed << 1U);
}

struct AnalysisTabKey
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    AnalysisRegionKey region;
};

Q_DECLARE_METATYPE(AnalysisRegionKey)

inline bool operator==(const AnalysisTabKey& left, const AnalysisTabKey& right) noexcept
{
    return left.mode == right.mode && left.region == right.region;
}

inline bool operator!=(const AnalysisTabKey& left, const AnalysisTabKey& right) noexcept
{
    return !(left == right);
}

inline size_t qHash(const AnalysisTabKey& key, const size_t seed = 0) noexcept
{
    return qHash(key.region, seed)
        ^ qHash(static_cast<int>(key.mode), seed << 1U);
}

struct AnalysisRegion
{
    std::uint64_t id = 0;
    AnalysisRegionShape shape = AnalysisRegionShape::Rectangle;
    QLine line;
    // Rectangle geometry is expressed in source-image pixel coordinates. The
    // center may be fractional because even-sized regions are centered between
    // pixel centers. Positive angle follows the screen convention: clockwise
    // in the image (X right, Y down). The rectangle is sampled by pixel center.
    QPointF center;
    double width = 0.0;
    double height = 0.0;
    double angle = 0.0;
    QVector<QPoint> vertices;
    QString sourceId;

    /**
     * @brief Returns the canonical source-qualified identity used by overlays and result tabs.
     *
     * Empty source IDs represent the default image source and therefore use the same
     * canonical token as the multi-source backend. This keeps repeated requests for
     * one default-source region on the same lifecycle key.
     * @return Canonical source identity and source-local region ID.
     */
    [[nodiscard]] AnalysisRegionKey key() const
    {
        return {AnalysisRegionKey::canonicalSourceId(sourceId), id};
    }
};

struct AnalysisRequest
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    AnalysisRegion region;
    /** Payload kind captured when the request was created. */
    std::optional<AnalysisSourceKind> sourceKind;
    /** RangeFrame field captured when the request was created. */
    std::optional<RangeFrameChannel> rangeChannel;
    ImageColorView colorView;
    int bins = 256;
    /** Construction policy used when mode is Histogram. */
    HistogramBinMode histogramBinMode = HistogramBinMode::Automatic;
    /** Requested width in histogramBinUnit, or in the builder output unit when unset. */
    double histogramBinWidth = 0.0;
    /** Unit of histogramBinWidth for calibrated RangeFrame values. */
    std::optional<GraphicsLengthUnit> histogramBinUnit;
};

enum class AnalysisSeriesRole
{
    Default,
    ProjectionX,
    ProjectionY
};

struct AnalysisSeries
{
    QString name;
    QColor color;
    AnalysisSeriesRole role = AnalysisSeriesRole::Default;
    QVector<double> x;
    QVector<double> y;
    /** Semantic field represented by this series. */
    MeasurementFieldDescriptor field;
    /** Exact histogram boundaries, when this series is a histogram. */
    QVector<double> binEdges;
    /** Integral histogram counts corresponding to binEdges. */
    QVector<std::uint64_t> binCounts;
    /** True only when binEdges/binCounts are authoritative source counts. */
    bool hasExactBins = false;
    /** True when source samples are integral even if the domain is too wide for unit bins. */
    bool hasIntegralSourceValues = false;
    /** True when each bin represents one discrete source code, not a range aggregate. */
    bool hasDiscreteUnitBins = false;
    /**
     * True when binEdges span the observed finite values instead of the
     * field's declared domain (for example a float field outside [0, 1]).
     */
    bool hasObservedDomain = false;
    /** Optional source-observation weights for projected mean samples. */
    QVector<std::uint64_t> sampleCounts;
    /** Total source locations represented by each projected mean sample. */
    QVector<std::uint64_t> totalSampleCounts;
};

struct AnalysisStatistics
{
    QString name;
    std::uint64_t count = 0;
    double minimum = 0.0;
    double maximum = 0.0;
    double mean = 0.0;
    // Population standard deviation over the complete set of valid samples.
    double stddev = 0.0;
    /** Semantic field summarized by this row. */
    MeasurementFieldDescriptor field;
    /** Number of source observations offered to the reducer. */
    std::uint64_t total = 0;
};

/** @brief Owns canonical series, Measure metrics and provenance for immutable publication. */
struct AnalysisDataset
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    QString title;
    // Local time when a result was accepted for presentation. This is used by
    // retained Measure rows and may remain invalid for other analysis data.
    QDateTime resultTime;
    QString xLabel;
    QString yLabel;
    /** Semantic independent-axis field, when available. */
    MeasurementFieldDescriptor xField;
    /** Alternate independent-axis field used when a Projection axis is toggled. */
    MeasurementFieldDescriptor projectionYField;
    /** Shared semantic dependent-axis field, when available. */
    MeasurementFieldDescriptor yField;
    // Series/statistics values are stored in these units when present. The
    // plot/table may convert them again when the display preference changes.
    std::optional<GraphicsLengthUnit> xUnit;
    std::optional<GraphicsLengthUnit> yUnit;
    std::optional<GraphicsLengthUnit> statisticsUnit;
    // Line Profile controls edit the source pixel geometry. When calibrated
    // coordinates are available, these fields expose the corresponding
    // physical endpoints for display and tooltip consumers.
    std::optional<GraphicsLengthUnit> lineCoordinateUnit;
    std::optional<QPointF> lineStartCoordinate;
    std::optional<QPointF> lineEndCoordinate;
    bool hasXRange = false;
    double minX = 0.0;
    double maxX = 0.0;
    AnalysisRegion region;
    /**
     * Display name of the page the region belongs to, set by an owner whose `region.sourceId` is an
     * opaque page ID (the viewer). An engaged value is the name to show (empty for the implicit
     * source); an unset value shows `region.sourceId` itself.
     */
    std::optional<QString> sourceLabel;
    /** True when sourceSampleTotal/sourceSampleValid are authoritative source observations. */
    bool hasExactSourceSampleCounts = false;
    /** Number of source observations addressed by this result before validity filtering. */
    std::uint64_t sourceSampleTotal = 0;
    /** Number of source observations accepted by the field validity rule. */
    std::uint64_t sourceSampleValid = 0;
    QVector<AnalysisSeries> series;
    QVector<AnalysisStatistics> statistics;
};

/** @brief Returns the complete, unique descriptor identity used by publication and recalculation. */
[[nodiscard]] inline QVector<QString> analysisFieldIds(const AnalysisDataset& data)
{
    QVector<QString> ids;
    const auto append = [&ids](const MeasurementFieldDescriptor& field)
    {
        if (!field.id.empty()) ids.push_back(QString::fromStdString(field.id));
    };
    append(data.xField); append(data.projectionYField); append(data.yField);
    for (const auto& series : data.series) append(series.field);
    for (const auto& statistic : data.statistics) append(statistic.field);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

/** @brief Flattens Measure rows with one accepted timestamp and preserved result metadata. */
[[nodiscard]] inline QVector<AnalysisDataset> measurementRows(const AnalysisDataset& data, const QDateTime& acceptedAt)
{
    QVector<AnalysisDataset> rows;
    for (const auto& statistic : data.statistics)
    {
        AnalysisDataset row = data;
        if (!row.resultTime.isValid()) row.resultTime = acceptedAt;
        row.statistics = {statistic};
        rows.push_back(std::move(row));
    }
    return rows;
}
