#pragma once

/**
 * @file AnalysisSourceResolver.h
 * @brief Binds analysis requests to an accepted GraphicsFrame component.
 */

#include "engine/GraphicsSceneTypes.h"
#include "engine/analysis/AnalysisResult.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/MeasurementSnapshot.h"

#include <cstdint>
#include <optional>

/**
 * @brief Resolves Histogram/Measure/Profile sources from GraphicsFrame, not display mode.
 */
class AnalysisSourceResolver final
{
public:
    struct Context
    {
        GraphicsDisplayMode displayMode = GraphicsDisplayMode::Image2D;
        GraphicsFrameView scene;
        QString activeSourceId;
        std::uint64_t generation = 0;
        QString imageSourceFormat;
        std::optional<RangeFrameChannel> hoverChannel;
        RangeFrameChannel activeChannel = RangeFrameChannel::Range;
        bool hasStandaloneGeometry = false;
        /** Coverage of scene.nativeImage, resolved from the same selected resource. */
        std::optional<MeasurementSnapshot::OwnedRasterCoverage> rasterCoverage;
    };

    explicit AnalysisSourceResolver(Context context);

    /** Empty source IDs collapse to the default analysis source. */
    [[nodiscard]] static QString canonicalSourceId(const QString& sourceId);

    [[nodiscard]] AnalysisSourceKind defaultKind() const noexcept;
    [[nodiscard]] std::optional<RangeFrameChannel> resolveChannel(const AnalysisRequest& request) const;
    [[nodiscard]] std::optional<MeasurementSnapshot> capture(const AnalysisRequest& request) const;
    [[nodiscard]] AnalysisResult missingSource(
        const AnalysisRequest& request,
        const QString& emptyMessage) const;

private:
    Context m_context;
};
