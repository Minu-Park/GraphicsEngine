#include "MeasurementSnapshot.h"
#include "engine/GraphicsSceneTypes.h"

#include <utility>

namespace
{
/** @brief Initializes provenance once for every captured payload representation. */
MeasurementSnapshot snapshotMetadata(const MeasurementSnapshotKind kind, const QString& sourceId,
                                     const std::uint64_t generation)
{
    MeasurementSnapshot snapshot;
    snapshot.kind = kind;
    snapshot.sourceId = sourceId;
    snapshot.generation = generation;
    snapshot.capturedAtUtc = QDateTime::currentDateTimeUtc();
    return snapshot;
}

/** The one place that derives image provenance from the selected resource itself. */
void applyImageProvenance(MeasurementSnapshot& snapshot, const GraphicsImageHandle& image)
{
    if (!image) return;
    snapshot.resourceId = QString::fromStdString(image.descriptor().id);
    const GraphicsImageReader reader(image);
    if (reader.isValid()) snapshot.sourceFormat = QString::fromStdString(graphicsImageFormatDescription(reader));
    if (const auto coverage = image.frame().imageRasterCoverage(image.descriptor().id))
    {
        snapshot.rasterCoverage = MeasurementSnapshot::OwnedRasterCoverage{
            std::string(coverage->resourceId), *coverage->report};
    }
    snapshot.producerFrameId = QString::fromStdString(image.frame().metadata().frameId);
}

/** The one place that derives range provenance from the selected resource itself. */
void applyRangeProvenance(MeasurementSnapshot& snapshot, const GraphicsRangeHandle& range)
{
    if (!range) return;
    snapshot.resourceId = QString::fromStdString(range.descriptor().id);
    snapshot.sourceFormat = range->sensorType.empty()
        ? QStringLiteral("RangeFrame")
        : QString::fromStdString(range->sensorType);
    snapshot.producerFrameId = QString::fromStdString(range->frameId);
}
}
MeasurementSnapshot MeasurementSnapshot::fromImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const QImage& image,
    const QString& sourceFormat)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::Image, sourceId, generation);
    snapshot.sourceFormat = sourceFormat;
    snapshot.image = image;
    return snapshot;
}

MeasurementSnapshot MeasurementSnapshot::fromGraphicsImage(
    const QString& sourceId,
    const std::uint64_t generation,
    const GraphicsImageHandle& image)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::Image, sourceId, generation);
    snapshot.nativeImage = image;
    applyImageProvenance(snapshot, image);
    return snapshot;
}

MeasurementSnapshot MeasurementSnapshot::fromRangeFrame(
    const QString& sourceId, const std::uint64_t generation,
    GraphicsRangeHandle frame,
    const std::optional<RangeFrameChannel>& rangeChannel)
{
    MeasurementSnapshot snapshot = snapshotMetadata(MeasurementSnapshotKind::RangeFrame, sourceId, generation);
    snapshot.rangeChannel = rangeChannel;
    snapshot.rangeFrame = std::move(frame);
    applyRangeProvenance(snapshot, snapshot.rangeFrame);
    return snapshot;
}

std::optional<MeasurementSnapshot> MeasurementSnapshot::fromGraphicsFrame(
    std::shared_ptr<const GraphicsFrame> frame, const QString& resourceId, AnalysisSourceKind kind,
    const QString& sourceId, const std::optional<RangeFrameChannel>& channel)
{
    if (!frame || (kind != AnalysisSourceKind::Image && kind != AnalysisSourceKind::RangeFrame)) return {};
    if (kind == AnalysisSourceKind::Image) {
        for (const auto& item : frame->images()) if (QString::fromStdString(item.descriptor.id) == resourceId && item.isValid())
            return fromGraphicsImage(sourceId, 0, GraphicsImageHandle(*frame, item));
    } else {
        for (const auto& item : frame->ranges()) if (QString::fromStdString(item.descriptor.id) == resourceId && item.isValid()
            && rangeFrameHasChannel(item.payload, channel.value_or(RangeFrameChannel::Range)))
            return fromRangeFrame(sourceId, 0, GraphicsRangeHandle(*frame, item),
                channel.value_or(RangeFrameChannel::Range));
    }
    return {};
}

bool MeasurementSnapshot::isValid() const noexcept
{
    if (kind == MeasurementSnapshotKind::RangeFrame)
    {
        return rangeFrame && rangeFrame->isValid();
    }

    return (image.has_value() && !image->isNull())
        || (nativeImage.isValid());
}
