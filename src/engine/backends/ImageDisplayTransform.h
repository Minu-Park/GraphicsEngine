#pragma once

#include "engine/GraphicsSceneTypes.h"

#include <QImage>
#include <QString>

class ImageDisplayTransform final
{
public:
    void setSourceImage(const QImage& image);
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
};
