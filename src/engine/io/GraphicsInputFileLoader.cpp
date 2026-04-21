#include "GraphicsInputFileLoader.h"

#include "engine/adapters/LMI/Gocator/GocatorCsvRangeFrameLoader.h"

#include <QFileInfo>
#include <QStringList>

bool GraphicsInputFileLoader::isImageFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    static const QStringList kImageSuffixes{
        "png", "jpg", "jpeg", "bmp", "tif", "tiff", "webp"
    };
    return kImageSuffixes.contains(suffix);
}

bool GraphicsInputFileLoader::isGocatorCsvFile(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::canLoad(filePath);
}

std::optional<RangeFrame> GraphicsInputFileLoader::loadGocatorCsv(const QString& filePath)
{
    return GocatorCsvRangeFrameLoader::load(filePath);
}
