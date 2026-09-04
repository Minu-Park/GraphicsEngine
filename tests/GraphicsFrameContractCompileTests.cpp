#include "engine/GraphicsFrame.h"

#include <utility>
#include <cassert>

int main()
{
    GraphicsFrame frame;
    RangeFrame range;
    PointCloudData cloud;
    SurfaceMeshData surface;
    frame.setRange(std::move(range))
        .setPointCloud(std::move(cloud))
        .setSurface(std::move(surface));
    assert(frame.rangeFrame.has_value());
    assert(frame.pointCloud.has_value());
    assert(frame.surfaceMesh.has_value());
    assert(!frame.isValid());
    return 0;
}
