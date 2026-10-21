#pragma once

/**
 * @file ImageConversionPolicy.h
 * @brief Measured row-parallel thresholds shared by the 2D conversion loops.
 *
 * The three budgets keep their original meaning: a cheap per-pixel loop needs
 * more rows before an OpenMP team pays for itself than an expensive one.
 */

#include <cstddef>

/** @brief Pixel count below which a lightweight conversion stays serial. */
inline constexpr std::size_t kLightweightOpenMpPixelThreshold = 1024U * 1024U;

/** @brief Pixel count below which a standard RGB conversion stays serial. */
inline constexpr std::size_t kStandardOpenMpPixelThreshold = 512U * 1024U;

/** @brief Pixel count below which an expensive conversion stays serial. */
inline constexpr std::size_t kExpensiveOpenMpPixelThreshold = 256U * 1024U;
