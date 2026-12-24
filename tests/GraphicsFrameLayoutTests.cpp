/**
 * Binary contract of the frame types.
 *
 * A separately built plugin and its host pass these objects to each other in one
 * process, and both sides contain the inline code that reads them. The Frozen types
 * below are the layout such a plugin was built with. They must not be edited within a
 * major version: a failure here means that an already built plugin would misread a frame.
 */

// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <GraphicsEngine/GraphicsFrame.h>

#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

using namespace graphics_frame_detail;

namespace Frozen {
struct Field
{
    std::string id, displayName, unitSymbol;
    MeasurementValueDomain domain{};
    MeasurementSampleKind sampleKind{};
    std::uint8_t bitsPerSample = 0;
};
struct Image
{
    GraphicsSpan<std::uint8_t> pixels;
    int width = 0, height = 0, stride = 0, bitsPerPixel = 0;
    std::uint8_t declaredMonoSourceBits = 0;
    int sourceFormat = 0;
    GraphicsImagePixelFormat pixelFormat{};
    GraphicsImageBitAlignment bitAlignment{};
    std::uint64_t frameSequence = 0;
};
struct Range
{
    int width = 0, height = 0;
    GraphicsLengthUnit lengthUnit{};
    double xScale = 0, yScale = 0, zScale = 0, xOffset = 0, yOffset = 0, zOffset = 0;
    RangeFrameXYCoordinateMode xyCoordinateMode{};
    GraphicsSpan<float> zValues, xValues, yValues;
    GraphicsSpan<std::uint8_t> validMask, intensityValidMask, confidenceValidMask;
    GraphicsSpan<float> intensity, confidence;
    GraphicsSpan<std::uint16_t> rangeRaw, intensityRaw, confidenceRaw;
    GraphicsSpan<std::uint8_t> rgb;
    std::uint8_t rangeBits = 0, intensityBits = 0, confidenceBits = 0;
    MeasurementFieldDescriptor rangeField, intensityField, confidenceField;
    std::string sensorType, frameId;
};
struct Scalars
{
    std::string name;
    GraphicsSpan<float> values;
    MeasurementFieldDescriptor descriptor;
};
struct Cloud
{
    GraphicsLengthUnit coordinateUnit{};
    GraphicsSpan<float> xyz;
    GraphicsSpan<std::uint8_t> rgb;
    std::vector<ScalarField> scalarFields;
};
struct Surface
{
    GraphicsLengthUnit coordinateUnit{};
    GraphicsSpan<float> xyz;
    GraphicsSpan<std::uint32_t> triangles;
    GraphicsSpan<float> scalars;
    GraphicsSpan<std::uint8_t> rgb;
    std::vector<ScalarField> scalarFields;
};
struct View
{
    std::array<double, 3> lookDirection{}, viewUp{};
    double distanceScale = 0;
    bool parallelProjection = false;
};
struct Descriptor
{
    std::string id, displayName, groupId, registeredResourceId;
    GraphicsImageRegistration registration{};
    std::string sourceGridResourceId;
    GraphicsCaptureInfo capture;
};
struct Time
{
    std::uint64_t ticks = 0, ticksPerSecond = 0;
    GraphicsClock clock{};
};
struct Region
{
    std::uint32_t x = 0, y = 0;
};
struct Pose
{
    std::array<double, 4> rotation{};
    std::array<double, 3> translation{};
};
struct Calibration
{
    std::array<double, 2> focalLength{}, principalPoint{};
    GraphicsDistortionModel distortionModel{};
    std::array<double, 8> distortion{};
    double stereoBaseline = 0;
};
struct Camera
{
    std::string vendor, model, serialNumber;
    std::optional<GraphicsCameraCalibration> calibration;
};
struct Attribute
{
    std::string name, unit;
    GraphicsAttributeType type{};
    std::int64_t integer = 0;
    double real = 0;
    std::string text;
};
struct AttributeList
{
    std::vector<GraphicsAttribute> storage;
    std::size_t size = 0;
};
struct Capture
{
    GraphicsCaptureTime time;
    GraphicsContentKind content{};
    GraphicsRegionOffset region;
    std::optional<GraphicsPose> pose;
    std::string poseReferenceId;
    GraphicsCamera camera;
    GraphicsAttributeList attributes;
};
template <typename Payload>
struct Resource
{
    GraphicsResourceDescriptor descriptor;
    Payload payload;
    std::optional<InitialView3D> initialView;
};
struct Metadata
{
    std::string sourceName, cohortId, frameId;
    std::uint64_t frameIndex = 0;
    GraphicsAttributeList attributes;
};
struct FileOrigin
{
    bool loaded = false;
    GraphicsFrameComponent component{};
};
struct Content
{
    GraphicsResourceList<GraphicsImage> images;
    GraphicsResourceList<RangeFrame> ranges;
    GraphicsResourceList<PointCloudData> pointClouds;
    GraphicsResourceList<SurfaceMeshData> surfaces;
    GraphicsFrameMetadata metadata;
    GraphicsFrameFileOrigin fileOrigin;
    GraphicsReservedRecords reservedRecords;
    std::shared_ptr<const GraphicsFrameExtension> extension;
};
struct Source
{
    unsigned int index = 0;
    std::string id, displayName;
};
struct Slice
{
    GraphicsAllocationRef backing;
    std::size_t offset = 0, size = 0;
};
struct Decision
{
    GraphicsImportAction action{};
    GraphicsMaterializeReason reason{};
};
struct Admission
{
    std::uint64_t domainId = 0;
    void (*release)(GraphicsAllocationAdmission*) noexcept = nullptr;
};

// Classes with private members, compared by size and through the raw bytes of an instance.
struct Span
{
    void* allocation;
    const void* data;
    std::size_t size;
};
struct Result
{
    std::optional<GraphicsAllocationSlice> value;
    GraphicsFrameError error;
    std::string reason;
};
template <typename Payload>
struct ResourceList
{
    std::vector<GraphicsResource<Payload>> storage;
    std::size_t size;
};
struct Context
{
    std::shared_ptr<GraphicsFrameAllocator> allocator;
    std::shared_ptr<GraphicsFrameContentPool> contentPool;
};
struct Life
{
    std::atomic<std::uint32_t> references;
    std::atomic<bool> alive;
    void (*destroy)(GraphicsAllocationLife*) noexcept;
};
struct PoolSlot;
struct Pool : std::enable_shared_from_this<Pool>
{
    mutable std::mutex mutex;
    std::vector<std::unique_ptr<PoolSlot>> slots;
    PoolSlot* free;
    std::size_t capacity, inUse;
    std::uint64_t acquisitions, fallbacks;
};

/** Same data members and virtual functions, in the same order, as GraphicsAllocation. */
class Allocation
{
public:
    [[nodiscard]] virtual bool attributesWholeBlock() const noexcept = 0;

protected:
    Allocation(std::byte* const base, const std::size_t capacity) noexcept : m_base(base), m_capacity(capacity) {}
    virtual ~Allocation() = default;
    virtual void destroy() noexcept = 0;
    virtual void onPublish() noexcept = 0;

public:
    std::byte* m_base;
    std::size_t m_capacity;
    GraphicsAllocationOrigin m_origin = GraphicsAllocationOrigin::Managed;
    std::uint32_t m_generation = 7U;
    std::uint64_t m_fixedDomainId = 11U;
    std::atomic<std::uint32_t> m_references{1U};
    std::atomic<GraphicsAllocationState> m_state{GraphicsAllocationState::Writable};
    std::atomic<GraphicsAllocationAdmission*> m_admission{nullptr};
    mutable std::atomic<GraphicsAllocationLife*> m_life{nullptr};
};

/** Same virtual functions in the same order as GraphicsFrameAllocator, overloads included. */
class Allocator
{
public:
    using Factory = GraphicsAllocation* (*)(void*) noexcept;
    virtual ~Allocator() = default;
    virtual GraphicsResult<GraphicsAllocationSlice> allocate(std::size_t, std::size_t) noexcept = 0;
    virtual GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin, std::size_t, Factory, void*) noexcept = 0;
    virtual GraphicsResult<GraphicsAllocationRef> admitExternal(const GraphicsAllocationRef&) noexcept = 0;
    virtual GraphicsImportDecision classifyImport(const GraphicsAllocation&) const noexcept = 0;
    virtual GraphicsResult<std::size_t> rebindExternal(const GraphicsAllocationRef* const*, std::size_t) noexcept = 0;
    virtual bool isConnected() const noexcept = 0;
    virtual bool isManaged() const noexcept = 0;
    virtual std::uint64_t domainId() const noexcept = 0;
};

class ContextSource
{
public:
    virtual ~ContextSource() = default;
    virtual GraphicsResult<GraphicsFrameContext> beginFrame(std::size_t) noexcept = 0;
    virtual std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept = 0;
};
} // namespace Frozen

namespace {

/**
 * Compares two aggregates field by field. @p fields names every field, so a swap of two
 * fields of one type is found, and binds them all, so a new field does not compile.
 */
template <typename Current, typename Expected, typename Fields>
void checkFields(const Fields fields)
{
    static_assert(sizeof(Current) == sizeof(Expected));
    static_assert(alignof(Current) == alignof(Expected));
    using CurrentTie = decltype(fields(std::declval<Current&>()));
    using ExpectedTie = decltype(fields(std::declval<Expected&>()));
    static_assert(std::is_same_v<CurrentTie, ExpectedTie>, "a field changed its type");
    Current current{};
    Expected expected{};
    const auto offsets = [&](auto& object) {
        return std::apply(
            [&](auto&... field) {
                return std::vector<std::ptrdiff_t>{
                    reinterpret_cast<const char*>(&field) - reinterpret_cast<const char*>(&object)...};
            },
            fields(object));
    };
    assert(offsets(current) == offsets(expected));
}

template <typename Payload>
void checkResource()
{
    checkFields<GraphicsResource<Payload>, Frozen::Resource<Payload>>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3] = v;
        return std::tie(v.descriptor, v.payload, v.initialView);
    });
    static_assert(sizeof(GraphicsResourceList<Payload>) == sizeof(Frozen::ResourceList<Payload>));
}

void checkAggregates()
{
    checkFields<MeasurementFieldDescriptor, Frozen::Field>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6] = v;
        return std::tie(v.id, v.displayName, v.unitSymbol, v.domain, v.sampleKind, v.bitsPerSample);
    });
    checkFields<GraphicsImage, Frozen::Image>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6, f7, f8, f9, f10] = v;
        return std::tie(v.pixels, v.width, v.height, v.stride, v.bitsPerPixel, v.declaredMonoSourceBits,
            v.sourceFormat, v.pixelFormat, v.bitAlignment, v.frameSequence);
    });
    checkFields<RangeFrame, Frozen::Range>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17, f18,
            f19, f20, f21, f22, f23, f24, f25, f26, f27, f28, f29, f30] = v;
        return std::tie(v.width, v.height, v.lengthUnit, v.xScale, v.yScale, v.zScale, v.xOffset, v.yOffset,
            v.zOffset, v.xyCoordinateMode, v.zValues, v.xValues, v.yValues, v.validMask, v.intensityValidMask,
            v.confidenceValidMask, v.intensity, v.confidence, v.rangeRaw, v.intensityRaw, v.confidenceRaw,
            v.rgb, v.rangeBits, v.intensityBits, v.confidenceBits, v.rangeField, v.intensityField,
            v.confidenceField, v.sensorType, v.frameId);
    });
    checkFields<ScalarField, Frozen::Scalars>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3] = v;
        return std::tie(v.name, v.values, v.descriptor);
    });
    checkFields<PointCloudData, Frozen::Cloud>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4] = v;
        return std::tie(v.coordinateUnit, v.xyz, v.rgb, v.scalarFields);
    });
    checkFields<SurfaceMeshData, Frozen::Surface>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6] = v;
        return std::tie(v.coordinateUnit, v.xyz, v.triangles, v.scalars, v.rgb, v.scalarFields);
    });
    checkFields<InitialView3D, Frozen::View>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4] = v;
        return std::tie(v.lookDirection, v.viewUp, v.distanceScale, v.parallelProjection);
    });
    checkFields<GraphicsResourceDescriptor, Frozen::Descriptor>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6, f7] = v;
        return std::tie(v.id, v.displayName, v.groupId, v.registeredResourceId, v.registration,
            v.sourceGridResourceId, v.capture);
    });
    checkFields<GraphicsCaptureTime, Frozen::Time>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3] = v;
        return std::tie(v.ticks, v.ticksPerSecond, v.clock);
    });
    checkFields<GraphicsRegionOffset, Frozen::Region>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2] = v;
        return std::tie(v.x, v.y);
    });
    checkFields<GraphicsPose, Frozen::Pose>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2] = v;
        return std::tie(v.rotation, v.translation);
    });
    checkFields<GraphicsCameraCalibration, Frozen::Calibration>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5] = v;
        return std::tie(v.focalLength, v.principalPoint, v.distortionModel, v.distortion, v.stereoBaseline);
    });
    checkFields<GraphicsCamera, Frozen::Camera>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4] = v;
        return std::tie(v.vendor, v.model, v.serialNumber, v.calibration);
    });
    checkFields<GraphicsAttribute, Frozen::Attribute>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6] = v;
        return std::tie(v.name, v.unit, v.type, v.integer, v.real, v.text);
    });
    checkFields<GraphicsCaptureInfo, Frozen::Capture>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6, f7] = v;
        return std::tie(v.time, v.content, v.region, v.pose, v.poseReferenceId, v.camera, v.attributes);
    });
    checkFields<GraphicsFrameMetadata, Frozen::Metadata>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5] = v;
        return std::tie(v.sourceName, v.cohortId, v.frameId, v.frameIndex, v.attributes);
    });
    checkFields<GraphicsFrameFileOrigin, Frozen::FileOrigin>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2] = v;
        return std::tie(v.loaded, v.component);
    });
    checkFields<GraphicsFrameContent, Frozen::Content>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3, f4, f5, f6, f7, f8] = v;
        return std::tie(v.images, v.ranges, v.pointClouds, v.surfaces, v.metadata, v.fileOrigin, v.reservedRecords,
            v.extension);
    });
    checkFields<GraphicsSourceDescriptor, Frozen::Source>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3] = v;
        return std::tie(v.index, v.id, v.displayName);
    });
    checkFields<GraphicsAllocationSlice, Frozen::Slice>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2, f3] = v;
        return std::tie(v.backing, v.offset, v.size);
    });
    checkFields<GraphicsImportDecision, Frozen::Decision>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2] = v;
        return std::tie(v.action, v.reason);
    });
    checkFields<GraphicsAllocationAdmission, Frozen::Admission>([](auto& v) {
        [[maybe_unused]] auto& [f1, f2] = v;
        return std::tie(v.domainId, v.release);
    });
    checkResource<GraphicsImage>();
    checkResource<RangeFrame>();
    checkResource<PointCloudData>();
    checkResource<SurfaceMeshData>();
}

static_assert(sizeof(GraphicsAllocationRef) == sizeof(void*));
static_assert(sizeof(GraphicsAllocationLifeRef) == sizeof(void*));
static_assert(sizeof(GraphicsAllocationLife) == sizeof(Frozen::Life));
static_assert(sizeof(GraphicsAllocation) == sizeof(Frozen::Allocation));
static_assert(sizeof(GraphicsResult<GraphicsAllocationSlice>) == sizeof(Frozen::Result));
static_assert(sizeof(GraphicsSpan<float>) == sizeof(Frozen::Span));
static_assert(sizeof(GraphicsAttributeList) == sizeof(Frozen::AttributeList));
static_assert(sizeof(GraphicsReservedRecords) == sizeof(std::vector<GraphicsAllocationRef>));
static_assert(sizeof(GraphicsFrame) == sizeof(std::shared_ptr<const GraphicsFrameContent>));
static_assert(sizeof(GraphicsFrameContext) == sizeof(Frozen::Context));
static_assert(sizeof(GraphicsFrameContentPool) == sizeof(Frozen::Pool));
static_assert(sizeof(GraphicsFrameAllocator) == sizeof(void*));
static_assert(sizeof(GraphicsFrameContextSource) == sizeof(void*));

// Enumerators keep their values; a new one is only appended.
template <typename Enum>
constexpr int value(const Enum enumerator) noexcept { return static_cast<int>(enumerator); }
static_assert(value(GraphicsFrameError::ClassRefused) == 9 && sizeof(GraphicsFrameError) == 1);
static_assert(value(GraphicsAllocationOrigin::Borrowed) == 3 && sizeof(GraphicsAllocationOrigin) == 1);
static_assert(value(GraphicsAllocationState::Published) == 1 && sizeof(GraphicsAllocationState) == 1);
static_assert(value(GraphicsImportAction::Invalid) == 3 && value(GraphicsMaterializeReason::UnattributedBorrow) == 4);
static_assert(value(GraphicsImagePixelFormat::Mono16) == 5 && value(GraphicsImagePixelFormat::RGB24) == 8
              && value(GraphicsImagePixelFormat::BayerGR8) == 36 && value(GraphicsImagePixelFormat::BiColorRGBG8) == 56
              && value(GraphicsImagePixelFormat::Raw) == 68 && value(GraphicsImagePixelFormat::Mono32Float) == 71);
static_assert(value(GraphicsImageBitAlignment::MostSignificant) == 2);
static_assert(value(GraphicsImageRegistration::RangeRegisteredToImage) == 3);
static_assert(value(GraphicsFrameComponent::Surface) == 8);
static_assert(value(GraphicsClock::Utc) == 3 && sizeof(GraphicsClock) == 1);
static_assert(value(GraphicsContentKind::Range) == 4 && value(GraphicsContentKind::Multispectral) == 9
              && sizeof(GraphicsContentKind) == 1);
static_assert(value(GraphicsDistortionModel::BrownConrady) == 1 && sizeof(GraphicsDistortionModel) == 1);
static_assert(value(GraphicsAttributeType::Text) == 3 && sizeof(GraphicsAttributeType) == 1);
static_assert(value(GraphicsLengthUnit::Unspecified) == 3 && value(RangeFrameXYCoordinateMode::ExplicitXY) == 2);
static_assert(value(MeasurementValueDomain::Displayed) == 4 && value(MeasurementSampleKind::Scalar) == 3);

struct Calls
{
    int allocate = 0, admitNew = 0, admitExisting = 0, classify = 0, rebind = 0;
    int connected = 0, managed = 0, domain = 0, publish = 0, destroy = 0, whole = 0, begin = 0, sourcePool = 0;
};
Calls calls;

/** Storage created by a plugin that was built with the frozen layout. */
class PluginAllocation final : public Frozen::Allocation
{
public:
    explicit PluginAllocation(const std::size_t bytes)
        : Allocation(static_cast<std::byte*>(::operator new(bytes, std::align_val_t(64))), bytes)
    {
    }
    [[nodiscard]] bool attributesWholeBlock() const noexcept override { ++calls.whole; return true; }

private:
    void destroy() noexcept override
    {
        ++calls.destroy;
        ::operator delete(m_base, std::align_val_t(64));
        delete this;
    }
    void onPublish() noexcept override { ++calls.publish; }
};

/** Hides the dynamic type from the optimizer, as a library boundary does. */
template <typename To, typename From>
To* acrossBoundary(From* const object)
{
    void* volatile opaque = object;
    return reinterpret_cast<To*>(opaque);
}

class PluginAllocator final : public Frozen::Allocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, std::size_t) noexcept override
    {
        ++calls.allocate;
        Frozen::Allocation* const allocation = new PluginAllocation(bytes);
        return GraphicsAllocationSlice{
            GraphicsAllocationRef::adoptNew(acrossBoundary<GraphicsAllocation>(allocation)), 0U, bytes};
    }
    GraphicsResult<GraphicsAllocationRef> admitExternal(
        GraphicsAllocationOrigin, std::size_t, Factory, void*) noexcept override
    {
        ++calls.admitNew;
        return GraphicsFrameError::Capacity;
    }
    GraphicsResult<GraphicsAllocationRef> admitExternal(const GraphicsAllocationRef&) noexcept override
    {
        ++calls.admitExisting;
        return GraphicsFrameError::Disconnected;
    }
    GraphicsImportDecision classifyImport(const GraphicsAllocation&) const noexcept override
    {
        ++calls.classify;
        return {GraphicsImportAction::Rebind, GraphicsMaterializeReason::DetachRequested};
    }
    GraphicsResult<std::size_t> rebindExternal(const GraphicsAllocationRef* const*, const std::size_t count) noexcept override
    {
        ++calls.rebind;
        return count;
    }
    bool isConnected() const noexcept override { ++calls.connected; return true; }
    bool isManaged() const noexcept override { ++calls.managed; return true; }
    std::uint64_t domainId() const noexcept override { ++calls.domain; return 11U; }
};

class PluginSource final : public Frozen::ContextSource
{
public:
    GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t bytes) noexcept override
    {
        ++calls.begin;
        return bytes == 5U ? GraphicsFrameError::NoReadyCredit : GraphicsFrameError::InvalidInput;
    }
    std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override
    {
        ++calls.sourcePool;
        return nullptr;
    }
};

/** Each current inline call must reach the same function of an object built with the frozen layout. */
void checkCallsAcrossBoundary()
{
    auto plugin = std::make_shared<PluginAllocator>();
    Frozen::Allocator* const frozen = plugin.get();
    GraphicsFrameContext context(
        std::shared_ptr<GraphicsFrameAllocator>(plugin, acrossBoundary<GraphicsFrameAllocator>(frozen)));
    {
        GraphicsFrameAssembler builder(context);
        auto region = builder.reserve<std::uint8_t>(6U);
        assert(region && calls.allocate == 1);
        for (std::size_t index = 0; index < 6U; ++index) region.value()[index] = static_cast<std::uint8_t>(index);
        const std::uint8_t* const samples = region.value().data();
        GraphicsImage image;
        image.pixels = builder.seal(std::move(region).value());

        Frozen::Span raw{};
        std::memcpy(&raw, &image.pixels, sizeof(raw));
        assert(raw.allocation == image.pixels.allocation().get() && raw.data == samples && raw.size == 6U);

        image.width = 3;
        image.height = 2;
        image.stride = 3;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        builder.addImage("image", image);
        image = {};
        auto published = std::move(builder).publish();
        assert(published && calls.publish == 1 && calls.managed > 0 && calls.domain > 0);

        const GraphicsAllocation* const allocation =
            published.value().firstImage()->payload.pixels.allocation().get();
        assert(allocation->capacity() == 6U && allocation->generation() == 7U && allocation->domainId() == 11U);
        assert(allocation->origin() == GraphicsAllocationOrigin::Managed);
        assert(allocation->state() == GraphicsAllocationState::Published && allocation->referenceCount() == 1U);
        assert(allocation->attributesWholeBlock() && calls.whole == 1);
        const GraphicsAllocationLifeRef life = allocation->life();
        assert(life.alive());
        const auto decision = context.classifyImport(*allocation);
        assert(calls.classify == 1 && decision.action == GraphicsImportAction::Rebind
               && decision.reason == GraphicsMaterializeReason::DetachRequested);
        assert(calls.destroy == 0);
        published = GraphicsFrameError::None;
        assert(calls.destroy == 1 && !life.alive());
    }
    assert(context.admitExternal(GraphicsAllocationOrigin::Adopted, 1U, nullptr, nullptr).error()
           == GraphicsFrameError::Capacity && calls.admitNew == 1);
    assert(context.admitExternal(GraphicsAllocationRef()).error() == GraphicsFrameError::Disconnected
           && calls.admitExisting == 1);
    assert(context.rebindExternal(nullptr, 3U).value() == 3U && calls.rebind == 1);
    assert(context.isConnected() && calls.connected == 1);

    PluginSource source;
    Frozen::ContextSource* const frozenSource = &source;
    assert(GraphicsFrameContextAccess::beginFrame(*acrossBoundary<GraphicsFrameContextSource>(frozenSource), 5U).error()
           == GraphicsFrameError::NoReadyCredit && calls.begin == 1);
    assert(!GraphicsFrameContextAccess::contentPool(*acrossBoundary<GraphicsFrameContextSource>(frozenSource))
           && calls.sourcePool == 1);
}

} // namespace

int main()
{
    checkAggregates();
    checkCallsAcrossBoundary();
    return 0;
}
