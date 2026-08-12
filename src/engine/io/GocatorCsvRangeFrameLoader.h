#pragma once

/**
 * @file GocatorCsvRangeFrameLoader.h
 * @brief Sensor adapter that converts Gocator CSV range exports into RangeFrame.
 *
 * Keeps Gocator-specific file detection and parsing outside engine core so the
 * public rendering API stays sensor-independent.
 */

#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <QString>

#include <optional>

class GocatorCsvRangeFrameLoader
{
public:
    static constexpr std::size_t DefaultMaxSamples = 2'000'000U;

    [[nodiscard]] static bool canLoad(const QString& filePath);
    [[nodiscard]] static std::optional<RangeFrame> load(
        const QString& filePath,
        std::size_t maxSamples = DefaultMaxSamples,
        QString* diagnostic = nullptr);
};
