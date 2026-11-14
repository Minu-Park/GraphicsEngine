#pragma once

/**
 * @file VtkHeightScalars.h
 * @brief Height-scalar derivation shared by the Surface3D and PointCloud3D paths.
 *
 * Both paths color by the Z coordinate. Owning the loop here keeps the
 * owned-XYZ variants from drifting apart (GE-34).
 */

#include "graphics/data/GraphicsSampleBuffer.h"

#include <cstddef>
#include <vector>

/** @brief Fills @p heights from the Z component of an XYZ triplet span. */
inline void fillHeightFromXyz(const float* xyz, const std::size_t sampleCount,
                              std::vector<float>& heights)
{
    const std::size_t pointCount = sampleCount / 3U;
    heights.resize(pointCount);
    for (std::size_t index = 0; index < pointCount; ++index)
    {
        heights[index] = xyz[index * 3U + 2U];
    }
}

/** @brief Fills @p heights from the Z component of a sample buffer. */
inline void fillHeightFromXyz(const GraphicsSampleBuffer<float>& xyz,
                              std::vector<float>& heights)
{
    fillHeightFromXyz(xyz.data(), xyz.size(), heights);
}

/** @brief Fills @p heights from the Z component of an owned XYZ triplet vector. */
inline void fillHeightFromXyz(const std::vector<float>& xyz,
                              std::vector<float>& heights)
{
    fillHeightFromXyz(xyz.data(), xyz.size(), heights);
}
