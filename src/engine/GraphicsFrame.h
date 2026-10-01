#pragma once

/**
 * @file GraphicsFrame.h
 * @brief Qt-free authoritative payload for one GraphicsEngine presentation.
 */

#include "GraphicsImage.h"
#include "graphics/data/GraphicsData.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
};

/** Stable, sensor-neutral identity and relationship metadata for one frame resource. */
struct GraphicsResourceDescriptor
{
    std::string id;
    std::string displayName;
    std::string groupId;
    std::string registeredResourceId;
    GraphicsImageRegistration registration = GraphicsImageRegistration::Unspecified;
};

/** One independently selectable resource owned by a GraphicsFrame revision. */
template <typename Payload>
struct GraphicsResource
{
    GraphicsResourceDescriptor descriptor;
    Payload payload;
    std::optional<InitialView3D> initialView;

    [[nodiscard]] bool isValid() const
    {
        return !descriptor.id.empty() && payload.isValid();
    }
};

using GraphicsImageResource = GraphicsResource<GraphicsImage>;
using GraphicsRangeResource = GraphicsResource<RangeFrame>;
using GraphicsPointCloudResource = GraphicsResource<PointCloudData>;
using GraphicsSurfaceResource = GraphicsResource<SurfaceMeshData>;

/**
 * The complete payload accepted by GraphicsEngine.
 *
 * Explicit point-cloud and surface resources are producer-owned
 * components. Point clouds and surfaces derived from a RangeFrame are
 * renderer caches for the current revision; they are discarded with that
 * revision and are never written back into this frame. The RangeFrame
 * remains the source of truth for those derived views.
 */
struct GraphicsFrame
{
    std::vector<GraphicsImageResource> images;
    std::vector<GraphicsRangeResource> ranges;
    std::vector<GraphicsPointCloudResource> pointClouds;
    std::vector<GraphicsSurfaceResource> surfaces;
    GraphicsFrameMetadata metadata;

    [[nodiscard]] bool hasImage() const noexcept
    {
        return !images.empty();
    }

    [[nodiscard]] bool hasRangeFrame() const noexcept
    {
        return !ranges.empty();
    }

    [[nodiscard]] bool hasPointCloud() const noexcept
    {
        return !pointClouds.empty();
    }

    [[nodiscard]] bool hasSurfaceMesh() const noexcept
    {
        return !surfaces.empty();
    }

    [[nodiscard]] const GraphicsImageResource* firstImage() const noexcept
    {
        return images.empty() ? nullptr : &images.front();
    }

    [[nodiscard]] const GraphicsRangeResource* firstRange() const noexcept
    {
        return ranges.empty() ? nullptr : &ranges.front();
    }

    [[nodiscard]] const GraphicsPointCloudResource* firstPointCloud() const noexcept
    {
        return pointClouds.empty() ? nullptr : &pointClouds.front();
    }

    [[nodiscard]] const GraphicsSurfaceResource* firstSurface() const noexcept
    {
        return surfaces.empty() ? nullptr : &surfaces.front();
    }

    [[nodiscard]] bool isValid() const
    {
        std::vector<std::string> ids;
        ids.reserve(images.size() + ranges.size() + pointClouds.size() + surfaces.size());
        const auto collect = [&ids](const auto& resources)
        {
            for (const auto& resource : resources)
            {
                if (!resource.isValid()
                    || std::find(ids.begin(), ids.end(), resource.descriptor.id) != ids.end())
                {
                    return false;
                }
                ids.push_back(resource.descriptor.id);
            }
            return true;
        };
        if (!collect(images) || !collect(ranges) || !collect(pointClouds) || !collect(surfaces)
            || ids.empty())
        {
            return false;
        }
        const auto hasUnsupportedRegistration = [](const auto& resources)
        {
            return std::any_of(resources.begin(), resources.end(), [](const auto& resource)
            {
                return !resource.descriptor.registeredResourceId.empty()
                    || resource.descriptor.registration != GraphicsImageRegistration::Unspecified;
            });
        };
        if (hasUnsupportedRegistration(ranges)
            || hasUnsupportedRegistration(pointClouds)
            || hasUnsupportedRegistration(surfaces))
        {
            return false;
        }
        for (const auto& image : images)
        {
            const auto& descriptor = image.descriptor;
            if (static_cast<std::uint8_t>(descriptor.registration)
                > static_cast<std::uint8_t>(GraphicsImageRegistration::RangeRegisteredToImage))
            {
                return false;
            }
            const bool declaresRegistration = descriptor.registration
                    == GraphicsImageRegistration::RegisteredToRange
                || descriptor.registration == GraphicsImageRegistration::RangeRegisteredToImage;
            if (!declaresRegistration)
            {
                if (!descriptor.registeredResourceId.empty())
                {
                    return false;
                }
                continue;
            }
            if (descriptor.registeredResourceId.empty())
            {
                return false;
            }
            const auto target = std::find_if(
                ranges.begin(), ranges.end(), [&descriptor](const GraphicsRangeResource& range)
                {
                    return range.descriptor.id == descriptor.registeredResourceId;
                });
            if (target == ranges.end())
            {
                return false;
            }
        }
        return true;
    }

    /** @brief Describes a rejected frame without logging from this Qt-free value contract. */
    [[nodiscard]] std::string validationFailureReason() const
    {
        std::vector<std::string> ids;
        const auto inspect = [&ids](const auto& resources, const char* kind) -> std::string {
            for (const auto& resource : resources) {
                const auto& id = resource.descriptor.id;
                if (id.empty()) return std::string(kind) + " resource has an empty id";
                if (!resource.isValid()) return std::string(kind) + " resource=" + id + " has an invalid payload";
                if (std::find(ids.begin(), ids.end(), id) != ids.end()) return "duplicate resource id=" + id;
                ids.push_back(id);
            }
            return {};
        };
        for (const auto& reason : {inspect(images, "image"), inspect(ranges, "range"),
                                  inspect(pointClouds, "point-cloud"), inspect(surfaces, "surface")})
            if (!reason.empty()) return reason;
        if (ids.empty()) return "frame has no resources";
        const auto unsupported = [](const auto& resources) -> std::string {
            for (const auto& resource : resources)
                if (!resource.descriptor.registeredResourceId.empty()
                    || resource.descriptor.registration != GraphicsImageRegistration::Unspecified)
                    return "unsupported registration on resource=" + resource.descriptor.id;
            return {};
        };
        for (const auto& reason : {unsupported(ranges), unsupported(pointClouds), unsupported(surfaces)})
            if (!reason.empty()) return reason;
        for (const auto& image : images) {
            const auto& descriptor = image.descriptor;
            const auto prefix = "image resource=" + descriptor.id + ": ";
            if (static_cast<std::uint8_t>(descriptor.registration)
                > static_cast<std::uint8_t>(GraphicsImageRegistration::RangeRegisteredToImage))
                return prefix + "unknown registration";
            const bool registered = descriptor.registration == GraphicsImageRegistration::RegisteredToRange
                || descriptor.registration == GraphicsImageRegistration::RangeRegisteredToImage;
            if (!registered && !descriptor.registeredResourceId.empty()) return prefix + "target without registration";
            if (registered && descriptor.registeredResourceId.empty()) return prefix + "registration target missing";
            if (registered && std::none_of(ranges.begin(), ranges.end(), [&](const auto& range) {
                    return range.descriptor.id == descriptor.registeredResourceId;
                })) return prefix + "range registration target not found=" + descriptor.registeredResourceId;
        }
        return {};
    }

    GraphicsFrame& addImage(std::string id, GraphicsImage value,
                            std::string displayName = {}, std::string groupId = {})
    {
        images.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                           GraphicsImageRegistration::Unspecified}, std::move(value), {}});
        return *this;
    }

    GraphicsFrame& addRange(std::string id, RangeFrame value,
                            std::string displayName = {}, std::string groupId = {})
    {
        ranges.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                           GraphicsImageRegistration::Unspecified}, std::move(value), {}});
        return *this;
    }

    GraphicsFrame& addPointCloud(std::string id, PointCloudData value,
                                 std::string displayName = {}, std::string groupId = {},
                                 std::optional<InitialView3D> initialView = {})
    {
        pointClouds.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                                GraphicsImageRegistration::Unspecified},
                               std::move(value), std::move(initialView)});
        return *this;
    }

    GraphicsFrame& addSurface(std::string id, SurfaceMeshData value,
                              std::string displayName = {}, std::string groupId = {},
                              std::optional<InitialView3D> initialView = {})
    {
        surfaces.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                             GraphicsImageRegistration::Unspecified},
                            std::move(value), std::move(initialView)});
        return *this;
    }

    GraphicsFrame& setMetadata(GraphicsFrameMetadata value)
    {
        metadata = std::move(value);
        return *this;
    }
};
