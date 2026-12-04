#pragma once

/**
 * @file NativeImageConversion.h
 * @brief Converts native GraphicsImage payloads into displayable QImages.
 *
 * Internal to the 2D backend: full-frame decode, native tile crop and
 * conversion, and the per-format display facts the backend needs. The
 * per-format layout itself comes from GraphicsImagePixelFormatInfo.
 */

#include "engine/GraphicsImage.h"
#include "engine/GraphicsSceneTypes.h"

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <cstddef>
#include <optional>

namespace NativeImageConversion
{
/** RGB channel mask that keeps all three channels. */
inline constexpr quint8 kAllRgbChannels = 0x07;

/** @brief Checked RGB888 output row stride and byte count. */
struct BayerOutputLayout
{
    int stride = 0;
    std::size_t bytes = 0;
};

/**
 * @brief Returns the checked RGB888 Bayer output layout.
 * @return Empty when the dimensions cannot produce a representable QImage.
 */
[[nodiscard]] std::optional<BayerOutputLayout> bayerOutputLayout(
    int width, int height) noexcept;

/**
 * @brief Returns the released conversion-output bytes kept for reuse.
 * @param format QImage::Format_RGB888 (Bayer output) or Format_Grayscale16
 *        (packed Mono output); other formats report 0.
 *
 * Diagnostic for retention tests; product code does not read it.
 */
[[nodiscard]] std::size_t pooledConversionOutputFreeBytes(QImage::Format format) noexcept;

/** @brief Component layout used to crop and convert native tiles. */
struct NativeTileLayout
{
    int componentBits = 0;
    int componentCount = 0;
    /** The CFA phase must be kept, so crops start on even coordinates. */
    bool phaseSensitive = false;
    bool ycbcr422 = false;
};

/**
 * @brief Returns the tile layout of @p format.
 * @return An empty layout (zero bits) for formats without a native tile path:
 *         Mono8, Mono16, RGB24, BGR24, Unknown, Raw, and Jpeg.
 */
[[nodiscard]] NativeTileLayout nativeTileLayout(GraphicsImagePixelFormat format);

/** Reports whether validated RGBA32 rows meet the alignment for a read-only QImage view. */
[[nodiscard]] bool canViewRgba32(const GraphicsImage& frame) noexcept;

/**
 * @brief Returns the mono code width that selects the 16-bit Mono window.
 * @note Only formats decoded into a Grayscale16 container may carry a declared
 *       width above 8 bits. Mono8, Mono32, and Binary decode to Grayscale8, so
 *       their declared width is reported as metadata only and never drives the
 *       16-bit window reader.
 */
[[nodiscard]] quint8 declaredMonoSourceBitsFor(const GraphicsImage& image) noexcept;

/**
 * @brief Decodes a whole native frame for display.
 * @param frame Native payload; an invalid frame yields a null image.
 * @param conversionBuffer Reused output storage for formats that need one.
 * @param presentationSize Output size for a downsampled decode; invalid keeps
 *        the frame size. Mono8, Mono16, RGB24, and BGR24 ignore it.
 * @param maxWorkerThreads OpenMP team limit; 0 uses the default team.
 * @param rgbMask RGB channels written by color decoders; dropped channels are zero.
 */
[[nodiscard]] QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    int maxWorkerThreads = 0,
    quint8 rgbMask = kAllRgbChannels,
    const ImageColorView& scalarView = {});

/**
 * @brief Aligns a requested source rectangle to the format's tile grid.
 * @return The clipped, aligned rectangle, or an empty rectangle when the
 *         format has no tile path or the request misses the frame.
 */
[[nodiscard]] QRect normalizedNativeTileRect(const GraphicsImage& source, QRect rect);

/** @brief Copies the rows and bytes of @p sourceRect into a standalone native image. */
[[nodiscard]] std::optional<GraphicsImage> copyNativeTileSource(
    const GraphicsImage& source,
    const QRect& sourceRect);

/**
 * @brief Demosaics one Bayer tile.
 * @details The crop carries an aligned margin of at least one sample, so
 *          interpolation at the tile border reads the true neighbors and
 *          adjacent tiles meet without a seam.
 */
[[nodiscard]] QImage convertBayerTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    int maxWorkerThreads,
    quint8 rgbMask);

/**
 * @brief Converts one native tile and applies the color view.
 * @param monoSourceBits Mono window source width, from declaredMonoSourceBitsFor().
 */
[[nodiscard]] QImage convertNativeTile(
    const GraphicsImage& source,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const ImageColorView& colorView,
    quint8 monoSourceBits,
    int maxWorkerThreads);

/** @brief Returns the display name of @p format, for example "Mono 12 Packed". */
[[nodiscard]] QString graphicsImageFormatName(GraphicsImagePixelFormat format);
}
