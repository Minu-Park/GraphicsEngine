#include "SceneFileLoader.h"

#include <QFile>
#include <QFileInfo>
#include <QStringList>

namespace
{
QStringList splitCsvLine(const QString& line)
{
    return line.split(',', Qt::KeepEmptyParts);
}

int findTrimmedLine(const QStringList& lines, const QString& value, const int from = 0)
{
    for (int index = from; index < lines.size(); ++index)
    {
        if (lines[index].trimmed() == value)
        {
            return index;
        }
    }

    return -1;
}
}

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
    if (QFileInfo(filePath).suffix().compare("csv", Qt::CaseInsensitive) != 0)
    {
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return false;
    }

    for (int index = 0; index < 24 && !file.atEnd(); ++index)
    {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line == "Info" || line == "Part" || line.contains("CSV Version"))
        {
            return true;
        }
    }

    return false;
}

std::optional<RangeFrame> SceneFileLoader::loadGocatorCsv(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return std::nullopt;
    }

    QStringList lines;
    while (!file.atEnd())
    {
        lines.push_back(QString::fromUtf8(file.readLine()).trimmed());
    }

    const int partIndex = findTrimmedLine(lines, "Part");
    if (partIndex < 0 || partIndex + 4 >= lines.size())
    {
        return std::nullopt;
    }

    const QStringList metadataHeaders = splitCsvLine(lines[partIndex + 1]);
    const QStringList metadataValues = splitCsvLine(lines[partIndex + 2]);
    const QStringList xHeader = splitCsvLine(lines[partIndex + 3]);
    const int endIndex = findTrimmedLine(lines, "End", partIndex + 4);
    if (endIndex < 0 || xHeader.size() < 2)
    {
        return std::nullopt;
    }

    const int width = xHeader.size() - 1;
    const int height = endIndex - (partIndex + 4);
    if (width <= 0 || height <= 0)
    {
        return std::nullopt;
    }

    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.zValues.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0.0F);
    frame.validMask.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0U);
    frame.sensorType = "Gocator CSV";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();

    bool okX = false;
    frame.xOffsetMm = xHeader[1].toDouble(&okX);
    if (!okX)
    {
        frame.xOffsetMm = 0.0;
    }

    if (xHeader.size() >= 3)
    {
        bool okX1 = false;
        bool okX2 = false;
        const double x1 = xHeader[1].toDouble(&okX1);
        const double x2 = xHeader[2].toDouble(&okX2);
        frame.xScaleMm = (okX1 && okX2) ? (x2 - x1) : 1.0;
    }

    for (int row = 0; row < height; ++row)
    {
        const QStringList values = splitCsvLine(lines[partIndex + 4 + row]);
        if (values.isEmpty())
        {
            continue;
        }

        bool okY = false;
        const double y = values[0].toDouble(&okY);
        if (row == 0 && okY)
        {
            frame.yOffsetMm = y;
        }
        else if (row == 1 && okY)
        {
            frame.yScaleMm = y - frame.yOffsetMm;
        }

        for (int column = 0; column < width; ++column)
        {
            const int csvColumn = column + 1;
            if (csvColumn >= values.size() || values[csvColumn].isEmpty())
            {
                continue;
            }

            bool okValue = false;
            const float z = values[csvColumn].toFloat(&okValue);
            if (!okValue)
            {
                continue;
            }

            const std::size_t index = static_cast<std::size_t>(row) * static_cast<std::size_t>(width)
                                    + static_cast<std::size_t>(column);
            frame.zValues[index] = z;
            frame.validMask[index] = 1U;
        }
    }

    const int frameIndex = metadataHeaders.indexOf("Frame");
    if (frameIndex >= 0 && frameIndex < metadataValues.size())
    {
        frame.frameId = metadataValues[frameIndex].toStdString();
    }

    if (frame.xScaleMm == 0.0)
    {
        frame.xScaleMm = 1.0;
    }
    if (frame.yScaleMm == 0.0)
    {
        frame.yScaleMm = 1.0;
    }

    return frame.isValid() ? std::optional<RangeFrame>(frame) : std::nullopt;
}
