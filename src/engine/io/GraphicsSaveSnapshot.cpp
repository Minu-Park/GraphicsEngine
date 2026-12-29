#include "GraphicsSaveSnapshot.h"

#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/io/GraphicsSaveScratchAccounting.h"
#include "engine/range/RangeFrameImageConverter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>
#include <type_traits>

namespace
{
/**
 * Initial OpenMP budget for one save conversion. A save worker must leave CPU
 * for live presentation; tune only with #428 S4 p95/FPS/RSS evidence.
 */
constexpr int kSaveRenderThreads = 2;

template <typename T>
const GraphicsResource<T>* findResource(
    const GraphicsResourceView<GraphicsResource<T>> resources,
    const std::string& id)
{
    if (id.empty()) return nullptr;
    const auto it = std::find_if(resources.cbegin(), resources.cend(), [&id](const auto& resource)
    {
        return resource.descriptor.id == id;
    });
    return it == resources.cend() ? nullptr : &*it;
}

template <typename T>
const T* selectedPayload(const std::shared_ptr<const T>& payload) noexcept
{
    return payload.get();
}

inline const RangeFrame* selectedPayload(const GraphicsRangeHandle& payload) noexcept
{
    return payload ? &*payload : nullptr;
}

template <typename T, typename Selected>
bool needsOverride(const GraphicsResourceView<GraphicsResource<T>> resources,
                   const std::string& id,
                   const Selected& payload,
                   const std::optional<InitialView3D>& view)
{
    const T* const selected = selectedPayload(payload);
    if (!selected || !selected->isValid())
    {
        return false;
    }
    const GraphicsResource<T>* base = findResource(resources, id);
    return base != nullptr
        && (selected != &base->payload || base->initialView != view);
}

/** A replaced measurement plane is derived data, not an alias of an unchanged original sample array. */
template <typename T>
void setSelectedPayload(GraphicsResource<T>& resource, const T& payload)
{
    if constexpr (std::is_same_v<T, RangeFrame>)
    {
        const auto& old = resource.payload;
        if (old.width != payload.width || old.height != payload.height || old.zValues.data() != payload.zValues.data()
            || old.zValues.size() != payload.zValues.size())
        {
            // Retain original provenance even when a new measurement is not an exact view.
            auto& sources = resource.descriptor.derivedFromSources;
            for (const auto& alias : resource.descriptor.sampleAliases)
                if (std::none_of(sources.begin(), sources.end(), [&](const auto& source) {
                        return source.sourceComponentId == alias.sourceComponentId
                            && (!source.partIndex || *source.partIndex == alias.partIndex);
                    }))
                    sources.push_back({alias.sourceComponentId, alias.partIndex});
            resource.descriptor.sampleAliases.clear();
        }
    }
    resource.payload = payload;
}

template <typename T, typename Selected>
void applyOverride(GraphicsResourceList<T>& resources,
                   const std::string& id,
                   const Selected& payload,
                   const std::optional<InitialView3D>& view)
{
    const T* const selected = selectedPayload(payload);
    if (!selected || !selected->isValid())
    {
        return;
    }
    const auto it = std::find_if(resources.begin(), resources.end(), [&id](const auto& resource)
    {
        return resource.descriptor.id == id;
    });
    if (it == resources.end())
    {
        return;
    }
    setSelectedPayload(*it, *selected);
    it->initialView = view;
}

template <typename T, typename Selected>
void appendSelection(const GraphicsResourceView<GraphicsResource<T>> source,
                     const std::string& id,
                     const Selected& payload,
                     const std::optional<InitialView3D>& view,
                     GraphicsResourceList<T>& destination)
{
    if (id.empty())
    {
        return;
    }
    const GraphicsResource<T>* base = findResource(source, id);
    if (base == nullptr)
    {
        return;
    }
    GraphicsResource<T> resource = *base;
    const T* const selected = selectedPayload(payload);
    if (selected && selected->isValid())
    {
        setSelectedPayload(resource, *selected);
        resource.initialView = view;
    }
    destination.push_back(std::move(resource));
}
} // namespace

bool GraphicsSaveImageSource::isValid() const noexcept
{
    switch (kind)
    {
    case GraphicsSaveImageKind::NativeImage:
        return nativeImage.has_value() && nativeImage->isValid();
    case GraphicsSaveImageKind::RangeFrameSource:
        return rangeFrame && rangeFrame->isValid();
    case GraphicsSaveImageKind::QImageSource:
        return !sourceImage.isNull();
    case GraphicsSaveImageKind::None:
        break;
    }
    return false;
}

bool GraphicsSaveImageSource::isWideScalar() const noexcept
{
    return kind == GraphicsSaveImageKind::NativeImage
        && nativeImage.has_value() && graphicsImageHasWideScalar(nativeImage->pixelFormat);
}

bool GraphicsSaveImageSource::isGrayscale() const
{
    if (kind == GraphicsSaveImageKind::QImageSource)
    {
        // Declared container color model only: QImage::isGrayscale() may scan
        // every pixel, which must not happen before the Save dialog opens.
        switch (sourceImage.format())
        {
        case QImage::Format_Grayscale8:
        case QImage::Format_Grayscale16:
        case QImage::Format_Mono:
        case QImage::Format_MonoLSB:
        case QImage::Format_Alpha8:
            return true;
        case QImage::Format_Indexed8:
            return sourceImage.allGray();
        default:
            return false;
        }
    }
    if (kind != GraphicsSaveImageKind::NativeImage || !nativeImage.has_value())
    {
        return false;
    }
    switch (nativeImage->pixelFormat)
    {
    case GraphicsImagePixelFormat::Mono8:
    case GraphicsImagePixelFormat::Mono10:
    case GraphicsImagePixelFormat::Mono12:
    case GraphicsImagePixelFormat::Mono14:
    case GraphicsImagePixelFormat::Mono16:
    case GraphicsImagePixelFormat::Mono32:
    case GraphicsImagePixelFormat::Binary:
    case GraphicsImagePixelFormat::Mono32Signed:
    case GraphicsImagePixelFormat::Mono32Float:
        return true;
    default:
        return false;
    }
}

QSize GraphicsSaveImageSource::size() const
{
    switch (kind)
    {
    case GraphicsSaveImageKind::NativeImage:
        return nativeImage.has_value() ? QSize(nativeImage->width, nativeImage->height) : QSize{};
    case GraphicsSaveImageKind::RangeFrameSource:
        return rangeFrame ? QSize(rangeFrame->width, rangeFrame->height) : QSize{};
    case GraphicsSaveImageKind::QImageSource:
        return sourceImage.size();
    case GraphicsSaveImageKind::None:
        break;
    }
    return {};
}

QImage GraphicsSaveImageSource::render() const
{
    if (!isValid())
    {
        return {};
    }
    if (kind == GraphicsSaveImageKind::NativeImage)
    {
        // A local buffer keeps the prepared snapshot independent of live
        // backdrop conversion state and is safe to move to a save worker later.
        QImage conversionBuffer;
        ImageDisplayTransform transform;
        const auto plan = ImageDisplayPlan::resolve(*nativeImage, colorView);
        transform.setNativeSourceImage(*nativeImage, plan, conversionBuffer, {}, kSaveRenderThreads, scalarWindow);
        return transform.displayImage();
    }
    QImage source;
    if (kind == GraphicsSaveImageKind::RangeFrameSource)
    {
        RangeFrameImageConverter converter;
        source = converter.convert(rangeFrame, rangeChannel, rangeOptions);
    }
    else
    {
        source = sourceImage;
    }
    ImageDisplayTransform transform;
    transform.setSourceImage(source);
    transform.setView(colorView);
    return transform.displayImage();
}

bool GraphicsSaveSnapshot::hasFrame() const noexcept
{
    return frame != nullptr && frame->isValid();
}

bool GraphicsSaveSnapshot::hasFrameOverrides() const
{
    if (frame == nullptr)
    {
        return false;
    }
    return needsOverride(frame->ranges(), selected.rangeId, selected.range, selected.rangeView)
        || needsOverride(frame->pointClouds(), selected.pointCloudId,
                         selected.pointCloud, selected.pointCloudView)
        || needsOverride(frame->surfaces(), selected.surfaceId,
                         selected.surface, selected.surfaceView);
}

GraphicsFrame GraphicsSaveSnapshot::materializeFrame() const
{
    if (frame == nullptr)
    {
        return {};
    }
    if (!hasFrameOverrides())
    {
        return *frame;
    }
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    builder.revise(*frame);
    applyOverride(builder.content().ranges, selected.rangeId, selected.range, selected.rangeView);
    applyOverride(builder.content().pointClouds, selected.pointCloudId,
                  selected.pointCloud, selected.pointCloudView);
    applyOverride(builder.content().surfaces, selected.surfaceId,
                  selected.surface, selected.surfaceView);
    auto published = std::move(builder).publish();
    if (!published)
    {
        return {};
    }
    noteGraphicsSaveScratchMaterializeFrame(*frame, published.value());
    return std::move(published).value();
}

GraphicsFrame GraphicsSaveSnapshot::materializeSelection() const
{
    if (frame == nullptr)
    {
        return {};
    }
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    auto& content = builder.content();
    content.metadata = frame->metadata();
    appendSelection(frame->ranges(), selected.rangeId, selected.range,
                    selected.rangeView, content.ranges);
    appendSelection(frame->pointClouds(), selected.pointCloudId, selected.pointCloud,
                    selected.pointCloudView, content.pointClouds);
    appendSelection(frame->surfaces(), selected.surfaceId, selected.surface,
                    selected.surfaceView, content.surfaces);
    const auto closeReferences = [&content](auto& resources) {
        for (auto& resource : resources) {
            auto& id = resource.descriptor.sourceGridResourceId;
            if (!id.empty() && std::none_of(content.ranges.begin(), content.ranges.end(),
                [&id](const auto& range) { return range.descriptor.id == id; })) id.clear();
        }
    };
    // Keep the original components referenced by the selected interpreted
    // resources, whether their samples are exact aliases or derived values.
    const auto retainSource = [&](const auto& reference) {
        if (std::any_of(content.sourceComponents.begin(), content.sourceComponents.end(),
            [&](const auto& source) { return source.descriptor.id == reference.sourceComponentId; })) return true;
        const auto* source = findResource(frame->sourceComponents(), reference.sourceComponentId);
        if (!source) return false;
        content.sourceComponents.push_back(*source);
        return true;
    };
    const auto retainSources = [&](const auto& resources) {
        for (const auto& resource : resources)
        {
            for (const auto& alias : resource.descriptor.sampleAliases) if (!retainSource(alias)) return false;
            for (const auto& source : resource.descriptor.derivedFromSources) if (!retainSource(source)) return false;
        }
        return true;
    };
    if (!retainSources(content.ranges) || !retainSources(content.pointClouds) || !retainSources(content.surfaces))
        return {};
    closeReferences(content.pointClouds);
    closeReferences(content.surfaces);
    auto published = std::move(builder).publish();
    if (!published)
    {
        return {};
    }
    noteGraphicsSaveScratchMaterializeSelection(*frame, published.value());
    return std::move(published).value();
}

namespace
{
struct ScratchAlloc
{
    const GraphicsAllocation* address = nullptr;
    std::uint32_t generation = 0;
    std::size_t capacity = 0;
};

struct ScratchCounters
{
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> copies{0};
    std::atomic<std::uint64_t> bytes{0};
};

ScratchCounters g_materializeFrame;
ScratchCounters g_materializeSelection;
ScratchCounters g_pointCloudExport;
ScratchCounters g_surfaceExport;
ScratchCounters g_geometryPreview;

template <typename Object>
void collectScratch(const Object& object, std::array<ScratchAlloc, 128>& found, std::size_t& count) noexcept
{
    auto visit = [&](const auto& span, std::size_t, std::size_t) noexcept {
        if (count >= found.size() || span.empty() || !span.allocation())
        {
            return;
        }
        const GraphicsAllocation* const address = span.allocation().get();
        const std::uint32_t generation = span.allocation()->generation();
        for (std::size_t index = 0; index < count; ++index)
        {
            if (found[index].address == address && found[index].generation == generation)
            {
                return;
            }
        }
        found[count++] = ScratchAlloc{address, generation, span.allocation()->capacity()};
    };
    graphics_frame_detail::forEachSpan(object, visit);
}

template <typename Object>
void noteFresh(ScratchCounters& site, const Object& object) noexcept
{
    std::array<ScratchAlloc, 128> found{};
    std::size_t count = 0;
    collectScratch(object, found, count);
    std::uint64_t bytes = 0;
    for (std::size_t index = 0; index < count; ++index)
    {
        bytes += static_cast<std::uint64_t>(found[index].capacity);
    }
    site.calls.fetch_add(1, std::memory_order_relaxed);
    site.copies.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
    site.bytes.fetch_add(bytes, std::memory_order_relaxed);
}

void noteDelta(ScratchCounters& site, const GraphicsFrame& source, const GraphicsFrame& published) noexcept
{
    std::array<ScratchAlloc, 128> before{};
    std::array<ScratchAlloc, 128> after{};
    std::size_t beforeCount = 0;
    std::size_t afterCount = 0;
    collectScratch(source, before, beforeCount);
    collectScratch(published, after, afterCount);
    std::uint64_t copies = 0;
    std::uint64_t bytes = 0;
    for (std::size_t index = 0; index < afterCount; ++index)
    {
        const ScratchAlloc& item = after[index];
        bool shared = false;
        for (std::size_t prior = 0; prior < beforeCount; ++prior)
        {
            if (before[prior].address == item.address && before[prior].generation == item.generation)
            {
                shared = true;
                break;
            }
        }
        if (!shared)
        {
            ++copies;
            bytes += static_cast<std::uint64_t>(item.capacity);
        }
    }
    site.calls.fetch_add(1, std::memory_order_relaxed);
    site.copies.fetch_add(copies, std::memory_order_relaxed);
    site.bytes.fetch_add(bytes, std::memory_order_relaxed);
}

GraphicsSaveScratchSite snapshotSite(const ScratchCounters& site)
{
    GraphicsSaveScratchSite result;
    result.calls = site.calls.load(std::memory_order_relaxed);
    result.copies = site.copies.load(std::memory_order_relaxed);
    result.bytes = site.bytes.load(std::memory_order_relaxed);
    return result;
}

void resetSite(ScratchCounters& site)
{
    site.calls.store(0, std::memory_order_relaxed);
    site.copies.store(0, std::memory_order_relaxed);
    site.bytes.store(0, std::memory_order_relaxed);
}
} // namespace

void resetGraphicsSaveScratchTotals()
{
    resetSite(g_materializeFrame);
    resetSite(g_materializeSelection);
    resetSite(g_pointCloudExport);
    resetSite(g_surfaceExport);
    resetSite(g_geometryPreview);
}

GraphicsSaveScratchTotals graphicsSaveScratchTotals()
{
    GraphicsSaveScratchTotals totals;
    totals.materializeFrame = snapshotSite(g_materializeFrame);
    totals.materializeSelection = snapshotSite(g_materializeSelection);
    totals.pointCloudExport = snapshotSite(g_pointCloudExport);
    totals.surfaceExport = snapshotSite(g_surfaceExport);
    totals.geometryPreview = snapshotSite(g_geometryPreview);
    return totals;
}

void noteGraphicsSaveScratchMaterializeFrame(const GraphicsFrame& source, const GraphicsFrame& published)
{
    noteDelta(g_materializeFrame, source, published);
}

void noteGraphicsSaveScratchMaterializeSelection(const GraphicsFrame& source, const GraphicsFrame& published)
{
    noteDelta(g_materializeSelection, source, published);
}

void noteGraphicsSaveScratchPointCloud(const PointCloudData& cloud)
{
    noteFresh(g_pointCloudExport, cloud);
}

void noteGraphicsSaveScratchSurface(const SurfaceMeshData& mesh)
{
    noteFresh(g_surfaceExport, mesh);
}

void noteGraphicsSaveScratchPreview(const RangeFrame& range)
{
    noteFresh(g_geometryPreview, range);
}
