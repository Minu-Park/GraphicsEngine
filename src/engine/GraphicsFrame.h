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
    // Runtime provenance set by file loaders. The scene codec preserves source metadata independently.
    bool loadedFromFile = false;
    /** Original component of a single-kind file import, before optional derived resources. */
    GraphicsFrameComponent primaryFileComponent = GraphicsFrameComponent::None;
};

/** Stable, sensor-neutral identity and relationship metadata for one frame resource. */
struct GraphicsResourceDescriptor
{
    std::string id;
    std::string displayName;
    std::string groupId;
    std::string registeredResourceId;
    GraphicsImageRegistration registration = GraphicsImageRegistration::Unspecified;
    // Direct 3D resource only: exact original XY grid, not a projected range.
    std::string sourceGridResourceId;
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
        return validationFailure().code == ValidationError::None;
    }

    /** @brief Formats diagnostics only after the allocation-free rule evaluation rejects a frame. */
    [[nodiscard]] std::string validationFailureReason() const
    {
        const auto failure = validationFailure();
        if (failure.code == ValidationError::None) return {};
        const char* message = "";
        switch (failure.code)
        {
        case ValidationError::None: break;
        case ValidationError::EmptyId: message = " has an empty id"; break;
        case ValidationError::InvalidPayload: message = " has an invalid payload"; break;
        case ValidationError::DuplicateId: message = "duplicate resource id="; break;
        case ValidationError::EmptyFrame: message = "frame has no resources"; break;
        case ValidationError::UnsupportedRegistration: message = "unsupported registration on resource="; break;
        case ValidationError::UnknownRegistration: message = "unknown registration"; break;
        case ValidationError::UnexpectedTarget: message = "target without registration"; break;
        case ValidationError::MissingTarget: message = "registration target missing"; break;
        case ValidationError::RangeTargetNotFound: message = "range registration target not found="; break;
        case ValidationError::InvalidSourceGrid: message = " has an invalid source grid relationship"; break;
        }
        const std::string id = failure.descriptor ? failure.descriptor->id : std::string();
        if (failure.kind)
            return std::string(failure.kind) + " resource" + (id.empty() ? "" : "=" + id)
                + message;
        if (failure.imageRegistration)
            return "image resource=" + id + ": " + message
                + (failure.includeTarget ? failure.descriptor->registeredResourceId : "");
        return std::string(message) + id;
    }

private:
    enum class ValidationError : std::uint8_t
    {
        None, EmptyId, InvalidPayload, DuplicateId, EmptyFrame, UnsupportedRegistration,
        UnknownRegistration, UnexpectedTarget, MissingTarget, RangeTargetNotFound,
        InvalidSourceGrid
    };
    struct ValidationFailure
    {
        ValidationError code = ValidationError::None;
        const GraphicsResourceDescriptor* descriptor = nullptr;
        const char* kind = nullptr;
        bool imageRegistration = false;
        bool includeTarget = false;
    };

    /** Resource counts are normally small; compare borrowed IDs without allocating or copying strings. */
    [[nodiscard]] ValidationFailure validationFailure() const
    {
        const auto duplicateBefore = [this](const GraphicsResourceDescriptor& descriptor) {
            bool found = false;
            const auto scan = [&](const auto& resources) {
                for (const auto& resource : resources) {
                    if (&resource.descriptor == &descriptor) return true;
                    if (resource.descriptor.id == descriptor.id) { found = true; return true; }
                }
                return false;
            };
            if (!scan(images) && !scan(ranges) && !scan(pointClouds)) scan(surfaces);
            return found;
        };
        const auto inspect = [&](const auto& resources, const char* kind) -> ValidationFailure {
            for (const auto& resource : resources) {
                const auto& descriptor = resource.descriptor;
                if (descriptor.id.empty()) return {ValidationError::EmptyId, &descriptor, kind};
                if (!resource.isValid()) return {ValidationError::InvalidPayload, &descriptor, kind};
                if (duplicateBefore(descriptor)) return {ValidationError::DuplicateId, &descriptor};
            }
            return {};
        };
        // Short circuit in resource order so invalid later resources cannot change the first diagnostic.
        auto failure = inspect(images, "image"); if (failure.code != ValidationError::None) return failure;
        failure = inspect(ranges, "range"); if (failure.code != ValidationError::None) return failure;
        failure = inspect(pointClouds, "point-cloud"); if (failure.code != ValidationError::None) return failure;
        failure = inspect(surfaces, "surface"); if (failure.code != ValidationError::None) return failure;
        if (images.empty() && ranges.empty() && pointClouds.empty() && surfaces.empty())
            return {ValidationError::EmptyFrame};
        const auto unsupported = [](const auto& resources) -> ValidationFailure {
            for (const auto& resource : resources)
                if (!resource.descriptor.registeredResourceId.empty()
                    || resource.descriptor.registration != GraphicsImageRegistration::Unspecified)
                    return {ValidationError::UnsupportedRegistration, &resource.descriptor};
            return {};
        };
        failure = unsupported(ranges); if (failure.code != ValidationError::None) return failure;
        failure = unsupported(pointClouds); if (failure.code != ValidationError::None) return failure;
        failure = unsupported(surfaces); if (failure.code != ValidationError::None) return failure;
        const auto noGridReference = [](const auto& resources) -> ValidationFailure {
            for (const auto& resource : resources)
                if (!resource.descriptor.sourceGridResourceId.empty())
                    return {ValidationError::InvalidSourceGrid, &resource.descriptor};
            return {};
        };
        failure = noGridReference(images); if (failure.code != ValidationError::None) return failure;
        failure = noGridReference(ranges); if (failure.code != ValidationError::None) return failure;
        const auto inspectGridReference = [this](const auto& resources) -> ValidationFailure {
            for (const auto& resource : resources) {
                const auto& descriptor = resource.descriptor;
                if (descriptor.sourceGridResourceId.empty()) continue;
                const auto target = std::find_if(ranges.begin(), ranges.end(), [&](const auto& range) {
                    return range.descriptor.id == descriptor.sourceGridResourceId;
                });
                if (target == ranges.end() || descriptor.groupId.empty()
                    || target->descriptor.groupId != descriptor.groupId)
                    return {ValidationError::InvalidSourceGrid, &descriptor};
            }
            return {};
        };
        failure = inspectGridReference(pointClouds); if (failure.code != ValidationError::None) return failure;
        failure = inspectGridReference(surfaces); if (failure.code != ValidationError::None) return failure;
        for (const auto& image : images) {
            const auto& descriptor = image.descriptor;
            if (static_cast<std::uint8_t>(descriptor.registration)
                > static_cast<std::uint8_t>(GraphicsImageRegistration::RangeRegisteredToImage))
                return {ValidationError::UnknownRegistration, &descriptor, nullptr, true};
            const bool registered = descriptor.registration == GraphicsImageRegistration::RegisteredToRange
                || descriptor.registration == GraphicsImageRegistration::RangeRegisteredToImage;
            if (!registered && !descriptor.registeredResourceId.empty())
                return {ValidationError::UnexpectedTarget, &descriptor, nullptr, true};
            if (registered && descriptor.registeredResourceId.empty())
                return {ValidationError::MissingTarget, &descriptor, nullptr, true};
            if (registered && std::none_of(ranges.begin(), ranges.end(), [&](const auto& range) {
                    return range.descriptor.id == descriptor.registeredResourceId;
                })) return {ValidationError::RangeTargetNotFound, &descriptor, nullptr, true, true};
        }
        return {};
    }

public:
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
