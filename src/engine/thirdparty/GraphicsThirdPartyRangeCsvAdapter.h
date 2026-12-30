#pragma once

/**
 * @file GraphicsThirdPartyRangeCsvAdapter.h
 * @brief Third-party compatibility adapter for organized range CSV exports.
 *
 * Keeps vendor-specific file detection and parsing outside engine core so the
 * public rendering API stays sensor-independent.
 */

#include "data/GraphicsResourceAssembly.h"
#include "engine/GraphicsFrameInternals.h"

#include <cstddef>
#include <QString>


class GraphicsThirdPartyRangeCsvAdapter final
{
public:
    static constexpr std::size_t DefaultMaxSamples = 2'000'000U;

    [[nodiscard]] static bool canLoad(const QString& filePath);
    [[nodiscard]] static GraphicsResult<GraphicsHeightGrid> load(
        const QString& filePath,
        GraphicsFrameAssembler& builder,
        std::size_t maxSamples = DefaultMaxSamples,
        QString* diagnostic = nullptr);
};
