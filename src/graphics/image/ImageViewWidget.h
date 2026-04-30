#pragma once

/**
 * @file ImageViewWidget.h
 * @brief QGraphicsView-based widget for the 2D fast path.
 *
 * Handles image display, zoom/fit/original, source-based hover, Range2D pixel
 * aspect, LineProfile overlay interaction, and analysis request context menus.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QImage>
#include <QPoint>
#include <QWidget>

#include <functional>

class QAction;
class QGraphicsEllipseItem;
class QGraphicsLineItem;
class QGraphicsPixmapItem;
class QGraphicsScene;
class QGraphicsView;

/**
 * @brief 경량 2D 이미지 표시와 overlay interaction을 담당하는 전용 위젯이다.
 *
 * @details
 * 기존 임시 2D 스택 의존을 제거하고 `GraphicsEngine`의 2D fast path를 단순화하기 위해 추가했다.
 * 파일 로딩과 analysis data 계산은 포함하지 않고, view interaction과 analysis request emit까지만 담당한다.
 */
class ImageViewWidget final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 이미지 표시용 scene/view와 기본 줌 액션을 초기화한다.
     *
     * @param parent
     * Qt 부모 위젯이다. null이면 독립 위젯으로 생성된다.
     */
    explicit ImageViewWidget(QWidget* parent = nullptr);

    /**
     * @brief 현재 표시할 이미지를 교체한다.
     *
     * @param image
     * 표시할 입력 이미지다. null image면 scene을 비운다.
     */
    void setImage(const QImage& image);
    void setHoverSourceImage(const QImage& image);
    void setHoverTextProvider(std::function<QString(const QPoint&)> provider);
    void setLineProfileLineFromExternal(const QLine& line);

    /**
     * @brief 픽셀 종횡비(Aspect Ratio)를 설정한다.
     *
     * @details
     * Range2D처럼 X/Y 해상도가 다른 경우 물리적 비율을 맞추기 위해 사용한다.
     * 1.0보다 크면 세로로 늘어나고, 작으면 가로로 늘어나는 효과를 준다.
     *
     * @param ratio
     * yScale / xScale 비율이다.
     */
    void setPixelAspectRatio(qreal ratio);

    /**
     * @brief 현재 표시 중인 이미지를 반환한다.
     *
     * @return
     * 마지막으로 설정된 원본 이미지다.
     */
    [[nodiscard]] const QImage& image() const noexcept;

    /**
     * @brief 화면을 현재 이미지에 맞춰 fit 모드로 전환한다.
     */
    void setFitMode(bool enabled);

    /**
     * @brief fit 모드 여부를 반환한다.
     *
     * @return
     * true면 resize 시 자동 fit이 유지된다.
     */
    [[nodiscard]] bool isFitMode() const noexcept;

    /**
     * @brief 수동 줌 배율을 100% 기준으로 다시 맞춘다.
     */
    void resetZoom();

    /**
     * @brief 수동 줌 배율을 변경한다.
     *
     * @param factor
     * 1.0이 100%이며, 허용 범위 내로 clamp되어 적용된다.
     */
    void setZoomFactor(qreal factor);

    /**
     * @brief 현재 view 변환 기준 줌 퍼센트를 반환한다.
     *
     * @return
     * fit 또는 수동 줌이 적용된 현재 화면 배율 값이다.
     */
    [[nodiscard]] qreal zoomPercent() const noexcept;

    /**
     * @brief toolbar에서 재사용할 줌 인 액션을 반환한다.
     */
    [[nodiscard]] QAction* actionZoomIn() const noexcept;

    /**
     * @brief toolbar에서 재사용할 줌 아웃 액션을 반환한다.
     */
    [[nodiscard]] QAction* actionZoomOut() const noexcept;

    /**
     * @brief toolbar에서 재사용할 1:1 액션을 반환한다.
     */
    [[nodiscard]] QAction* actionOriginal() const noexcept;

    /**
     * @brief toolbar에서 재사용할 fit 액션을 반환한다.
     */
    [[nodiscard]] QAction* actionFit() const noexcept;

signals:
    void analysisRequestCreated(AnalysisRequest request);
    void analysisViewsClearRequested();

    /**
     * @brief 현재 마우스 위치가 가리키는 2D 픽셀 정보를 전달한다.
     *
     * @param text
     * 좌표와 색상/강도 정보를 사람이 읽을 수 있는 형태로 정리한 문자열이다.
     */
    void hoverInfoChanged(const QString& text);

    /**
     * @brief 현재 뷰 변환 기준 줌 비율이 바뀌었음을 알린다.
     *
     * @param zoomPercent
     * 100 기준 퍼센트 값이다.
     */
    void zoomChanged(qreal zoomPercent);

private:
    /**
     * @brief 현재 fit/manual 상태에 맞는 변환을 view에 다시 적용한다.
     */
    void applyViewTransform();

    /**
     * @brief 이미지 교체나 resize 후 scene rect와 정렬 상태를 갱신한다.
     */
    void updateSceneContent();

    /**
     * @brief scene 좌표를 이미지 픽셀 좌표로 해석해 hover 정보를 갱신한다.
     *
     * @param scenePosition
     * `QGraphicsView::mapToScene()` 기준 위치다.
     */
    void updateHoverInfo(const QPointF& scenePosition);
    void showContextMenu(const QPoint& globalPosition);
    void showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition);
    void handleSceneClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneDoubleClick(const QPointF& scenePosition, Qt::MouseButton button);
    void handleSceneRelease(Qt::MouseButton button);
    void updateLineProfilePreview(const QPointF& scenePosition);
    void setLineProfileDrawMode(bool enabled);
    void setLineProfileLine(const QPoint& start, const QPoint& end);
    void updateLineProfileHandleRects();
    void updateLineProfileItems();
    void clearLineProfileLine();
    void emitLineProfileRequest();
    [[nodiscard]] bool isNearLineProfileEndpoint(const QPointF& scenePosition, int* endpointIndex = nullptr) const;
    [[nodiscard]] bool isNearLineProfileLine(const QPointF& scenePosition) const;
    [[nodiscard]] QPoint clampImagePoint(const QPointF& scenePosition) const;

    QGraphicsView* m_view = nullptr;
    QGraphicsScene* m_scene = nullptr;
    QGraphicsPixmapItem* m_pixmapItem = nullptr;
    QGraphicsLineItem* m_lineProfileOutlineItem = nullptr;
    QGraphicsLineItem* m_lineProfileInnerItem = nullptr;
    QGraphicsLineItem* m_lineProfilePreviewOutlineItem = nullptr;
    QGraphicsLineItem* m_lineProfilePreviewItem = nullptr;
    QGraphicsEllipseItem* m_lineProfileStartHandle = nullptr;
    QGraphicsEllipseItem* m_lineProfileEndHandle = nullptr;

    QAction* m_actionZoomIn = nullptr;
    QAction* m_actionZoomOut = nullptr;
    QAction* m_actionOriginal = nullptr;
    QAction* m_actionFit = nullptr;

    QImage m_image;
    QImage m_hoverSourceImage;
    std::function<QString(const QPoint&)> m_hoverTextProvider;
    qreal m_zoomFactor = 1.0;
    qreal m_pixelAspectRatio = 1.0;
    bool m_fitMode = false;
    bool m_lineProfileDrawMode = false;
    bool m_hasLineProfileStart = false;
    bool m_hasLineProfileLine = false;
    int m_dragLineProfileEndpoint = -1;
    QPoint m_lineProfileStart;
    QPoint m_lineProfileEnd;

    int m_lastHoverX = -1;
    int m_lastHoverY = -1;
};
