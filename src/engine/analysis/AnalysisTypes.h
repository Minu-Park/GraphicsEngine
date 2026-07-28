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
#include <QRect>
#include <QString>
#include <QVector>

#include <cstdint>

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
    bool hasXRange = false;
    double minX = 0.0;
    double maxX = 0.0;
    AnalysisRegion region;
    QVector<AnalysisSeries> series;
    QVector<AnalysisStatistics> statistics;
};
