#include "ImageDisplayPlan.h"

#include "engine/color/ColorLayerCatalog.h"

#include <algorithm>
#include <numeric>

namespace ImageDisplayPlan
{
namespace
{
using Format = GraphicsImagePixelFormat;
using Family = GraphicsImagePixelFamily;
using namespace NativePixelDecoding;

/** Rows are already a QImage format, so they are shown without conversion or tiles. */
constexpr bool rowsAreQImageFormat(const Format format) noexcept
{
    return format == Format::Mono8 || format == Format::Mono16
        || format == Format::RGB24 || format == Format::BGR24;
}

MonoRows packedMonoRows(const GraphicsImagePacking packing)
{
    switch (packing)
    {
    case GraphicsImagePacking::Packed: break;
    case GraphicsImagePacking::LowBits: return MonoRows::LowBits;
    case GraphicsImagePacking::HighBits: return MonoRows::HighBits;
    case GraphicsImagePacking::PackedPairs: return MonoRows::PackedPairs;
    }
    return MonoRows::Packed;
}

ColorLayerModel rasterModel(const QImage::Format format)
{
    if (format == QImage::Format_Invalid)
        return ColorLayerModel::Source;
    if (format == QImage::Format_Grayscale16)
        return ColorLayerModel::Mono;

    switch (QImage::toPixelFormat(format).colorModel())
    {
    case QPixelFormat::RGB:
    case QPixelFormat::BGR:
    case QPixelFormat::Indexed: return ColorLayerModel::RGB;
    case QPixelFormat::CMYK: return ColorLayerModel::CMYK;
    case QPixelFormat::HSL: return ColorLayerModel::HSL;
    case QPixelFormat::HSV: return ColorLayerModel::HSV;
    case QPixelFormat::YUV: return ColorLayerModel::YUV;
    case QPixelFormat::Grayscale: return ColorLayerModel::Mono;
    case QPixelFormat::Alpha: return ColorLayerModel::Alpha;
    default: return ColorLayerModel::Source;
    }
}

quint8 rasterMonoBits(const QImage::Format format, const quint8 declaredBits)
{
    if (declaredBits != 0U && declaredBits <= 16U
        && (format == QImage::Format_Grayscale16 || declaredBits <= 8U))
        return declaredBits;
    if (format == QImage::Format_Grayscale16)
        return 16U;
    return static_cast<quint8>(std::clamp<int>(QImage::toPixelFormat(format).bitsPerPixel(), 1, 16));
}

void resolveRaster(Plan& plan, const quint8 declaredBits, ImageColorView view)
{
    plan.model = rasterModel(plan.sampleFormat);
    plan.displayFormat = plan.sampleFormat;
    if (plan.model == ColorLayerModel::Source)
    {
        plan.view = {};
        return;
    }

    const bool modelChanged = view.model != plan.model;
    if (modelChanged)
        view = ColorLayerCatalog::defaultViewForModel(plan.model);

    const quint8 allMask = ColorLayerCatalog::defaultViewForModel(plan.model).mask;
    if (allMask != 0U)
    {
        view.mask = static_cast<quint8>(view.mask & allMask);
        if (view.mask == 0U)
            view.mask = allMask;
        if (view.mask != allMask)
        {
            const bool byteMask = plan.sampleFormat == QImage::Format_RGB888
                || plan.sampleFormat == QImage::Format_BGR888
                || plan.sampleFormat == QImage::Format_RGBA8888;
            plan.stage = byteMask ? Stage::RgbMask : Stage::ColorLayer;
            if (byteMask)
            {
                plan.sampleChannels = plan.sampleFormat == QImage::Format_RGBA8888 ? 4U : 3U;
                plan.sampleBgr = plan.sampleFormat == QImage::Format_BGR888;
            }
            else
            {
                plan.displayFormat = QImage::Format_ARGB32;
            }
        }
    }
    else if (plan.model == ColorLayerModel::Mono)
    {
        plan.monoSourceBits = rasterMonoBits(plan.sampleFormat, declaredBits);
        view.monoSourceBits = plan.monoSourceBits;
        view.monoWindowBits = std::clamp<quint8>(view.monoWindowBits, 1U,
                                               std::min<quint8>(8U, plan.monoSourceBits));
        const quint8 maxShift = static_cast<quint8>(plan.monoSourceBits - view.monoWindowBits);
        view.monoShift = modelChanged ? maxShift : std::min(view.monoShift, maxShift);
        if (plan.sampleFormat == QImage::Format_Grayscale16)
        {
            plan.stage = Stage::MonoWindow;
            plan.displayFormat = QImage::Format_Grayscale8;
            if (plan.monoSourceBits <= 8U)
            {
                // Low-bit codes in a 16-bit container fill the display window.
                view.monoWindowBits = plan.monoSourceBits;
                view.monoShift = 0;
            }
        }
    }
    plan.view = view;
}

quint8 nativeWindowBits(const GraphicsImage& source, const GraphicsImagePixelFormatInfo& info) noexcept
{
    if (info.family != Family::Mono || info.componentBits <= 8U || info.componentBits > 16U)
        return 0U;
    return source.declaredMonoSourceBits > 0U && source.declaredMonoSourceBits <= 16U
        ? source.declaredMonoSourceBits : info.componentBits;
}

ImageColorView nativeSourceView(ImageColorView view, const quint8 windowBits)
{
    if (windowBits > 8U)
    {
        if (view.model != ColorLayerModel::Mono)
            view = ColorLayerCatalog::defaultViewForModel(ColorLayerModel::Mono);
        view.monoSourceBits = windowBits;
        view.monoWindowBits = 8U;
        view.monoShift = std::min<quint8>(view.monoShift, windowBits - 8U);
    }
    else if (view.model == ColorLayerModel::Mono)
    {
        view = {};
    }
    return view;
}

Plan resolveNative(const GraphicsImage& source, ImageColorView& view,
                   const QSize& presentationSize, const ImageColorView* scalarWindow)
{
    const auto format = source.pixelFormat;
    const auto& info = graphicsImagePixelFormatInfo(format);
    Plan plan;
    plan.componentBits = info.componentBits;
    plan.componentCount = info.componentCount;
    plan.bgr = info.bgr;
    plan.alpha = info.alpha;
    plan.cbFirst = info.cbFirst;
    plan.rgba32 = format == Format::RGBA32;
    plan.floatingScalar = format == Format::Mono32Float;

    switch (info.family)
    {
    case Family::Mono:
        if (rowsAreQImageFormat(format))
        {
            plan.decoder = Decoder::SourceView;
            plan.hover = Hover::Scalar;
            plan.sampleFormat = info.componentBits == 8 ? QImage::Format_Grayscale8
                                                       : QImage::Format_Grayscale16;
            if (info.componentBits == 16)
                plan.monoRows = MonoRows::LittleEndian16;
        }
        else if (info.componentBits == 32)
        {
            plan.decoder = Decoder::WideScalar;
            plan.hover = Hover::WideScalar;
            plan.sampleFormat = QImage::Format_Grayscale8;
        }
        else
        {
            plan.decoder = Decoder::PackedMono;
            plan.hover = Hover::Scalar;
            plan.sampleFormat = QImage::Format_Grayscale16;
        }
        break;
    case Family::Binary:
        plan.decoder = Decoder::Binary;
        plan.hover = Hover::Scalar; // Original bit (0/1), not display shade (0/255).
        plan.sampleFormat = QImage::Format_Grayscale8;
        break;
    case Family::Rgb:
        plan.hover = Hover::ConvertedSample;
        // The existing original RGB readers already use the stored component
        // count and omit X padding. RGBX does not need a converted readout.
        if (info.componentBits == 8) plan.hover = Hover::PackedRgb8;
        if (info.componentBits > 8 && info.componentBits <= 16) plan.hover = Hover::RgbFullDepth;
        if (rowsAreQImageFormat(format))
        {
            plan.decoder = Decoder::SourceView;
            plan.sampleFormat = info.bgr ? QImage::Format_BGR888 : QImage::Format_RGB888;
        }
        else
        {
            plan.decoder = info.componentBits == 8 || info.componentBits == 16
                ? Decoder::InterleavedRgb : Decoder::PackedRgb;
            plan.sampleFormat = info.alpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
        }
        break;
    case Family::Bayer:
        plan.decoder = Decoder::Bayer;
        plan.hover = Hover::BayerRaw;
        plan.sampleFormat = QImage::Format_RGB888;
        plan.bayerPattern = *bayerPatternFor(info.cfa);
        break;
    case Family::BiColor:
        plan.decoder = Decoder::BiColor;
        plan.hover = Hover::BiColorRaw;
        plan.sampleFormat = QImage::Format_RGB888;
        plan.biColorPattern = *biColorPatternFor(info.cfa);
        break;
    case Family::YCbCr422:
        plan.decoder = Decoder::YCbCr422;
        plan.hover = Hover::YCbCr;
        plan.sampleFormat = QImage::Format_RGBA8888;
        break;
    case Family::Jpeg:
        plan.decoder = Decoder::Jpeg;
        plan.hover = Hover::JpegRaster;
        break;
    default:
        break;
    }

    if (!rowsAreQImageFormat(format) && info.componentBits != 0U)
    {
        const bool phaseSensitive = plan.decoder == Decoder::Bayer || plan.decoder == Decoder::BiColor;
        const bool ycbcr422 = plan.decoder == Decoder::YCbCr422;
        const int storedBits = GraphicsImageValidation::storedBitsPerPixel(format, source.packing);
        plan.tile = {info.componentBits, info.componentCount, phaseSensitive, ycbcr422, storedBits};
        const int byteAlignment = 8 / std::gcd(storedBits, 8);
        plan.tileAlignment = phaseSensitive || ycbcr422 ? std::lcm(byteAlignment, 2) : byteAlignment;
    }

    const quint8 windowBits = nativeWindowBits(source, info);
    if (scalarWindow)
    {
        view = nativeSourceView(view, windowBits);
        view.scalarAutoRange = scalarWindow->scalarAutoRange;
        view.scalarMinimum = scalarWindow->scalarMinimum;
        view.scalarMaximum = scalarWindow->scalarMaximum;
    }
    if ((format == Format::Mono16 || format == Format::Mono32)
        && source.declaredMonoSourceBits < info.componentBits)
        plan.declaredMonoStatusBits = source.declaredMonoSourceBits;
    resolveRaster(plan, windowBits, view);
    const quint8 rgbMask = static_cast<quint8>(view.mask & kRgbChannelMask);
    const bool allChannels = view.model == ColorLayerModel::Source
        || (view.model == ColorLayerModel::RGB && (rgbMask == 0U || rgbMask == kRgbChannelMask));
    plan = forNativeDecode(plan, source, presentationSize,
        view.model == ColorLayerModel::RGB && rgbMask != 0U ? rgbMask : kRgbChannelMask);
    plan.directView = allChannels
        && (plan.decoder == Decoder::SourceView || plan.decoder == Decoder::Rgba32View);
    if (plan.decoder == Decoder::Bayer && info.componentBits == 8U && allChannels)
        plan.profile = &ImageRenderingPolicy::kBayer8;
    if (format == Format::Mono12 && source.packing == GraphicsImagePacking::Packed
        && view.model == ColorLayerModel::Mono && view.monoWindowBits == 8U)
        plan.profile = &ImageRenderingPolicy::kMono12Packed;

    // Qt chooses the JPEG raster format at decode time. Keep its requested
    // view so the transform can normalize it against the resulting QImage.
    if (plan.decoder == Decoder::Jpeg)
        plan.view = view;
    return plan;
}
}

Plan resolve(const GraphicsImage& source, const ImageColorView& view, const QSize& presentationSize)
{
    ImageColorView requestedView = view;
    return resolveNative(source, requestedView, presentationSize, nullptr);
}

Plan resolveNewSource(const GraphicsImage& source, ImageColorView& view,
                       const ImageColorView& scalarWindow)
{
    return resolveNative(source, view, {}, &scalarWindow);
}

Plan resolve(const QImage& source, const quint8 declaredMonoBits, const ImageColorView& view,
             const Decoder sourceKind)
{
    Plan plan;
    plan.decoder = sourceKind;
    if (sourceKind == Decoder::Range)
        plan.hover = Hover::Range;
    plan.sampleFormat = source.format();
    if (plan.sampleFormat == QImage::Format_Grayscale16)
        plan.monoRows = MonoRows::HostEndian16;
    resolveRaster(plan, declaredMonoBits, view);
    return plan;
}

Plan resolveRange(const ImageColorView& view)
{
    Plan plan;
    plan.decoder = Decoder::Range;
    plan.hover = Hover::Range;
    plan.sampleFormat = QImage::Format_RGB888;
    resolveRaster(plan, 0U, view);
    return plan;
}

Plan forNativeDecode(Plan plan, const GraphicsImage& source,
                     const QSize& presentationSize, const quint8 rgbMask)
{
    plan.rgbMask = rgbMask;
    if (plan.decoder == Decoder::PackedMono)
        plan.monoRows = packedMonoRows(source.packing);
    if (plan.rgba32)
    {
        const bool aligned = reinterpret_cast<std::uintptr_t>(source.data()) % 4 == 0
            && source.stride % 4 == 0;
        const bool oneToOne = !presentationSize.isValid()
            || presentationSize == QSize(source.width, source.height);
        plan.decoder = aligned && oneToOne && (rgbMask & kRgbChannelMask) == kRgbChannelMask
            ? Decoder::Rgba32View : Decoder::InterleavedRgb;
    }
    return plan;
}

}
