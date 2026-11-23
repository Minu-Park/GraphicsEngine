#pragma once
#include "GraphicsEngineExport.h"
#include "engine/GraphicsImage.h"
#include "engine/range/GeometryRangeBuilder.h"
#include "graphics/data/GraphicsData.h"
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

/** @brief Previews common unpacked images through the owning native conversion path.
 * @note Bounds use source pixels. Zero maximumDimension preserves native dimensions;
 *       1..2048 explicitly requests downscaling. Crop conversion
 *       is limited to 64 MiB at four bytes per pixel. No automatic contrast or source mutation.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsImagePreview(const GraphicsImage& image,
    const QRect& sourceRect, int maximumDimension = 0);

/** @brief Colors native Z with the whole-source automatic Rainbow range.
 * @note Fills zMin/zMax/zUnit from the resolved range only when at least one cell is valid, so the
 * empty-frame display fallback is never reported as data. Low Z is blue, high Z is red. Uses the same crop bound as image previews. Explicit downscaling
 * samples the nearest source cell, including its original validity.
 */
[[nodiscard]] GraphicsImagePreview makeGraphicsRangePreview(const RangeFrame& range,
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

/** @brief PNG-ready preview plus the projection it came from. */
struct GraphicsGeometryPreview {
    GraphicsImagePreview preview;
    GraphicsGeometryProjection projection;
};

/** @brief Projects retained geometry orthographically and renders it as a Rainbow height map.
 * @note Absent spacing chooses longest-side/1023 (nudged upward only by rounding) so the longest projected side is at most 1024 cells
 * (a degenerate extent uses 1). Projection keeps GeometryRangeBuilder's 2,000,000-sample limit and its
 * nearest-depth point / first-hit triangle rules; empty cells are invalid and hidden or back faces do not
 * appear. Input is only read, so it is safe on a retained immutable snapshot. Failures set preview.error.
 */
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsGeometryPreview makeGraphicsGeometryPreview(
    const SurfaceMeshData& mesh, const GraphicsGeometryPreviewOptions& options,
    const std::atomic_bool* cancelled = nullptr);
[[nodiscard]] GRAPHICSENGINE_EXPORT GraphicsGeometryPreview makeGraphicsGeometryPreview(
    const PointCloudData& cloud, const GraphicsGeometryPreviewOptions& options,
    const std::atomic_bool* cancelled = nullptr);
