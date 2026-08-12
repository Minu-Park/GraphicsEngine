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
#include <QLine>
#include <QPointF>
#include <QRect>
#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>

enum class AnalysisMode
{
    LineProfile,
    Histogram,
    ProjectionProfile,
    RoiHistogram,
    RoiProjection,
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

struct AnalysisRegion
{
    std::uint64_t id = 0;
    AnalysisRegionShape shape = AnalysisRegionShape::Rectangle;
    QLine line;
    QRect rectangle;
    QVector<QPoint> vertices;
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
