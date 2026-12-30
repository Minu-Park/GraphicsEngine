#pragma once

/**
 * @file ImageConversionPolicy.h
 * @brief Measured row-parallel thresholds shared by the 2D conversion loops.
 *
 * The three budgets keep their original meaning: a cheap per-pixel loop needs
 * more rows before parallel work pays for itself than an expensive one.
 */

#include <cstddef>

/** @brief Pixel count below which a lightweight conversion stays serial. */
inline constexpr std::size_t kLightweightParallelPixelThreshold = 1024U * 1024U;

/** @brief Pixel count below which a standard RGB conversion stays serial. */
inline constexpr std::size_t kStandardParallelPixelThreshold = 512U * 1024U;

/** @brief Pixel count below which an expensive conversion stays serial. */
inline constexpr std::size_t kExpensiveParallelPixelThreshold = 256U * 1024U;
