#include "GraphicsLoadFormatPlan.h"

#include <QFileInfo>

namespace
{
using GraphicsLoadFormatPlan::Route;

/** @brief One extension's general-file and explicit-scene meanings. */
struct Format
{
    const char* extension;
    Route fileRoute;
    Route sceneRoute;
};

constexpr Format formats[] = {
    {"gfd", Route::GraphicsFrame, Route::GraphicsFrame},
    {"csv", Route::RangeCsv, Route::RangeCsv},
    {"ply", Route::Ply, Route::Ply},
    {"stl", Route::Stl, Route::Stl},
    {"obj", Route::Obj, Route::Obj},
    {"vtp", Route::Vtp, Route::Vtp},
    {"xyz", Route::Xyz, Route::Xyz},
    {"vti", Route::Vti, Route::Vti},
    {"vts", Route::Vts, Route::Vts},
    {"tif", Route::Tiff, Route::Tiff},
    {"tiff", Route::Tiff, Route::Tiff},
    {"png", Route::Image, Route::DepthPng},
    {"pgm", Route::DepthPgm, Route::DepthPgm},
    {"pnm", Route::DepthPgm, Route::DepthPgm},
    {"jpg", Route::Image, Route::Unsupported},
    {"jpeg", Route::Image, Route::Unsupported},
    {"bmp", Route::Image, Route::Unsupported},
    {"webp", Route::Image, Route::Unsupported},
};
}

namespace GraphicsLoadFormatPlan
{
Route routeForPath(const QString& path, const Context context)
{
    const QString extension = QFileInfo(path).suffix().toLower();
    for (const auto& format : formats)
    {
        if (extension == QLatin1String(format.extension))
            return context == Context::File ? format.fileRoute : format.sceneRoute;
    }
    return Route::Unsupported;
}

QStringList patterns(const Context context, const Group group)
{
    QStringList result;
    for (const auto& format : formats)
    {
        const Route route = context == Context::File ? format.fileRoute : format.sceneRoute;
        if (route == Route::Unsupported) continue;
        if (group == Group::Images && !isImageRoute(route)) continue;
        if (group == Group::Scene && isImageRoute(route)) continue;
        result << QStringLiteral("*.") + QLatin1String(format.extension);
    }
    return result;
}
}
