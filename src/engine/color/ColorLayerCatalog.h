#pragma once

/**
 * @file ColorLayerCatalog.h
 * @brief Provides names, channel labels, masks, and defaults for 2D color/layer views.
 *
 * GraphicsEngineChrome and ImageDisplayTransform use this shared catalog to keep
 * menu state and transform normalization aligned.
 */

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
