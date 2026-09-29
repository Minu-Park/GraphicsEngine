#pragma once

/**
 * @file PlotDataset.h
 * @brief Defines the typed dataset boundary consumed by analysis presenters.
 *
 * The current renderer still accepts AnalysisData through a compatibility
 * adapter. These types make the future analysis core independent from widget
 * storage and preserve integer histogram counts when the native sampler is
 * connected.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QString>
#include <QVector>

#include <cstdint>

enum class PlotDatasetKind
{
    XY,
    Histogram,
    Statistics
};

/**
 * @brief One typed series in an immutable plot dataset.
 *
 * XY series use x/y. Histogram series use binEdges/binCounts; binEdges has
 * one more element than binCounts when exact bin boundaries are available.
 */
struct PlotDatasetSeries
{
    QString id;
    QString label;
    MeasurementFieldDescriptor field;
    AnalysisSeriesRole role = AnalysisSeriesRole::Default;
    QVector<double> x;
    QVector<double> y;
    QVector<double> binEdges;
    QVector<std::uint64_t> binCounts;
    /** Valid source-observation weights for projected mean samples. */
    QVector<std::uint64_t> sampleCounts;
    /** Total source locations represented by each projected mean sample. */
    QVector<std::uint64_t> totalSampleCounts;
    bool hasExactBins = false;
    /** True when source samples are integral but bins may aggregate a wide domain. */
    bool hasIntegralSourceValues = false;
    /** True when each histogram bin maps to one discrete source code. */
    bool hasDiscreteUnitBins = false;
    /** True when binEdges span observed finite values, not the field's declared domain. */
    bool hasObservedDomain = false;
};

/**
 * @brief Plot-ready values separated from widget-owned presentation state.
 *
 * @note The legacy compatibility adapter may populate x/y for a histogram
 *       without exact bin edges. Such data is marked with hasExactBins=false
 *       and is not an authoritative metrology histogram.
 */
struct PlotDataset
{
    PlotDatasetKind kind = PlotDatasetKind::XY;
    AnalysisMode mode = AnalysisMode::LineProfile;
    QString xLabel;
    QString yLabel;
    MeasurementFieldDescriptor xField;
    MeasurementFieldDescriptor projectionYField;
    MeasurementFieldDescriptor yField;
    QVector<PlotDatasetSeries> series;

    /**
     * @brief Returns whether this dataset contains no series or points.
     * @return true when no plot values are available.
     */
    [[nodiscard]] bool isEmpty() const noexcept
    {
        return series.isEmpty();
    }
};
