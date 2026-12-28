#pragma once

/**
 * @file MeasurementSnapshot.h
 * @brief Defines the bounded source snapshot passed to analysis calculation.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "engine/analysis/AnalysisTypes.h"

#include <QDateTime>
#include <QImage>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

using MeasurementSnapshotKind = AnalysisSourceKind;

/**
 * @brief Owns the exact source payload captured for one analysis request.
 *
 * A snapshot is created at request time and never points at the renderer's
 * mutable frame. It is intentionally short-lived: published results retain
 * provenance, not the full image or range frame.
 */
struct MeasurementSnapshot
{
    MeasurementSnapshotKind kind = MeasurementSnapshotKind::Image;
    QString sourceId;
    /** Opaque retained-input identity and exact resource identity, when supplied. */
    QString inputId;
    QString resourceId;
    std::uint64_t generation = 0;
    QDateTime capturedAtUtc;
    QString sourceFormat;
    QString producerFrameId;
    /** RangeFrame field captured for this snapshot, when applicable. */
    std::optional<RangeFrameChannel> rangeChannel;
    std::optional<QImage> image;
    std::optional<GraphicsImage> nativeImage;
    std::shared_ptr<const RangeFrame> rangeFrame;

    /** Exact selected image's explicit coverage, owned as metadata only. */
    struct OwnedRasterCoverage
    {
        std::string authorityResourceId;
        GraphicsRasterCoverageReport report;
    };
    std::optional<OwnedRasterCoverage> rasterCoverage;

    [[nodiscard]] std::optional<GraphicsRasterCoverageView> imageRasterCoverage() const noexcept
    {
        if (!rasterCoverage) return std::nullopt;
        return GraphicsRasterCoverageView{rasterCoverage->authorityResourceId, &rasterCoverage->report};
    }

    /**
     * @brief Captures a QImage source by value.
     * @param sourceId Canonical source identity.
     * @param generation Monotonic accepted-payload generation.
     * @param image Source image to retain for calculation.
     * @param sourceFormat Optional producer pixel-format description.
     * @return An owned image snapshot.
     */
    [[nodiscard]] static MeasurementSnapshot fromImage(
        const QString& sourceId,
        std::uint64_t generation,
        const QImage& image,
        const QString& sourceFormat = QString());

    /**
     * @brief Captures a native image payload without reducing it to display pixels.
     * @param sourceId Canonical source identity.
     * @param generation Monotonic accepted-payload generation.
     * @param image Native image payload and layout metadata.
     * @param sourceFormat Optional producer pixel-format description.
     * @return An owned native image snapshot.
     * @note The payload storage remains shared through GraphicsImage ownership.
     */
    [[nodiscard]] static MeasurementSnapshot fromGraphicsImage(
        const QString& sourceId,
        std::uint64_t generation,
        const GraphicsImage& image,
        const QString& sourceFormat = QString());

    /**
     * @brief Captures a RangeFrame source by deep value copy.
     * @param sourceId Canonical source identity.
     * @param generation Monotonic accepted-payload generation.
     * @param frame RangeFrame to retain for calculation.
     * @param sourceFormat Optional producer/source description.
     * @param rangeChannel RangeFrame field selected for this snapshot.
     * @return An owned range snapshot.
     */
    [[nodiscard]] static MeasurementSnapshot fromRangeFrame(
        const QString& sourceId,
        std::uint64_t generation,
        const RangeFrame& frame,
        const QString& sourceFormat = QString(),
        std::optional<RangeFrameChannel> rangeChannel = std::nullopt);

    /** @brief Retains an immutable range source without copying its sample arrays. */
    [[nodiscard]] static MeasurementSnapshot fromRangeFrame(
        const QString& sourceId, std::uint64_t generation,
        std::shared_ptr<const RangeFrame> frame, const QString& sourceFormat = QString(),
        std::optional<RangeFrameChannel> rangeChannel = std::nullopt);

    /** @brief Retains exactly one named immutable resource; no implicit resource fallback or range copy. */
    [[nodiscard]] static std::optional<MeasurementSnapshot> fromGraphicsFrame(
        std::shared_ptr<const GraphicsFrame> frame, const QString& resourceId, AnalysisSourceKind kind,
        const QString& sourceId, std::optional<RangeFrameChannel> channel = std::nullopt);

    /**
     * @brief Checks whether the captured payload can be used by an analysis builder.
     * @return true when the selected image or range frame is valid.
     */
    [[nodiscard]] bool isValid() const noexcept;
};
