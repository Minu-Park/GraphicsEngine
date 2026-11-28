#include "GraphicsSaveSnapshot.h"

#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/range/RangeFrameImageConverter.h"

#include <algorithm>
#include <utility>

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
bool needsOverride(const GraphicsResourceView<GraphicsResource<T>> resources,
                   const std::string& id,
                   const std::shared_ptr<const T>& payload,
                   const std::optional<InitialView3D>& view)
{
    if (!payload || !payload->isValid())
    {
        return false;
    }
    const GraphicsResource<T>* base = findResource(resources, id);
    return base != nullptr
        && (payload.get() != &base->payload || base->initialView != view);
}

template <typename T>
void applyOverride(GraphicsResourceList<T>& resources,
                   const std::string& id,
                   const std::shared_ptr<const T>& payload,
                   const std::optional<InitialView3D>& view)
{
    if (!payload || !payload->isValid())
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
    it->payload = *payload;
    it->initialView = view;
}

template <typename T>
void appendSelection(const GraphicsResourceView<GraphicsResource<T>> source,
                     const std::string& id,
                     const std::shared_ptr<const T>& payload,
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
    if (payload && payload->isValid())
    {
        resource.payload = *payload;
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
        return rangeFrame != nullptr && rangeFrame->isValid();
    case GraphicsSaveImageKind::QImageSource:
    case GraphicsSaveImageKind::CapturedImage:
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
    if (kind == GraphicsSaveImageKind::QImageSource
        || kind == GraphicsSaveImageKind::CapturedImage)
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
    case GraphicsImagePixelFormat::Mono10Packed:
    case GraphicsImagePixelFormat::Mono12Packed:
    case GraphicsImagePixelFormat::Mono14Packed:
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
    case GraphicsSaveImageKind::CapturedImage:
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
    if (kind == GraphicsSaveImageKind::CapturedImage)
    {
        return sourceImage;
    }
    if (kind == GraphicsSaveImageKind::NativeImage)
    {
        // A local buffer keeps the prepared snapshot independent of live
        // backdrop conversion state and is safe to move to a save worker later.
        QImage conversionBuffer;
        const QImage decoded = NativeImageConversion::convertGraphicsImageToQImage(
            *nativeImage, conversionBuffer, QSize(), kSaveRenderThreads,
            NativeImageConversion::kAllRgbChannels, scalarWindow);
        ImageDisplayTransform transform;
        transform.setSourceImage(
            decoded, NativeImageConversion::declaredMonoSourceBitsFor(*nativeImage));
        transform.setView(colorView);
        return transform.displayImage();
    }
    QImage source;
    if (kind == GraphicsSaveImageKind::RangeFrameSource)
    {
        RangeFrameImageConverter converter;
        source = converter.convert(*rangeFrame, rangeChannel, rangeOptions);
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
    GraphicsFrameBuilder builder(GraphicsFrameContext::local());
    builder.revise(*frame);
    applyOverride(builder.content().ranges, selected.rangeId, selected.range, selected.rangeView);
    applyOverride(builder.content().pointClouds, selected.pointCloudId,
                  selected.pointCloud, selected.pointCloudView);
    applyOverride(builder.content().surfaces, selected.surfaceId,
                  selected.surface, selected.surfaceView);
    auto published = std::move(builder).publish();
    return published ? std::move(published).value() : GraphicsFrame{};
}

GraphicsFrame GraphicsSaveSnapshot::materializeSelection() const
{
    if (frame == nullptr)
    {
        return {};
    }
    GraphicsFrameBuilder builder(GraphicsFrameContext::local());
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
    closeReferences(content.pointClouds);
    closeReferences(content.surfaces);
    auto published = std::move(builder).publish();
    return published ? std::move(published).value() : GraphicsFrame{};
}
