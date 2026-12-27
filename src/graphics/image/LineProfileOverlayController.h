#pragma once

/**
 * @file LineProfileOverlayController.h
 * @brief Owns 2D analysis-region graphics items and analysis request creation.
 */

#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/RoiRepository.h"

#include <QObject>
#include <QPointer>
#include <QLine>
#include <QPoint>
#include <QSize>
#include <QVector>

#include <functional>
#include <cstdint>

class QGraphicsEllipseItem;
class QGraphicsLineItem;
class QGraphicsRectItem;
class QGraphicsScene;
class QGraphicsSimpleTextItem;
class QGraphicsView;
class QKeyEvent;
class QMenu;
class QWidget;

class LineProfileOverlayController final : public QObject
{
public:
    explicit LineProfileOverlayController(QGraphicsScene* scene,
                                          QGraphicsView* view,
                                          QWidget* menuParent,
                                          QObject* parent = nullptr);

    void setImageSize(const QSize& size);
    void setPixelAspectRatio(qreal ratio);
    void syncViewportTransform();
    void clearHover();
    void setActiveRegion(std::uint64_t regionId);
    /** @brief Returns copies of the current source-local ROI geometry. */
    [[nodiscard]] QVector<AnalysisRegion> regionGeometry() const;
    /** @brief Observes committed creation or edits without requesting analysis. */
    void setRegionChangedCallback(std::function<void(AnalysisRegion)> callback);
    void setLineFromExternal(std::uint64_t lineProfileId, const QLine& line);
    /** @brief Copies source geometry and observed revisions independently of scene items. */
    QVector<RoiRecord> regions();
    /** @brief Copies the highlighted analysis ROI; hover, removed and cleared geometry have no active record. */
    std::optional<RoiRecord> activeRegion();
    /** @brief Creates a validated image-space line or rotated rectangle without analysis. */
    RoiResult createRegion(const AnalysisRegion& geometry);
    /** @brief Replaces geometry of one exact lifetime identity at an optional observed revision. */
    RoiResult updateRegion(const QString& id, const AnalysisRegion& geometry, std::optional<quint64> revision = {});
    /** @brief Changes the optional label override and updates the visible overlay. */
    RoiResult renameRegion(const QString& id, const QString& name, std::optional<quint64> revision = {});
    /** @brief Removes one exact identity using the existing overlay/result notification boundary. */
    RoiResult removeRegion(const QString& id, std::optional<quint64> revision = {});
    void updatePreview(const QPointF& scenePosition,
                       Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void handleSceneClick(const QPointF& scenePosition,
                          Qt::MouseButton button,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void handleSceneDoubleClick(const QPointF& scenePosition, Qt::MouseButton button);
    /**
     * @brief Completes an overlay drag without requesting a new analysis.
     * @param button Released mouse button.
     * @note Line Profile remains an explicit context-menu or double-click action.
     */
    void handleSceneRelease(Qt::MouseButton button);
    /**
     * @brief Applies a Rectangle rotation shortcut when the view owns focus.
     * @param event Key event received by the image view.
     * @return true when the event was consumed by a Rectangle rotation action.
     */
    bool handleKeyPress(QKeyEvent* event);
    /**
     * @brief Opens actions for the hovered region or full-image analysis target.
     * @param scenePosition Image-space position used to resolve the hovered overlay.
     * @param globalPosition Screen-space position for the menu.
     */
    void showContextMenu(const QPointF& scenePosition, const QPoint& globalPosition);
    /** @brief Cancels an open ROI popup when its view is hidden. */
    void dismissContextMenu();

    void setAnalysisRequestCallback(std::function<void(AnalysisRequest)> callback);
    /**
     * @brief Installs the callback used only by the explicit Clear Results action.
     * @param callback Result-store action owned by the parent presentation layer.
     * @note ROI clearing remains local to this controller and never invokes this callback.
     */
    void setClearResultsCallback(std::function<void()> callback);
    void setAnalysisAvailabilityCallback(std::function<bool()> callback);
    void setRegionRemovedCallback(std::function<void(std::uint64_t)> callback);

private:
    enum class DrawShape { None, Line, Rectangle };
    enum class ContextAction { Line, Rectangle, Histogram, Projection, Measure, Delete, ClearRois, ClearResults };
    void performContextAction(ContextAction action, std::uint64_t selectedRectangleId,
                              std::uint64_t selectedLineId);
    /**
     * @brief Starts or stops interactive creation of a line or Rectangle region.
     * @param shape Active drawing shape, or None to return to navigation.
     */
    void setDrawMode(DrawShape shape);
    struct LineProfileOverlay
    {
        std::shared_ptr<RoiGeometry> geometry;
        QGraphicsLineItem* outline = nullptr;
        QGraphicsLineItem* inner = nullptr;
        QGraphicsEllipseItem* startHandle = nullptr;
        QGraphicsEllipseItem* endHandle = nullptr;
        QGraphicsRectItem* labelBackground = nullptr;
        QGraphicsSimpleTextItem* label = nullptr;
    };
    struct RectangleOverlay
    {
        std::shared_ptr<RoiGeometry> geometry;
        QGraphicsRectItem* outline = nullptr;
        QGraphicsRectItem* inner = nullptr;
        QVector<QGraphicsEllipseItem*> handles;
        QGraphicsRectItem* labelBackground = nullptr;
        QGraphicsSimpleTextItem* label = nullptr;
    };

    [[nodiscard]] int addLine(const QPoint& start, const QPoint& end);
    /** @brief Validates geometry against the current logical image extent before effects. */
    bool validGeometry(const AnalysisRegion& geometry) const;
    /** @brief Finds copied geometry by exact repository-lifetime identity. */
    std::optional<RoiRecord> findRegion(const QString& id);
    /** @brief Rejects external edits while an interactive gesture is in progress. */
    bool regionEditBusy() const;
    /**
     * @brief Creates a persistent Rectangle overlay without starting analysis.
     * @param start First image-space corner.
     * @param end Opposite image-space corner.
     * @return The new overlay index.
     */
    int addRectangle(const QPoint& start, const QPoint& end);
    /** Creates the overlay from committed geometry before notifying observers. */
    int addRectangle(const AnalysisRegion& region);
    void updateHandleRects();
    void updateHover(const QPointF& scenePosition);
    /** @brief Updates the view cursor for the current hover or drag state. */
    void updateCursor();
    void updateOverlayAppearance();
    /** @brief Updates overlay geometry and screen-fixed ID label positions. */
    void updateItems();
    void removeLine(int index);
    void removeRectangle(int index);
    void clearLines();
    void clearRectangles();
    void emitLineProfileRequest(int index);
    /**
     * @brief Requests Histogram or Measure for the sampled pixels of a line.
     * @param index Line overlay index.
     * @param mode Histogram or Measure mode.
     */
    void emitLineAnalysisRequest(int index, AnalysisMode mode);
    /**
     * @brief Requests generic analysis for a persistent Rectangle region.
     * @param index Rectangle overlay index.
     * @param mode Generic Histogram, Projection, or Measure mode.
     */
    void emitRectangleAnalysisRequest(int index, AnalysisMode mode);
    /**
     * @brief Requests generic analysis for the complete current image.
     * @param mode Generic Histogram, Projection, or Measure mode.
     */
    void emitFullImageAnalysisRequest(AnalysisMode mode);
    [[nodiscard]] bool hasImage() const noexcept;
    [[nodiscard]] int lineNearEndpoint(const QPointF& scenePosition, int* endpointIndex = nullptr) const;
    [[nodiscard]] int lineNearLine(const QPointF& scenePosition) const;
    [[nodiscard]] int rectangleNearHandle(const QPointF& scenePosition, int* handleIndex = nullptr) const;
    [[nodiscard]] int rectangleContaining(const QPointF& scenePosition) const;
    /** @brief Returns a resize-corner or outside-corner rotation-zone position in image coordinates. */
    [[nodiscard]] QPointF rectangleHandlePosition(const AnalysisRegion& region, int handleIndex) const;
    /** @brief Snaps a line endpoint to the nearest absolute 45-degree direction when requested. */
    [[nodiscard]] QPoint snappedLineEndpoint(const QPointF& scenePosition,
                                              const QPoint& origin,
                                              Qt::KeyboardModifiers modifiers) const;
    /** @brief Converts an image-space point into the rectangle's local axes. */
    [[nodiscard]] QPointF rectangleLocalPoint(const AnalysisRegion& region,
                                              const QPointF& scenePosition) const;
    /** @brief Converts a rectangle-local point into image coordinates. */
    [[nodiscard]] QPointF rectangleScenePoint(const AnalysisRegion& region,
                                              const QPointF& localPosition) const;
    /** @brief Normalizes a screen-clockwise angle to [-180, 180) degrees. */
    [[nodiscard]] static double normalizedRectangleAngle(double angle) noexcept;
    [[nodiscard]] QPoint clampImagePoint(const QPointF& scenePosition) const;
    /** @brief Rotates the selected Rectangle to a snapped keyboard angle. */
    void rotateRectangleByShortcut(int direction, double step);
    [[nodiscard]] int shortcutRectangleIndex() const;

    QGraphicsScene* m_scene = nullptr;
    QGraphicsView* m_view = nullptr;
    QWidget* m_menuParent = nullptr;
    QPointer<QMenu> m_contextMenu;
    QGraphicsLineItem* m_previewOutlineItem = nullptr;
    QGraphicsLineItem* m_previewItem = nullptr;
    QGraphicsRectItem* m_previewRectangleOutline = nullptr;
    QGraphicsRectItem* m_previewRectangle = nullptr;

    QSize m_imageSize;
    qreal m_pixelAspectRatio = 1.0;
    DrawShape m_drawShape = DrawShape::None;
    bool m_hasStart = false;
    int m_dragLineIndex = -1;
    int m_dragEndpoint = -1;
    QPoint m_lineDragStart;
    QLine m_lineDragOrigin;
    int m_dragRectangleIndex = -1;
    int m_dragRectangleHandle = -1;
    int m_hoverLineIndex = -1;
    int m_hoverLineEndpoint = -1;
    int m_hoverRectangleIndex = -1;
    int m_hoverRectangleHandle = -1;
    std::uint64_t m_activeRegionId = 0;
    QPointF m_rectangleDragStart;
    double m_rectangleDragStartAngle = 0.0;
    AnalysisRegion m_rectangleDragOrigin;
    QPoint m_lineStart;
    RoiRepository m_regions;
    QVector<LineProfileOverlay> m_lines;
    QVector<RectangleOverlay> m_rectangles;
    std::function<void(AnalysisRequest)> m_analysisRequestCallback;
    std::function<void()> m_clearResultsCallback;
    std::function<bool()> m_analysisAvailabilityCallback;
    std::function<void(std::uint64_t)> m_regionRemovedCallback;
    std::function<void(AnalysisRegion)> m_regionChangedCallback;
};
