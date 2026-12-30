#pragma once

/**
 * @file StoredValueText.h
 * @brief Text of one stored sample in the detailed 2D and 3D readouts.
 */

#include <GraphicsEngine/frame/GraphicsNumber.h>
#include <GraphicsEngine/frame/GraphicsSampleChannels.h>

#include <QLocale>
#include <QString>

#include <cmath>
#include <cstdint>

namespace graphics
{
/** One sample as the producer stored it. */
struct StoredSample
{
    GraphicsNumber value;
    GraphicsSampleType type = GraphicsSampleType::Unknown;
    unsigned bits = 0U;
};

/**
 * @brief Formats a stored sample without rounding its meaningful digits.
 *
 * Integers keep all their digits, Float32 keeps nine significant digits and Float64 uses the shortest text that reads
 * back as the same number. A compact label keeps four digits for floating-point samples. Calibrated values use their
 * own presentation policy.
 */
[[nodiscard]] inline QString storedValueText(const StoredSample& sample, const bool compact = false)
{
    const GraphicsNumber& value = sample.value;
    if (sample.type == GraphicsSampleType::Float)
    {
        const double real = value.toDouble();
        if (!std::isfinite(real)) return QStringLiteral("--");
        const int precision = compact ? 4 : sample.bits <= 32U ? 9 : QLocale::FloatingPointShortest;
        return QString::number(real, 'g', precision);
    }
    if (const auto positive = value.as<quint64>()) return QString::number(*positive);
    if (const auto negative = value.as<qint64>()) return QString::number(*negative);
    const double real = value.toDouble();
    if (!std::isfinite(real)) return QStringLiteral("--");
    return QString::number(real, 'f', 0);
}
}
