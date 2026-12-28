#pragma once

/**
 * @file GraphicsSaveFormatPlan.h
 * @brief Chooses Save-dialog formats and executes an immutable save request.
 */

#include "engine/GraphicsSceneTypes.h"
#include "engine/io/GraphicsFileSaveResult.h"
#include "engine/io/GraphicsSaveSnapshot.h"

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

/** Save action whose output meaning differs from the engine scene action. */
enum class Action
{
    FrameOrImage2D,
    CurrentImage
};

/** UI-safe prepared dialog state; contains no rendered pixels. */
struct Prepared
{
    GraphicsDisplayMode mode = GraphicsDisplayMode::Image2D;
    Action action = Action::FrameOrImage2D;
    Offer offer;
    QString defaultExtension;
    QStringList filters;
};

/** One immutable save operation after the destination is known. */
struct Request
{
    Prepared plan;
    GraphicsSaveSnapshot snapshot;
    QString destination;
    QString selectedFilter;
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
 * @brief Computes the offer, default extension and filters from immutable owners.
 * @details Uses source format and writer capabilities only; no full-resolution
 *          conversion is performed. The Save dialog can therefore open without
 *          touching source pixels.
 */
[[nodiscard]] Prepared prepare(GraphicsDisplayMode mode,
                               Action action,
                               const GraphicsSaveSnapshot& snapshot);

/**
 * @brief Returns the path that a save writes for a path chosen in the dialog.
 * @details A path without a suffix takes the suffix of the selected filter, or
 *          else the prepared default. The result can name an existing file that
 *          the dialog did not ask about. A blank path is returned unchanged.
 */
[[nodiscard]] QString resolvedDestination(const Prepared& plan,
                                          const QString& path,
                                          const QString& selectedFilter);

/**
 * @brief Writes the selected format from one prepared snapshot.
 * @details Writes to `resolvedDestination()` of the request. Scene writes use
 *          shared frame ownership when no active payload override exists;
 *          selected geometry is materialized only for the chosen format.
 *          Rendered images are converted here, after the destination is known.
 */
[[nodiscard]] GraphicsFileSaveResult execute(const Request& request);
} // namespace GraphicsSaveFormatPlan
