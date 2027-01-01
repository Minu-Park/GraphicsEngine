#pragma once

/**
 * @file GraphicsFrameTypes.h
 * @brief GraphicsFrame and the resources that it holds.
 */

#include "GraphicsCaptureInfo.h"
#include "GraphicsChannelReader.h"
#include "GraphicsData.h"
#include "GraphicsField.h"
#include "GraphicsFieldReader.h"
#include "GraphicsImage.h"
#include "GraphicsRasterCoverage.h"
#include "GraphicsSampleComponent.h"
#include "GraphicsStandardChannels.h"
#include "GraphicsText.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * Whether an image shows the same view as a Range of its frame. If it does, both cover the whole view: positions agree in
 * proportion to the two sizes, and pixel by pixel if the sizes are equal.
 */
enum class GraphicsImageRegistration : std::uint8_t
{
    // Frame records store these values: only append.
    /** The producer did not report it. */
    Unspecified,
    /** The image shows another view than the ranges. */
    Unregistered,
    /** The image was taken or mapped into the view of the Range `registeredResourceId`. */
    RegisteredToRange,
    /** The Range `registeredResourceId` was mapped into the view of the image. */
    RangeRegisteredToImage
};

/** Metadata shared by all resources in a frame. */
struct GraphicsFrameMetadata
{
    /** Who produced the frame, for example the name of a camera. */
    std::string sourceName;
    /** The same for frames that belong together, for example those of one trigger. */
    std::string cohortId;
    /** What the producer calls this frame, for example a file name. */
    std::string frameId;
    /** The number that the source gave this frame; 0 is a number like any other. Empty when it gave none. */
    std::optional<std::uint64_t> frameIndex;
    /** Values that belong to the whole frame rather than to the capture of one resource. */
    GraphicsAttributeList attributes;
};

/** Stable, sensor-neutral identity, relationships and capture information of one frame resource. */
struct GraphicsResourceDescriptor
{
    /** Not empty, without control characters, and used once in a frame. */
    std::string id;
    std::string displayName;
    std::string groupId;
    std::string registeredResourceId;
    GraphicsImageRegistration registration = GraphicsImageRegistration::Unspecified;
    // Direct 3D resource only: exact original XY grid, not a projected range.
    std::string sourceGridResourceId;
    GraphicsCaptureInfo capture;
    /** Source identities of interpreted data that may require different physical storage. */
    std::vector<GraphicsSourceReference> derivedFromSources;
    /** Explicit raster sample coverage of this resource's own declared grid.
     * Absence is not an assertion of complete coverage. An image without its own
     * report uses the one of the component that holds its samples.
     * This value does not change numerical validity or physical sample storage.
     */
    std::optional<GraphicsRasterCoverageReport> rasterCoverage;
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
using GraphicsSampleComponentResource = GraphicsResource<GraphicsSampleComponent>;

struct GraphicsImageSource;

namespace graphics_frame_detail
{
/** How many resources of one kind a frame can have, and how many sources one of them can be derived from. */
inline constexpr std::size_t kMaximumResources = 4096U;

inline GraphicsChannelReader readChannel(const GraphicsSampleComponent& component, const std::size_t channel)
{
    const auto& layout = component.layout;
    if (layout.channels.empty()) return {component, graphicsChannelLayout(layout), channel};
    std::uint64_t width = 0U;
    std::uint64_t height = 0U;
    if (const char* const problem = componentSize(layout, width, height)) return GraphicsChannelReader(problem);
    if (channel >= layout.channels.size()) return GraphicsChannelReader(GraphicsChannelReader::kNoChannel);
    GraphicsChannelReader reader;
    reader.openChannel(component, width, height, layout.channels[channel]);
    return reader;
}

template <typename Payload>
class GraphicsResourceList;
}

/**
 * The resources of one kind in a frame. The view and every reference taken from it are valid
 * while a handle of that frame exists, so keep the GraphicsFrame, not the view.
 */
template <typename T>
class GraphicsResourceView final
{
public:
    using value_type = T;
    using const_iterator = const T*;
    using iterator = const T*;

    constexpr GraphicsResourceView() noexcept = default;

    [[nodiscard]] constexpr const T* data() const noexcept { return m_data; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_size == 0U; }
    [[nodiscard]] constexpr const T* begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr const T* end() const noexcept { return m_data + m_size; }
    [[nodiscard]] constexpr const T* cbegin() const noexcept { return m_data; }
    [[nodiscard]] constexpr const T* cend() const noexcept { return m_data + m_size; }
    [[nodiscard]] constexpr const T& operator[](const std::size_t index) const noexcept { return m_data[index]; }
    [[nodiscard]] constexpr const T& front() const noexcept { return m_data[0]; }
    [[nodiscard]] constexpr const T& back() const noexcept { return m_data[m_size - 1U]; }

private:
    template <typename Payload>
    friend class graphics_frame_detail::GraphicsResourceList;

    constexpr GraphicsResourceView(const T* const data, const std::size_t size) noexcept
        : m_data(data)
        , m_size(size)
    {
    }

    const T* m_data = nullptr;
    std::size_t m_size = 0;
};

namespace graphics_frame_detail
{
class GraphicsFrameAssembler;
struct GraphicsFrameAccess;

enum class GraphicsFrameComponent : std::uint8_t
{
    // Frame records store these values: only append.
    NoComponent = 0U,
    Image = 1U << 0U,
    Range = 1U << 1U,
    PointCloud = 1U << 2U,
    Surface = 1U << 3U,
    SourceComponent = 1U << 4U,
    All = (1U << 0U) | (1U << 1U) | (1U << 2U) | (1U << 3U) | (1U << 4U)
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

/** What a file loader knows about a frame; a Viewer opens such a frame differently from a live one. */
struct GraphicsFrameFileOrigin
{
    bool loaded = false;
    /** Component that the file itself held, when it held only one kind. */
    GraphicsFrameComponent component = GraphicsFrameComponent::NoComponent;
};

/**
 * Resources of one kind in a GraphicsFrameContent, recycled by count.
 *
 * Only the first size() elements belong to the frame. Elements past size()
 * stay constructed for later assignment, so string and vector capacity can
 * be reused instead of allocating. clear() and shrinking assignments drop
 * every logical value and sample span. An inactive source-component slot
 * may retain only cleared optional identity string capacity; a default
 * appendRecycled() never exposes this internal spare.
 * Storage grows only past the high-water mark.
 */
template <typename Payload>
class GraphicsResourceList final
{
public:
    using value_type = GraphicsResource<Payload>;
    using iterator = value_type*;
    using const_iterator = const value_type*;

    GraphicsResourceList() = default;
    GraphicsResourceList(const GraphicsResourceList& other) { assign(other.view()); }
    GraphicsResourceList(GraphicsResourceList&& other) noexcept
        : m_storage(std::move(other.m_storage))
        , m_size(std::exchange(other.m_size, 0U))
    {
        other.m_storage.clear();
    }
    GraphicsResourceList& operator=(const GraphicsResourceList& other)
    {
        if (this != &other) assign(other.view());
        return *this;
    }
    GraphicsResourceList& operator=(GraphicsResourceList&& other) noexcept
    {
        if (this != &other)
        {
            m_storage = std::move(other.m_storage);
            m_size = std::exchange(other.m_size, 0U);
            other.m_storage.clear();
        }
        return *this;
    }
    /** Copy-assigns @p resources element by element into the recycled storage. */
    GraphicsResourceList& operator=(const GraphicsResourceView<value_type> resources)
    {
        assign(resources);
        return *this;
    }

    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] bool empty() const noexcept { return m_size == 0U; }
    [[nodiscard]] value_type* data() noexcept { return m_storage.data(); }
    [[nodiscard]] const value_type* data() const noexcept { return m_storage.data(); }
    [[nodiscard]] value_type* begin() noexcept { return m_storage.data(); }
    [[nodiscard]] value_type* end() noexcept { return m_storage.data() + m_size; }
    [[nodiscard]] const value_type* begin() const noexcept { return m_storage.data(); }
    [[nodiscard]] const value_type* end() const noexcept { return m_storage.data() + m_size; }
    [[nodiscard]] const value_type* cbegin() const noexcept { return m_storage.data(); }
    [[nodiscard]] const value_type* cend() const noexcept { return m_storage.data() + m_size; }
    [[nodiscard]] value_type& operator[](const std::size_t index) noexcept { return m_storage[index]; }
    [[nodiscard]] const value_type& operator[](const std::size_t index) const noexcept { return m_storage[index]; }
    [[nodiscard]] value_type& front() noexcept { return m_storage[0]; }
    [[nodiscard]] const value_type& front() const noexcept { return m_storage[0]; }
    [[nodiscard]] value_type& back() noexcept { return m_storage[m_size - 1U]; }
    [[nodiscard]] const value_type& back() const noexcept { return m_storage[m_size - 1U]; }

    [[nodiscard]] GraphicsResourceView<value_type> view() const noexcept
    {
        return GraphicsResourceView<value_type>(m_storage.data(), m_size);
    }
    operator GraphicsResourceView<value_type>() const noexcept { return view(); }

    /** Constructed elements kept for reuse: the high-water mark of size(). */
    [[nodiscard]] std::size_t recycledCapacity() const noexcept { return m_storage.size(); }

    /** Pre-constructs default elements so the first @p count appends reuse storage. */
    void reserve(const std::size_t count)
    {
        if (count <= m_storage.size()) return;
        m_storage.reserve(count);
        m_storage.resize(count);
    }

    /** Copy-assigns @p value into the next recycled element, reusing its capacity. */
    void push_back(const value_type& value)
    {
        appendWith([&value](value_type& target) { target = value; });
    }

    /**
     * Takes over the span references of @p value and leaves it in its default
     * state. A recycled element keeps its own string capacity: @p value is
     * copy-assigned into it and then reset.
     */
    void push_back(value_type&& value)
    {
        if (m_size < m_storage.size())
        {
            push_back(static_cast<const value_type&>(value));
            value = value_type{};
            return;
        }
        m_storage.push_back(std::move(value));
        ++m_size;
    }

    /**
     * Appends the next element in its default state for in-place filling. Growing
     * past the high-water mark invalidates references to other elements.
     */
    [[nodiscard]] value_type& appendRecycled()
    {
        if (m_size == m_storage.size()) m_storage.emplace_back();
        // This entry point promises a default resource, unlike appendWith
        // which replaces the inactive source layout as a complete value.
        if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>)
            m_storage[m_size].payload.layout.format.reset();
        return m_storage[m_size++];
    }

    /**
     * Appends an element filled by @p fill. The fill runs before any storage
     * growth, so its arguments may refer to elements of this list. A throwing
     * fill leaves the list unchanged.
     */
    template <typename Fill>
    value_type& appendWith(Fill&& fill, const bool reuseSourceIdentity = false)
    {
        if (m_size < m_storage.size())
        {
            value_type& target = m_storage[m_size];
            // Generic fills receive a default resource. Only the internal
            // complete-layout append may use the inactive identity spare.
            if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>)
                if (!reuseSourceIdentity) target.payload.layout.format.reset();
            try
            {
                fill(target);
            }
            catch (...)
            {
                resetElement(target);
                throw;
            }
            ++m_size;
            return target;
        }
        value_type fresh;
        fill(fresh);
        m_storage.push_back(std::move(fresh));
        return m_storage[m_size++];
    }

    /** Drops every active value and sample span, keeping inactive capacity. */
    void clear() noexcept
    {
        for (std::size_t index = 0; index < m_size; ++index) resetElement(m_storage[index]);
        m_size = 0U;
    }

private:
    void assign(const GraphicsResourceView<value_type> resources)
    {
        // A view into this list never exceeds its storage, so aliasing never meets growth.
        const std::size_t count = resources.size();
        for (std::size_t index = 0; index < count; ++index)
        {
            if (index < m_storage.size()) m_storage[index] = resources[index];
            else m_storage.push_back(resources[index]);
        }
        for (std::size_t index = count; index < m_size; ++index) resetElement(m_storage[index]);
        m_size = count;
    }

    /** Drops every sample span and logical metadata value. */
    static void resetElement(value_type& element) noexcept
    {
        if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>)
        {
            // The reported identity is optional. Ordinary assignment of the
            // default disengages it and discards long vendor-authority string
            // capacity every frame. Save only cleared capacity in the
            // inactive element, never its code, namespace, or string values.
            auto spare = std::move(element.payload.layout.format);
            element = defaultValue<value_type>();
            if (spare)
            {
                spare->authority.clear();
                spare->vendorAuthority.clear();
                spare->code = 0U;
                spare->namespaceCode.reset();
                element.payload.layout.format = std::move(spare);
            }
        }
        else element = defaultValue<value_type>();
    }

    std::vector<value_type> m_storage;
    std::size_t m_size = 0;
};

/**
 * Builder bookkeeping that rides in a recycled content slot so its capacity survives across frames:
 * the reserved allocations of one transaction beyond the assembler's inline records. It is not frame
 * content: copying or assigning a content neither copies nor replaces it, and reset() empties it.
 */
class GraphicsReservedRecords final
{
public:
    GraphicsReservedRecords() = default;
    GraphicsReservedRecords(const GraphicsReservedRecords&) noexcept {}
    GraphicsReservedRecords& operator=(const GraphicsReservedRecords&) noexcept { return *this; }

    [[nodiscard]] bool contains(const GraphicsAllocation* const allocation) const noexcept
    {
        for (const GraphicsAllocationRef& existing : m_records)
            if (existing.get() == allocation) return true;
        return false;
    }
    void add(const GraphicsAllocationRef& allocation) { m_records.push_back(allocation); }
    /** Drops the references and keeps the capacity. */
    void clear() noexcept { m_records.clear(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return m_records.capacity(); }

private:
    std::vector<GraphicsAllocationRef> m_records;
};

/**
 * Editable resource and metadata staging struct for building a GraphicsFrame.
 *
 * Explicit point-cloud and surface resources are producer-owned
 * components. Point clouds and surfaces derived from a RangeFrame are
 * renderer caches for the current revision; they are discarded with that
 * revision and are never written back into this frame. The RangeFrame
 * remains the source of truth for those derived views.
 *
 * Content is recycled: the add*() calls and assigned metadata reuse the
 * elements and strings kept from earlier frames, and reset() returns the
 * content to its empty state without releasing that capacity.
 */
struct GraphicsFrameContent
{
    GraphicsResourceList<GraphicsImage> images;
    GraphicsResourceList<RangeFrame> ranges;
    GraphicsResourceList<PointCloudData> pointClouds;
    GraphicsResourceList<SurfaceMeshData> surfaces;
    GraphicsResourceList<GraphicsSampleComponent> sourceComponents;
    GraphicsFrameMetadata metadata;
    GraphicsFrameFileOrigin fileOrigin;
    /** Builder bookkeeping, not content; see GraphicsReservedRecords. */
    GraphicsReservedRecords reservedRecords;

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

    [[nodiscard]] bool hasSourceComponents() const noexcept { return !sourceComponents.empty(); }
    [[nodiscard]] bool hasResources() const noexcept
    {
        return hasImage() || hasRangeFrame() || hasPointCloud() || hasSurfaceMesh() || hasSourceComponents();
    }
    [[nodiscard]] const GraphicsSampleComponentResource* firstSourceComponent() const noexcept
    {
        return sourceComponents.empty() ? nullptr : &sourceComponents.front();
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
        return validationFailure().code == ValidationError::NoError;
    }

    /** Like isValid(), without the rules that read samples; for content whose samples cannot be read yet. */
    [[nodiscard]] bool hasValidStructure() const
    {
        return validationFailure(false).code == ValidationError::NoError;
    }

    /** @brief Formats diagnostics only after the allocation-free rule evaluation rejects a frame. */
    [[nodiscard]] std::string validationFailureReason() const
    {
        const auto failure = validationFailure();
        if (failure.code == ValidationError::NoError) return {};
        const char* message = "";
        switch (failure.code)
        {
        case ValidationError::NoError: break;
        case ValidationError::EmptyId: message = " has an empty id"; break;
        case ValidationError::InvalidPayload: message = ": "; break;
        case ValidationError::InvalidView: message = " has an initial view that is not finite"; break;
        case ValidationError::DuplicateId: message = "duplicate resource id="; break;
        case ValidationError::EmptyFrame: message = "frame has no resources"; break;
        case ValidationError::UnsupportedRegistration: message = "unsupported registration on resource="; break;
        case ValidationError::UnknownRegistration: message = "unknown registration"; break;
        case ValidationError::UnexpectedTarget: message = "target without registration"; break;
        case ValidationError::MissingTarget: message = "registration target missing"; break;
        case ValidationError::RangeTargetNotFound: message = "range registration target not found="; break;
        case ValidationError::InvalidSourceGrid: message = "the source grid must be a range of the same group, resource="; break;
        case ValidationError::InvalidSourceReference: message = "the derived source reference must name an original component or part, resource="; break;
        case ValidationError::InvalidCapture: message = " has invalid capture information"; break;
        case ValidationError::InvalidRasterCoverage: message = " has an invalid raster coverage report: "; break;
        case ValidationError::PoseOnPixelGrid: message = " has a pose but no physical X/Y coordinates"; break;
        case ValidationError::InvalidFrameAttributes: message = "frame has invalid attributes"; break;
        // The id is no part of the reason, because it is not a text.
        case ValidationError::InvalidId: return std::string(failure.kind) + " resource: the id" + failure.problem;
        case ValidationError::InvalidText: message = ": "; break;
        case ValidationError::InvalidFrameText: return std::string("frame: ") + failure.subject + failure.problem;
        case ValidationError::TooManyResources: return std::string("frame has too many ") + failure.kind + " resources";
        }
        const std::string id = failure.descriptor ? failure.descriptor->id : std::string();
        if (failure.kind)
            return std::string(failure.kind) + " resource" + (id.empty() ? "" : "=" + id)
                + message + failure.subject + (failure.problem ? failure.problem : "");
        if (failure.imageRegistration)
            return "image resource=" + id + ": " + message
                + (failure.includeTarget ? failure.descriptor->registeredResourceId : "");
        return std::string(message) + id;
    }

private:
    enum class ValidationError : std::uint8_t
    {
        NoError, EmptyId, InvalidPayload, InvalidView, DuplicateId, EmptyFrame, UnsupportedRegistration,
        UnknownRegistration, UnexpectedTarget, MissingTarget, RangeTargetNotFound,
        InvalidSourceGrid, InvalidSourceReference, InvalidCapture, InvalidRasterCoverage, PoseOnPixelGrid,
        InvalidFrameAttributes, InvalidId, InvalidText, InvalidFrameText, TooManyResources
    };
    struct ValidationFailure
    {
        ValidationError code = ValidationError::NoError;
        const GraphicsResourceDescriptor* descriptor = nullptr;
        const char* kind = nullptr;
        bool imageRegistration = false;
        bool includeTarget = false;
        /** The rule that an invalid payload, coverage report or text breaks. */
        const char* problem = nullptr;
        /** Which text is not valid. */
        const char* subject = "";
    };

    // Every text that a frame record or a file writes. The ids of source components that fields, channels and derived
    // sources name are left out, because each of them must also be the id of a resource.
    static void checkText(TextProblem& texts, const GraphicsAttributeList& attributes) noexcept
    {
        for (const GraphicsAttribute& attribute : attributes)
        {
            texts.check("the name of an attribute", attribute.name);
            texts.check("the unit of an attribute", attribute.unit);
            texts.check("the text of an attribute", attribute.text);
        }
    }
    static void checkText(TextProblem& texts, const GraphicsFrameMetadata& metadata) noexcept
    {
        texts.check("the source name", metadata.sourceName);
        texts.check("the cohort id", metadata.cohortId);
        texts.check("the frame id", metadata.frameId);
        checkText(texts, metadata.attributes);
    }
    static void checkText(TextProblem& texts, const GraphicsResourceDescriptor& descriptor) noexcept
    {
        texts.check("the display name", descriptor.displayName);
        texts.check("the group id", descriptor.groupId);
        texts.check("the id of the registered resource", descriptor.registeredResourceId);
        texts.check("the id of the source grid", descriptor.sourceGridResourceId);
        texts.check("the pose reference id", descriptor.capture.poseReferenceId);
        texts.check("the camera vendor", descriptor.capture.camera.vendor);
        texts.check("the camera model", descriptor.capture.camera.model);
        texts.check("the camera serial number", descriptor.capture.camera.serialNumber);
        checkText(texts, descriptor.capture.attributes);
    }
    static void checkText(TextProblem& texts, const MeasurementFieldDescriptor& field) noexcept
    {
        texts.check("the id of a field", field.id);
        texts.check("the display name of a field", field.displayName);
        texts.check("the unit of a field", field.unitSymbol);
    }
    static void checkText(TextProblem& texts, const std::vector<ScalarField>& fields) noexcept
    {
        for (const ScalarField& field : fields)
        {
            texts.check("the name of a scalar field", field.name);
            checkText(texts, field.descriptor);
        }
    }
    static void checkText(TextProblem& texts, const std::optional<GraphicsFormatIdentity>& format) noexcept
    {
        if (!format) return;
        texts.check("the authority of a format", format->authority);
        texts.check("the vendor of a format", format->vendorAuthority);
    }
    static void checkText(TextProblem& texts, const GraphicsImage& image) noexcept
    {
        if (image.physicalGrid) texts.check("the physical grid reference id", image.physicalGridReferenceId);
    }
    static void checkText(TextProblem& texts, const GraphicsPointSet& points) noexcept { checkText(texts, points.scalarFields); }
    static void checkText(TextProblem& texts, const RangeFrame& range) noexcept
    {
        texts.check("the sensor type", range.sensorType);
        texts.check("the frame id", range.frameId);
        checkText(texts, range.rangeField);
        checkText(texts, range.intensityField);
        checkText(texts, range.confidenceField);
        checkText(texts, range.scalarFields);
    }
    static void checkText(TextProblem& texts, const GraphicsSampleComponent& source) noexcept
    {
        checkText(texts, source.layout.format);
        checkText(texts, source.layout.standardLayoutFormat);
        texts.check("the name of a format", source.layout.reportedFormatName);
        for (const auto& part : source.layout.parts)
        {
            checkText(texts, part.format);
            checkText(texts, part.standardLayoutFormat);
            checkText(texts, part.encoding);
            texts.check("the name of a format", part.reportedFormatName);
        }
    }

    /** Why a coverage report says nothing about the grid of its resource, or null. */
    template <typename Payload>
    [[nodiscard]] static const char* coverageProblem(const GraphicsRasterCoverageReport& report, const Payload& payload) noexcept
    {
        if (!graphicsRasterCoverageIsValid(report.coverage))
            return "regions must have a size and a known state and must not overlap, and there are at most 256";
        std::optional<GraphicsSampleExtent> grid;
        if constexpr (std::is_same_v<Payload, GraphicsSampleComponent>)
        {
            const auto& parts = payload.layout.parts;
            if (report.sourcePartIndex && *report.sourcePartIndex >= parts.size()) return "the component has no such part";
            grid = report.sourcePartIndex ? parts[*report.sourcePartIndex].extent : payload.layout.extent;
        }
        else if (report.sourcePartIndex) return "only an original source component has parts";
        else if constexpr (std::is_same_v<Payload, GraphicsImage> || std::is_same_v<Payload, RangeFrame>)
            grid = GraphicsSampleExtent{static_cast<std::uint64_t>(payload.width), static_cast<std::uint64_t>(payload.height)};
        if (!grid || !grid->height) return "the resource declares no grid of rows and columns";
        if (const auto* const regions = std::get_if<std::vector<GraphicsRasterCoverageRegion>>(&report.coverage))
            for (const auto& region : *regions)
                if (region.column >= grid->width || region.width > grid->width - region.column
                    || region.row >= *grid->height || region.height > *grid->height - region.row)
                    return "a region is outside the grid";
        return nullptr;
    }

    /** The source component that a reference names, or null. */
    [[nodiscard]] const GraphicsSampleComponent* componentOf(const GraphicsChannelRef& reference) const noexcept
    {
        for (const auto& source : sourceComponents)
            if (source.descriptor.id == reference.componentId) return &source.payload;
        return nullptr;
    }

    /** Why a channel cannot belong to a grid of this size, or null. */
    [[nodiscard]] const char* referenceProblem(const GraphicsChannelRef& reference, const int width, const int height) const
    {
        const auto* const component = componentOf(reference);
        return component == nullptr ? "a field refers to a source component that does not exist"
                                    : channelReferenceProblem(component->layout, reference.channel, width, height);
    }

    /** Why the channels that a resource names cannot belong to it, or null. */
    template <typename Payload>
    [[nodiscard]] const char* samplesProblem(const Payload& payload, const bool readSamples) const
    {
        int width = 0;
        int height = 1;
        if constexpr (std::is_same_v<Payload, RangeFrame> || std::is_same_v<Payload, GraphicsImage>)
        {
            width = payload.width;
            height = payload.height;
        }
        else width = static_cast<int>(payload.pointCount);

        const char* problem = nullptr;
        forEachChannelRef(payload, [&](const GraphicsChannelRef& reference) {
            if (problem != nullptr) return;
            if constexpr (std::is_same_v<Payload, SurfaceMeshData>)
                if (&reference == &payload.triangles)
                {
                    problem = trianglesProblem(payload, readSamples);
                    return;
                }
            problem = referenceProblem(reference, width, height);
        });
        if constexpr (std::is_same_v<Payload, GraphicsImage>)
        {
            if (problem == nullptr) problem = colorsProblem(payload);
            if (problem == nullptr) problem = significantBitsProblem(payload);
        }
        return problem;
    }

    /** Why the channels of an image do not make up a picture, or null. */
    [[nodiscard]] const char* colorsProblem(const GraphicsImage& image) const noexcept
    {
        using Role = GraphicsChannelRole;
        // A single channel can hold anything.
        if (!image.channels[1U]) return nullptr;
        // A picture of a later version is kept. Its channels can be read, but they do not show as colors.
        for (const auto& reference : image.channels)
            if (reference && channelRole(componentOf(reference)->layout, reference.channel) > Role::Index) return nullptr;
        const auto bit = [](const Role role) { return std::uint64_t{1} << static_cast<unsigned>(role); };
        std::uint64_t roles = 0U;
        std::size_t count = 0U;
        for (const auto& reference : image.channels)
            if (reference)
            {
                roles |= bit(channelRole(componentOf(reference)->layout, reference.channel));
                ++count;
            }
        const std::uint64_t rgb = bit(Role::Red) | bit(Role::Green) | bit(Role::Blue);
        if ((count == 3U && (roles == rgb || roles == (bit(Role::Luma) | bit(Role::ChromaBlue) | bit(Role::ChromaRed))))
            || (count == 4U && roles == (rgb | bit(Role::Alpha))))
            return nullptr;
        return "an image has one channel, or red, green and blue with or without alpha, or luma and both chroma channels";
    }

    /** Why the bits that the sensor delivers contradict the channels of an image, or null. */
    [[nodiscard]] const char* significantBitsProblem(const GraphicsImage& image) const noexcept
    {
        // Nothing is known about the channels, also if a later version knows the format.
        if (image.channelsUnknown) return nullptr;
        unsigned bits = 0U;
        for (const auto& reference : image.channels)
            if (reference) bits = (std::max)(bits, channelBits(componentOf(reference)->layout, reference.channel));
        return bits == 0U || image.significantBits <= bits ? nullptr : kTooManySignificantBits;
    }

    /** Why the triangles of a surface cannot be used, or null. */
    [[nodiscard]] const char* trianglesProblem(const SurfaceMeshData& surface, const bool readSamples) const
    {
        const int count = static_cast<int>(surface.triangleCount);
        if (const char* const problem = referenceProblem(surface.triangles, 3, count)) return problem;
        if (!readSamples) return nullptr;
        const auto& component = *componentOf(surface.triangles);
        const GraphicsChannelReader corners = readChannel(component, surface.triangles.channel);
        if (!corners) return corners.problem();
        if (corners.channel().type == GraphicsSampleType::Float) return "the corners of triangles must be integers";
        bool inside = false;
        if (const auto indices = corners.view<std::uint32_t>())
            inside = cornersNamePoints(*indices, count, static_cast<std::uint32_t>(surface.pointCount));
        else
            corners.visit([&](const auto& samples) {
                inside = cornersNamePoints(samples, count, static_cast<double>(surface.pointCount));
            });
        return inside ? nullptr : "a triangle refers to a point that does not exist";
    }

    /** Whether every corner is the index of a point. A missing sample, which is NaN, is none. */
    template <typename Corners, typename Number>
    [[nodiscard]] static bool cornersNamePoints(const Corners& corners, const int triangles, const Number points) noexcept
    {
        for (int row = 0; row < triangles; ++row)
        {
            const auto a = static_cast<Number>(corners(0, row));
            const auto b = static_cast<Number>(corners(1, row));
            const auto c = static_cast<Number>(corners(2, row));
            if (!(a >= Number{} && b >= Number{} && c >= Number{} && a < points && b < points && c < points)) return false;
        }
        return true;
    }

    /** The first resource of a list whose channels cannot belong to it. */
    template <typename Payload>
    [[nodiscard]] ValidationFailure samplesFailure(const GraphicsResourceList<Payload>& resources, const char* const kind,
                                                   const bool readSamples) const
    {
        for (const auto& resource : resources)
            if (const char* const problem = samplesProblem(resource.payload, readSamples))
                return {ValidationError::InvalidPayload, &resource.descriptor, kind, false, false, problem};
        return {};
    }

    /** Check source links without allocating or instantiating a nested generic lambda. */
    [[nodiscard]] ValidationFailure sourceReferencesFailure(const GraphicsResourceDescriptor& descriptor) const noexcept
    {
        for (const auto& reference : descriptor.derivedFromSources)
        {
            const GraphicsSampleComponentResource* source = nullptr;
            for (const auto& component : sourceComponents)
                if (component.descriptor.id == reference.sourceComponentId)
                {
                    source = &component;
                    break;
                }
            if (!source || (reference.partIndex && *reference.partIndex >= source->payload.partBytes.size()))
                return {ValidationError::InvalidSourceReference, &descriptor};
        }
        return {};
    }

    template <typename Payload>
    [[nodiscard]] ValidationFailure verifySourceReferences(const GraphicsResourceList<Payload>& resources) const noexcept
    {
        for (const auto& resource : resources)
        {
            const auto failure = sourceReferencesFailure(resource.descriptor);
            if (failure.code != ValidationError::NoError) return failure;
        }
        return {};
    }

    /** Resource counts are normally small; compare borrowed IDs without allocating or copying strings. */
    [[nodiscard]] ValidationFailure validationFailure(const bool readSamples = true) const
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
            if (!scan(images) && !scan(ranges) && !scan(pointClouds) && !scan(surfaces)) scan(sourceComponents);
            return found;
        };
        const auto inspect = [&](const auto& resources, const char* kind) -> ValidationFailure {
            if (resources.size() > kMaximumResources) return {ValidationError::TooManyResources, nullptr, kind};
            for (const auto& resource : resources) {
                const auto& descriptor = resource.descriptor;
                if (descriptor.id.empty()) return {ValidationError::EmptyId, &descriptor, kind};
                TextProblem texts;
                texts.checkId("the id", descriptor.id);
                if (texts) return {ValidationError::InvalidId, &descriptor, kind, false, false, texts.problem};
                checkText(texts, descriptor);
                checkText(texts, resource.payload);
                if (texts)
                    return {ValidationError::InvalidText, &descriptor, kind, false, false, texts.problem, texts.subject};
                if (const char* const problem = payloadProblem(resource.payload))
                    return {ValidationError::InvalidPayload, &descriptor, kind, false, false, problem};
                if (descriptor.derivedFromSources.size() > kMaximumResources)
                    return {ValidationError::InvalidPayload, &descriptor, kind, false, false, "it is derived from too many sources"};
                if (resource.initialView && !isUsable(*resource.initialView))
                    return {ValidationError::InvalidView, &descriptor, kind};
                if (!descriptor.capture.isValid()) return {ValidationError::InvalidCapture, &descriptor, kind};
                if (descriptor.rasterCoverage)
                    if (const char* const problem = coverageProblem(*descriptor.rasterCoverage, resource.payload))
                        return {ValidationError::InvalidRasterCoverage, &descriptor, kind, false, false, problem};
                if (duplicateBefore(descriptor)) return {ValidationError::DuplicateId, &descriptor};
            }
            return {};
        };
        // Short circuit in resource order so invalid later resources cannot change the first diagnostic.
        auto failure = inspect(images, "image"); if (failure.code != ValidationError::NoError) return failure;
        failure = inspect(ranges, "range"); if (failure.code != ValidationError::NoError) return failure;
        failure = inspect(pointClouds, "point-cloud"); if (failure.code != ValidationError::NoError) return failure;
        failure = inspect(surfaces, "surface"); if (failure.code != ValidationError::NoError) return failure;
        failure = inspect(sourceComponents, "source-component"); if (failure.code != ValidationError::NoError) return failure;
        if (!hasResources()) return {ValidationError::EmptyFrame};
        TextProblem texts;
        checkText(texts, metadata);
        if (texts)
            return {ValidationError::InvalidFrameText, nullptr, nullptr, false, false, texts.problem, texts.subject};
        if (!metadata.attributes.isValid()) return {ValidationError::InvalidFrameAttributes};
        for (const auto& source : sourceComponents)
            if (!source.descriptor.derivedFromSources.empty())
                return {ValidationError::InvalidSourceReference, &source.descriptor};
        failure = samplesFailure(images, "image", readSamples); if (failure.code != ValidationError::NoError) return failure;
        failure = samplesFailure(ranges, "range", readSamples); if (failure.code != ValidationError::NoError) return failure;
        failure = samplesFailure(pointClouds, "point-cloud", readSamples); if (failure.code != ValidationError::NoError) return failure;
        failure = samplesFailure(surfaces, "surface", readSamples); if (failure.code != ValidationError::NoError) return failure;
        failure = verifySourceReferences(images); if (failure.code != ValidationError::NoError) return failure;
        failure = verifySourceReferences(ranges); if (failure.code != ValidationError::NoError) return failure;
        failure = verifySourceReferences(pointClouds); if (failure.code != ValidationError::NoError) return failure;
        failure = verifySourceReferences(surfaces); if (failure.code != ValidationError::NoError) return failure;
        for (const auto& range : ranges)
            if (range.descriptor.capture.pose
                && range.payload.xyCoordinateMode == RangeFrameXYCoordinateMode::PixelGrid)
                return {ValidationError::PoseOnPixelGrid, &range.descriptor, "range"};
        const auto unsupported = [](const auto& resources) -> ValidationFailure {
            for (const auto& resource : resources)
                if (!resource.descriptor.registeredResourceId.empty()
                    || resource.descriptor.registration != GraphicsImageRegistration::Unspecified)
                    return {ValidationError::UnsupportedRegistration, &resource.descriptor};
            return {};
        };
        failure = unsupported(ranges); if (failure.code != ValidationError::NoError) return failure;
        failure = unsupported(pointClouds); if (failure.code != ValidationError::NoError) return failure;
        failure = unsupported(surfaces); if (failure.code != ValidationError::NoError) return failure;
        failure = unsupported(sourceComponents); if (failure.code != ValidationError::NoError) return failure;
        const auto noGridReference = [](const auto& resources) -> ValidationFailure {
            for (const auto& resource : resources)
                if (!resource.descriptor.sourceGridResourceId.empty())
                    return {ValidationError::InvalidSourceGrid, &resource.descriptor};
            return {};
        };
        failure = noGridReference(images); if (failure.code != ValidationError::NoError) return failure;
        failure = noGridReference(ranges); if (failure.code != ValidationError::NoError) return failure;
        failure = noGridReference(sourceComponents); if (failure.code != ValidationError::NoError) return failure;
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
        failure = inspectGridReference(pointClouds); if (failure.code != ValidationError::NoError) return failure;
        failure = inspectGridReference(surfaces); if (failure.code != ValidationError::NoError) return failure;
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
    /**
     * The add*() calls assign the strings and the payload into the next recycled
     * element, reusing its string capacity, so names and payload descriptors cost
     * no allocation once the content is warm. A const payload is copied and the
     * caller keeps its span references. An rvalue payload hands its span
     * references to the content and is left in its default state.
     */
    GraphicsFrameContent& addImage(const std::string_view id, const GraphicsImage& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        append(images, id, value, displayName, groupId, std::nullopt);
        return *this;
    }

    GraphicsFrameContent& addImage(const std::string_view id, GraphicsImage&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        append(images, id, std::move(value), displayName, groupId, std::nullopt);
        return *this;
    }

    GraphicsFrameContent& addRange(const std::string_view id, const RangeFrame& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        append(ranges, id, value, displayName, groupId, std::nullopt);
        return *this;
    }

    GraphicsFrameContent& addRange(const std::string_view id, RangeFrame&& value,
                                   const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        append(ranges, id, std::move(value), displayName, groupId, std::nullopt);
        return *this;
    }

    GraphicsFrameContent& addPointCloud(const std::string_view id, const PointCloudData& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        append(pointClouds, id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameContent& addPointCloud(const std::string_view id, PointCloudData&& value,
                                        const std::string_view displayName = {}, const std::string_view groupId = {},
                                        const std::optional<InitialView3D>& initialView = {})
    {
        append(pointClouds, id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameContent& addSurface(const std::string_view id, const SurfaceMeshData& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        append(surfaces, id, value, displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameContent& addSurface(const std::string_view id, SurfaceMeshData&& value,
                                     const std::string_view displayName = {}, const std::string_view groupId = {},
                                     const std::optional<InitialView3D>& initialView = {})
    {
        append(surfaces, id, std::move(value), displayName, groupId, initialView);
        return *this;
    }

    GraphicsFrameContent& addSourceComponent(const std::string_view id, const GraphicsSampleComponent& value,
                                             const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        append(sourceComponents, id, value, displayName, groupId, std::nullopt);
        return *this;
    }

    /** Internal builder entry: assign a complete source layout directly into
     * a recycled slot, before any source bytes are placed. A null descriptor
     * denotes the same default resource used by the builder's error path.
     */
    GraphicsFrameContent& addSourceLayout(const std::string_view id, const GraphicsSampleComponentLayout* layout,
                                          const std::string_view displayName = {}, const std::string_view groupId = {})
    {
        sourceComponents.appendWith([&](GraphicsSampleComponentResource& target) {
            target.descriptor.id.assign(id.data(), id.size());
            target.descriptor.displayName.assign(displayName.data(), displayName.size());
            target.descriptor.groupId.assign(groupId.data(), groupId.size());
            target.payload.layout = layout ? *layout : defaultValue<GraphicsSampleComponentLayout>();
            target.payload.partBytes.clear();
            target.initialView.reset();
        }, true);
        return *this;
    }

    /** An orphan reference has no coordinate meaning. Clear it before validation or serialization. */
    void normalizeImageGrids() noexcept
    {
        for (auto& image : images)
            if (!image.payload.physicalGrid) image.payload.physicalGridReferenceId.clear();
    }

    /**
     * Names the channels of images that an earlier version stored without knowing their format. Called for content that was
     * read. An image whose channels do not make up a picture stays as it is: kept, but not shown.
     */
    void nameUnknownChannels()
    {
        for (auto& resource : images)
        {
            auto& image = resource.payload;
            if (!image.channelsUnknown || payloadProblem(image) != nullptr || !nameAllChannels(image)) continue;
            image.channelsUnknown = false;
            // The producer could not know that its report contradicts the format.
            if (significantBitsProblem(image) != nullptr) image.significantBits = 0U;
        }
    }

    /**
     * Clears the mark of an image whose producer chose other channels after addImage(). In a new frame the mark cannot belong
     * to channels that this version knows.
     */
    void forgetUnknownChannels()
    {
        for (auto& resource : images)
        {
            auto& image = resource.payload;
            if (!image.channelsUnknown) continue;
            if (payloadProblem(image) == nullptr)
            {
                if (!nameAllChannels(image)) continue;
                for (std::size_t i = 1U; i < image.channels.size(); ++i) image.channels[i] = {};
            }
            image.channelsUnknown = false;
        }
    }

    /** Drops every resource, span reference, and metadata value while keeping element and string capacity. */
    void reset() noexcept
    {
        images.clear();
        ranges.clear();
        pointClouds.clear();
        surfaces.clear();
        sourceComponents.clear();
        metadata = defaultValue<GraphicsFrameMetadata>();
        fileOrigin = {};
        reservedRecords.clear();
    }

private:
    /** Lets an image name all channels of the component of its first one, if they are known and make up a picture. */
    [[nodiscard]] bool nameAllChannels(GraphicsImage& image) const
    {
        const auto* const component = componentOf(image.channels[0U]);
        if (component == nullptr || hasUnknownChannels(component->layout)) return false;
        const std::size_t count = channelCount(component->layout);
        if (count == 0U || count > image.channels.size()) return false;
        for (std::size_t i = 1U; i < count; ++i)
        {
            image.channels[i].componentId = image.channels[0U].componentId;
            image.channels[i].channel = static_cast<std::uint32_t>(i);
        }
        if (colorsProblem(image) == nullptr) return true;
        for (std::size_t i = 1U; i < count; ++i) image.channels[i] = {};
        return false;
    }

    template <typename Payload, typename Value>
    static void append(GraphicsResourceList<Payload>& resources, const std::string_view id, Value&& value,
                       const std::string_view displayName, const std::string_view groupId,
                       const std::optional<InitialView3D>& initialView)
    {
        resources.appendWith([&](GraphicsResource<Payload>& target) {
            target.descriptor.id.assign(id.data(), id.size());
            target.descriptor.displayName.assign(displayName.data(), displayName.size());
            target.descriptor.groupId.assign(groupId.data(), groupId.size());
            // Copy-assign even an rvalue so the recycled element keeps its string capacity.
            target.payload = static_cast<const Payload&>(value);
            if constexpr (!std::is_lvalue_reference_v<Value>) value = Payload{};
            target.initialView = initialView;
        });
    }
};

/** The report that applies to an image: its own, or the one of the only component with its samples for the same grid. */
template <typename Components>
[[nodiscard]] std::optional<GraphicsRasterCoverageView> rasterCoverage(const GraphicsImageResource& image,
                                                                       const Components& components) noexcept
{
    if (const auto& report = image.descriptor.rasterCoverage)
    {
        if (report->sourcePartIndex) return std::nullopt;
        return GraphicsRasterCoverageView{image.descriptor.id, &*report};
    }
    const std::string& componentId = image.payload.channels.front().componentId;
    for (const auto& channel : image.payload.channels)
        if (channel && channel.componentId != componentId) return std::nullopt;
    for (const auto& source : components)
    {
        if (source.descriptor.id != componentId) continue;
        const auto& report = source.descriptor.rasterCoverage;
        if (!report) return std::nullopt;
        const auto& layout = source.payload.layout;
        // A report about one of several parts says nothing about the others.
        if (report->sourcePartIndex && (layout.parts.size() != 1U || *report->sourcePartIndex != 0U))
            return std::nullopt;
        const auto& extent = report->sourcePartIndex ? layout.parts.front().extent : layout.extent;
        if (!extent || !extent->height || extent->width != static_cast<std::uint64_t>(image.payload.width)
            || *extent->height != static_cast<std::uint64_t>(image.payload.height))
            return std::nullopt;
        return GraphicsRasterCoverageView{source.descriptor.id, &*report};
    }
    return std::nullopt;
}
} // namespace graphics_frame_detail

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

    /**
     * A frame with one resource, copied from samples that already exist. The resource is
     * named "image", "range", "point-cloud" or "surface". GraphicsFrameBuilder.h defines
     * these functions, and its class creates frames with more resources or channels.
     */
    [[nodiscard]] static GraphicsResult<GraphicsFrame> fromImage(const GraphicsImageSource& source);
    /** @p z holds `width * height` samples, row by row. X/Y are pixel indices without a distance. */
    [[nodiscard]] static GraphicsResult<GraphicsFrame> fromRange(const float* z, int width, int height);
    /** @p xyz holds three coordinates for each point. */
    [[nodiscard]] static GraphicsResult<GraphicsFrame> fromPointCloud(const float* xyz, std::size_t pointCount);
    /** @p triangles holds three point indices for each triangle. */
    [[nodiscard]] static GraphicsResult<GraphicsFrame> fromSurface(
        const float* xyz, std::size_t pointCount, const std::uint32_t* triangles, std::size_t triangleCount);

    [[nodiscard]] GraphicsResourceView<GraphicsImageResource> images() const noexcept
    {
        return m_content ? m_content->images.view() : GraphicsResourceView<GraphicsImageResource>();
    }

    [[nodiscard]] GraphicsResourceView<GraphicsRangeResource> ranges() const noexcept
    {
        return m_content ? m_content->ranges.view() : GraphicsResourceView<GraphicsRangeResource>();
    }

    [[nodiscard]] GraphicsResourceView<GraphicsPointCloudResource> pointClouds() const noexcept
    {
        return m_content ? m_content->pointClouds.view() : GraphicsResourceView<GraphicsPointCloudResource>();
    }

    [[nodiscard]] GraphicsResourceView<GraphicsSurfaceResource> surfaces() const noexcept
    {
        return m_content ? m_content->surfaces.view() : GraphicsResourceView<GraphicsSurfaceResource>();
    }

    [[nodiscard]] GraphicsResourceView<GraphicsSampleComponentResource> sourceComponents() const noexcept
    {
        return m_content ? m_content->sourceComponents.view() : GraphicsResourceView<GraphicsSampleComponentResource>();
    }

    /** Opens a channel of a source component. The reader tells why, if that is not possible. */
    [[nodiscard]] GraphicsChannelReader read(const GraphicsChannelRef& reference) const
    {
        for (const auto& source : sourceComponents())
            if (source.descriptor.id == reference.componentId)
                return graphics_frame_detail::readChannel(source.payload, reference.channel);
        return GraphicsChannelReader("the frame has no such source component");
    }

    /** Opens the samples of a field, its calibration and its validity. */
    [[nodiscard]] GraphicsFieldReader read(const GraphicsField& field) const
    {
        std::optional<GraphicsChannelReader> validity;
        if (field.validity) validity = read(field.validity);
        return {read(field.samples), field, std::move(validity)};
    }

    /**
     * Which samples of an image are measured, if that is reported. The value refers to this frame. Nothing means that
     * there is no report, not that the image is complete. An image without its own report uses the one of the
     * component with its samples, if that describes the same grid.
     */
    [[nodiscard]] std::optional<GraphicsRasterCoverageView> imageRasterCoverage(
        const std::string_view imageResourceId) const noexcept
    {
        for (const auto& image : images())
        {
            if (image.descriptor.id == imageResourceId)
                return graphics_frame_detail::rasterCoverage(image, sourceComponents());
        }
        return std::nullopt;
    }

    [[nodiscard]] const GraphicsFrameMetadata& metadata() const noexcept
    {
        return m_content ? m_content->metadata : graphics_frame_detail::defaultValue<GraphicsFrameMetadata>();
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

    [[nodiscard]] bool hasSourceComponents() const noexcept { return m_content && m_content->hasSourceComponents(); }
    [[nodiscard]] bool hasResources() const noexcept { return m_content && m_content->hasResources(); }
    [[nodiscard]] const GraphicsSampleComponentResource* firstSourceComponent() const noexcept
    {
        return m_content ? m_content->firstSourceComponent() : nullptr;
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

    /** Why isValid() is false; empty for a valid frame. */
    [[nodiscard]] std::string validationFailureReason() const
    {
        if (!m_content) return "frame has no resources";
        return m_content->validationFailureReason();
    }

private:
    friend class graphics_frame_detail::GraphicsFrameAssembler;
    friend struct graphics_frame_detail::GraphicsFrameAccess;

    explicit GraphicsFrame(std::shared_ptr<const graphics_frame_detail::GraphicsFrameContent> content) noexcept
        : m_content(std::move(content))
    {
    }

    std::shared_ptr<const graphics_frame_detail::GraphicsFrameContent> m_content;
};

namespace graphics_frame_detail
{
/** What GraphicsEngine code reads from a frame besides the public members. */
struct GraphicsFrameAccess final
{
    [[nodiscard]] static GraphicsFrameFileOrigin fileOrigin(const GraphicsFrame& frame) noexcept
    {
        return frame.m_content ? frame.m_content->fileOrigin : GraphicsFrameFileOrigin{};
    }
};

/**
 * Alignment that a part keeps when it moves. Numbers of this computer can be read directly only while they are aligned;
 * a part that a producer placed without alignment does not get one.
 */
[[nodiscard]] inline std::size_t sourcePartAlignment(const GraphicsSampleComponent& source, const std::size_t part) noexcept
{
    const std::size_t alignment = naturalPartAlignment(source.layout, part);
    return source.partBytes[part].byteOffset() % alignment == 0U ? alignment : alignof(std::uint8_t);
}

/** Visits all memory of a frame. Only source components have some; the other resources refer to them. */
template <typename Sources, typename Visitor>
void forEachPartSpan(Sources&& sources, Visitor& visit) noexcept
{
    for (auto& source : sources)
        for (std::size_t part = 0U; part < source.payload.partBytes.size(); ++part)
        {
            auto& bytes = source.payload.partBytes[part];
            visit(bytes, sourcePartAlignment(source.payload, part), bytes.byteOffset());
        }
}

template <typename Visitor>
void forEachSpan(const GraphicsFrameContent& content, Visitor& visit) noexcept
{
    forEachPartSpan(content.sourceComponents, visit);
}

/** The same, for a visitor that moves the parts. */
template <typename Visitor>
void forEachSpanMutable(GraphicsFrameContent& content, Visitor& visit) noexcept
{
    forEachPartSpan(content.sourceComponents, visit);
}

template <typename Visitor>
void forEachSpan(const GraphicsFrame& frame, Visitor& visit) noexcept
{
    forEachPartSpan(frame.sourceComponents(), visit);
}
} // namespace graphics_frame_detail
