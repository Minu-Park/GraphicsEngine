#pragma once

/**
 * @file VtkHeightScalars.h
 * @brief Height-scalar derivation shared by the Surface3D and PointCloud3D paths.
 *
 * Both paths color by the Z coordinate. Owning the loop here keeps the
 * external-polydata and owned-XYZ variants from drifting apart (GE-34).
 */

#include <vtkPolyData.h>
#include <vtkPoints.h>

#include <cstddef>
#include <vector>

/** @brief Fills @p heights from the Z component of an owned XYZ triplet buffer. */
inline void fillHeightFromXyz(const std::vector<float>& xyz,
                              std::vector<float>& heights)
{
    const std::size_t pointCount = xyz.size() / 3U;
    heights.resize(pointCount);
    for (std::size_t index = 0; index < pointCount; ++index)
    {
        heights[index] = xyz[index * 3U + 2U];
    }
}

/** @brief Fills @p heights from the Z component of every point in @p data. */
inline void fillHeightFromPolyData(vtkPolyData& data, std::vector<float>& heights)
{
    const vtkIdType pointCount = data.GetNumberOfPoints();
    heights.resize(static_cast<std::size_t>(pointCount));
    double point[3]{};
    for (vtkIdType index = 0; index < pointCount; ++index)
    {
        data.GetPoint(index, point);
        heights[static_cast<std::size_t>(index)] = static_cast<float>(point[2]);
    }
}
