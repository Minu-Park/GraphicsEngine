#pragma once

#include "graphics/GraphicsData.h"

#include <QString>

#include <optional>

class GraphicsInputFileLoader
{
public:
    [[nodiscard]] static bool isImageFile(const QString& filePath);
    [[nodiscard]] static bool isGocatorCsvFile(const QString& filePath);
    [[nodiscard]] static std::optional<RangeFrame> loadGocatorCsv(const QString& filePath);
};
