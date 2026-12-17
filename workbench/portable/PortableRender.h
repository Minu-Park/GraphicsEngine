#pragma once

#include "Raster.h"
#include "data/GraphicsRenderSource.h"

#include <string_view>

namespace ge::workbench::portable {

[[nodiscard]] GraphicsResult<Raster> renderImage(const GraphicsRenderSource& source, std::string_view resourceId);
[[nodiscard]] GraphicsResult<Raster> renderRange(const GraphicsRenderSource& source, std::string_view resourceId);

[[nodiscard]] GraphicsResult<Raster> renderCloud(const GraphicsRenderSource& source, std::string_view resourceId);
[[nodiscard]] GraphicsResult<Raster> renderMesh(const GraphicsRenderSource& source, std::string_view resourceId);

} // namespace ge::workbench::portable
