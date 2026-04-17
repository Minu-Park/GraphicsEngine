#pragma once

#include "engine/GraphicsSceneTypes.h"

#include <QString>
#include <QStringList>

namespace ColorLayerCatalog
{
[[nodiscard]] QString modelName(ColorLayerModel model);
[[nodiscard]] QStringList channelLabels(ColorLayerModel model);
[[nodiscard]] quint8 allMaskForModel(ColorLayerModel model);
[[nodiscard]] ImageColorView defaultViewForModel(ColorLayerModel model) noexcept;
[[nodiscard]] bool sameView(const ImageColorView& lhs, const ImageColorView& rhs) noexcept;
}
