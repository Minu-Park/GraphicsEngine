#pragma once

#include <array>
#include <algorithm>
#include <cmath>
#include <limits>

/** @brief Copies a populated 2D viewport in logical source pixels; no image storage is retained. */
struct Graphics2DViewportState
{
    /** Inclusive manual zoom limits shared by presentation and consumer commands. */
    static constexpr double kMinimumZoomPercent = 5.0;
    static constexpr double kMaximumZoomPercent = 102400.0;
    /** Finite logical-pixel envelope accepted by coordinate mapping commands. */
    static constexpr double kMaximumMappingCoordinate = 1.0e12;

    bool fit = false;
    double zoomPercent = 0;
    int x = 0, y = 0, width = 0, height = 0;
    int sourceWidth = 0, sourceHeight = 0;
    double centerX = 0, centerY = 0;
    int viewportWidth = 0, viewportHeight = 0;
    double devicePixelRatio = 1;
    bool transformValid = false;
    /** Row-major homogeneous transforms; viewport coordinates are logical Qt pixels. */
    std::array<double, 9> sourceToViewport{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<double, 9> viewportToSource{1, 0, 0, 0, 1, 0, 0, 0, 1};
};

/** @brief Copies the active render camera in rendered-scene coordinates, independently of source geometry. */
struct GraphicsCameraState
{
    /** Inclusive adjustment limits shared by camera commands and consumer schemas. */
    static constexpr double kMaximumRotationDegrees = 360.0;
    static constexpr double kMinimumDollyFactor = 0.01;
    static constexpr double kMaximumDollyFactor = 100.0;
    /** Largest coordinate a Viewer gives the camera it forms from a view hint. */
    static constexpr double kMaximumHintedCoordinate = 1.0e15;

    std::array<double, 3> position{}, focalPoint{}, viewUp{};
    std::array<double, 2> clippingRange{}, windowCenter{};
    std::array<double, 3> viewShear{};
    double viewAngle = 30, parallelScale = 1;
    bool parallelProjection = false, useHorizontalViewAngle = false;
};

/**
 * @brief Eye distance for a view hint: @p fittedDistance times @p scale.
 *
 * Keeps the fitted distance when the scaled one is not a number, overflows, or together with
 * @p reach (the largest coordinate it is added to) exceeds kMaximumHintedCoordinate.
 */
[[nodiscard]] inline double graphicsHintedCameraDistance(
    double fittedDistance, double scale, double reach) noexcept
{
    const double distance = fittedDistance * scale;
    return distance + reach <= GraphicsCameraState::kMaximumHintedCoordinate ? distance : fittedDistance;
}

/** @brief Validates a manual zoom request; widget interaction may clamp to the same limits. */
[[nodiscard]] inline bool graphics2DZoomIsValid(double percent) noexcept
{
    return std::isfinite(percent) && percent >= Graphics2DViewportState::kMinimumZoomPercent
        && percent <= Graphics2DViewportState::kMaximumZoomPercent;
}

/** @brief Validates source/viewport mapping coordinates independently of the current transform. */
[[nodiscard]] inline bool graphics2DMappingPointIsValid(double x, double y) noexcept
{
    return std::isfinite(x) && std::isfinite(y)
        && std::abs(x) <= Graphics2DViewportState::kMaximumMappingCoordinate
        && std::abs(y) <= Graphics2DViewportState::kMaximumMappingCoordinate;
}

/** @brief Validates finite azimuth/elevation command inputs before camera mutation. */
[[nodiscard]] inline bool graphicsCameraRotationIsValid(double azimuth, double elevation) noexcept
{
    return std::isfinite(azimuth) && std::isfinite(elevation)
        && std::abs(azimuth) <= GraphicsCameraState::kMaximumRotationDegrees
        && std::abs(elevation) <= GraphicsCameraState::kMaximumRotationDegrees;
}

/** @brief Validates the finite dolly input independently of the current camera geometry. */
[[nodiscard]] inline bool graphicsCameraDollyFactorIsValid(double factor) noexcept
{
    return std::isfinite(factor) && factor >= GraphicsCameraState::kMinimumDollyFactor
        && factor <= GraphicsCameraState::kMaximumDollyFactor;
}

/** @brief Checks finite camera values and a stable nondegenerate view within a cube-safe numeric envelope. */
[[nodiscard]] inline bool graphicsCameraStateIsValid(const GraphicsCameraState& state) noexcept
{
    constexpr double limit = 1e100;
    const auto bounded = [](const auto& values) {
        return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value) && std::abs(value) <= 1e100; });
    };
    if (!bounded(state.position) || !bounded(state.focalPoint) || !bounded(state.viewUp) || !bounded(state.clippingRange)
        || !bounded(state.windowCenter) || !bounded(state.viewShear) || !std::isfinite(state.viewAngle)
        || state.viewAngle < 0.01 || state.viewAngle > 179.99 || !std::isfinite(state.parallelScale)
        || state.parallelScale < 1e-100 || state.parallelScale > limit
        || state.clippingRange[0] < 1e-100 || state.clippingRange[0] >= state.clippingRange[1]
        || state.clippingRange[1] - state.clippingRange[0] <= state.clippingRange[1] * std::numeric_limits<double>::epsilon() * 64) return false;
    std::array<double, 3> direction{};
    double coordinateScale = 0;
    for (int i = 0; i < 3; ++i) {
        direction[i] = state.position[i] - state.focalPoint[i];
        coordinateScale = std::max({coordinateScale, std::abs(state.position[i]), std::abs(state.focalPoint[i])});
    }
    const double distance = std::hypot(direction[0], direction[1], direction[2]);
    const double upLength = std::hypot(state.viewUp[0], state.viewUp[1], state.viewUp[2]);
    if (!std::isfinite(distance) || distance > limit || distance < 1e-100
        || distance <= coordinateScale * std::numeric_limits<double>::epsilon() * 64 || upLength < 1e-100 || upLength > limit) return false;
    for (auto& value : direction) value /= distance;
    std::array<double, 3> up{}; for (int i = 0; i < 3; ++i) up[i] = state.viewUp[i] / upLength;
    const double crossLength = std::hypot(direction[1] * up[2] - direction[2] * up[1],
        direction[2] * up[0] - direction[0] * up[2], direction[0] * up[1] - direction[1] * up[0]);
    return crossLength > 1e-8;
}

/** @brief Rejects dolly results that would overflow or lose position/focal-point separation before mutation. */
[[nodiscard]] inline bool graphicsCameraDollyIsValid(const GraphicsCameraState& state, double factor) noexcept
{
    if (!graphicsCameraDollyFactorIsValid(factor) || !graphicsCameraStateIsValid(state)) return false;
    auto candidate = state;
    double distanceSquared = 0, focalScale = 0;
    for (int i = 0; i < 3; ++i) {
        const double delta = state.position[i] - state.focalPoint[i];
        distanceSquared += delta * delta;
        focalScale = std::max(focalScale, std::abs(state.focalPoint[i]));
    }
    if (focalScale + std::sqrt(distanceSquared) / (state.parallelProjection ? 1 : factor) > 1e100) return false;
    if (state.parallelProjection) candidate.parallelScale /= factor;
    else for (int i = 0; i < 3; ++i) candidate.position[i] = state.focalPoint[i] + (state.position[i] - state.focalPoint[i]) / factor;
    return graphicsCameraStateIsValid(candidate);
}
