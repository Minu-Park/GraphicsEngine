#pragma once

/**
 * @file GraphicsSaveFormatPlan.h
 * @brief Chooses Save-dialog filter order and the default extension.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QString>
#include <QStringList>

namespace GraphicsSaveFormatPlan
{
/** Formats the current scene can actually write. */
struct Offer
{
    bool hasGraphicsFrame = false;
    bool hasImage = false;
    bool hasPly = false;
    bool hasVtp = false;
    bool hasVts = false;
    bool hasVti = false;
};

/** Surface3D and PointCloud3D default to `.gfd`; Image2D and Range2D do not. */
[[nodiscard]] bool prefersGraphicsFrameDefault(GraphicsDisplayMode mode) noexcept;

/** Extension used when the dialog path has none. */
[[nodiscard]] QString defaultExtension(GraphicsDisplayMode mode, const Offer& offer);

/** @brief Returns the first extension advertised by a Save-dialog filter. */
[[nodiscard]] QString extensionForFilter(const QString& filter);

/**
 * Ordered Save filters for the current display mode.
 * @param imageFilters Image-writer entries without an All Files fallback.
 */
[[nodiscard]] QStringList filters(GraphicsDisplayMode mode,
                                  const Offer& offer,
                                  const QStringList& imageFilters);
} // namespace GraphicsSaveFormatPlan
