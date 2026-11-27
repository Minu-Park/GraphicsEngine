#pragma once

/**
 * @file GraphicsThirdPartyRangeCsvAdapter.h
 * @brief Third-party compatibility adapter for organized range CSV exports.
 *
 * Keeps vendor-specific file detection and parsing outside engine core so the
 * public rendering API stays sensor-independent.
 */

#include "engine/GraphicsAllocation.h"
#include "graphics/data/GraphicsData.h"

#include <cstddef>
#include <QString>

class GraphicsFrameBuilder;

class GraphicsThirdPartyRangeCsvAdapter final
{
public:
    static constexpr std::size_t DefaultMaxSamples = 2'000'000U;

    [[nodiscard]] static bool canLoad(const QString& filePath);
    [[nodiscard]] static GraphicsResult<RangeFrame> load(
        const QString& filePath,
        GraphicsFrameBuilder& builder,
        std::size_t maxSamples = DefaultMaxSamples,
        QString* diagnostic = nullptr);
};
