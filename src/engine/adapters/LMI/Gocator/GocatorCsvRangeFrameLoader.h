#pragma once

/**
 * @file GocatorCsvRangeFrameLoader.h
 * @brief Sensor adapter that converts Gocator CSV range exports into RangeFrame.
 *
 * Keeps Gocator-specific file detection and parsing outside engine core so the
 * public rendering API stays sensor-independent.
 */

#include "graphics/data/GraphicsData.h"

#include <QString>

#include <optional>

class GocatorCsvRangeFrameLoader
{
public:
    [[nodiscard]] static bool canLoad(const QString& filePath);
    [[nodiscard]] static std::optional<RangeFrame> load(const QString& filePath);
};
