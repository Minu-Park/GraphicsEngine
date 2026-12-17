#pragma once

#include <type_traits>

namespace GraphicsGeometryDetail {

// Row-major organized meshes agree on the top-left to bottom-right
// diagonal. A negative point ID denotes a missing sample, so either
// triangle may be emitted independently without spanning that hole.
template<class Index, class AppendTriangle>
static constexpr void visitOrganizedQuadTriangles(
    Index topLeft, Index topRight, Index bottomLeft, Index bottomRight,
    AppendTriangle&& appendTriangle)
{
    static_assert(std::is_integral_v<Index> && std::is_signed_v<Index>,
                  "Organized triangle point IDs use negative missing-sample sentinels.");
    if (topLeft >= 0 && topRight >= 0 && bottomRight >= 0)
        appendTriangle(topLeft, topRight, bottomRight);
    if (topLeft >= 0 && bottomRight >= 0 && bottomLeft >= 0)
        appendTriangle(topLeft, bottomRight, bottomLeft);
}

} // namespace GraphicsGeometryDetail
