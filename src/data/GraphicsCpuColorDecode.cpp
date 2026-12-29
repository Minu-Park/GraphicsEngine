#include "data/GraphicsCpuColorDecode.h"

#include "data/detail/ColorDecodeRows.h"
#include "data/detail/Rgb10p32Rows.h"
#include "data/detail/Ycbcr411Rows.h"
#include "data/detail/YcbcrRgbRows.h"
#include "data/detail/Ycbcr420Rows.h"
#include "engine/GraphicsFrameInternals.h"

#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
namespace {
using graphics::detail::ColorRaster;

[[nodiscard]] std::optional<ColorRaster> describe(
    const GraphicsImage& source, const ColorDecodeOptions& options) noexcept
{
    if (!source.isValid() || (options.rgbMask & ~0x07U)) return std::nullopt;
    const auto rect = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (rect.x < 0 || rect.y < 0 || rect.width <= 0 || rect.height <= 0
        || rect.width > source.width || rect.height > source.height
        || rect.x > source.width - rect.width || rect.y > source.height - rect.height)
        return std::nullopt;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? rect.width : options.outputWidth;
    const int height = natural ? rect.height : options.outputHeight;
    if (width <= 0 || height <= 0) return std::nullopt;
    return ColorRaster{rect.x, rect.y, rect.width, rect.height, width, height, options.rgbMask};
}

template <class Rows>
GraphicsResult<GraphicsImage> render(GraphicsFrameContext& context, const GraphicsImage& source,
    const ColorRaster& raster, int pixelBytes, GraphicsImagePixelFormat format, const Rows& rows)
{
    if (raster.outputWidth > (std::numeric_limits<int>::max)() / pixelBytes)
        return GraphicsFrameError::Capacity;
    const int stride = raster.outputWidth * pixelBytes;
    const auto rowBytes = static_cast<std::size_t>(stride);
    if (static_cast<std::size_t>(raster.outputHeight) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
        return GraphicsFrameError::Capacity;
    try
    {
        GraphicsFrameAssembler builder(context);
        auto reservation = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(raster.outputHeight));
        if (!reservation) return reservation.error();
        auto output = std::move(reservation).value();
        for (int y = 0; y < raster.outputHeight; ++y)
            rows.write(y, output.data() + static_cast<std::size_t>(y) * rowBytes);
        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = raster.outputWidth;
        image.height = raster.outputHeight;
        image.stride = stride;
        image.pixelFormat = format;
        image.bitsPerPixel = pixelBytes * 8;
        image.frameSequence = source.frameSequence;
        builder.addImage("decoded", std::move(image));
        auto published = std::move(builder).publish();
        if (!published) return published.error();
        return published.value().images().front().payload;
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}
template<class Rows>
GraphicsResult<GraphicsFrame> deriveSourceRows(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    const auto sources = frame.sourceComponents();
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& resource) {
        return resource.descriptor.id == sourceId;
    });
    if (source == sources.end() || imageId.empty()) return GraphicsFrameError::InvalidInput;
    const auto alreadyNamed = [&](const auto& resources) {
        return std::any_of(resources.begin(), resources.end(), [&](const auto& resource) {
            return resource.descriptor.id == imageId;
        });
    };
    if (alreadyNamed(frame.images()) || alreadyNamed(frame.ranges())
        || alreadyNamed(frame.pointClouds()) || alreadyNamed(frame.surfaces()) || alreadyNamed(sources))
        return GraphicsFrameError::InvalidInput;
    const auto rows = Rows::describe(source->payload);
    if (!rows) return GraphicsFrameError::InvalidInput;
    if (rows->width > (std::numeric_limits<int>::max)() / rows->pixelBytes())
        return GraphicsFrameError::Capacity;
    const int stride = rows->width * rows->pixelBytes();
    const auto rowBytes = static_cast<std::size_t>(stride);
    if (static_cast<std::size_t>(rows->height) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
        return GraphicsFrameError::Capacity;

    try
    {
        // One output allocation in the caller's existing publication domain.
        // revise shares original spans and retains frame metadata; the
        // output bytes are a derived representation, not an alias.
        GraphicsFrameAssembler builder(context);
        builder.revise(frame);
        auto reservation = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(rows->height));
        if (!reservation) return reservation.error();
        auto output = std::move(reservation).value();
        for (int y = 0; y < rows->height; ++y)
            rows->write(y, output.data() + static_cast<std::size_t>(y) * rowBytes);
        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = rows->width;
        image.height = rows->height;
        image.stride = stride;
        image.pixelFormat = rows->pixelFormat;
        image.packing = rows->packing;
        image.bitsPerPixel = rows->pixelBytes() * 8;
        builder.addImage(imageId, std::move(image), source->descriptor.displayName, source->descriptor.groupId);
        auto& descriptor = builder.content().images.back().descriptor;
        descriptor.capture = source->descriptor.capture;
        descriptor.derivedFromSources.push_back({source->descriptor.id, std::nullopt});
        // These projections retain the same logical pixels. An explicit
        // whole-grid report belongs on the independent image; in a single
        // part, part zero is that same grid. A report for just one RGB plane
        // does not establish coverage of a complete color pixel.
        if (const auto& report = source->descriptor.rasterCoverage; report)
        {
            const auto& layout = source->payload.layout;
            const bool matchingComponent = !report->sourcePartIndex && layout.extent
                && layout.extent->width == static_cast<std::uint64_t>(rows->width)
                && layout.extent->height == static_cast<std::uint64_t>(rows->height);
            const bool matchingSinglePart = layout.parts.size() == 1U && report->sourcePartIndex == 0U;
            if (matchingComponent || matchingSinglePart)
                descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, report->coverage};
        }
        return builder.publish();
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}

} // namespace

GraphicsResult<GraphicsImage> decodeBiColor(GraphicsFrameContext& context,
    const GraphicsImage& source, ColorDecodeOptions options)
{
    const auto& format = graphicsImagePixelFormatInfo(source.pixelFormat);
    if (format.family != GraphicsImagePixelFamily::BiColor)
        return GraphicsFrameError::InvalidInput;
    const auto raster = describe(source, options);
    if (!raster) return GraphicsFrameError::InvalidInput;
    return render(context, source, *raster, 3, GraphicsImagePixelFormat::RGB24,
        graphics::detail::BiColorRows(source, format.cfa, format.componentBits, *raster));
}

GraphicsResult<GraphicsImage> decodeYcbcr422(GraphicsFrameContext& context,
    const GraphicsImage& source, ColorDecodeOptions options)
{
    const auto& format = graphicsImagePixelFormatInfo(source.pixelFormat);
    if (format.family != GraphicsImagePixelFamily::YCbCr422)
        return GraphicsFrameError::InvalidInput;
    const auto raster = describe(source, options);
    if (!raster) return GraphicsFrameError::InvalidInput;
    return render(context, source, *raster, 4, GraphicsImagePixelFormat::RGBA32,
        graphics::detail::Ycbcr422Rows(source.data(), static_cast<std::size_t>(source.stride),
            source.pixelFormat == GraphicsImagePixelFormat::YCbCr422_8_CbYCrY, *raster));
}
bool canDeriveRgbPlanarView(const GraphicsSampleComponent& original) noexcept
{
    return graphics::detail::RgbPlanarRows::describe(original).has_value();
}

GraphicsResult<GraphicsFrame> deriveRgbPlanarView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::RgbPlanarRows>(context, frame, sourceId, imageId);
}

bool canDeriveYcbcr420View(const GraphicsSampleComponent& original) noexcept
{
    return graphics::detail::Ycbcr420Rows::describe(original).has_value();
}

GraphicsResult<GraphicsFrame> deriveYcbcr420View(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::Ycbcr420Rows>(context, frame, sourceId, imageId);
}

bool canDeriveYcbcr422SemiplanarView(const GraphicsSampleComponent& original) noexcept
{
    return graphics::detail::Ycbcr422SemiplanarRows::describe(original).has_value();
}

GraphicsResult<GraphicsFrame> deriveYcbcr422SemiplanarView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::Ycbcr422SemiplanarRows>(context, frame, sourceId, imageId);
}

bool canDeriveBgrAlignedView(const GraphicsSampleComponent& original) noexcept
{
    return graphics::detail::BgrAlignedRows::describe(original).has_value();
}

GraphicsResult<GraphicsFrame> deriveBgrAlignedView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::BgrAlignedRows>(context, frame, sourceId, imageId);
}
bool canDeriveYcbcr411View(const GraphicsSampleComponent& original) noexcept
{
    return graphics::detail::Ycbcr411Rows::describe(original).has_value();
}

GraphicsResult<GraphicsFrame> deriveYcbcr411View(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::Ycbcr411Rows>(context, frame, sourceId, imageId);
}
bool canDeriveRgb10p32View(const GraphicsSampleComponent& source) noexcept
{
    return graphics::detail::Rgb10p32Rows::describe(source).has_value();
}

GraphicsResult<GraphicsFrame> deriveRgb10p32View(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::Rgb10p32Rows>(context,frame,sourceId,imageId);
}

bool canDeriveYcbcrRgbPresentation(const GraphicsSampleComponent& source) noexcept
{
    return graphics::detail::YcbcrRgbRows::describe(source).has_value();
}

GraphicsResult<GraphicsFrame> deriveYcbcrRgbPresentation(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSourceRows<graphics::detail::YcbcrRgbRows>(context,frame,sourceId,imageId);
}
} // namespace GraphicsCpu
