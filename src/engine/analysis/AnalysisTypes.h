#pragma once

/**
 * @file AnalysisTypes.h
 * @brief Defines analysis request, plot series, statistics, and render data structures.
 *
 * This is the analysis data contract between ImageViewWidget, AnalysisDataBuilder,
 * PlotViewWidget, StatisticsTableWidget, and AnalysisPanelManager.
 */

#include "engine/GraphicsSceneTypes.h"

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

enum class AnalysisMode
{
    LineProfile,
    Histogram,
    ProjectionProfile,
    Statistics
};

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
 * Identifies an analysis overlay without assuming that region IDs are global.
 * Each image source owns its own overlay ID sequence, so the source identity
 * must travel with lifecycle, panel, and edit callbacks.
 */
struct AnalysisRegionKey
{
    QString sourceId;
    std::uint64_t regionId = 0;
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
        const QString trimmedSourceId = sourceId.trimmed();
        return {trimmedSourceId.isEmpty() ? QStringLiteral("__default__") : trimmedSourceId, id};
    }
};

struct AnalysisRequest
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    AnalysisRegion region;
    ImageColorView colorView;
    int bins = 256;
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
};

struct AnalysisStatistics
{
    QString name;
    int count = 0;
    double minimum = 0.0;
    double maximum = 0.0;
    double mean = 0.0;
    double stddev = 0.0;
};

struct AnalysisData
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    QString title;
    // Local time when a result was accepted for presentation. This is used by
    // retained Statistics rows and may remain invalid for other analysis data.
    QDateTime resultTime;
    QString xLabel;
    QString yLabel;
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
    QVector<AnalysisSeries> series;
    QVector<AnalysisStatistics> statistics;
};
