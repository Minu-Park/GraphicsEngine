#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QString>
#include <QStringList>

namespace GraphicsColorViewModel
{
[[nodiscard]] QString modelName(GraphicsColorLayerModel model);
[[nodiscard]] QStringList channelLabels(GraphicsColorLayerModel model);
[[nodiscard]] quint8 allMaskForModel(GraphicsColorLayerModel model);
[[nodiscard]] GraphicsColorView defaultViewForModel(GraphicsColorLayerModel model) noexcept;
[[nodiscard]] bool sameView(const GraphicsColorView& lhs, const GraphicsColorView& rhs) noexcept;
}
