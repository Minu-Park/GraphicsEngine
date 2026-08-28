#include "MeasurementSnapshot.h"

#include <utility>

MeasurementSnapshot MeasurementSnapshot::fromImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const QImage& image,
    const QString& sourceFormat)
{
    MeasurementSnapshot snapshot;
    snapshot.kind = MeasurementSnapshotKind::Image;
    snapshot.sourceId = sourceId;
    snapshot.generation = generation;
    snapshot.capturedAtUtc = QDateTime::currentDateTimeUtc();
    snapshot.sourceFormat = sourceFormat;
    snapshot.image = image;
    return snapshot;
}

MeasurementSnapshot MeasurementSnapshot::fromGraphicsImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const GraphicsImage& image,
    const QString& sourceFormat)
{
    MeasurementSnapshot snapshot;
    snapshot.kind = MeasurementSnapshotKind::Image;
    snapshot.sourceId = sourceId;
    snapshot.generation = generation;
    snapshot.capturedAtUtc = QDateTime::currentDateTimeUtc();
    snapshot.sourceFormat = sourceFormat;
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
    MeasurementSnapshot snapshot;
    snapshot.kind = MeasurementSnapshotKind::RangeFrame;
    snapshot.sourceId = sourceId;
    snapshot.generation = generation;
    snapshot.capturedAtUtc = QDateTime::currentDateTimeUtc();
    snapshot.sourceFormat = sourceFormat;
    snapshot.producerFrameId = QString::fromStdString(frame.frameId);
    snapshot.rangeChannel = rangeChannel;
    snapshot.rangeFrame = frame;
    return snapshot;
}

bool MeasurementSnapshot::isValid() const noexcept
{
    if (kind == MeasurementSnapshotKind::RangeFrame)
    {
        return rangeFrame.has_value() && rangeFrame->isValid();
    }

    return (image.has_value() && !image->isNull())
        || (nativeImage.has_value() && nativeImage->isValid());
}
