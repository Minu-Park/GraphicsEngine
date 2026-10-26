#include "engine/GraphicsImagePreview.h"
#include "engine/backends/NativeImageConversion.h"

GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImage& source, const QRect& rect, int maximumDimension) {
    GraphicsImagePreview result; result.sourceRect = rect;
    if (!source.isValid() || maximumDimension < 0 || maximumDimension > 2048 || rect.x() < 0 || rect.y() < 0
        || rect.width() <= 0 || rect.height() <= 0 || qint64(rect.x()) + rect.width() > source.width || qint64(rect.y()) + rect.height() > source.height) {
        result.error = "Invalid native image, crop, or preview dimension."; return result;
    }
    if (quint64(rect.width()) * quint64(rect.height()) > 64ULL * 1024 * 1024 / 4) {
        result.error = "Preview crop exceeds the 64 MiB conversion bound."; return result;
    }
    switch (source.pixelFormat) {
    case GraphicsImagePixelFormat::Mono8: case GraphicsImagePixelFormat::Mono16:
    case GraphicsImagePixelFormat::RGB24: case GraphicsImagePixelFormat::BGR24:
    case GraphicsImagePixelFormat::RGBA32: break;
    default: result.error = "Preview supports unpacked Mono8/Mono16/RGB24/BGR24/RGBA32; use native scene export for other formats."; return result;
    }
    QImage storage;
    const auto decoded = NativeImageConversion::convertGraphicsImageToQImage(source, storage, {}, 1);
    if (decoded.isNull()) { result.error = "The owning native decoder could not produce a preview."; return result; }
    result.image = decoded.copy(rect);
    if (maximumDimension > 0 && (result.image.width() > maximumDimension || result.image.height() > maximumDimension))
        result.image = result.image.scaled(maximumDimension, maximumDimension, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (result.image.isNull()) result.error = "Preview allocation failed.";
    return result;
}
