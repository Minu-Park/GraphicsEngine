#pragma once

/**
 * @file ImageViewBackend.h
 * @brief 2D backend adapter for GraphicsEngine.
 *
 * Bridges QImage and RangeFrame input to ImageViewWidget and owns color view,
 * Range2D hover, analysis request forwarding, and zoom/status integration.
 */

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/range/RangeFrameImageConverter.h"

#include <QImage>
#include <QPoint>
#include <QString>
#include <QWidget>

#include <optional>

class QAction;
class ImageViewWidget;

class ImageViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit ImageViewBackend(QWidget* parent = nullptr);

    void setImage(const QImage& image, const QString& sourcePixelText = QString());
    void setImage(
        const GraphicsImage& image,
        const QString& sourcePixelText = QString());
    void setRangeFrame(const RangeFrame& frame, RangeFrameChannel channel);
    void setRangeDisplayOptions(const RangeImageDisplayOptions& options);
    void resetRangeDisplayState();
    void setColorView(ImageColorView view);
    void setLineProfileLine(const QLine& line);
    void clearData();
    void resetView(const GraphicsDisplayOptions& options);
    void setDisplayOptions(const GraphicsDisplayOptions& options);
    void saveCurrentImage(QWidget* dialogParent = nullptr) const;

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] QString renderPathText() const;
    [[nodiscard]] ImageColorView colorView() const noexcept;
    [[nodiscard]] QString colorViewText() const;
    [[nodiscard]] ColorLayerModel colorLayerModel() const;
    [[nodiscard]] bool hasColorLayerView() const;
    [[nodiscard]] bool hasDisplayableImage() const;
    [[nodiscard]] QImage analysisSourceImage() const;
    [[nodiscard]] qreal zoomPercent() const noexcept;

    [[nodiscard]] ImageViewWidget* widget() const noexcept;
    [[nodiscard]] QAction* actionZoomIn() const noexcept;
    [[nodiscard]] QAction* actionZoomOut() const noexcept;
    [[nodiscard]] QAction* actionOriginal() const noexcept;
    [[nodiscard]] QAction* actionFit() const noexcept;

signals:
    void analysisRequestCreated(AnalysisRequest request);
    void analysisViewsClearRequested();

    /**
     * @brief 현재 2D 마우스 hover 정보를 상위 엔진에 전달한다.
     *
     * @param text
     * 좌표 및 픽셀 정보를 요약한 문자열이다.
     */
    void hoverInfoChanged(const QString& text);

    /**
     * @brief 현재 2D 줌 비율이 바뀌었음을 상위 엔진에 전달한다.
     *
     * @param zoomPercent
     * 100 기준 퍼센트 값이다.
     */
    void zoomChanged(qreal zoomPercent);

private:
    [[nodiscard]] QString imageFormatSummary(const QImage& image) const;
    [[nodiscard]] QString nativeImageFormatText() const;
    [[nodiscard]] QString rangeHoverText(const QPoint& pixel) const;
    [[nodiscard]] QString nativeHoverText(const QPoint& pixel) const;
    [[nodiscard]] std::optional<float> rangeChannelValueAt(const QPoint& pixel) const;
    [[nodiscard]] QString rangeChannelName() const;
    [[nodiscard]] QImage fullResolutionSourceImage() const;
    void refreshImageView();

private:
    ImageViewWidget* m_widget = nullptr;
    ImageDisplayTransform m_viewTransform;
    QImage m_nativeConversionBuffer;
    std::optional<GraphicsImage> m_nativeSourceImage;
    mutable QImage m_nativeFullResolutionBuffer;
    QSize m_displayLogicalSize;
    RangeFrameImageConverter m_rangeImageConverter;
    const RangeFrame* m_rangeHoverFrame = nullptr;
    RangeFrameChannel m_rangeHoverChannel = RangeFrameChannel::Range;
    RangeImageDisplayOptions m_rangeDisplayOptions;
    QString m_sourcePixelText;
    QString m_renderPathText;
    GraphicsImage m_nativeHoverImage;
    bool m_nativeHoverProviderActive = false;
};
