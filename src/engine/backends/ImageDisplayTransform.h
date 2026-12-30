#pragma once

#include "data/GraphicsImageReader.h"

/**
 * @file ImageDisplayTransform.h
 * @brief Separates 2D source image storage from display-image transforms.
 *
 * Preserves compatible source rasters for hover, analysis, and save paths while
 * generating display views. Native Mono windows produce the final raster during
 * source installation. The backend owns the original native payload.
 */

#include "engine/backends/ImageDisplayPlan.h"
#include "engine/backends/ImageBufferPair.h"

#include <QImage>
#include <QString>

/**
 * @brief Builds the displayed QImage for the selected color layer or Mono window.
 *
 * @details Transformed views are written into alternating buffers, so a
 *          displayed result is never copied or rewritten by the next frame.
 */
class ImageDisplayTransform final
{
public:
    void setSourceImage(const QImage& image, quint8 monoSourceBits = 0,
                        ImageDisplayPlan::Decoder sourceKind = ImageDisplayPlan::Decoder::QImageSource);
    /** @brief Installs a raster with a transform already resolved for it. */
    void setSourceImage(const QImage& image, const ImageDisplayPlan::Plan& plan);
    /** @brief Installs a native presentation, decoding the Mono window directly when selected. */
    void setNativeSourceImage(const GraphicsImageReader& source, const ImageDisplayPlan::Plan& plan,
                              QImage& conversionBuffer, const QSize& presentationSize,
                              int maxWorkerThreads, const ImageColorView& scalarView = {});
    void clear();

    /** @brief Applies a source-model view, normalizing incompatible model requests. */
    void setView(ImageColorView view);
    [[nodiscard]] ImageColorView view() const noexcept;
    [[nodiscard]] ColorLayerModel viewModel() const;
    [[nodiscard]] bool hasViewControls() const;
    [[nodiscard]] QString viewText() const;

    /** @brief Returns the installed raster, already final for a native Mono window. */
    [[nodiscard]] const QImage& sourceImage() const noexcept;
    [[nodiscard]] QImage displayImage();

private:
    /** Masks R/G/B bytes of an 8-bit RGB888, BGR888, or RGBA8888 source. */
    [[nodiscard]] QImage buildMaskedRgbImage();
    [[nodiscard]] QImage buildLayerImage();

private:
    QImage m_sourceImage;
    ImageBufferPair m_outputBuffers;
    ImageDisplayPlan::Plan m_plan;
    quint8 m_declaredMonoSourceBits = 0;
};
