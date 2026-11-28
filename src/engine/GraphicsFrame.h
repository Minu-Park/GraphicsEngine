#pragma once

/**
 * @file GraphicsFrame.h
 * @brief Qt-free authoritative payload for one GraphicsEngine presentation.
 */

#include "engine/GraphicsImage.h"
#include "graphics/data/GraphicsData.h"

#include <algorithm>
#include <cstdint>
#include <memory>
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

class GraphicsFrameBuilder;

/**
 * Editable resource and metadata staging struct for building a GraphicsFrame.
 *
 * Explicit point-cloud and surface resources are producer-owned
 * components. Point clouds and surfaces derived from a RangeFrame are
 * renderer caches for the current revision; they are discarded with that
 * revision and are never written back into this frame. The RangeFrame
 * remains the source of truth for those derived views.
 */
struct GraphicsFrameContent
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
    GraphicsFrameContent& addImage(std::string id, GraphicsImage value,
                                   std::string displayName = {}, std::string groupId = {})
    {
        images.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                           GraphicsImageRegistration::Unspecified}, std::move(value), {}});
        return *this;
    }

    GraphicsFrameContent& addRange(std::string id, RangeFrame value,
                                   std::string displayName = {}, std::string groupId = {})
    {
        ranges.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                           GraphicsImageRegistration::Unspecified}, std::move(value), {}});
        return *this;
    }

    GraphicsFrameContent& addPointCloud(std::string id, PointCloudData value,
                                        std::string displayName = {}, std::string groupId = {},
                                        std::optional<InitialView3D> initialView = {})
    {
        pointClouds.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                                GraphicsImageRegistration::Unspecified},
                               std::move(value), std::move(initialView)});
        return *this;
    }

    GraphicsFrameContent& addSurface(std::string id, SurfaceMeshData value,
                                     std::string displayName = {}, std::string groupId = {},
                                     std::optional<InitialView3D> initialView = {})
    {
        surfaces.push_back({{std::move(id), std::move(displayName), std::move(groupId), {},
                             GraphicsImageRegistration::Unspecified},
                            std::move(value), std::move(initialView)});
        return *this;
    }

    GraphicsFrameContent& setMetadata(GraphicsFrameMetadata value)
    {
        metadata = std::move(value);
        return *this;
    }

    /** Drops every resource, span reference, and metadata value so the content can be reused. */
    void reset() noexcept
    {
        images.clear();
        ranges.clear();
        pointClouds.clear();
        surfaces.clear();
        metadata.sourceName.clear();
        metadata.cohortId.clear();
        metadata.frameId.clear();
        metadata.frameIndex = 0U;
        metadata.loadedFromFile = false;
        metadata.primaryFileComponent = GraphicsFrameComponent::None;
    }
};

/**
 * @brief Immutable published handle for a complete GraphicsEngine frame.
 *
 * Copying a GraphicsFrame shares the underlying published GraphicsFrameContent
 * without copying descriptors or sample spans. An empty (default-constructed)
 * handle is not valid and reads as having no resources.
 */
class GraphicsFrame final
{
public:
    GraphicsFrame() noexcept = default;

    [[nodiscard]] const std::vector<GraphicsImageResource>& images() const noexcept
    {
        static const std::vector<GraphicsImageResource> empty;
        return m_content ? m_content->images : empty;
    }

    [[nodiscard]] const std::vector<GraphicsRangeResource>& ranges() const noexcept
    {
        static const std::vector<GraphicsRangeResource> empty;
        return m_content ? m_content->ranges : empty;
    }

    [[nodiscard]] const std::vector<GraphicsPointCloudResource>& pointClouds() const noexcept
    {
        static const std::vector<GraphicsPointCloudResource> empty;
        return m_content ? m_content->pointClouds : empty;
    }

    [[nodiscard]] const std::vector<GraphicsSurfaceResource>& surfaces() const noexcept
    {
        static const std::vector<GraphicsSurfaceResource> empty;
        return m_content ? m_content->surfaces : empty;
    }

    [[nodiscard]] const GraphicsFrameMetadata& metadata() const noexcept
    {
        static const GraphicsFrameMetadata empty;
        return m_content ? m_content->metadata : empty;
    }

    [[nodiscard]] bool hasImage() const noexcept
    {
        return m_content && m_content->hasImage();
    }

    [[nodiscard]] bool hasRangeFrame() const noexcept
    {
        return m_content && m_content->hasRangeFrame();
    }

    [[nodiscard]] bool hasPointCloud() const noexcept
    {
        return m_content && m_content->hasPointCloud();
    }

    [[nodiscard]] bool hasSurfaceMesh() const noexcept
    {
        return m_content && m_content->hasSurfaceMesh();
    }

    [[nodiscard]] const GraphicsImageResource* firstImage() const noexcept
    {
        return m_content ? m_content->firstImage() : nullptr;
    }

    [[nodiscard]] const GraphicsRangeResource* firstRange() const noexcept
    {
        return m_content ? m_content->firstRange() : nullptr;
    }

    [[nodiscard]] const GraphicsPointCloudResource* firstPointCloud() const noexcept
    {
        return m_content ? m_content->firstPointCloud() : nullptr;
    }

    [[nodiscard]] const GraphicsSurfaceResource* firstSurface() const noexcept
    {
        return m_content ? m_content->firstSurface() : nullptr;
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return m_content && m_content->isValid();
    }

    [[nodiscard]] std::string validationFailureReason() const
    {
        if (!m_content) return "frame has no resources";
        return m_content->validationFailureReason();
    }

private:
    friend class GraphicsFrameBuilder;

    explicit GraphicsFrame(std::shared_ptr<const GraphicsFrameContent> content) noexcept
        : m_content(std::move(content))
    {
    }

    std::shared_ptr<const GraphicsFrameContent> m_content;
};

namespace graphics_frame_detail
{
template <typename T, typename Visitor>
void visitSpan(const GraphicsSpan<T>& span, Visitor& visit) noexcept
{
    visit(span, alignof(T), span.byteOffset());
}

template <typename Visitor>
void forEachSpan(const RangeFrame& range, Visitor& visit) noexcept
{
    visitSpan(range.zValues, visit);
    visitSpan(range.xValues, visit);
    visitSpan(range.yValues, visit);
    visitSpan(range.validMask, visit);
    visitSpan(range.intensityValidMask, visit);
    visitSpan(range.confidenceValidMask, visit);
    visitSpan(range.intensity, visit);
    visitSpan(range.confidence, visit);
    visitSpan(range.rangeRaw, visit);
    visitSpan(range.intensityRaw, visit);
    visitSpan(range.confidenceRaw, visit);
    visitSpan(range.rgb, visit);
}

template <typename Visitor>
void forEachSpan(const PointCloudData& cloud, Visitor& visit) noexcept
{
    visitSpan(cloud.xyz, visit);
    visitSpan(cloud.rgb, visit);
    for (const ScalarField& field : cloud.scalarFields)
    {
        visitSpan(field.values, visit);
    }
}

template <typename Visitor>
void forEachSpan(const SurfaceMeshData& surface, Visitor& visit) noexcept
{
    visitSpan(surface.xyz, visit);
    visitSpan(surface.triangles, visit);
    visitSpan(surface.scalars, visit);
    visitSpan(surface.rgb, visit);
    for (const ScalarField& field : surface.scalarFields)
    {
        visitSpan(field.values, visit);
    }
}

template <typename Visitor>
void forEachResourceSpan(const std::vector<GraphicsImageResource>& images,
                         const std::vector<GraphicsRangeResource>& ranges,
                         const std::vector<GraphicsPointCloudResource>& pointClouds,
                         const std::vector<GraphicsSurfaceResource>& surfaces,
                         Visitor& visit) noexcept
{
    for (const GraphicsImageResource& image : images)
    {
        visitSpan(image.payload.pixels, visit);
    }
    for (const GraphicsRangeResource& range : ranges)
    {
        forEachSpan(range.payload, visit);
    }
    for (const GraphicsPointCloudResource& cloud : pointClouds)
    {
        forEachSpan(cloud.payload, visit);
    }
    for (const GraphicsSurfaceResource& surface : surfaces)
    {
        forEachSpan(surface.payload, visit);
    }
}

template <typename Visitor>
void forEachSpan(const GraphicsFrameContent& content, Visitor& visit) noexcept
{
    forEachResourceSpan(content.images, content.ranges, content.pointClouds, content.surfaces, visit);
}

template <typename Visitor>
void forEachSpan(const GraphicsFrame& frame, Visitor& visit) noexcept
{
    forEachResourceSpan(frame.images(), frame.ranges(), frame.pointClouds(), frame.surfaces(), visit);
}
} // namespace graphics_frame_detail
