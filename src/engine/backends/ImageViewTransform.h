#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QImage>
#include <QString>

class ImageViewTransform final
{
public:
    void setSourceImage(const QImage& image);
    void clear();

    void setView(GraphicsColorView view);
    [[nodiscard]] GraphicsColorView view() const noexcept;
    [[nodiscard]] GraphicsColorLayerModel viewModel() const;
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
    GraphicsColorView m_view;
};
