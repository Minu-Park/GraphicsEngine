#include "GraphicsThirdPartyRangeCsvAdapter.h"

#include "engine/GraphicsFrameInternals.h"

#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace
{
QStringList splitCsvLine(const QString& line)
{
    return line.split(',', Qt::KeepEmptyParts);
}

bool readTrimmedLine(QFile& file, QString& line)
{
    if (file.atEnd())
    {
        line.clear();
        return false;
    }
    line = QString::fromUtf8(file.readLine()).trimmed();
    return true;
}

struct PartLayout
{
    QStringList metadataHeaders;
    QStringList metadataValues;
    QStringList xHeader;
    qint64 dataOffset = -1;
    int width = 0;
    int height = 0;
};

bool inspectFirstPart(QFile& file, PartLayout& layout)
{
    if (!file.seek(0))
    {
        return false;
    }

    QString line;
    while (readTrimmedLine(file, line))
    {
        if (line != QStringLiteral("Part"))
        {
            continue;
        }

        QString metadataHeader;
        QString metadataValue;
        QString xHeader;
        if (!readTrimmedLine(file, metadataHeader)
            || !readTrimmedLine(file, metadataValue)
            || !readTrimmedLine(file, xHeader))
        {
            return false;
        }

        layout.metadataHeaders = splitCsvLine(metadataHeader);
        layout.metadataValues = splitCsvLine(metadataValue);
        layout.xHeader = splitCsvLine(xHeader);
        if (layout.xHeader.size() < 2)
        {
            return false;
        }

        layout.width = layout.xHeader.size() - 1;
        layout.dataOffset = file.pos();
        while (readTrimmedLine(file, line))
        {
            if (line == QStringLiteral("End"))
            {
                return layout.height > 0;
            }
            ++layout.height;
        }
        return false;
    }

    return false;
}

int sampledDimension(const int dimension, const int stride) noexcept
{
    if (dimension <= 1)
    {
        return dimension;
    }
    // Keep a uniform grid. The output geometry is described by one offset and
    // one scale per axis, so an extra non-stride edge sample would be placed
    // at the wrong coordinate. Up to stride - 1 trailing source samples are
    // omitted instead.
    return (dimension - 1) / stride + 1;
}

struct SamplingPlan
{
    int rowStride = 1;
    int columnStride = 1;
    int width = 0;
    int height = 0;
    bool downsampled = false;
};

SamplingPlan makeSamplingPlan(const int sourceWidth,
                              const int sourceHeight,
                              const std::size_t maxSamples)
{
    SamplingPlan plan;
    plan.width = sourceWidth;
    plan.height = sourceHeight;
    if (sourceWidth <= 0 || sourceHeight <= 0 || maxSamples == 0)
    {
        return plan;
    }

    const std::size_t sourceSamples = static_cast<std::size_t>(sourceWidth)
        * static_cast<std::size_t>(sourceHeight);
    const std::size_t minimumSamples = static_cast<std::size_t>(sourceWidth > 1 ? 2 : 1)
        * static_cast<std::size_t>(sourceHeight > 1 ? 2 : 1);
    const std::size_t effectiveMaxSamples = std::max(maxSamples, minimumSamples);
    if (sourceSamples <= effectiveMaxSamples)
    {
        return plan;
    }

    const double reduction = std::sqrt(static_cast<double>(sourceSamples)
                                       / static_cast<double>(effectiveMaxSamples));
    plan.rowStride = std::max(1, static_cast<int>(std::ceil(reduction)));
    plan.columnStride = plan.rowStride;

    auto sampledCount = [&plan]() {
        return static_cast<std::size_t>(sampledDimension(plan.width, plan.columnStride))
            * static_cast<std::size_t>(sampledDimension(plan.height, plan.rowStride));
    };

    while (sampledCount() > effectiveMaxSamples)
    {
        const int sampledWidth = sampledDimension(sourceWidth, plan.columnStride);
        const int sampledHeight = sampledDimension(sourceHeight, plan.rowStride);
        if (sampledHeight >= sampledWidth)
        {
            ++plan.rowStride;
        }
        else
        {
            ++plan.columnStride;
        }
    }

    plan.width = sampledDimension(sourceWidth, plan.columnStride);
    plan.height = sampledDimension(sourceHeight, plan.rowStride);
    plan.downsampled = plan.rowStride > 1 || plan.columnStride > 1;
    return plan;
}

bool parseFiniteFloat(const QString& value, float& output)
{
    bool ok = false;
    const float parsed = value.toFloat(&ok);
    if (!ok || !std::isfinite(parsed))
    {
        return false;
    }
    output = parsed;
    return true;
}
}

bool GraphicsThirdPartyRangeCsvAdapter::canLoad(const QString& filePath)
{
    if (QFileInfo(filePath).suffix().compare("csv", Qt::CaseInsensitive) != 0)
    {
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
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

GraphicsResult<RangeFrame> GraphicsThirdPartyRangeCsvAdapter::load(
    const QString& filePath,
    GraphicsFrameAssembler& builder,
    const std::size_t maxSamples,
    QString* diagnostic)
{
    if (diagnostic)
    {
        diagnostic->clear();
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return GraphicsFrameError::InvalidInput;
    }

    PartLayout layout;
    if (!inspectFirstPart(file, layout)
        || layout.width <= 0 || layout.height <= 0
        || layout.width > (std::numeric_limits<int>::max)()
        || layout.height > (std::numeric_limits<int>::max)())
    {
        return GraphicsFrameError::InvalidInput;
    }

    const std::size_t sampleBudget = maxSamples == 0
        ? DefaultMaxSamples
        : maxSamples;
    const SamplingPlan sampling = makeSamplingPlan(layout.width, layout.height, sampleBudget);

    RangeFrame frame;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.width = sampling.width;
    frame.height = sampling.height;
    const std::size_t sampleCount = static_cast<std::size_t>(frame.width)
        * static_cast<std::size_t>(frame.height);
    auto zRegionRes = builder.reserve<float>(sampleCount);
    if (!zRegionRes)
    {
        return zRegionRes.error();
    }
    auto maskRegionRes = builder.reserve<std::uint8_t>(sampleCount);
    if (!maskRegionRes)
    {
        return maskRegionRes.error();
    }
    GraphicsWriteRegion<float> zRegion = std::move(zRegionRes).value();
    GraphicsWriteRegion<std::uint8_t> maskRegion = std::move(maskRegionRes).value();
    std::fill(zRegion.begin(), zRegion.end(), 0.0F);
    std::fill(maskRegion.begin(), maskRegion.end(), std::uint8_t{0});
    frame.rangeField = {
        "gocator.csv.range",
        "Range",
        "",
        MeasurementValueDomain::Calibrated,
        MeasurementSampleKind::GridSample,
        0U};
    frame.sensorType = "Third-party range CSV";
    frame.frameId = QFileInfo(filePath).baseName().toStdString();

    bool okX0 = false;
    const double x0 = layout.xHeader[1].toDouble(&okX0);
    frame.xOffset = okX0 ? x0 : 0.0;
    const int xStepColumn = std::min(sampling.columnStride, layout.width - 1);
    if (xStepColumn > 0 && xStepColumn + 1 < layout.xHeader.size())
    {
        bool okX1 = false;
        const double x1 = layout.xHeader[xStepColumn + 1].toDouble(&okX1);
        frame.xScale = (okX0 && okX1) ? x1 - x0 : static_cast<double>(sampling.columnStride);
    }
    else
    {
        frame.xScale = static_cast<double>(sampling.columnStride);
    }

    if (!file.seek(layout.dataOffset))
    {
        return GraphicsFrameError::InvalidInput;
    }

    QString line;
    int outputRow = 0;
    for (int sourceRow = 0; sourceRow < layout.height && readTrimmedLine(file, line); ++sourceRow)
    {
        if (line == QStringLiteral("End"))
        {
            break;
        }
        if (sourceRow % sampling.rowStride != 0)
        {
            continue;
        }
        if (outputRow >= frame.height)
        {
            break;
        }

        const QStringList values = splitCsvLine(line);
        if (!values.isEmpty())
        {
            bool okY = false;
            const double y = values[0].toDouble(&okY);
            if (outputRow == 0 && okY)
            {
                frame.yOffset = y;
            }
            else if (outputRow == 1 && okY)
            {
                frame.yScale = y - frame.yOffset;
            }

            for (int outputColumn = 0; outputColumn < frame.width; ++outputColumn)
            {
                const int sourceColumn = std::min(outputColumn * sampling.columnStride,
                                                  layout.width - 1);
                const int csvColumn = sourceColumn + 1;
                if (csvColumn >= values.size() || values[csvColumn].isEmpty())
                {
                    continue;
                }

                float z = 0.0F;
                if (!parseFiniteFloat(values[csvColumn], z))
                {
                    continue;
                }

                const std::size_t index = static_cast<std::size_t>(outputRow)
                    * static_cast<std::size_t>(frame.width)
                    + static_cast<std::size_t>(outputColumn);
                zRegion[index] = z;
                maskRegion[index] = 1U;
            }
        }
        ++outputRow;
    }

    if (outputRow != frame.height)
    {
        return GraphicsFrameError::InvalidInput;
    }
    frame.zValues = builder.seal(std::move(zRegion));
    frame.validMask = builder.seal(std::move(maskRegion));
    if (frame.xScale == 0.0)
    {
        frame.xScale = static_cast<double>(sampling.columnStride);
    }
    if (frame.yScale == 0.0)
    {
        frame.yScale = static_cast<double>(sampling.rowStride);
    }

    const int frameIndex = layout.metadataHeaders.indexOf("Frame");
    if (frameIndex >= 0 && frameIndex < layout.metadataValues.size())
    {
        frame.frameId = layout.metadataValues[frameIndex].toStdString();
    }

    if (sampling.downsampled && diagnostic)
    {
        *diagnostic = QStringLiteral("Large third-party range CSV sampled from %1x%2 to %3x%4 points.")
                          .arg(layout.width)
                          .arg(layout.height)
                          .arg(frame.width)
                          .arg(frame.height);
    }

    if (!frame.isValid())
    {
        return GraphicsFrameError::InvalidInput;
    }
    return frame;
}
