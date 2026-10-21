#pragma once

/**
 * @file GraphicsSaveFormatPlan.h
 * @brief Chooses Save-dialog formats and dispatches the selected writer.
 */

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsFrame.h"
#include "engine/io/GraphicsFileSaveResult.h"

#include <QImage>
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

/**
 * @brief Saves an offered format, resolving a missing suffix from the selected filter or mode default.
 * @details An explicit path suffix takes precedence. Native scene writes use the complete
 *          frame; geometry exports use the selected resource cohort. Unsupported or
 *          unavailable formats fail before writing. The returned path includes the suffix.
 */
[[nodiscard]] GraphicsFileSaveResult save(GraphicsDisplayMode mode,
                                         const Offer& offer,
                                         const GraphicsFrame& frame,
                                         const GraphicsFrame& selectedFrame,
                                         const QImage& image,
                                         const QString& path,
                                         const QString& selectedFilter = {});
} // namespace GraphicsSaveFormatPlan
