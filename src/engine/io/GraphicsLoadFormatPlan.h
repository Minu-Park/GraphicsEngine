#pragma once

#include <QString>
#include <QStringList>

/** @brief Shared file-extension policy for general file input and explicit scene import. */
namespace GraphicsLoadFormatPlan
{
/** @brief General file input prefers images; explicit scene import can interpret PNG as depth. */
enum class Context { File, Scene };

/** @brief Owning decoder selected by a format definition in the requested context. */
enum class Route
{
    Unsupported, Image, Tiff, GraphicsFrame, RangeCsv, Ply, Stl, Obj, Vtp, Xyz, Vti, Vts,
    DepthPng, DepthPgm
};

/** @brief Dialog group derived from the selected context's decoder, not another format list. */
enum class Group { All, Images, Scene };

/** @brief Reports routes decoded as original image resources rather than range data. */
[[nodiscard]] constexpr bool isImageRoute(const Route route) noexcept
{
    return route == Route::Image || route == Route::Tiff;
}

/** @brief Resolves a path's case-insensitive suffix; general Open of an existing PNM asks Qt if it is color PPM. */
[[nodiscard]] Route routeForPath(const QString& path, Context context);

/** @brief Tests whether the configured file service can dispatch this route. */
[[nodiscard]] bool available(Route route, const QString& extension = {});

/** @brief Tests an extension in the requested context against the active readers. */
[[nodiscard]] bool supportsPath(const QString& path, Context context);

/** @brief Returns wildcard patterns for available decoders in the requested context and group. */
[[nodiscard]] QStringList patterns(Context context, Group group = Group::All);
}
