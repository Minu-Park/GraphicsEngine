#pragma once

#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/HistogramBinPlan.h"

/**
 * @brief Sizes @p series for @p plan: edges, centers, zeroed counts, and bin flags.
 * @note hasIntegralSourceValues stays with the caller, which knows the source codes.
 */
void initializeHistogramSeries(const HistogramBinPlan& plan, AnalysisSeries& series);
