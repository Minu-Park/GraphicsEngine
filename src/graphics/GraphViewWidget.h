#pragma once

/**
 * @file GraphViewWidget.h
 * @brief Renders GraphData with Qt painter and provides LineProfile coordinate editing.
 *
 * Handles Histogram, LineProfile, ProjectionProfile rendering, hover tooltips,
 * projection X/Y toggles, and mean baseline display.
 */

#include "engine/graph/GraphTypes.h"

#include <QMarginsF>
#include <QWidget>

class QLabel;
class QSpinBox;

class GraphViewWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit GraphViewWidget(QWidget* parent = nullptr);

    void setGraphData(const GraphData& data);

signals:
    void lineProfileLineEdited(QLine line);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct AxisRange
    {
        double minX = 0.0;
        double maxX = 1.0;
        double minY = 0.0;
        double maxY = 1.0;
        bool valid = false;
    };

    struct LayoutMetrics
    {
        QRectF titleRect;
        QRectF plotRect;
        QRectF xLabelRect;
        QRectF minXRect;
        QRectF maxXRect;
        QRectF minYRect;
        QRectF maxYRect;
        QRectF legendRect;
        QRectF projectionXRect;
        QRectF projectionYRect;
    };

    [[nodiscard]] QRectF plotRect() const;
    [[nodiscard]] LayoutMetrics layoutMetrics() const;
    [[nodiscard]] AxisRange axisRange() const;
    [[nodiscard]] QVector<const GraphSeries*> activeSeries() const;
    [[nodiscard]] QPointF mapToPlot(double x, double y, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] double plotToX(double plotX, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] QString formatAxisValue(double value) const;
    [[nodiscard]] bool hasProjectionAxisToggle() const noexcept;
    [[nodiscard]] bool hasLineProfileControls() const noexcept;
    void drawProjectionAxisToggle(QPainter& painter, const LayoutMetrics& layout);
    void updateLineProfileControls();
    void updateLineProfileControlGeometry();
    void emitLineProfileLineEdited();
    void updateHover(const QPoint& position);

    GraphData m_data;
    QPoint m_hoverPosition;
    int m_hoverIndex = -1;
    Qt::Orientation m_projectionAxis = Qt::Horizontal;
    mutable AxisRange m_cachedAxisRange;
    mutable GraphSeriesRole m_cachedAxisRole = GraphSeriesRole::Default;
    mutable bool m_axisRangeDirty = true;
    QSpinBox* m_lineX1 = nullptr;
    QSpinBox* m_lineY1 = nullptr;
    QSpinBox* m_lineX2 = nullptr;
    QSpinBox* m_lineY2 = nullptr;
    QLabel* m_lineStartLabel = nullptr;
    QLabel* m_lineEndLabel = nullptr;
    bool m_updatingLineControls = false;
};
