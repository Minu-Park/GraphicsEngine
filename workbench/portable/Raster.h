#pragma once

#include "data/GraphicsImageReader.h"

#include <GraphicsEngine/GraphicsFrame.h>

#include <iosfwd>
#include <vector>

namespace ge::workbench::portable {

struct Raster {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgb;
    [[nodiscard]] bool writePpm(std::ostream& destination) const;
};

struct Point {
    double x;
    double y;
    double z;
};

// These are private implementation details of the PPM consumer. Resource
// lookup, measurement calibration and revision ownership happen before this.
[[nodiscard]] GraphicsResult<Raster> imageRaster(const GraphicsImageReader& image);
[[nodiscard]] GraphicsResult<Raster> pointRaster(
    const std::vector<Point>& millimeters, GraphicsSpan<std::uint32_t> triangleIndices = {});

} // namespace ge::workbench::portable
