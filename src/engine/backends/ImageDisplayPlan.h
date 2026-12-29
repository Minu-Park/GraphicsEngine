#pragma once

#include "data/GraphicsImageReader.h"

/** @file ImageDisplayPlan.h
 *  @brief Resolved conversion, presentation and readout choices for a 2D source.
 */

#include "engine/backends/ImageRenderingPolicy.h"
#include "engine/backends/NativePixelDecoding.h"
#include "engine/GraphicsSceneTypes.h"

#include <QImage>

namespace ImageDisplayPlan
{
enum class Decoder : std::uint8_t
{
    None, SourceView, Rgba32View, Jpeg, PackedMono, WideScalar, Binary,
    InterleavedRgb, PackedRgb, Bayer, BiColor, YCbCr422, QImageSource, Range
};
enum class Stage : std::uint8_t { None, MonoWindow, RgbMask, ColorLayer };
/** Row storage used to read high-bit Mono codes before windowing. */
enum class MonoRows : std::uint8_t { None, Packed, LowBits, HighBits, PackedPairs, LittleEndian16, HostEndian16 };
enum class Hover : std::uint8_t
{
    None, BayerRaw, BiColorRaw, Scalar, WideScalar, PackedRgb8, RgbFullDepth, ConvertedSample, YCbCr, JpegRaster, Range
};

/** Native crop layout. Zero component bits indicate that no tile path is available. */
struct NativeTileLayout
{
    int componentBits = 0;
    int componentCount = 0;
    bool phaseSensitive = false;
    bool ycbcr422 = false;
    /** Bits from one pixel to the next in the source rows. */
    int storedBitsPerPixel = 0;
};

/** Cheap value copied with a tile request. The profile has static lifetime. */
struct Plan
{
    Decoder decoder = Decoder::None;
    // JPEG raster formats are resolved after Qt decodes the compressed stream.
    QImage::Format sampleFormat = QImage::Format_Invalid;
    QImage::Format displayFormat = QImage::Format_Invalid;
    Stage stage = Stage::None;
    MonoRows monoRows = MonoRows::None;
    ColorLayerModel model = ColorLayerModel::Source;
    ImageColorView view;
    quint8 sampleChannels = 0;
    bool sampleBgr = false;
    quint8 monoSourceBits = 0;
    quint8 declaredMonoStatusBits = 0;
    // Eligibility for the adaptive DirectView path with the requested view.
    bool directView = false;
    NativeTileLayout tile;
    int tileAlignment = 1;
    const ImageRenderingPolicy::Profile* profile = nullptr;
    Hover hover = Hover::None;
    quint8 rgbMask = NativePixelDecoding::kRgbChannelMask;
    std::uint8_t componentBits = 0;
    std::uint8_t componentCount = 0;
    bool bgr = false;
    bool alpha = false;
    bool cbFirst = false;
    bool rgba32 = false;
    bool floatingScalar = false;
    bool markUnavailableSamples = false; // Interactive Float32 presentation only.
    NativePixelDecoding::BayerPattern bayerPattern = NativePixelDecoding::BayerPattern::GR;
    NativePixelDecoding::BiColorPattern biColorPattern = NativePixelDecoding::BiColorPattern::RGBG;
};

/** Resolves native display decisions using the requested color view and output size. */
[[nodiscard]] Plan resolve(const GraphicsImageReader& source, const ImageColorView& view,
                           const QSize& presentationSize = {});

/** Normalizes the pending view for a native source transition before selecting its path. */
[[nodiscard]] Plan resolveNewSource(const GraphicsImageReader& source, ImageColorView& view,
                                    const ImageColorView& scalarWindow);

/** Resolves the transform for an actual QImage raster. */
[[nodiscard]] Plan resolve(const QImage& source, quint8 declaredMonoBits, const ImageColorView& view,
                           Decoder sourceKind = Decoder::QImageSource);

/** Resolves Range2D's RGB888 raster and original range-sample readout. */
[[nodiscard]] Plan resolveRange(const ImageColorView& view);

/** Selects storage for a decode with a different size, RGB mask or crop. */
[[nodiscard]] Plan forNativeDecode(Plan plan, const GraphicsImageReader& source,
                                   const QSize& presentationSize, quint8 rgbMask);

}
