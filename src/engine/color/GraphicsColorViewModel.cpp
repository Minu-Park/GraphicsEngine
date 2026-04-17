#include "GraphicsColorViewModel.h"

namespace GraphicsColorViewModel
{
QString modelName(const GraphicsColorLayerModel model)
{
    switch (model)
    {
    case GraphicsColorLayerModel::RGB:
        return QStringLiteral("RGB");
    case GraphicsColorLayerModel::CMYK:
        return QStringLiteral("CMYK");
    case GraphicsColorLayerModel::HSL:
        return QStringLiteral("HSL");
    case GraphicsColorLayerModel::HSV:
        return QStringLiteral("HSV");
    case GraphicsColorLayerModel::YUV:
        return QStringLiteral("YUV");
    case GraphicsColorLayerModel::Grayscale:
        return QStringLiteral("Gray");
    case GraphicsColorLayerModel::Alpha:
        return QStringLiteral("Alpha");
    case GraphicsColorLayerModel::Mono:
        return QStringLiteral("Mono");
    case GraphicsColorLayerModel::Source:
        break;
    }

    return QStringLiteral("Source");
}

QStringList channelLabels(const GraphicsColorLayerModel model)
{
    switch (model)
    {
    case GraphicsColorLayerModel::RGB:
        return {QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B")};
    case GraphicsColorLayerModel::CMYK:
        return {QStringLiteral("C"), QStringLiteral("M"), QStringLiteral("Y"), QStringLiteral("K")};
    case GraphicsColorLayerModel::HSL:
        return {QStringLiteral("H"), QStringLiteral("S"), QStringLiteral("L")};
    case GraphicsColorLayerModel::HSV:
        return {QStringLiteral("H"), QStringLiteral("S"), QStringLiteral("V")};
    case GraphicsColorLayerModel::YUV:
        return {QStringLiteral("Y"), QStringLiteral("U"), QStringLiteral("V")};
    case GraphicsColorLayerModel::Grayscale:
        return {QStringLiteral("Y")};
    case GraphicsColorLayerModel::Alpha:
        return {QStringLiteral("A")};
    default:
        break;
    }

    return {};
}

quint8 allMaskForModel(const GraphicsColorLayerModel model)
{
    const int count = channelLabels(model).size();
    if (count <= 0)
    {
        return 0U;
    }

    return static_cast<quint8>((1U << count) - 1U);
}

GraphicsColorView defaultViewForModel(const GraphicsColorLayerModel model) noexcept
{
    switch (model)
    {
    case GraphicsColorLayerModel::RGB:
        return {model, 0x07U};
    case GraphicsColorLayerModel::CMYK:
        return {model, 0x0FU};
    case GraphicsColorLayerModel::HSL:
    case GraphicsColorLayerModel::HSV:
    case GraphicsColorLayerModel::YUV:
        return {model, 0x07U};
    case GraphicsColorLayerModel::Grayscale:
    case GraphicsColorLayerModel::Alpha:
        return {model, 0x01U};
    case GraphicsColorLayerModel::Mono:
        return {model, 0U, 16U, 8U, 0U};
    case GraphicsColorLayerModel::Source:
        break;
    }

    return {};
}

bool sameView(const GraphicsColorView& lhs, const GraphicsColorView& rhs) noexcept
{
    return lhs.model == rhs.model
        && lhs.mask == rhs.mask
        && lhs.monoSourceBits == rhs.monoSourceBits
        && lhs.monoWindowBits == rhs.monoWindowBits
        && lhs.monoShift == rhs.monoShift;
}
}
