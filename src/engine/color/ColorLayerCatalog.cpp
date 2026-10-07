#include "ColorLayerCatalog.h"

namespace ColorLayerCatalog
{
QString modelName(const ColorLayerModel model)
{
    switch (model)
    {
    case ColorLayerModel::RGB:
        return QStringLiteral("RGB");
    case ColorLayerModel::CMYK:
        return QStringLiteral("CMYK");
    case ColorLayerModel::HSL:
        return QStringLiteral("HSL");
    case ColorLayerModel::HSV:
        return QStringLiteral("HSV");
    case ColorLayerModel::YUV:
        return QStringLiteral("YUV");
    case ColorLayerModel::Grayscale:
        return QStringLiteral("Gray");
    case ColorLayerModel::Alpha:
        return QStringLiteral("Alpha");
    case ColorLayerModel::Mono:
        return QStringLiteral("Mono");
    case ColorLayerModel::Source:
        break;
    }

    return QStringLiteral("Source");
}

QStringList channelLabels(const ColorLayerModel model)
{
    switch (model)
    {
    case ColorLayerModel::RGB:
        return {QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B")};
    case ColorLayerModel::CMYK:
        return {QStringLiteral("C"), QStringLiteral("M"), QStringLiteral("Y"), QStringLiteral("K")};
    case ColorLayerModel::HSL:
        return {QStringLiteral("H"), QStringLiteral("S"), QStringLiteral("L")};
    case ColorLayerModel::HSV:
        return {QStringLiteral("H"), QStringLiteral("S"), QStringLiteral("V")};
    case ColorLayerModel::YUV:
        return {QStringLiteral("Y"), QStringLiteral("U"), QStringLiteral("V")};
    case ColorLayerModel::Grayscale:
        return {QStringLiteral("Y")};
    case ColorLayerModel::Alpha:
        return {QStringLiteral("A")};
    default:
        break;
    }

    return {};
}

quint8 allMaskForModel(const ColorLayerModel model)
{
    const int count = channelLabels(model).size();
    if (count <= 0)
    {
        return 0U;
    }

    return static_cast<quint8>((1U << count) - 1U);
}

ImageColorView defaultViewForModel(const ColorLayerModel model) noexcept
{
    switch (model)
    {
    case ColorLayerModel::RGB:
        return {model, 0x07U};
    case ColorLayerModel::CMYK:
        return {model, 0x0FU};
    case ColorLayerModel::HSL:
    case ColorLayerModel::HSV:
    case ColorLayerModel::YUV:
        return {model, 0x07U};
    case ColorLayerModel::Grayscale:
    case ColorLayerModel::Alpha:
        return {model, 0x01U};
    case ColorLayerModel::Mono:
        return {model, 0U, 16U, 8U, 0U};
    case ColorLayerModel::Source:
        break;
    }

    return {};
}

bool sameView(const ImageColorView& lhs, const ImageColorView& rhs) noexcept
{
    return lhs.model == rhs.model
        && lhs.mask == rhs.mask
        && lhs.monoSourceBits == rhs.monoSourceBits
        && lhs.monoWindowBits == rhs.monoWindowBits
        && lhs.monoShift == rhs.monoShift
        && lhs.scalarAutoRange == rhs.scalarAutoRange
        && lhs.scalarMinimum == rhs.scalarMinimum
        && lhs.scalarMaximum == rhs.scalarMaximum;
}
}
