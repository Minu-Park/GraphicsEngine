#pragma once

/**
 * @file GraphicsFrame.h
 * @brief Qt-free authoritative payload for one GraphicsEngine presentation.
 */

#include "GraphicsImage.h"
#include "graphics/data/GraphicsData.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

enum class GraphicsImageRegistration : std::uint8_t
{
    Unspecified,
    Unregistered,
    RegisteredToRange,
    RangeRegisteredToImage
};

enum class GraphicsFrameComponent : std::uint8_t
{
    None = 0U,
    Image = 1U << 0U,
    Range = 1U << 1U,
    PointCloud = 1U << 2U,
    Surface = 1U << 3U,
    All = (1U << 0U) | (1U << 1U) | (1U << 2U) | (1U << 3U)
};

[[nodiscard]] constexpr GraphicsFrameComponent operator|(
    const GraphicsFrameComponent lhs,
    const GraphicsFrameComponent rhs) noexcept
{
    return static_cast<GraphicsFrameComponent>(
        static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

[[nodiscard]] constexpr bool hasGraphicsFrameComponent(
    const GraphicsFrameComponent value,
    const GraphicsFrameComponent component) noexcept
{
    return (static_cast<std::uint8_t>(value) & static_cast<std::uint8_t>(component)) != 0U;
}

/** Optional producer request used by third-party adapters before assembly. */
struct GraphicsFrameRequest
{
    GraphicsFrameComponent components = GraphicsFrameComponent::All;
    bool includeRangeAuxiliaryChannels = true;
    bool includePointCloudColors = true;
};

/** Metadata shared by all resources in a frame. */
struct GraphicsFrameMetadata
{
    std::string sourceName;
    std::string cohortId;
    std::string frameId;
    std::uint64_t frameIndex = 0;
    GraphicsImageRegistration colorRegistration = GraphicsImageRegistration::Unspecified;
};

/**
 * The complete payload accepted by GraphicsEngine.
 *
 * Explicit `pointCloud` and `surfaceMesh` values are producer-owned
 * components. Point clouds and surfaces derived from a RangeFrame are
 * renderer caches for the current revision; they are discarded with that
 * revision and are never written back into this frame. The RangeFrame
 * remains the source of truth for those derived views.
 */
struct GraphicsFrame
{
    std::optional<GraphicsImage> image;
    std::optional<RangeFrame> rangeFrame;
    std::optional<PointCloudData> pointCloud;
    std::optional<SurfaceMeshData> surfaceMesh;
    GraphicsFrameMetadata metadata;
    std::optional<InitialView3D> surfaceInitialView;
    std::optional<InitialView3D> pointCloudInitialView;

    [[nodiscard]] bool hasImage() const noexcept
    {
        return image.has_value() && image->isValid();
    }

    [[nodiscard]] bool hasRangeFrame() const noexcept
    {
        return rangeFrame.has_value() && rangeFrame->isValid();
    }

    [[nodiscard]] bool hasPointCloud() const noexcept
    {
        return pointCloud.has_value() && pointCloud->isValid();
    }

    [[nodiscard]] bool hasSurfaceMesh() const noexcept
    {
        return surfaceMesh.has_value() && surfaceMesh->isValid();
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        if (image.has_value() && !image->isValid())
        {
            return false;
        }
        if (rangeFrame.has_value() && !rangeFrame->isValid())
        {
            return false;
        }
        if (pointCloud.has_value() && !pointCloud->isValid())
        {
            return false;
        }
        if (surfaceMesh.has_value() && !surfaceMesh->isValid())
        {
            return false;
        }
        return hasImage() || hasRangeFrame() || hasPointCloud() || hasSurfaceMesh();
    }

    GraphicsFrame& setImage(GraphicsImage value)
    {
        image = std::move(value);
        return *this;
    }

    GraphicsFrame& setRange(RangeFrame value)
    {
        rangeFrame = std::move(value);
        return *this;
    }

    GraphicsFrame& setPointCloud(PointCloudData value)
    {
        pointCloud = std::move(value);
        return *this;
    }

    GraphicsFrame& setSurface(SurfaceMeshData value)
    {
        surfaceMesh = std::move(value);
        return *this;
    }

    GraphicsFrame& setMetadata(GraphicsFrameMetadata value)
    {
        metadata = std::move(value);
        return *this;
    }
};
