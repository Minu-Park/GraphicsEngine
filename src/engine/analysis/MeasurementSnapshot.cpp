#include "MeasurementSnapshot.h"
#include "engine/GraphicsSceneTypes.h"

#include <utility>

namespace
{
/** @brief Initializes provenance once for every captured payload representation. */
MeasurementSnapshot snapshotMetadata(const MeasurementSnapshotKind kind, const QString& sourceId,
                                     const std::uint64_t generation, const QString& sourceFormat)
{
    MeasurementSnapshot snapshot;
    snapshot.kind = kind;
    snapshot.sourceId = sourceId;
    snapshot.generation = generation;
    snapshot.capturedAtUtc = QDateTime::currentDateTimeUtc();
    snapshot.sourceFormat = sourceFormat;
    return snapshot;
}
}
MeasurementSnapshot MeasurementSnapshot::fromImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const QImage& image,
    const QString& sourceFormat)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::Image, sourceId, generation, sourceFormat);
    snapshot.image = image;
    return snapshot;
}

MeasurementSnapshot MeasurementSnapshot::fromGraphicsImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const GraphicsImage& image,
    const QString& sourceFormat)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::Image, sourceId, generation, sourceFormat);
    snapshot.nativeImage = image;
    return snapshot;
}

MeasurementSnapshot MeasurementSnapshot::fromRangeFrame(
    const QString& sourceId,
    const std::uint64_t generation,
    const RangeFrame& frame,
    const QString& sourceFormat,
    const std::optional<RangeFrameChannel> rangeChannel)
{
    return fromRangeFrame(sourceId, generation, std::make_shared<const RangeFrame>(frame),
                          sourceFormat, rangeChannel);
}

MeasurementSnapshot MeasurementSnapshot::fromRangeFrame(
    const QString& sourceId, const std::uint64_t generation,
    std::shared_ptr<const RangeFrame> frame, const QString& sourceFormat,
    const std::optional<RangeFrameChannel> rangeChannel)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::RangeFrame, sourceId, generation, sourceFormat);
    if (frame) snapshot.producerFrameId = QString::fromStdString(frame->frameId);
    snapshot.rangeChannel = rangeChannel;
    snapshot.rangeFrame = std::move(frame);
    return snapshot;
}

std::optional<MeasurementSnapshot> MeasurementSnapshot::fromGraphicsFrame(
    std::shared_ptr<const GraphicsFrame> frame, const QString& resourceId, AnalysisSourceKind kind,
    const QString& sourceId, std::optional<RangeFrameChannel> channel)
{
    if (!frame || (kind != AnalysisSourceKind::Image && kind != AnalysisSourceKind::RangeFrame)) return {};
    std::optional<MeasurementSnapshot> result;
    if (kind == AnalysisSourceKind::Image) {
        for (const auto& item : frame->images()) if (QString::fromStdString(item.descriptor.id) == resourceId && item.isValid()) {
            result = fromGraphicsImage(sourceId, 0, item.payload);
            if (const auto coverage = frame->imageRasterCoverage(item.descriptor.id))
            {
                result->rasterCoverage = OwnedRasterCoverage{
                    std::string(coverage->resourceId), *coverage->report};
            }
            break;
        }
    } else {
        for (const auto& item : frame->ranges()) if (QString::fromStdString(item.descriptor.id) == resourceId && item.isValid()
            && rangeFrameHasChannel(item.payload, channel.value_or(RangeFrameChannel::Range))) {
            result = fromRangeFrame(sourceId, 0, std::shared_ptr<const RangeFrame>(frame, &item.payload),
                QString::fromStdString(item.payload.sensorType), channel.value_or(RangeFrameChannel::Range));
            break;
        }
    }
    if (result) {
        result->resourceId = resourceId;
        if (result->producerFrameId.isEmpty()) result->producerFrameId = QString::fromStdString(frame->metadata().frameId);
    }
    return result;
}

bool MeasurementSnapshot::isValid() const noexcept
{
    if (kind == MeasurementSnapshotKind::RangeFrame)
    {
        return rangeFrame && rangeFrame->isValid();
    }

    return (image.has_value() && !image->isNull())
        || (nativeImage.has_value() && nativeImage->isValid());
}
