#include "engine/GraphicsImagePreview.h"
#include "data/GraphicsRangeReader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"
#include "engine/range/RangeFrameImageConverter.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
bool validPreviewExtent(const QRect& rect, int width, int height, int maximumDimension) {
    return maximumDimension >= 0 && maximumDimension <= 2048 && rect.x() >= 0 && rect.y() >= 0
        && rect.width() > 0 && rect.height() > 0 && qint64(rect.x()) + rect.width() <= width
        && qint64(rect.y()) + rect.height() <= height;
}

bool exceedsPreviewBound(const QRect& rect) {
    return quint64(rect.width()) * quint64(rect.height()) > 64ULL * 1024 * 1024 / 4;
}
}

namespace {
using Role = GraphicsChannelRole;

/** The channels in the order of the components of the preview: one number, or colors with or without alpha. */
struct PreviewSamples {
    std::array<std::size_t, 4> channels{};
    int count = 0;
    QImage::Format format = QImage::Format_Invalid;
};

/** Finds samples that a PNG file holds as they are. How the image stores them, and whether all arrived, does not matter. */
PreviewSamples previewSamples(const GraphicsImageReader& source) {
    if (source.info.cfa != GraphicsImageCfaPattern::None || source.info.family == GraphicsImagePixelFamily::BiColor) return {};
    for (std::size_t i = 0; i < source.channelCount(); ++i)
        if (source.channel(i).type != GraphicsSampleType::Unsigned || (source.channel(i).bits != 8U && source.channel(i).bits != 16U)) return {};
    if (source.channelCount() == 1U)
        return {{0U}, 1, source.channel(0U).bits == 8U ? QImage::Format_Grayscale8 : QImage::Format_Grayscale16};
    PreviewSamples result;
    for (const Role role : {Role::Red, Role::Green, Role::Blue, Role::Alpha}) {
        const auto channel = source.find(role);
        if (!channel && role == Role::Alpha) break;
        if (!channel || source.channel(*channel).bits != 8U) return {};
        result.channels[static_cast<std::size_t>(result.count++)] = *channel;
    }
    if (static_cast<std::size_t>(result.count) != source.channelCount()) return {};
    result.format = result.count == 4 ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    return result;
}

/** Copies the codes of a crop. A missing sample has no code and gets zero, as in the display. */
template <typename Code>
QImage copyCodes(const GraphicsImageReader& source, const PreviewSamples& samples, const QRect& rect) {
    QImage image(rect.size(), samples.format);
    if (image.isNull()) return image;
    auto* const pixels = image.bits();
    const auto stride = image.bytesPerLine();
    for (int component = 0; component < samples.count; ++component)
        source.visit(samples.channels[static_cast<std::size_t>(component)], [&](const auto& values) {
            for (int y = 0; y < rect.height(); ++y) {
                auto* const row = reinterpret_cast<Code*>(pixels + y * stride) + component;
                for (int x = 0; x < rect.width(); ++x) {
                    const auto value = static_cast<double>(values(rect.x() + x, rect.y() + y));
                    row[qsizetype(x) * samples.count] = std::isnan(value) ? Code{0} : static_cast<Code>(value);
                }
            }
        });
    return image;
}
}

GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImageReader& source, const QRect& rect, int maximumDimension) {
    GraphicsImagePreview result; result.sourceRect = rect;
    if (!source.isValid() || !validPreviewExtent(rect, source.width, source.height, maximumDimension)) {
        result.error = "Invalid native image, crop, or preview dimension."; return result;
    }
    if (exceedsPreviewBound(rect)) {
        result.error = "Preview crop exceeds the 64 MiB conversion bound."; return result;
    }
    const PreviewSamples samples = previewSamples(source);
    if (samples.count == 0) {
        result.error = "Preview supports one number of 8 or 16 unsigned bits, and RGB with or without alpha of 8 bits; use native scene export for other formats."; return result;
    }
    result.image = samples.format == QImage::Format_Grayscale16 ? copyCodes<std::uint16_t>(source, samples, rect)
                                                              : copyCodes<std::uint8_t>(source, samples, rect);
    if (maximumDimension > 0 && (result.image.width() > maximumDimension || result.image.height() > maximumDimension))
        result.image = result.image.scaled(maximumDimension, maximumDimension, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (result.image.isNull()) result.error = "Preview allocation failed.";
    return result;
}

namespace {
/** Number of valid heights; counting ends at `enough`. */
std::size_t validHeights(const GraphicsRangeHandle& frame, std::size_t enough = (std::numeric_limits<std::size_t>::max)()) {
    const GraphicsRangeReader range(frame);
    std::size_t result = 0U;
    range.visit(RangeFrameChannel::Range, range.lengthUnit(), [&](const auto& heights) {
        std::size_t count = 0U;
        for (int y = 0; y < range.height() && count < enough; ++y)
            for (int x = 0; x < range.width() && count < enough; ++x) {
                const double height = heights(x, y);
                count += height == height ? 1U : 0U;
            }
        result = count;
    });
    return result;
}
}

GraphicsImagePreview makeGraphicsRangePreview(const GraphicsRangeHandle& source, const QRect& rect, int maximumDimension) {
    GraphicsImagePreview result;
    result.sourceRect = rect;
    if (!source || !source->isValid() || !validPreviewExtent(rect, source->width, source->height, maximumDimension)) {
        result.error = "Invalid native range, crop, or preview dimension.";
        return result;
    }
    if (exceedsPreviewBound(rect)) {
        result.error = "Preview crop exceeds the 64 MiB conversion bound.";
        return result;
    }
    QSize size = rect.size();
    if (maximumDimension > 0 && (size.width() > maximumDimension || size.height() > maximumDimension)) {
        size.scale(maximumDimension, maximumDimension, Qt::KeepAspectRatio);
        size = size.expandedTo(QSize(1, 1));
    }
    RangeFrameImageConverter converter;
    result.image = converter.convert(source, RangeFrameChannel::Range, {}, rect, size);
    if (result.image.isNull()) { result.error = "The owning range converter could not produce a preview."; return result; }
    for (int channel = 0; channel < 3; ++channel) result.invalidColor[channel] = qRound(kInvalidDataColor[channel] * 255.0);
    // The converter maps physical Z in millimeters unless the unit is unspecified (unitless).
    result.zUnit = source->lengthUnit == GraphicsLengthUnit::Unspecified ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Millimeter;
    if (validHeights(source, 1U) != 0U) {
        const auto resolved = converter.resolvedOptions();
        const auto& displayed = resolved.rainbowRanges.at(rainbowRangeKeyFor(resolved.scalarSource));
        result.zMin = displayed.minimum;
        result.zMax = displayed.maximum;
    }
    return result;
}

namespace {
using GeometryRangeBuilder::Plane;

int planeAxis(Plane plane, int slot) {
    static constexpr int axes[3][2] = {{0, 1}, {0, 2}, {1, 2}};
    return axes[static_cast<int>(plane)][slot];
}

// A producer can publish a valid observation with no drawable geometry.
bool hasGeometrySamples(const PointCloudData& cloud) noexcept { return cloud.pointCount != 0U; }
bool hasGeometrySamples(const SurfaceMeshData& mesh) noexcept
{
    return mesh.pointCount != 0U && mesh.triangleCount != 0U;
}

template <typename Geometry>
GraphicsGeometryPreview previewGeometry(const Geometry& geometry, const GraphicsGeometryPreviewOptions& options,
    const std::atomic_bool* cancelled) {
    GraphicsGeometryPreview result;
    auto& projection = result.projection;
    auto& error = result.preview.error;
    projection.plane = options.plane;
    projection.side = options.side;
    if (options.maximumDimension < 0 || options.maximumDimension > 2048) {
        result.failure = GraphicsGeometryPreviewError::InvalidArgument; error = "Invalid preview dimension."; return result;
    }
    if (!geometry.isValid() || !hasGeometrySamples(*geometry)) {
        result.failure = GraphicsGeometryPreviewError::EmptyGeometry; error = "The geometry is empty or inconsistent."; return result;
    }
    projection.unit = geometry->lengthUnit;
    const auto bounds = GeometryRangeBuilder::projectionBounds(GraphicsPointReader(geometry));
    if (!bounds) { result.failure = GraphicsGeometryPreviewError::NonFinite; error = "The geometry has non-finite coordinates."; return result; }
    projection.low = bounds->low;
    projection.high = bounds->high;
    double spacing = 0.0;
    if (options.spacing) {
        spacing = *options.spacing;
        if (!std::isfinite(spacing) || spacing <= 0.0) {
            result.failure = GraphicsGeometryPreviewError::InvalidArgument; error = "Spacing must be a positive finite number."; return result;
        }
    } else {
        const double longest = std::max(bounds->high[planeAxis(options.plane, 0)] - bounds->low[planeAxis(options.plane, 0)],
            bounds->high[planeAxis(options.plane, 1)] - bounds->low[planeAxis(options.plane, 1)]);
        spacing = longest > 0.0 ? longest / (GraphicsGeometryPreviewOptions::automaticMaximumCells - 1) : 1.0;
        // Rounding can add one cell; the smallest upward steps keep the last cell on the geometry edge.
        const auto cells = [&](const double pitch) {
            return std::max(std::ceil((bounds->high[planeAxis(options.plane, 0)] - bounds->low[planeAxis(options.plane, 0)]) / pitch),
                std::ceil((bounds->high[planeAxis(options.plane, 1)] - bounds->low[planeAxis(options.plane, 1)]) / pitch)) + 1.0;
        };
        for (int step = 0; step < 64 && cells(spacing) > GraphicsGeometryPreviewOptions::automaticMaximumCells; ++step)
            spacing = std::nextafter(spacing, std::numeric_limits<double>::infinity());
    }
    projection.spacing = spacing;
    GeometryRangeBuilder::ProjectionOptions projectionOptions;
    projectionOptions.plane = options.plane;
    projectionOptions.side = options.side;
    projectionOptions.spacing = spacing;
    const auto estimate = GeometryRangeBuilder::estimateProjection(*bounds, projectionOptions);
    if (!estimate.fitsLimit()) {
        result.failure = GraphicsGeometryPreviewError::SampleLimit;
        error = QStringLiteral("The projection would exceed the %1 sample limit at this spacing; use a larger spacing.")
            .arg(GeometryRangeBuilder::ProjectionOptions::maximumSamples);
        return result;
    }
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    auto range = GeometryRangeBuilder::project(builder, geometry, projectionOptions, cancelled);
    if (cancelled && cancelled->load(std::memory_order_relaxed)) {
        result.failure = GraphicsGeometryPreviewError::Cancelled; error = "The projection was cancelled."; return result;
    }
    if (!range) {
        result.failure = GraphicsGeometryPreviewError::NoCoverage;
        error = "No projected cell is covered by the geometry (degenerate or empty projection)."; return result;
    }
    addGraphicsRange(builder, "range", std::move(range).value(), {});
    auto published = std::move(builder).publish();
    if (!published) {
        result.failure = GraphicsGeometryPreviewError::Conversion;
        error = "The owning range converter could not produce a preview.";
        return result;
    }
    noteGraphicsSaveScratchPreview(published.value());
    const GraphicsRangeHandle projected(published.value(), published.value().ranges().front());
    projection.width = projected->width;
    projection.height = projected->height;
    projection.validCells = validHeights(projected);
    result.preview = makeGraphicsRangePreview(projected, QRect(0, 0, projected->width, projected->height), options.maximumDimension);
    if (result.preview.image.isNull()) result.failure = GraphicsGeometryPreviewError::Conversion;
    return result;
}
}

GraphicsGeometryPreview makeGraphicsGeometryPreview(const GraphicsSurfaceHandle& mesh,
    const GraphicsGeometryPreviewOptions& options, const std::atomic_bool* cancelled) {
    return previewGeometry(mesh, options, cancelled);
}

GraphicsGeometryPreview makeGraphicsGeometryPreview(const GraphicsPointCloudHandle& cloud,
    const GraphicsGeometryPreviewOptions& options, const std::atomic_bool* cancelled) {
    return previewGeometry(cloud, options, cancelled);
}
