#pragma once

/**
 * @file GraphTypes.h
 * @brief Defines graph request, series, statistics, and render data structures.
 *
 * This is the analysis data contract between ImageViewWidget, GraphDataBuilder,
 * GraphViewWidget, and GraphDialogManager.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QColor>
#include <QLine>
#include <QRect>
#include <QString>
#include <QVector>

enum class GraphMode
{
    LineProfile,
    Histogram,
    ProjectionProfile,
    StatisticsBar
};

struct GraphRequest
{
    GraphMode mode = GraphMode::LineProfile;
    QRect roi;
    QLine line;
    ImageColorView colorView;
    int bins = 256;
};

enum class GraphSeriesRole
{
    Default,
    ProjectionX,
    ProjectionY
};

struct GraphSeries
{
    QString name;
    QColor color;
    GraphSeriesRole role = GraphSeriesRole::Default;
    QVector<double> x;
    QVector<double> y;
};

struct GraphStatistics
{
    QString name;
    int count = 0;
    double minimum = 0.0;
    double maximum = 0.0;
    double mean = 0.0;
    double stddev = 0.0;
};

struct GraphData
{
    GraphMode mode = GraphMode::LineProfile;
    QString title;
    QString xLabel;
    QString yLabel;
    bool hasXRange = false;
    double minX = 0.0;
    double maxX = 0.0;
    bool hasLine = false;
    QLine line;
    QVector<GraphSeries> series;
    QVector<GraphStatistics> statistics;
};
