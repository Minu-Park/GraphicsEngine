#include "SceneFileLoader.h"

#include "engine/adapters/gocator/GocatorCsvRangeFrameLoader.h"

#include <QFileInfo>
#include <QStringList>

bool SceneFileLoader::isImageFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    static const QStringList kImageSuffixes{
        "png", "jpg", "jpeg", "bmp", "tif", "tiff", "webp"
    };
    return kImageSuffixes.contains(suffix);
}

bool SceneFileLoader::isGocatorCsvFile(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::canLoad(filePath);
}

std::optional<RangeFrame> SceneFileLoader::loadGocatorCsv(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::load(filePath);
}
