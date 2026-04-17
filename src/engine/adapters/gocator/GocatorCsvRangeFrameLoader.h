#pragma once

#include "graphics/GraphicsData.h"

#include <QString>

#include <optional>

class GocatorCsvRangeFrameLoader
{
public:
    [[nodiscard]] static bool canLoad(const QString& filePath);
    [[nodiscard]] static std::optional<RangeFrame> load(const QString& filePath);
};
