#pragma once

#include "engine/graph/GraphTypes.h"

#include <QImage>

class GraphDataBuilder final
{
public:
    [[nodiscard]] static GraphData fromImage(const QImage& image, const GraphRequest& request);
};
