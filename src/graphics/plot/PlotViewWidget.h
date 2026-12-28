#pragma once
#include "graphics/data/GraphicsLengthDisplayUnit.h"
#include "graphics/plot/PlotInteractionState.h"

#include "GraphicsEnginePresentationExport.h"

/**
 * @file PlotViewWidget.h
 * @brief Renders AnalysisDataset with Qt painter and provides LineProfile coordinate editing.
 *
 * Handles Histogram, LineProfile, ProjectionProfile rendering, direct Inspect
 * annotations, interval comparison output, projection X/Y toggles, and mean baselines.
 */

#include "engine/analysis/AnalysisTypes.h"
#include "graphics/plot/PlotSeriesSummary.h"

#include <QMarginsF>
#include <QUuid>
#include <QWidget>

#include <optional>

class QLabel;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class PlotReadoutWidget;
class QSpinBox;
class QToolButton;
class QCheckBox;
class QButtonGroup;
class QWheelEvent;

class GRAPHICSENGINEPRESENTATION_EXPORT PlotViewWidget final : public QWidget
{
    Q_OBJECT
    /** @brief Optional consumer UI colors; invalid values use the Qt palette. */
    Q_PROPERTY(QColor plotSurfaceColor MEMBER m_plotSurfaceColor)
    Q_PROPERTY(QColor plotBorderColor MEMBER m_plotBorderColor)
    Q_PROPERTY(QColor plotSecondaryTextColor MEMBER m_plotSecondaryTextColor)
    Q_PROPERTY(QColor plotWarningColor MEMBER m_plotWarningColor)
    Q_PROPERTY(QColor plotHoverColor MEMBER m_plotHoverColor)
    Q_PROPERTY(QColor plotActiveColor MEMBER m_plotActiveColor)

public:
    explicit PlotViewWidget(QWidget* parent = nullptr);
    using InteractionMode = PlotInteractionMode;
    /** @brief Copies actual GUI selections and current displayed X-axis field. */
    [[nodiscard]] PlotInteractionState interactionState() const;
    /** @brief Validates then assigns selections through existing axis/mode commands. */
    bool setInteractionState(const PlotInteractionState& state);
    /** @brief Uses the same clear action as the GUI across both Projection axes. */
    void clearInteractionState();
    /** @brief Copies effective Y bounds and their displayed-data identity. */
    [[nodiscard]] PlotViewSettings viewSettings() const;
    /** @brief Shares Y-range validation and application with the GUI controls. */
    bool setViewSettings(const PlotViewSettings& settings);

    void setAnalysisDataset(const AnalysisDataset& data);
    /** @brief Returns a copy of the latest source-domain data represented by this view. */
    [[nodiscard]] AnalysisDataset analysisData() const;
    /**
     * @brief Refreshes the same tool without resetting plot interaction.
     * @param data New samples in the same source, region, field and axis domain.
     * @note A changed domain starts a new plot state. Pinned coordinates refer to
     *       the new dataset; use a separate result view for a fixed-frame reference.
     */
    void refreshAnalysisDataset(const AnalysisDataset& data);
    /** @brief Shows the opt-in Live control in the analysis band. */
    void setLiveControlVisible(bool visible);
    /** @brief Updates the opt-in Live state and whether current geometry can be followed. */
    void setLiveControlState(bool live, bool available);
    /**
     * @brief Stores the request metadata needed for safe Histogram recalculation.
     * @param request Request that produced the current immutable result.
     */
    void setAnalysisRequest(const AnalysisRequest& request);
    /**
     * @brief Associates the immutable result identity with this plot tab.
     * @param resultId Published result ID; a null ID clears the association.
     */
    void setAnalysisResultId(const QUuid& resultId);
    /** @brief Returns the published result identity represented by this tab. */
    [[nodiscard]] QUuid analysisResultId() const;
    void setLengthDisplayUnit(GraphicsLengthDisplayUnit unit);
    void fitToData();
    [[nodiscard]] std::uint64_t lineProfileId() const noexcept;
    [[nodiscard]] std::uint64_t analysisRegionId() const noexcept;
    /** @brief Returns the source-qualified region identity represented by this plot. */
    [[nodiscard]] AnalysisRegionKey analysisRegionKey() const;

signals:
    void lineProfileLineEdited(QLine line);
    /** Requests a new immutable Histogram result using edited bin settings. */
    void histogramBinSettingsRequested(AnalysisRequest request);
    /** Requests that the owner change this plot's update mode. */
    void liveModeRequested(bool live);

protected:
    void paintEvent(QPaintEvent* event) override;
    /** @brief Repaints axis command feedback when a settings popup opens or closes. */
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    /** @brief Shares the emphasized axis-title font between layout and painting. */
    [[nodiscard]] QFont axisLabelFont() const;
    QColor m_plotSurfaceColor;
    QColor m_plotBorderColor;
    QColor m_plotSecondaryTextColor;
    QColor m_plotWarningColor;
    QColor m_plotHoverColor;
    QColor m_plotActiveColor;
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

    /** @brief Stores Inspect and Interval Compare selections for one Projection axis. */
    struct ProjectionSelectionState
    {
        std::optional<double> pinnedInspectX;
        QVector<XRangeSelection> ranges;
    };

    struct AxisRange
    {
        double minX = 0.0;
        double maxX = 1.0;
        double minY = 0.0;
        double maxY = 1.0;
        bool valid = false;
    };

    /** @brief Shares one displayed Y scale across grid ticks and mean labels. */
    struct YAxisTicks
    {
        int exponent = 0;
        double offset = 0.0;
        QString scaleLabel;
        QVector<double> values;
        QStringList labels;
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
        QRectF yScaleRect;
        QVector<QRectF> yTickRects;
        QRectF legendRect;
        QVector<int> legendRowForItem;
        qreal legendLineHeight = 0.0;
        qreal analysisBandHeight = 0.0;
        QRectF zoomInRect;
        QRectF zoomOutRect;
        QRectF fitRect;
        QRectF inspectModeRect;
        QRectF intervalCompareModeRect;
        QRectF clearComparisonRect;
        QRectF actionGroupRect;
        QRectF liveToggleRect;
        QRectF projectionXRect;
        QRectF projectionYRect;
    };

    [[nodiscard]] QRectF plotRect() const;
    /** @brief Computes plot geometry with endpoint tick labels kept inside the axis span. */
    [[nodiscard]] LayoutMetrics layoutMetrics() const;
    /** @brief Returns the visible range: the zoom, or the cached data range with any manual Y range. */
    [[nodiscard]] AxisRange axisRange() const;
    /** @brief Computes the data range of the active series; invalid when no finite X exists. */
    [[nodiscard]] AxisRange dataAxisRange() const;
    /**
     * @brief Recomputes the cached data range after data, unit, projection axis or manual Y changes.
     * @note Drops the zoom when no data remains, except for an empty histogram that keeps the user's range.
     */
    void refreshAxisRange();
    /** @brief Builds six Y ticks for the five plot divisions and their common scale label. */
    [[nodiscard]] YAxisTicks yAxisTicks(const AxisRange& range) const;
    /** @brief Formats axis-only text within a fixed gutter; readouts retain source precision. */
    [[nodiscard]] QString formatYAxisTick(double value, int exponent, double offset = 0.0) const;
    /** @brief Reserves Y text space from font metrics independently of the current data. */
    [[nodiscard]] qreal yAxisValueWidth() const;
    [[nodiscard]] QVector<const AnalysisSeries*> activeSeries() const;
    [[nodiscard]] QPointF mapToPlot(double x, double y, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] double plotToX(double plotX, const QRectF& plot, const AxisRange& range) const;
    [[nodiscard]] double plotToY(double plotY, const QRectF& plot, const AxisRange& range) const;
    /** @brief Snaps an interval endpoint to an authoritative histogram edge. */
    [[nodiscard]] double snapHistogramX(double x) const;
    /**
     * @brief Formats a plotted value with adaptive precision and a four-place minimum when needed.
     * @param value Numeric axis, tooltip, or comparison value.
     * @param span Visible span of the axis whose ends must stay distinct, or zero.
     * @return The formatted value with unnecessary trailing places omitted.
     * @note Small magnitudes retain their existing higher precision, while integer values are not
     *       padded with unnecessary fractional zeros.
    */
    [[nodiscard]] QString formatAxisValue(double value, double span = 0.0) const;
    /** @brief Formats an X position, bin edge or X difference down to 1 nm for a length. */
    [[nodiscard]] QString formatXReadout(double value) const;
    /** @brief Formats a Y sample, mean or Y difference down to 1 nm for a length. */
    [[nodiscard]] QString formatYReadout(double value) const;
    /** @brief Formats a difference of two X values; a result that is only double rounding reads as zero. */
    [[nodiscard]] QString formatXDifference(double difference) const;
    /** @brief Formats a difference of two Y values; a result that is only double rounding reads as zero. */
    [[nodiscard]] QString formatYDifference(double difference) const;
    /** @brief Formats an integral source code without fractional padding. */
    [[nodiscard]] QString formatSourceCodeValue(double value) const;
    /** @brief Formats Histogram counts as integral values whenever possible. */
    [[nodiscard]] QString formatCountValue(double value) const;
    /** @brief Formats a plotted Y value according to the active analysis mode. */
    [[nodiscard]] QString formatYValue(double value) const;
    [[nodiscard]] QString xAxisLabel() const;
    [[nodiscard]] QString yAxisLabel() const;
    /** @brief Returns compact `X` text with only its declared unit appended. */
    [[nodiscard]] QString compactXAxisValueLabel() const;
    /**
     * @brief Returns compact `Y` or `Y (Mean)` text with unit and series identity when required.
     * @param series Series whose identity disambiguates a multi-series plot.
     * @param mean True to append the `Mean` qualifier.
     * @param includeSeries True to append the series identity on multi-series plots.
     */
    [[nodiscard]] QString compactYAxisValueLabel(const AnalysisSeries& series,
                                                 bool mean = false,
                                                 bool includeSeries = true) const;
    /**
     * @brief Returns plot-bounded annotation placements in preferred collision order.
     * @param anchor Plotted data point that owns the annotation.
     * @param width Annotation width in widget pixels.
     * @param height Annotation height in widget pixels.
     * @param plot Active plot rectangle.
     * @return Candidate rectangles, with Projection annotations centered on their marker first.
     */
    [[nodiscard]] QVector<QRectF> dataAnnotationCandidates(const QPointF& anchor,
                                                           qreal width,
                                                           qreal height,
                                                           const QRectF& plot) const;
    /**
     * @brief Formats an X interval with its actual inclusive or exclusive boundaries.
     * @param selection Selected data-domain X interval.
     * @param exactHistogramBins True when the upper histogram edge is exclusive.
     * @param discreteSource True when source-code formatting is appropriate.
     * @return A compact inequality expression that matches the range calculation.
     */
    [[nodiscard]] QString formatXRangeAnnotation(const XRangeSelection& selection,
                                                 bool exactHistogramBins,
                                                 bool discreteSource) const;
    void rebuildDisplayedData();
    /** @brief Clears hover, inspect pins, A/B intervals and drags that belong to the previous data domain. */
    void clearDomainInteraction();
    /** @brief Refreshes the axis range and every domain-dependent control after a domain change. */
    void refreshDomainPresentation();
    [[nodiscard]] bool hasProjectionAxisToggle() const noexcept;
    /** @brief Switches Projection axes while preserving independent X/Y selections. */
    void setProjectionAxis(Qt::Orientation axis);
    [[nodiscard]] bool hasLineProfileControls() const noexcept;
    /** @brief Changes the meaning of a primary plot drag. */
    void setInteractionMode(InteractionMode mode);
    /** @brief Synchronizes the mode controls and cursor with the active mode. */
    void updateInteractionModeControls();
    /** @brief Removes the pinned inspection point and range selections without changing the view range. */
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
    /** @brief Returns whether the Histogram X-axis title opens the bin editor. */
    [[nodiscard]] bool isXAxisHistogramControlHit(const QPointF& position, const LayoutMetrics& layout) const;
    /** @brief Opens or closes the compact Histogram bin editor beside the X-axis title. */
    void toggleHistogramBinPopup();
    /** @brief Synchronizes the Histogram bin popup with the current result and unit; keeps an unconfirmed edit. */
    void updateHistogramBinPopupControls();
    /** @brief Enables only the controls for the selected Histogram bin mode. */
    void updateHistogramBinModeControls();
    /** @brief Emits a safe Histogram recalculation request from popup values. */
    void commitHistogramBinSettings();
    void updateLineProfileControls();
    /** @brief Measures endpoint editors using the active style and their complete coordinate range. */
    [[nodiscard]] QSize lineProfileEditorSize() const;
    /** @brief Right edge of the first legend row, where the coordinate group starts after a fixed gap. */
    [[nodiscard]] qreal lineProfileLegendRight(const LayoutMetrics& layout) const;
    /** @brief Left edge of the first visible tool action in the band/overlay row. */
    [[nodiscard]] int lineProfileFirstToolLeft(const LayoutMetrics& layout) const;
    /** @brief Whether the whole natural-width coordinate group fits before the first tool action. */
    [[nodiscard]] bool lineProfileGroupFits() const;
    void updateLineProfileControlGeometry();
    void emitLineProfileLineEdited();
    void zoomX(double scale);
    /** @brief Shares domain-coordinate picking between pointer and consumer interaction. */
    void selectHoverAtX(double xValue);
    /** @brief Shares the same point lookup between formatted GUI annotations and typed readouts. */
    [[nodiscard]] int inspectIndexAtX(const AnalysisSeries& series, double x) const;
    void updateHover(const QPoint& position);
    /**
     * @brief Updates the hovered A/B range without creating a native tooltip.
     * @param xValue Displayed X under the pointer inside the plot.
     */
    void updateRangeComparisonHover(double xValue);
    /** @brief Builds a compact X-value annotation for an inspected coordinate. */
    [[nodiscard]] QString inspectXAnnotation(double x) const;
    /** @brief Builds a compact Y-value annotation for one inspected series marker. */
    [[nodiscard]] QString inspectYAnnotation(const AnalysisSeries& series, double x) const;
    /**
     * @brief Builds one combined X/Y annotation for an inspected series marker.
     * @param series Series that owns the inspected point.
     * @param x Inspected data-domain X coordinate.
     * @param prefix Optional A/B inspection identity shown on the X line.
     * @return Two-line annotation text attached to the inspected data point.
     */
    [[nodiscard]] QString inspectXYAnnotation(const AnalysisSeries& series,
                                              double x,
                                              const QString& prefix = {}) const;
    /**
     * @brief Builds comparison-only Delta lines for pinned A and live B inspection points.
     * @return X and per-series Y `B - A` values, or no lines until both points exist.
     */
    [[nodiscard]] QStringList inspectComparisonDeltaLines() const;
    /** @brief Builds the source range and mean-value annotation attached to an A/B band. */
    [[nodiscard]] QStringList rangeAnnotationLines(const XRangeSelection& selection,
                                                   const QString& label) const;
    /**
     * @brief Builds one combined X-range/Y-mean annotation for an A/B interval.
     * @param selection Selected data-domain X interval.
     * @param label Optional A/B interval identity shown on the X line.
     * @return Multiline annotation text containing the X range and every series mean.
     */
    [[nodiscard]] QString rangeXYAnnotation(const XRangeSelection& selection,
                                            const QString& label) const;
    /** @brief Builds comparison-only delta lines after both A/B intervals exist. */
    [[nodiscard]] QStringList rangeComparisonDeltaLines() const;
    /** @brief Updates the comparison-only readout used by Inspect and Interval Compare. */
    void updateReadout();
    /** @brief Positions the readout below the common right-anchored action set. */
    void updateReadoutGeometry();
    /** @brief Returns true when finite plotted Y data lies outside the visible Y range. */
    [[nodiscard]] bool isYRangeClipped(const AxisRange& range) const;
    void setViewRange(AxisRange range);
    /** @brief Returns the A and B intervals: the two most recent selections, oldest first. */
    [[nodiscard]] static QVector<XRangeSelection> comparedRanges(
        const QVector<XRangeSelection>& selections);
    /** @brief Appends a completed interval and keeps only the two most recent ones. */
    static void appendComparedRange(QVector<XRangeSelection>& selections,
                                    const XRangeSelection& selection);
    /** @brief Returns the series role that activeSeries() selects. */
    [[nodiscard]] AnalysisSeriesRole activeSeriesRole() const noexcept;
    /**
     * @brief Returns the finite mean of each active series' Y values, in activeSeries() order.
     * @note Computed once per data revision and active role; returned by value
     *       (implicitly shared).
     */
    [[nodiscard]] QVector<std::optional<double>> activeSeriesMeans() const;
    /**
     * @brief Returns each active series' summary over [minX, maxX], in activeSeries() order.
     * @note Cached per data revision, active role, and interval, so repeated
     *       paints and readout updates do not rescan the series. Returned by
     *       value (implicitly shared) because a later call may evict the entry.
     */
    [[nodiscard]] QVector<PlotSeriesSummary::RangeSummary> activeRangeSummaries(
        double minX,
        double maxX) const;

    /** Data-dependent results keyed by the displayed-data revision and active role. */
    struct SeriesMeanCache
    {
        std::uint64_t revision = 0;
        AnalysisSeriesRole role = AnalysisSeriesRole::Default;
        bool valid = false;
        QVector<std::optional<double>> means;
    };
    struct RangeSummaryCacheEntry
    {
        std::uint64_t revision = 0;
        AnalysisSeriesRole role = AnalysisSeriesRole::Default;
        double minX = 0.0;
        double maxX = 0.0;
        QVector<PlotSeriesSummary::RangeSummary> summaries;
    };
    struct YClipCache
    {
        std::uint64_t revision = 0;
        AnalysisSeriesRole role = AnalysisSeriesRole::Default;
        AxisRange range;
        bool valid = false;
        bool clipped = false;
    };

    friend class PlotViewWidgetTests;

    AnalysisDataset m_sourceData;
    AnalysisDataset m_data;
    AnalysisRequest m_analysisRequest;
    bool m_hasAnalysisRequest = false;
    QUuid m_analysisResultId;
    GraphicsLengthDisplayUnit m_lengthDisplayUnit = GraphicsLengthDisplayUnit::Automatic;
    QPoint m_hoverPosition;
    int m_hoverIndex = -1;
    std::optional<double> m_hoverX;
    std::optional<double> m_pinnedInspectX;
    QVector<XRangeSelection> m_rangeSelections;
    YRangeSelection m_manualYRange;
    bool m_manualYRangeActive = false;
    bool m_yAxisRangeHovered = false;
    bool m_xAxisHistogramHovered = false;
    int m_hoveredRangeIndex = -1;
    InteractionMode m_interactionMode = InteractionMode::Inspect;
    Qt::Orientation m_projectionAxis = Qt::Horizontal;
    ProjectionSelectionState m_projectionXSelections;
    ProjectionSelectionState m_projectionYSelections;
    /** Data axis range for m_cachedAxisRevision and m_cachedAxisRole; see refreshAxisRange(). */
    AxisRange m_cachedAxisRange;
    AnalysisSeriesRole m_cachedAxisRole = AnalysisSeriesRole::Default;
    std::uint64_t m_cachedAxisRevision = 0;
    /** Advanced whenever m_data is rebuilt; keys the axis range and the summary caches below. */
    std::uint64_t m_dataRevision = 0;
    mutable SeriesMeanCache m_seriesMeanCache;
    /** A few recent intervals: the two A/B selections, a live drag, and the whole series. */
    mutable QVector<RangeSummaryCacheEntry> m_rangeSummaryCache;
    mutable int m_nextRangeSummarySlot = 0;
    mutable YClipCache m_yClipCache;
    AxisRange m_viewRange;
    bool m_viewRangeActive = false;
    QPoint m_xPanStart;
    AxisRange m_xPanRange;
    bool m_xPanActive = false;
    bool m_xPanMoved = false;
    QPoint m_rangeDragStartPosition;
    std::optional<double> m_rangeDragStartX;
    std::optional<double> m_rangeDragCurrentX;
    bool m_rangeDragActive = false;
    bool m_rangeDragMoved = false;
    QWidget* m_lineProfileGroup = nullptr;
    QSpinBox* m_lineX1 = nullptr;
    QSpinBox* m_lineY1 = nullptr;
    QSpinBox* m_lineX2 = nullptr;
    QSpinBox* m_lineY2 = nullptr;
    QLabel* m_lineStartLabel = nullptr;
    QLabel* m_lineEndLabel = nullptr;
    QToolButton* m_zoomInButton = nullptr;
    QToolButton* m_zoomOutButton = nullptr;
    QToolButton* m_fitButton = nullptr;
    QToolButton* m_inspectModeButton = nullptr;
    QToolButton* m_intervalCompareModeButton = nullptr;
    QToolButton* m_clearComparisonButton = nullptr;
    QToolButton* m_projectionAxisXButton = nullptr;
    QToolButton* m_projectionAxisYButton = nullptr;
    QButtonGroup* m_projectionAxisButtonGroup = nullptr;
    QCheckBox* m_liveToggle = nullptr;
    PlotReadoutWidget* m_readout = nullptr;
    QFrame* m_yRangePopup = nullptr;
    QComboBox* m_yRangeModeComboBox = nullptr;
    QDoubleSpinBox* m_yRangeMinimumSpinBox = nullptr;
    QDoubleSpinBox* m_yRangeMaximumSpinBox = nullptr;
    QFrame* m_histogramBinPopup = nullptr;
    QComboBox* m_histogramBinModeComboBox = nullptr;
    QDoubleSpinBox* m_histogramBinWidthSpinBox = nullptr;
    QSpinBox* m_histogramBinCountSpinBox = nullptr;
    /** Field texts as last shown from a result or requested by the user; another text is an unconfirmed edit. */
    QString m_confirmedHistogramBinWidthText;
    QString m_confirmedHistogramBinCountText;
    QLabel* m_histogramBinSummaryLabel = nullptr;
    bool m_updatingHistogramBinControls = false;
    bool m_updatingLineControls = false;
};
