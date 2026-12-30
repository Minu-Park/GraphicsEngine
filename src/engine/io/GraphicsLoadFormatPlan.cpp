#include "GraphicsLoadFormatPlan.h"

#include <QFileInfo>
#include <QImageReader>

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
    // PNM is a family of formats: our color Save writes PPM. Only general
    // Open uses the existing Qt PPM decoder when it recognizes the content.
    // The explicit depth route, and grayscale PNM, remain PGM.
    if (context == Context::File && extension == QLatin1String("pnm")
        && QImageReader::imageFormat(path) == QByteArrayLiteral("ppm"))
        return Route::Image;
    for (const auto& format : formats)
    {
        if (extension == QLatin1String(format.extension))
            return context == Context::File ? format.fileRoute : format.sceneRoute;
    }
    return Route::Unsupported;
}

bool available(const Route route, const QString& extension)
{
    switch (route)
    {
    case Route::Unsupported:
        return false;
    case Route::Image:
        return QImageReader::supportedImageFormats().contains(
            extension == QLatin1String("pnm") ? QByteArrayLiteral("ppm") : extension.toLatin1());
    case Route::Ply: case Route::Stl: case Route::Obj:
    case Route::Vtp: case Route::Vti: case Route::Vts: case Route::DepthPng:
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
        return true;
#else
        return false;
#endif
    default:
        return true;
    }
}

bool supportsPath(const QString& path, const Context context)
{
    return available(routeForPath(path, context), QFileInfo(path).suffix().toLower());
}

QStringList patterns(const Context context, const Group group)
{
    QStringList result;
    for (const auto& format : formats)
    {
        const Route route = context == Context::File ? format.fileRoute : format.sceneRoute;
        if (!available(route, QString::fromLatin1(format.extension))) continue;
        if (group == Group::Images && !isImageRoute(route)) continue;
        if (group == Group::Scene && isImageRoute(route)) continue;
        result << QStringLiteral("*.") + QLatin1String(format.extension);
    }
    return result;
}
}
