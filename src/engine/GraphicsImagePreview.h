#pragma once

#include "data/GraphicsImageReader.h"
#include "GraphicsEngineExport.h"
#include <GraphicsEngine/GraphicsFrame.h>
#include "data/GraphicsResourceHandle.h"
#include "engine/range/GeometryRangeBuilder.h"
#include <QImage>
#include <QRect>
#include <QString>
#include <array>
#include <atomic>
#include <optional>

struct RangeFrame;

/** @brief Holds a bounded visual preview and its exact source-pixel crop. */
struct GraphicsImagePreview {
    QImage image;
    QRect sourceRect;
    QString error;
    /** Whole-source Rainbow range of a Range preview; absent for images and when no cell is valid. */
    std::optional<double> zMin;
    std::optional<double> zMax;
    /** Unit of zMin/zMax: Millimeter for any known source unit (the converter maps physical Z in mm), Unspecified for unitless data. */
    GraphicsLengthUnit zUnit = GraphicsLengthUnit::Unspecified;
    /** RGB bytes painted for invalid Range cells (Range previews only). */
    std::array<int, 3> invalidColor{0, 0, 0};
};

/** @brief Previews the stored codes of 8-bit and 16-bit numbers and of 8-bit RGB with or without alpha.
 * How the image stores them does not matter. A sample that did not arrive has no code and is zero in the preview.
 * @note Bounds use source pixels. Zero maximumDimension preserves native dimensions;
 *       1..2048 explicitly requests downscaling. Crop conversion
 *       is limited to 64 MiB at four bytes per pixel. No automatic contrast or source mutation.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImageReader& image,
    const QRect& sourceRect, int maximumDimension = 0);

/** @brief Colors native Z with the whole-source automatic Rainbow range.
 * @note Fills zMin/zMax/zUnit from the resolved range only when at least one cell is valid, so the
 * empty-frame display fallback is never reported as data. Low Z is blue, high Z is red. Uses the same crop bound as image previews. Explicit downscaling
 * samples the nearest source cell, including its original validity.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsRangePreview(const GraphicsRangeHandle& range,
    const QRect& sourceRect, int maximumDimension = 0);

/** @brief Options for an orthographic height-map preview of retained geometry. */
struct GraphicsGeometryPreviewOptions {
    /** Largest automatic projected grid side, in cells. */
    static constexpr int automaticMaximumCells = 1024;
    GeometryRangeBuilder::Plane plane = GeometryRangeBuilder::Plane::XY;
    GeometryRangeBuilder::Side side = GeometryRangeBuilder::Side::Positive;
    /** Cell pitch in source units; absent chooses the automatic pitch. */
    std::optional<double> spacing;
    /** Same bound as makeGraphicsRangePreview; 0 keeps the projected grid size. */
    int maximumDimension = 0;
};

/** @brief Facts of the projection that produced a geometry preview. */
struct GraphicsGeometryProjection {
    GeometryRangeBuilder::Plane plane = GeometryRangeBuilder::Plane::XY;
    GeometryRangeBuilder::Side side = GeometryRangeBuilder::Side::Positive;
    double spacing = 0.0;
    int width = 0;
    int height = 0;
    /** Geometry bounds on the X, Y, Z axes. */
    std::array<double, 3> low{};
    std::array<double, 3> high{};
    GraphicsLengthUnit unit = GraphicsLengthUnit::Unspecified;
    /** Projected cells that received a surface or point. */
    quint64 validCells = 0;
};

/** @brief Why a geometry preview failed; `None` when it succeeded. */
enum class GraphicsGeometryPreviewError {
    None,
    InvalidArgument, ///< Spacing or preview dimension out of range.
    EmptyGeometry,   ///< No points or triangles, or inconsistent arrays.
    NonFinite,       ///< A coordinate is not finite.
    SampleLimit,     ///< The projection at this spacing would exceed the sample limit; a larger spacing fits.
    Cancelled,       ///< The caller's cancellation flag was set.
    NoCoverage,      ///< No projected cell is covered (degenerate or empty projection).
    Conversion,      ///< The owning range converter produced no image.
};

/** @brief PNG-ready preview plus the projection it came from. */
struct GraphicsGeometryPreview {
    GraphicsImagePreview preview;
    GraphicsGeometryProjection projection;
    /** Failure kind for callers that map it to their own codes; `preview.error` holds the text. */
    GraphicsGeometryPreviewError failure = GraphicsGeometryPreviewError::None;
};

/** @brief Projects retained geometry orthographically and renders it as a Rainbow height map.
 * @note Absent spacing chooses longest-side/1023 (nudged upward only by rounding) so the longest projected side is at most 1024 cells
 * (a degenerate extent uses 1). Projection keeps GeometryRangeBuilder's 2,000,000-sample limit and its
 * nearest-depth point / first-hit triangle rules; empty cells are invalid and hidden or back faces do not
 * appear. Input is only read, so it is safe on a retained immutable snapshot. Failures set preview.error.
 */
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsGeometryPreview makeGraphicsGeometryPreview(
    const GraphicsSurfaceHandle& mesh, const GraphicsGeometryPreviewOptions& options,
    const std::atomic_bool* cancelled = nullptr);
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsGeometryPreview makeGraphicsGeometryPreview(
    const GraphicsPointCloudHandle& cloud, const GraphicsGeometryPreviewOptions& options,
    const std::atomic_bool* cancelled = nullptr);
