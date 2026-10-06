#pragma once
#include "engine/analysis/AnalysisTypes.h"
#include <QPair>
#include <QVector>
#include <optional>

/** @brief Semantic interaction mode shared by plot controls and consumer commands. */
enum class PlotInteractionMode { Inspect, IntervalCompare };

/** @brief Copies effective Y bounds in displayed plot units, separately from measurements. */
struct PlotViewSettings {
    std::uint64_t dataRevision = 0;
    bool manualY = false;
    double minimum = 0;
    double maximum = 1;
    QString yUnit;
};

/** @brief One finite or explicitly invalid selected plot sample with its own field/weights. */
struct PlotPointReadout {
    QString label;
    MeasurementFieldDescriptor field;
    std::optional<double> x;
    std::optional<double> y;
    std::optional<std::uint64_t> exactBinCount;
    std::uint64_t sampleCount = 0;
    std::uint64_t totalSampleCount = 0;
};

/** @brief The same displayed-ordinate interval reduction used by GUI comparisons. */
struct PlotIntervalReadout {
    int interval = 0;
    QString label;
    MeasurementFieldDescriptor field;
    std::uint64_t pointCount = 0;
    std::uint64_t sampleCount = 0;
    std::uint64_t totalSampleCount = 0;
    std::optional<double> mean;
    double sum = 0;
};

/** @brief Copies one plot view's selections in its current displayed axis units.
 * @note Selections do not modify the immutable result or its canonical measurements.
 */
struct PlotInteractionState {
    /** Optional setter fence; getters report the current displayed-data revision. */
    std::uint64_t dataRevision = 0;
    PlotInteractionMode mode = PlotInteractionMode::Inspect;
    AnalysisSeriesRole axis = AnalysisSeriesRole::Default;
    std::optional<double> pinnedX;
    std::optional<double> liveX;
    QVector<QPair<double, double>> intervals;
    MeasurementFieldDescriptor xField;
    QVector<PlotPointReadout> pinnedValues;
    QVector<PlotPointReadout> liveValues;
    QVector<PlotIntervalReadout> intervalValues;
};
