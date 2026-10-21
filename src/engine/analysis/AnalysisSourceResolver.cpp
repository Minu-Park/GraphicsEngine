#include "AnalysisSourceResolver.h"

#include "engine/analysis/AnalysisResultFactory.h"

AnalysisSourceResolver::AnalysisSourceResolver(Context context)
    : m_context(std::move(context))
{
}

QString AnalysisSourceResolver::canonicalSourceId(const QString& sourceId)
{
    const QString trimmed = sourceId.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("__default__") : trimmed;
}

AnalysisSourceKind AnalysisSourceResolver::defaultKind() const noexcept
{
    if ((!m_context.scene.hasValidImage() && !m_context.scene.hasValidRangeFrame()))
    {
        return AnalysisSourceKind::Image;
    }

    switch (m_context.displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        if (m_context.scene.hasValidImage())
        {
            return AnalysisSourceKind::Image;
        }
        if (m_context.scene.hasValidRangeFrame())
        {
            return AnalysisSourceKind::RangeFrame;
        }
        break;
    case GraphicsDisplayMode::Range2D:
    case GraphicsDisplayMode::Surface3D:
    case GraphicsDisplayMode::PointCloud3D:
        if (m_context.scene.hasValidRangeFrame())
        {
            return AnalysisSourceKind::RangeFrame;
        }
        if (m_context.scene.hasValidImage())
        {
            return AnalysisSourceKind::Image;
        }
        break;
    }

    return AnalysisSourceKind::Image;
}

std::optional<RangeFrameChannel> AnalysisSourceResolver::resolveChannel(
    const AnalysisRequest& request) const
{
    if (request.rangeChannel.has_value())
    {
        return request.rangeChannel;
    }
    if (m_context.hoverChannel.has_value())
    {
        return m_context.hoverChannel;
    }
    if ((!m_context.scene.hasValidImage() && !m_context.scene.hasValidRangeFrame()) || !m_context.scene.hasValidRangeFrame())
    {
        return std::nullopt;
    }
    const RangeFrame& frame = *m_context.scene.rangeFrame;
    if (rangeFrameHasChannel(frame, m_context.activeChannel))
    {
        return m_context.activeChannel;
    }
    if (rangeFrameHasChannel(frame, RangeFrameChannel::Range))
    {
        return RangeFrameChannel::Range;
    }
    return std::nullopt;
}

std::optional<MeasurementSnapshot> AnalysisSourceResolver::capture(
    const AnalysisRequest& request) const
{
    if ((!m_context.scene.hasValidImage() && !m_context.scene.hasValidRangeFrame()))
    {
        return std::nullopt;
    }

    const QString sourceId = canonicalSourceId(m_context.activeSourceId);
    const AnalysisSourceKind sourceKind = request.sourceKind.value_or(defaultKind());
    if (sourceKind == AnalysisSourceKind::RangeFrame)
    {
        if (!m_context.scene.hasValidRangeFrame())
        {
            return std::nullopt;
        }
        const RangeFrame& frame = *m_context.scene.rangeFrame;
        const std::optional<RangeFrameChannel> channel = resolveChannel(request);
        if (!channel.has_value() || !rangeFrameHasChannel(frame, *channel))
        {
            return std::nullopt;
        }
        const QString sourceFormat = frame.sensorType.empty()
            ? QStringLiteral("RangeFrame")
            : QString::fromStdString(frame.sensorType);
        return MeasurementSnapshot::fromRangeFrame(
            sourceId,
            m_context.generation,
            frame,
            sourceFormat,
            channel);
    }

    if (!m_context.scene.hasValidImage())
    {
        return std::nullopt;
    }

    if (m_context.scene.nativeImage.has_value() && m_context.scene.nativeImage->isValid())
    {
        return MeasurementSnapshot::fromGraphicsImage(
            sourceId,
            m_context.generation,
            *m_context.scene.nativeImage,
            m_context.imageSourceFormat);
    }

    return std::nullopt;
}

AnalysisResult AnalysisSourceResolver::missingSource(
    const AnalysisRequest& request,
    const QString& emptyMessage) const
{
    return AnalysisResultFactory::error(
        request,
        std::nullopt,
        m_context.hasStandaloneGeometry
            ? AnalysisErrorCode::UnsupportedSource
            : AnalysisErrorCode::EmptySource,
        m_context.hasStandaloneGeometry
            ? QStringLiteral("Standalone SurfaceMesh and PointCloud analysis is not defined.")
            : emptyMessage);
}
