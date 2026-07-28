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
    Statistics
};

struct AnalysisRequest
{
    AnalysisMode mode = AnalysisMode::LineProfile;
    QRect roi;
    QLine line;
    std::uint64_t lineProfileId = 0;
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
    bool hasLine = false;
    QLine line;
    std::uint64_t lineProfileId = 0;
    QVector<AnalysisSeries> series;
    QVector<AnalysisStatistics> statistics;
};
