#pragma once

/**
 * @file ImageDisplayTransform.h
 * @brief Separates 2D source image storage from display-image transforms.
 *
 * Preserves the source QImage for hover, analysis, and save paths while generating
 * RGB/CMYK/HSL/HSV/YUV/Gray/Alpha/Mono display views on demand.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QImage>
#include <QString>

class ImageDisplayTransform final
{
public:
    void setSourceImage(const QImage& image, quint8 monoSourceBits = 0);
    void clear();

    void setView(ImageColorView view);
    [[nodiscard]] ImageColorView view() const noexcept;
    [[nodiscard]] ColorLayerModel viewModel() const;
    [[nodiscard]] bool hasViewControls() const;
    [[nodiscard]] QString viewText() const;

    [[nodiscard]] const QImage& sourceImage() const noexcept;
    [[nodiscard]] QImage displayImage();

private:
    void normalizeView();
    void ensureArgbBuffer(const QSize& size);
    void ensureMonoBuffer(const QSize& size);

    [[nodiscard]] QImage buildLayerImage();
    [[nodiscard]] QImage buildMonoWindowImage();

    [[nodiscard]] int monoSourceBits() const noexcept;

private:
    QImage m_sourceImage;
    QImage m_argbBuffer;
    QImage m_monoBuffer;
    ImageColorView m_view;
    quint8 m_declaredMonoSourceBits = 0;
};
