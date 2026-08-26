#pragma once

/**
 * @file PlotViewWidget.h
 * @brief Renders AnalysisData with Qt painter and provides LineProfile coordinate editing.
 *
 * Handles Histogram, LineProfile, ProjectionProfile rendering, hover tooltips,
 * temporary point comparison, recent range-mean comparison, projection X/Y
 * toggles, and mean baseline display.
 */

#include "engine/analysis/AnalysisTypes.h"

#include <QMarginsF>
#include <QWidget>

#include <optional>

class QLabel;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QSpinBox;
class QToolButton;
class QWheelEvent;

class PlotViewWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit PlotViewWidget(QWidget* parent = nullptr);

    void setAnalysisData(const AnalysisData& data);
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    void fitToData();
    [[nodiscard]] std::uint64_t lineProfileId() const noexcept;
    [[nodiscard]] std::uint64_t analysisRegionId() const noexcept;
    /** @brief Returns the source-qualified region identity represented by this plot. */
    [[nodiscard]] AnalysisRegionKey analysisRegionKey() const;

signals:
    void lineProfileLineEdited(QLine line);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    enum class InteractionMode
    {
        Move,
        RangeCompare
    };

    struct XRangeSelection
    {
        double minX = 0.0;
        double maxX = 0.0;
    };

    struct YRangeSelection
    {
        double minY = 0.0;
        double maxY = 1.0;
    };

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
        QRectF yAxisLabelRect;
        QRectF legendRect;
        QRectF zoomInRect;
        QRectF zoomOutRect;
        QRectF fitRect;
        QRectF moveModeRect;
        QRectF rangeCompareModeRect;
        QRectF clearComparisonRect;
        QRectF actionGroupRect;
        QRectF projectionXRect;
        QRectF projectionYRect;
    };

    [[nodiscard]] QRectF plotRect() const;
    [[nodiscard]] LayoutMetrics layoutMetrics() const;
    [[nodiscard]] AxisRange axisRange() const;
    [[nodiscard]] QVector<const AnalysisSeries*> activeSeries() const;
    [[nodiscard]] QPointF mapToPlot(double x, double y, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] double plotToX(double plotX, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] double plotToY(double plotY, const QRectF& plot, const AxisRange& range) const;
    /**
     * @brief Formats a plotted value with adaptive precision and a four-place minimum when needed.
     * @param value Numeric axis, tooltip, or comparison value.
     * @return The formatted value with unnecessary trailing places omitted.
     * @note Small magnitudes retain their existing higher precision, while integer values are not
     *       padded with unnecessary fractional zeros.
     */
    [[nodiscard]] QString formatAxisValue(double value) const;
    [[nodiscard]] QString xAxisLabel() const;
    [[nodiscard]] QString yAxisLabel() const;
    void rebuildDisplayedData();
    [[nodiscard]] bool hasProjectionAxisToggle() const noexcept;
    [[nodiscard]] bool hasLineProfileControls() const noexcept;
    void drawProjectionAxisToggle(QPainter& painter, const LayoutMetrics& layout);
    /** @brief Changes the meaning of a primary plot drag. */
    void setInteractionMode(InteractionMode mode);
    /** @brief Synchronizes the mode controls and cursor with the active mode. */
    void updateInteractionModeControls();
    /** @brief Removes the point and range comparison state without changing the view range. */
    void clearComparisons();
    /** @brief Opens or closes the compact Y-axis range editor beside the axis title. */
    void toggleYRangePopup();
    /** @brief Synchronizes the Y-axis popup controls with the current range state. */
    void updateYRangePopupControls();
    /** @brief Enables manual Y fields only when the popup is in Manual mode. */
    void updateYRangeModeControls();
    /** @brief Commits a valid automatic or manual Y-axis range without closing the popup. */
    void commitYRangeSettings();
    /** @brief Updates presentation that depends on whether Y is manually bounded. */
    void updateYRangePresentation();
    /** @brief Returns whether the visible Y-axis title was clicked or hovered. */
    [[nodiscard]] bool isYAxisRangeControlHit(const QPointF& position) const;
    void updateLineProfileControls();
    void updateLineProfileControlGeometry();
    void emitLineProfileLineEdited();
    void zoomX(double scale);
    void updateHover(const QPoint& position);
    /**
     * @brief Updates the hovered A/B range without creating a native tooltip.
     * @param position Current plot-local pointer position.
     */
    void updateRangeComparisonHover(const QPoint& position);
    /** @brief Builds the fixed in-plot A/B comparison summary. */
    [[nodiscard]] QStringList rangeComparisonSummaryLines() const;
    void setViewRange(AxisRange range);

    AnalysisData m_sourceData;
    AnalysisData m_data;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    QPoint m_hoverPosition;
    int m_hoverIndex = -1;
    std::optional<double> m_hoverX;
    std::optional<double> m_comparisonReferenceX;
    QVector<XRangeSelection> m_rangeSelections;
    YRangeSelection m_manualYRange;
    bool m_manualYRangeActive = false;
    bool m_yAxisRangeHovered = false;
    int m_hoveredRangeIndex = -1;
    InteractionMode m_interactionMode = InteractionMode::Move;
    Qt::Orientation m_projectionAxis = Qt::Horizontal;
    mutable AxisRange m_cachedAxisRange;
    mutable AnalysisSeriesRole m_cachedAxisRole = AnalysisSeriesRole::Default;
    mutable bool m_axisRangeDirty = true;
    AxisRange m_viewRange;
    mutable bool m_viewRangeActive = false;
    QPoint m_xPanStart;
    AxisRange m_xPanRange;
    bool m_xPanActive = false;
    bool m_xPanMoved = false;
    QPoint m_rangeDragStartPosition;
    std::optional<double> m_rangeDragStartX;
    std::optional<double> m_rangeDragCurrentX;
    bool m_rangeDragActive = false;
    bool m_rangeDragMoved = false;
    QSpinBox* m_lineX1 = nullptr;
    QSpinBox* m_lineY1 = nullptr;
    QSpinBox* m_lineX2 = nullptr;
    QSpinBox* m_lineY2 = nullptr;
    QLabel* m_lineStartLabel = nullptr;
    QLabel* m_lineEndLabel = nullptr;
    QToolButton* m_zoomInButton = nullptr;
    QToolButton* m_zoomOutButton = nullptr;
    QToolButton* m_fitButton = nullptr;
    QToolButton* m_moveModeButton = nullptr;
    QToolButton* m_rangeCompareModeButton = nullptr;
    QToolButton* m_clearComparisonButton = nullptr;
    QFrame* m_yRangePopup = nullptr;
    QComboBox* m_yRangeModeComboBox = nullptr;
    QDoubleSpinBox* m_yRangeMinimumSpinBox = nullptr;
    QDoubleSpinBox* m_yRangeMaximumSpinBox = nullptr;
    bool m_updatingLineControls = false;
};
