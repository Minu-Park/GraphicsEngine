#pragma once

/**
 * @file NativeImageConversion.h
 * @brief Converts native GraphicsImage payloads into displayable QImages.
 *
 * Internal to the 2D backend: full-frame decode, native tile crop and
 * conversion driven by the resolved display plan.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "engine/backends/ImageDisplayPlan.h"

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <cstddef>
#include <optional>

class ImageBufferPair;

namespace NativeImageConversion
{
/** RGB channel mask that keeps all three channels. */
inline constexpr quint8 kAllRgbChannels = NativePixelDecoding::kRgbChannelMask;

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
 * @brief Decodes a native source raster before applying any display transform.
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

/** @brief Decodes a frame using a plan resolved for that output size and RGB mask. */
[[nodiscard]] QImage convertGraphicsImageToQImage(
    const GraphicsImage& frame,
    const ImageDisplayPlan::Plan& plan,
    QImage& conversionBuffer,
    const QSize& presentationSize,
    int maxWorkerThreads,
    const ImageColorView& scalarView = {});

/** @brief Reads native codes in a normalized source rect directly into the 8-bit window. */
[[nodiscard]] QImage convertNativeMonoWindow(
    const GraphicsImage& source, const ImageDisplayPlan::Plan& plan,
    const QRect& rect, const QSize& presentationSize, int maxWorkerThreads,
    ImageBufferPair* buffers = nullptr);

/** @brief Applies the shared Mono window to a host-endian Grayscale16 raster. */
[[nodiscard]] QImage windowMonoRaster(
    const QImage& source, const ImageDisplayPlan::Plan& plan, ImageBufferPair& buffers);

/**
 * @brief Aligns a requested source rectangle to the format's tile grid.
 * @return The clipped, aligned rectangle, or an empty rectangle when the
 *         format has no tile path or the request misses the frame.
 */
[[nodiscard]] QRect normalizedNativeTileRect(
    const GraphicsImage& source, const ImageDisplayPlan::Plan& plan, QRect rect);

/** @brief Copies the rows and bytes of @p sourceRect into a standalone native image. */
[[nodiscard]] std::optional<GraphicsImage> copyNativeTileSource(
    const GraphicsImage& source,
    const ImageDisplayPlan::Plan& plan,
    const QRect& sourceRect);

/**
 * @brief Demosaics one Bayer tile.
 * @details The crop carries an aligned margin of at least one sample, so
 *          interpolation at the tile border reads the true neighbors and
 *          adjacent tiles meet without a seam.
 */
[[nodiscard]] QImage convertBayerTile(
    const GraphicsImage& source,
    const ImageDisplayPlan::Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    int maxWorkerThreads,
    quint8 rgbMask);

/** @brief Converts and transforms a native tile using the captured source plan. */
[[nodiscard]] QImage convertNativeTile(
    const GraphicsImage& source,
    const ImageDisplayPlan::Plan& plan,
    const QRect& sourceRect,
    const QSize& presentationSize,
    const ImageColorView& colorView,
    int maxWorkerThreads);

/** @brief Returns the display name of @p format, for example "Mono 12 Packed". */
[[nodiscard]] QString graphicsImageFormatName(GraphicsImagePixelFormat format);
}
