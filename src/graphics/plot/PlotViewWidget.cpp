#include "PlotViewWidget.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QLabel>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QScreen>
#include <QSignalBlocker>
#include <QStringList>
#include <QSpinBox>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace
{
constexpr int kGridLineCount = 4;
constexpr qreal kPlotVerticalStrokeInset = 2.0;
constexpr qreal kMinimumXAxisLabelInset = 8.0;

struct MeanAnnotation
{
    QString label;
    QColor color;
    qreal y = 0.0;
};

[[nodiscard]] QColor plotLineColor(const AnalysisSeries& series)
{
    return series.color.isValid() ? series.color : QColor(47, 98, 190);
}

[[nodiscard]] QColor softenedLineColor(const QColor& color)
{
    return QColor::fromHsv(color.hue(), std::min(220, color.saturation() + 20), std::max(120, color.value()));
}

[[nodiscard]] QColor plotStrokeColor(const QColor& color)
{
    QColor strokeColor = softenedLineColor(color);
    strokeColor.setAlpha(200);
    return strokeColor;
}

[[nodiscard]] std::optional<double> meanValue(const QVector<double>& values)
{
    double sum = 0.0;
    int count = 0;
    for (const double value : values)
    {
        if (!std::isfinite(value))
        {
            continue;
        }

        sum += value;
        ++count;
    }

    if (count <= 0)
    {
        return std::nullopt;
    }

    return sum / static_cast<double>(count);
}

/**
 * @brief Computes the finite Y mean for samples whose X values fall in a range.
 * @param series Series to sample.
 * @param minX Inclusive lower X bound.
 * @param maxX Inclusive upper X bound.
 * @return The finite sample mean, or no value when the range has no finite samples.
 */
[[nodiscard]] std::optional<double> meanValueInRange(const AnalysisSeries& series,
                                                     const double minX,
                                                     const double maxX)
{
    const int count = std::min(series.x.size(), series.y.size());
    double sum = 0.0;
    int finiteCount = 0;
    for (int index = 0; index < count; ++index)
    {
        if (!std::isfinite(series.x[index]) || !std::isfinite(series.y[index])
            || series.x[index] < minX || series.x[index] > maxX)
        {
            continue;
        }

        sum += series.y[index];
        ++finiteCount;
    }

    if (finiteCount <= 0)
    {
        return std::nullopt;
    }

    return sum / static_cast<double>(finiteCount);
}

[[nodiscard]] int nearestFiniteSampleIndex(const AnalysisSeries& series, const double x)
{
    const int count = std::min(series.x.size(), series.y.size());
    int nearest = -1;
    double nearestDistance = std::numeric_limits<double>::max();
    for (int index = 0; index < count; ++index)
    {
        if (!std::isfinite(series.x[index]) || !std::isfinite(series.y[index]))
        {
            continue;
        }

        const double distance = std::abs(series.x[index] - x);
        if (distance < nearestDistance)
        {
            nearestDistance = distance;
            nearest = index;
        }
    }

    return nearest;
}

[[nodiscard]] QString axisLabelWithUnit(const QString& label,
                                        const std::optional<GraphicsLengthUnit>& unit)
{
    if (!unit.has_value() || label.isEmpty())
    {
        return label;
    }

    return QStringLiteral("%1 (%2)")
        .arg(label, QString::fromUtf8(graphicsLengthUnitSymbol(*unit)));
}

[[nodiscard]] QString physicalEndpointTooltip(
    const QString& pointName,
    const std::optional<QPointF>& point,
    const std::optional<GraphicsLengthUnit>& unit)
{
    if (!point.has_value() || !unit.has_value())
    {
        return QString();
    }

    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(*unit));
    return QObject::tr("%1 physical endpoint: X %2 %3, Y %4 %3. Pixel coordinates remain editable.")
        .arg(pointName,
             QString::number(point->x(), 'g', 8),
             symbol,
             QString::number(point->y(), 'g', 8));
}

/**
 * @brief Paints the Y-axis editor background independently of the platform popup palette.
 */
class YRangePopupFrame final : public QFrame
{
public:
    explicit YRangePopupFrame(QWidget* parent = nullptr)
        : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
    {
        setFrameStyle(QFrame::NoFrame);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAutoFillBackground(false);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

        const QRectF panelRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(QColor(215, 222, 230, 235), 1.0));
        painter.setBrush(QColor(255, 255, 255, 242));
        painter.drawRoundedRect(panelRect, 10.0, 10.0);
    }
};
}

PlotViewWidget::PlotViewWidget(QWidget* parent)
    : QWidget(parent)
    , m_lineX1(new QSpinBox(this))
    , m_lineY1(new QSpinBox(this))
    , m_lineX2(new QSpinBox(this))
    , m_lineY2(new QSpinBox(this))
    , m_lineStartLabel(new QLabel(tr("P1"), this))
    , m_lineEndLabel(new QLabel(tr("P2"), this))
    , m_zoomInButton(new QToolButton(this))
    , m_zoomOutButton(new QToolButton(this))
    , m_fitButton(new QToolButton(this))
    , m_moveModeButton(new QToolButton(this))
    , m_rangeCompareModeButton(new QToolButton(this))
    , m_clearComparisonButton(new QToolButton(this))
{
    setMinimumSize(420, 210);
    setAttribute(Qt::WA_TranslucentBackground);
    setAutoFillBackground(false);
    setMouseTracking(true);

    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
    {
        spinBox->setObjectName(QStringLiteral("PlotLineProfileCoordinateSpinBox"));
        spinBox->setRange(0, 1000000);
        spinBox->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spinBox->setAlignment(Qt::AlignCenter);
        spinBox->setVisible(false);
        spinBox->setMinimumWidth(54);
        connect(spinBox, qOverload<int>(&QSpinBox::valueChanged), this, [this]()
        {
            emitLineProfileLineEdited();
        });
    }
    m_lineX1->setPrefix(QStringLiteral("X "));
    m_lineY1->setPrefix(QStringLiteral("Y "));
    m_lineX2->setPrefix(QStringLiteral("X "));
    m_lineY2->setPrefix(QStringLiteral("Y "));

    for (QLabel* label : {m_lineStartLabel, m_lineEndLabel})
    {
        label->setObjectName(QStringLiteral("PlotLineProfilePointLabel"));
        label->setAlignment(Qt::AlignCenter);
        label->setVisible(false);
        label->setToolTip(label == m_lineStartLabel ? tr("Start point") : tr("End point"));
    }

    const auto configureActionButton = [](QToolButton* const button,
                                          const QString& iconPath,
                                          const QString& tooltip)
    {
        button->setObjectName(QStringLiteral("PlotViewActionButton"));
        button->setProperty("plotActionRole", QStringLiteral("action"));
        button->setIcon(QIcon(iconPath));
        button->setIconSize(QSize(14, 14));
        button->setToolTip(tooltip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::ArrowCursor);
    };
    configureActionButton(m_zoomInButton,
                          QStringLiteral(":/Resources/Icons/icons8-zoom-in-48.png"),
                          tr("Zoom In"));
    configureActionButton(m_zoomOutButton,
                          QStringLiteral(":/Resources/Icons/icons8-zoom-out-48.png"),
                          tr("Zoom Out"));
    configureActionButton(m_fitButton,
                          QStringLiteral(":/Resources/Icons/icons8-expand-48.png"),
                          tr("Fit plot to data"));
    connect(m_zoomInButton, &QToolButton::clicked, this, [this]() { zoomX(1.2); });
    connect(m_zoomOutButton, &QToolButton::clicked, this, [this]() { zoomX(1.0 / 1.2); });
    connect(m_fitButton, &QToolButton::clicked, this, &PlotViewWidget::fitToData);

    m_yRangePopup = new YRangePopupFrame(this);
    m_yRangePopup->setObjectName(QStringLiteral("PlotViewYRangePopup"));
    m_yRangePopup->setFrameShape(QFrame::NoFrame);
    m_yRangePopup->setFrameShadow(QFrame::Plain);
    m_yRangePopup->setAttribute(Qt::WA_TranslucentBackground, true);
    m_yRangePopup->setFocusPolicy(Qt::StrongFocus);
    m_yRangePopup->setAccessibleName(tr("Y-axis range editor"));

    auto* popupLayout = new QVBoxLayout(m_yRangePopup);
    popupLayout->setContentsMargins(12, 10, 12, 10);
    popupLayout->setSpacing(8);
    auto* popupTitle = new QLabel(tr("Y-axis range"), m_yRangePopup);
    popupTitle->setObjectName(QStringLiteral("PlotViewYRangePopupTitle"));
    popupLayout->addWidget(popupTitle);

    auto* rangeForm = new QFormLayout;
    rangeForm->setHorizontalSpacing(10);
    rangeForm->setVerticalSpacing(6);

    m_yRangeModeComboBox = new QComboBox(m_yRangePopup);
    m_yRangeModeComboBox->setObjectName(QStringLiteral("PlotViewYRangeModeComboBox"));
    m_yRangeModeComboBox->addItem(tr("Automatic"), false);
    m_yRangeModeComboBox->addItem(tr("Manual"), true);
    m_yRangeModeComboBox->setFixedWidth(132);
    rangeForm->addRow(tr("Mode"), m_yRangeModeComboBox);

    const auto configureYRangeSpinBox = [](QDoubleSpinBox* const spinBox,
                                           const QString& objectName)
    {
        spinBox->setObjectName(objectName);
        spinBox->setRange(-1.0e12, 1.0e12);
        spinBox->setDecimals(3);
        spinBox->setSingleStep(1.0);
        spinBox->setAlignment(Qt::AlignRight);
        spinBox->setFixedWidth(132);
    };
    m_yRangeMinimumSpinBox = new QDoubleSpinBox(m_yRangePopup);
    configureYRangeSpinBox(m_yRangeMinimumSpinBox,
                            QStringLiteral("PlotViewYRangeMinimumSpinBox"));
    rangeForm->addRow(tr("Minimum"), m_yRangeMinimumSpinBox);
    m_yRangeMaximumSpinBox = new QDoubleSpinBox(m_yRangePopup);
    configureYRangeSpinBox(m_yRangeMaximumSpinBox,
                            QStringLiteral("PlotViewYRangeMaximumSpinBox"));
    rangeForm->addRow(tr("Maximum"), m_yRangeMaximumSpinBox);
    popupLayout->addLayout(rangeForm);

    connect(m_yRangeModeComboBox,
            qOverload<int>(&QComboBox::currentIndexChanged),
            this,
            [this]()
            {
                updateYRangeModeControls();
                commitYRangeSettings();
            });
    connect(m_yRangeMinimumSpinBox,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this,
            [this]()
            {
                updateYRangeModeControls();
                commitYRangeSettings();
            });
    connect(m_yRangeMaximumSpinBox,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this,
            [this]()
            {
                updateYRangeModeControls();
                commitYRangeSettings();
            });

    const auto configureModeButton = [](QToolButton* const button,
                                         const QString& objectName,
                                         const QString& fallbackText,
                                         const QString& iconPath,
                                         const QString& accessibleName,
                                         const QString& tooltip)
    {
        button->setObjectName(objectName);
        button->setProperty("plotActionRole", QStringLiteral("action"));
        button->setText(fallbackText);
        const QIcon icon(iconPath);
        button->setIcon(icon);
        button->setIconSize(QSize(14, 14));
        button->setAccessibleName(accessibleName);
        button->setToolTip(tooltip);
        button->setToolButtonStyle(icon.isNull() ? Qt::ToolButtonTextOnly
                                                 : Qt::ToolButtonIconOnly);
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::ArrowCursor);
    };
    configureModeButton(m_moveModeButton,
                        QStringLiteral("PlotViewDefaultModeButton"),
                        QStringLiteral("D"),
                        QStringLiteral(":/Resources/Icons/icons8-cursor-48.png"),
                        tr("Default"),
                        tr("Default: drag to move the X axis"));
    configureModeButton(m_rangeCompareModeButton,
                        QStringLiteral("PlotViewRangeModeButton"),
                        QStringLiteral("R"),
                        QStringLiteral(":/Resources/Icons/icons8-text-cursor-48.png"),
                        tr("Range"),
                        tr("Range: drag to compare interval distances and plotted-axis averages"));

    m_clearComparisonButton->setObjectName(QStringLiteral("PlotViewClearComparisonButton"));
    m_clearComparisonButton->setProperty("plotActionRole", QStringLiteral("action"));
    m_clearComparisonButton->setText(QStringLiteral("C"));
    const QIcon clearIcon(QStringLiteral(":/Resources/Icons/icons8-clear-48.png"));
    m_clearComparisonButton->setIcon(clearIcon);
    m_clearComparisonButton->setIconSize(QSize(14, 14));
    m_clearComparisonButton->setAccessibleName(tr("Clear"));
    m_clearComparisonButton->setToolTip(tr("Clear range and point comparisons"));
    m_clearComparisonButton->setToolButtonStyle(clearIcon.isNull()
                                                    ? Qt::ToolButtonTextOnly
                                                    : Qt::ToolButtonIconOnly);
    m_clearComparisonButton->setAutoRaise(true);
    m_clearComparisonButton->setFocusPolicy(Qt::NoFocus);
    m_clearComparisonButton->setCursor(Qt::ArrowCursor);

    connect(m_moveModeButton, &QToolButton::clicked, this, [this]()
    {
        setInteractionMode(InteractionMode::Move);
    });
    connect(m_rangeCompareModeButton, &QToolButton::clicked, this, [this]()
    {
        setInteractionMode(InteractionMode::RangeCompare);
    });
    connect(m_clearComparisonButton, &QToolButton::clicked, this, &PlotViewWidget::clearComparisons);
    updateYRangeModeControls();
    updateYRangePresentation();
    updateInteractionModeControls();
}

void PlotViewWidget::setAnalysisData(const AnalysisData& data)
{
    m_sourceData = data;
    rebuildDisplayedData();
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_comparisonReferenceX.reset();
    m_rangeSelections.clear();
    m_hoveredRangeIndex = -1;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    QToolTip::hideText();
    m_projectionAxis = Qt::Horizontal;
    m_axisRangeDirty = true;
    updateYRangePresentation();
    updateLineProfileControls();
    updateLineProfileControlGeometry();
    updateInteractionModeControls();
    update();
}

void PlotViewWidget::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    if (m_lengthDisplayUnit == unit)
    {
        return;
    }

    const std::optional<GraphicsLengthUnit> previousYUnit = m_data.yUnit;
    m_lengthDisplayUnit = unit;
    rebuildDisplayedData();
    if (m_manualYRangeActive
        && previousYUnit.has_value()
        && m_data.yUnit.has_value()
        && previousYUnit != m_data.yUnit)
    {
        m_manualYRange.minY = convertGraphicsLength(
            m_manualYRange.minY, *previousYUnit, *m_data.yUnit);
        m_manualYRange.maxY = convertGraphicsLength(
            m_manualYRange.maxY, *previousYUnit, *m_data.yUnit);
    }
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_comparisonReferenceX.reset();
    m_rangeSelections.clear();
    m_hoveredRangeIndex = -1;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    QToolTip::hideText();
    m_axisRangeDirty = true;
    updateYRangePresentation();
    updateLineProfileControls();
    updateLineProfileControlGeometry();
    updateInteractionModeControls();
    update();
}

void PlotViewWidget::rebuildDisplayedData()
{
    m_data = m_sourceData;

    if (m_sourceData.xUnit.has_value())
    {
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit,
            *m_sourceData.xUnit);
        for (AnalysisSeries& series : m_data.series)
        {
            if (targetUnit != *m_sourceData.xUnit)
            {
                for (double& value : series.x)
                {
                    value = convertGraphicsLength(value, *m_sourceData.xUnit, targetUnit);
                }
            }
        }
        if (m_sourceData.hasXRange && targetUnit != *m_sourceData.xUnit)
        {
            m_data.minX = convertGraphicsLength(m_sourceData.minX, *m_sourceData.xUnit, targetUnit);
            m_data.maxX = convertGraphicsLength(m_sourceData.maxX, *m_sourceData.xUnit, targetUnit);
        }
        m_data.xUnit = targetUnit;
    }

    if (m_sourceData.yUnit.has_value())
    {
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit,
            *m_sourceData.yUnit);
        for (AnalysisSeries& series : m_data.series)
        {
            if (targetUnit != *m_sourceData.yUnit)
            {
                for (double& value : series.y)
                {
                    value = convertGraphicsLength(value, *m_sourceData.yUnit, targetUnit);
                }
            }
        }
        m_data.yUnit = targetUnit;
    }

    if (m_sourceData.lineCoordinateUnit.has_value())
    {
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit,
            *m_sourceData.lineCoordinateUnit);
        if (targetUnit != *m_sourceData.lineCoordinateUnit)
        {
            const auto convertPoint = [this, targetUnit](const std::optional<QPointF>& point)
                -> std::optional<QPointF>
            {
                if (!point.has_value())
                {
                    return std::nullopt;
                }
                return QPointF(
                    convertGraphicsLength(point->x(), *m_sourceData.lineCoordinateUnit, targetUnit),
                    convertGraphicsLength(point->y(), *m_sourceData.lineCoordinateUnit, targetUnit));
            };
            m_data.lineStartCoordinate = convertPoint(m_sourceData.lineStartCoordinate);
            m_data.lineEndCoordinate = convertPoint(m_sourceData.lineEndCoordinate);
        }
        m_data.lineCoordinateUnit = targetUnit;
    }
}

void PlotViewWidget::fitToData()
{
    if (!m_viewRangeActive)
    {
        return;
    }

    m_viewRangeActive = false;
    m_hoverIndex = -1;
    m_hoverX.reset();
    QToolTip::hideText();
    update();
}

std::uint64_t PlotViewWidget::lineProfileId() const noexcept
{
    return analysisRegionId();
}

std::uint64_t PlotViewWidget::analysisRegionId() const noexcept
{
    return m_data.region.id;
}

AnalysisRegionKey PlotViewWidget::analysisRegionKey() const
{
    return m_data.region.key();
}

QRectF PlotViewWidget::plotRect() const
{
    return layoutMetrics().plotRect;
}

PlotViewWidget::LayoutMetrics PlotViewWidget::layoutMetrics() const
{
    const QFontMetricsF metrics(font());
    const qreal bottomAxisHeight = metrics.height() + 8.0;
    const qreal controlRowHeight = hasLineProfileControls() ? 30.0 : 0.0;
    const AxisRange range = axisRange();
    const QString minXText = formatAxisValue(range.minX);
    const QString maxXText = formatAxisValue(range.maxX);
    const QString minYText = formatAxisValue(range.minY);
    const QString maxYText = formatAxisValue(range.maxY);
    qreal yValueWidth = std::max(metrics.horizontalAdvance(minYText),
                                 metrics.horizontalAdvance(maxYText)) + 10.0;
    if (m_data.mode == AnalysisMode::LineProfile)
    {
        const QVector<const AnalysisSeries*> seriesList = activeSeries();
        for (const AnalysisSeries* series : seriesList)
        {
            const std::optional<double> mean = meanValue(series->y);
            if (mean.has_value())
            {
                yValueWidth = std::max(yValueWidth, metrics.horizontalAdvance(formatAxisValue(*mean)) + 12.0);
            }
        }
    }
    const qreal left = std::max<qreal>(58.0, yValueWidth + 34.0);
    const qreal right = 26.0;
    const qreal top = 14.0;
    const qreal bottom = bottomAxisHeight + controlRowHeight + 8.0;

    LayoutMetrics layout;
    layout.plotRect = QRectF(left,
                             top,
                             std::max<qreal>(1.0, width() - left - right),
                             std::max<qreal>(1.0, height() - top - bottom));
    constexpr qreal kActionButtonSize = 20.0;
    constexpr qreal kActionButtonGap = 2.0;
    constexpr qreal kPlotOverlayInset = 8.0;
    constexpr qreal kOverlayPanelPadding = 5.0;
    constexpr qreal kActionGroupRightShift = 3.0;
    layout.titleRect = QRectF();
    if (hasProjectionAxisToggle())
    {
        const qreal toggleY = layout.plotRect.top() + kPlotOverlayInset;
        const qreal toggleRight = std::floor(layout.plotRect.right()) - kPlotOverlayInset;
        layout.projectionYRect = QRectF(toggleRight - 32.0, toggleY, 32.0, 18.0);
        layout.projectionXRect = QRectF(layout.projectionYRect.left() - 32.0, toggleY, 32.0, 18.0);
    }
    const qreal actionsRight = hasProjectionAxisToggle()
        ? layout.projectionXRect.left() - kPlotOverlayInset - kOverlayPanelPadding
            + kActionGroupRightShift
        : std::floor(layout.plotRect.right()) - kPlotOverlayInset - kOverlayPanelPadding
            + kActionGroupRightShift;
    const qreal actionY = layout.plotRect.top() + kPlotOverlayInset;
    layout.fitRect = QRectF(actionsRight - kActionButtonSize,
                            actionY,
                            kActionButtonSize,
                            kActionButtonSize);
    layout.zoomOutRect = layout.fitRect.translated(-(kActionButtonSize + kActionButtonGap), 0.0);
    layout.zoomInRect = layout.zoomOutRect.translated(-(kActionButtonSize + kActionButtonGap), 0.0);

    // Keep the mode/clear actions in the same compact action group as zoom.
    // The larger gap separates comparison state from view navigation.
    constexpr qreal kComparisonActionGap = 8.0;
    layout.clearComparisonRect = QRectF(
        layout.zoomInRect.left() - kComparisonActionGap - kActionButtonSize,
        actionY,
        kActionButtonSize,
        kActionButtonSize);
    layout.rangeCompareModeRect = layout.clearComparisonRect.translated(
        -(kActionButtonSize + kActionButtonGap), 0.0);
    layout.moveModeRect = layout.rangeCompareModeRect.translated(
        -(kActionButtonSize + kActionButtonGap), 0.0);
    layout.actionGroupRect = QRectF(layout.moveModeRect.left() - 5.0,
                                    actionY - 3.0,
                                    layout.fitRect.right() - layout.moveModeRect.left() + 10.0,
                                    26.0);

    const qreal minWidth = metrics.horizontalAdvance(minXText) + 12.0;
    const qreal maxWidth = metrics.horizontalAdvance(maxXText) + 12.0;
    const qreal axisY = layout.plotRect.bottom() + 5.0;
    layout.minXRect = QRectF(layout.plotRect.left() + kMinimumXAxisLabelInset - minWidth / 2.0,
                             axisY,
                             minWidth,
                             metrics.height());
    layout.maxXRect = QRectF(layout.plotRect.right() - maxWidth / 2.0,
                             axisY,
                             maxWidth,
                             metrics.height());
    layout.xLabelRect = QRectF(layout.minXRect.right() + 8.0,
                               axisY,
                               std::max<qreal>(1.0, layout.maxXRect.left() - layout.minXRect.right() - 16.0),
                               metrics.height());
    layout.maxYRect = QRectF(layout.plotRect.left() - yValueWidth - 6.0,
                             layout.plotRect.top() - metrics.height() / 2.0,
                             yValueWidth,
                             metrics.height());
    layout.minYRect = QRectF(layout.plotRect.left() - yValueWidth - 6.0,
                             layout.plotRect.bottom() - metrics.height() / 2.0,
                             yValueWidth,
                             metrics.height());
    const qreal yAxisTitleExtent = std::max<qreal>(
        metrics.height(), metrics.horizontalAdvance(yAxisLabel()));
    layout.yAxisLabelRect = QRectF(
        4.0,
        layout.plotRect.center().y() - yAxisTitleExtent / 2.0 - 8.0,
        28.0,
        yAxisTitleExtent + 16.0);
    // Keep the legend panel close to the plot edge while retaining enough room
    // for the series labels before the action group begins.
    const qreal legendLeft = layout.plotRect.left() + 12.0;
    const qreal legendRight = layout.moveModeRect.left() - 8.0;
    layout.legendRect = QRectF(legendLeft,
                               layout.zoomInRect.top(),
                               std::max<qreal>(1.0, legendRight - legendLeft),
                               layout.zoomInRect.height());
    return layout;
}

PlotViewWidget::AxisRange PlotViewWidget::axisRange() const
{
    const AnalysisSeriesRole activeRole = hasProjectionAxisToggle()
        ? (m_projectionAxis == Qt::Horizontal ? AnalysisSeriesRole::ProjectionX : AnalysisSeriesRole::ProjectionY)
        : AnalysisSeriesRole::Default;
    if (!m_axisRangeDirty && m_cachedAxisRole == activeRole)
    {
        return m_viewRangeActive ? m_viewRange : m_cachedAxisRange;
    }

    AxisRange range;
    range.minX = std::numeric_limits<double>::max();
    range.maxX = std::numeric_limits<double>::lowest();
    range.minY = std::numeric_limits<double>::max();
    range.maxY = std::numeric_limits<double>::lowest();

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    for (const AnalysisSeries* series : seriesList)
    {
        const int count = std::min(series->x.size(), series->y.size());
        for (int i = 0; i < count; ++i)
        {
            if (!std::isfinite(series->x[i]) || !std::isfinite(series->y[i]))
            {
                continue;
            }
            range.minX = std::min(range.minX, series->x[i]);
            range.maxX = std::max(range.maxX, series->x[i]);
            range.minY = std::min(range.minY, series->y[i]);
            range.maxY = std::max(range.maxY, series->y[i]);
        }
    }

    if (range.minX == std::numeric_limits<double>::max())
    {
        m_cachedAxisRange = {};
        m_cachedAxisRole = activeRole;
        m_axisRangeDirty = false;
        m_viewRangeActive = false;
        return m_cachedAxisRange;
    }
    if (m_data.hasXRange)
    {
        range.minX = m_data.minX;
        range.maxX = m_data.maxX;
    }
    if (qFuzzyCompare(range.minX, range.maxX))
    {
        range.maxX = range.minX + 1.0;
    }
    if (qFuzzyCompare(range.minY, range.maxY))
    {
        range.maxY = range.minY + 1.0;
    }

    if (m_manualYRangeActive
        && std::isfinite(m_manualYRange.minY)
        && std::isfinite(m_manualYRange.maxY)
        && m_manualYRange.minY < m_manualYRange.maxY)
    {
        range.minY = m_manualYRange.minY;
        range.maxY = m_manualYRange.maxY;
    }

    range.valid = true;
    m_cachedAxisRange = range;
    m_cachedAxisRole = activeRole;
    m_axisRangeDirty = false;
    return m_viewRangeActive ? m_viewRange : m_cachedAxisRange;
}

QVector<const AnalysisSeries*> PlotViewWidget::activeSeries() const
{
    QVector<const AnalysisSeries*> seriesList;
    seriesList.reserve(m_data.series.size());

    const bool filterProjection = hasProjectionAxisToggle();
    const AnalysisSeriesRole role = m_projectionAxis == Qt::Horizontal
        ? AnalysisSeriesRole::ProjectionX
        : AnalysisSeriesRole::ProjectionY;
    for (const AnalysisSeries& series : m_data.series)
    {
        if (!filterProjection || series.role == role)
        {
            seriesList.push_back(&series);
        }
    }

    return seriesList;
}

QPointF PlotViewWidget::mapToPlot(const double x,
                                   const double y,
                                   const QRectF& plot,
                                   const AxisRange& range) const
{
    const double px = plot.left() + (x - range.minX) / (range.maxX - range.minX) * plot.width();
    const qreal verticalInset = std::min(kPlotVerticalStrokeInset, plot.height() / 4.0);
    const qreal dataTop = plot.top() + verticalInset;
    const qreal dataBottom = plot.bottom() - verticalInset;
    const double py = dataBottom - (y - range.minY) / (range.maxY - range.minY) * (dataBottom - dataTop);
    return QPointF(px, py);
}

double PlotViewWidget::plotToX(const double plotX, const QRectF& plot, const AxisRange& range) const
{
    return range.minX + (plotX - plot.left()) / plot.width() * (range.maxX - range.minX);
}

double PlotViewWidget::plotToY(const double plotY, const QRectF& plot, const AxisRange& range) const
{
    const qreal verticalInset = std::min(kPlotVerticalStrokeInset, plot.height() / 4.0);
    const qreal dataTop = plot.top() + verticalInset;
    const qreal dataBottom = plot.bottom() - verticalInset;
    const qreal boundedPlotY = std::clamp(static_cast<qreal>(plotY), dataTop, dataBottom);
    return range.minY + (dataBottom - boundedPlotY) / (dataBottom - dataTop) * (range.maxY - range.minY);
}

QString PlotViewWidget::formatAxisValue(const double value) const
{
    const double magnitude = std::abs(value);
    const int adaptiveDecimals = magnitude >= 1000.0 ? 0
        : magnitude >= 100.0 ? 1
        : magnitude >= 10.0 ? 2
        : magnitude >= 1.0 ? 3
        : magnitude >= 0.1 ? 4
        : magnitude >= 0.01 ? 5
        : 6;
    constexpr int kMinimumPrecision = 4;
    const int precision = std::max(adaptiveDecimals, kMinimumPrecision);
    QString formatted = QString::number(value, 'f', precision);
    const int decimalPoint = formatted.indexOf(QLatin1Char('.'));
    while (decimalPoint >= 0
           && formatted.endsWith(QLatin1Char('0'))
           && formatted.size() - decimalPoint - 1 > adaptiveDecimals)
    {
        formatted.chop(1);
    }
    if (decimalPoint >= 0 && adaptiveDecimals == 0 && formatted.endsWith(QLatin1Char('.')))
    {
        formatted.chop(1);
    }
    return formatted;
}

QString PlotViewWidget::xAxisLabel() const
{
    if (hasProjectionAxisToggle())
    {
        const bool physicalAxis = m_data.xUnit.has_value();
        return axisLabelWithUnit(m_projectionAxis == Qt::Horizontal
                                     ? (physicalAxis ? tr("Coordinate X") : tr("Pixel X"))
                                     : (physicalAxis ? tr("Coordinate Y") : tr("Pixel Y")),
                                 m_data.xUnit);
    }

    return axisLabelWithUnit(m_data.xLabel.isEmpty() ? QStringLiteral("X") : m_data.xLabel,
                             m_data.xUnit);
}

QString PlotViewWidget::yAxisLabel() const
{
    return axisLabelWithUnit(m_data.yLabel, m_data.yUnit);
}

bool PlotViewWidget::hasProjectionAxisToggle() const noexcept
{
    return m_data.mode == AnalysisMode::ProjectionProfile;
}

bool PlotViewWidget::hasLineProfileControls() const noexcept
{
    return m_data.mode == AnalysisMode::LineProfile && !m_data.region.line.isNull();
}

void PlotViewWidget::drawProjectionAxisToggle(QPainter& painter, const LayoutMetrics& layout)
{
    if (!hasProjectionAxisToggle())
    {
        return;
    }

    const QRectF groupRect = layout.projectionXRect.united(layout.projectionYRect);
    painter.setPen(QPen(QColor(199, 207, 215), 1));
    painter.setBrush(QColor(244, 247, 250));
    painter.drawRoundedRect(groupRect, 5.0, 5.0);

    const QRectF activeRect = m_projectionAxis == Qt::Horizontal
        ? layout.projectionXRect
        : layout.projectionYRect;
    painter.setPen(QPen(QColor(188, 198, 208), 1));
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(activeRect.adjusted(1.5, 1.5, -1.5, -1.5), 4.0, 4.0);

    painter.setPen(QPen(QColor(210, 218, 226), 1));
    painter.drawLine(QPointF(layout.projectionYRect.left(), groupRect.top() + 3.0),
                     QPointF(layout.projectionYRect.left(), groupRect.bottom() - 3.0));

    const auto drawSegmentText = [&](const QRectF& rect, const QString& text, const bool active)
    {
        painter.setPen(active ? QColor(34, 45, 57) : QColor(91, 101, 112));
        painter.drawText(rect, Qt::AlignCenter, text);
    };

    drawSegmentText(layout.projectionXRect, QStringLiteral("X"), m_projectionAxis == Qt::Horizontal);
    drawSegmentText(layout.projectionYRect, QStringLiteral("Y"), m_projectionAxis == Qt::Vertical);
}

void PlotViewWidget::setInteractionMode(const InteractionMode mode)
{
    if (m_interactionMode == mode)
    {
        updateInteractionModeControls();
        return;
    }

    m_interactionMode = mode;
    m_xPanActive = false;
    m_xPanMoved = false;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    m_comparisonReferenceX.reset();
    m_hoveredRangeIndex = -1;
    m_hoverIndex = -1;
    m_hoverX.reset();
    QToolTip::hideText();
    updateInteractionModeControls();
    update();
}

void PlotViewWidget::updateInteractionModeControls()
{
    const bool rangeCompare = m_interactionMode == InteractionMode::RangeCompare;
    m_moveModeButton->setChecked(!rangeCompare);
    m_rangeCompareModeButton->setChecked(rangeCompare);
    m_clearComparisonButton->setVisible(true);
    m_clearComparisonButton->setEnabled(m_comparisonReferenceX.has_value()
                                       || !m_rangeSelections.isEmpty());
    setCursor(rangeCompare ? Qt::IBeamCursor : Qt::CrossCursor);
}

void PlotViewWidget::clearComparisons()
{
    m_comparisonReferenceX.reset();
    m_rangeSelections.clear();
    m_hoveredRangeIndex = -1;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    m_hoverIndex = -1;
    m_hoverX.reset();
    QToolTip::hideText();
    updateInteractionModeControls();
    update();
}

void PlotViewWidget::toggleYRangePopup()
{
    if (m_yRangePopup == nullptr)
    {
        return;
    }

    if (m_yRangePopup->isVisible())
    {
        m_yRangePopup->hide();
        return;
    }

    updateYRangePopupControls();
    m_yRangePopup->adjustSize();

    const LayoutMetrics layout = layoutMetrics();
    const QRectF trigger = layout.yAxisLabelRect;
    const QPoint globalAnchor = mapToGlobal(
        QPoint(qRound(trigger.right() + 10.0), qRound(trigger.center().y())));
    QPoint popupPosition(globalAnchor.x(),
                         globalAnchor.y() - m_yRangePopup->height() / 2);

    QScreen* screen = QGuiApplication::screenAt(globalAnchor);
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen != nullptr)
    {
        const QRect available = screen->availableGeometry();
        if (popupPosition.x() + m_yRangePopup->width() > available.right() + 1)
        {
            popupPosition.setX(globalAnchor.x() - m_yRangePopup->width() - 10);
        }
        if (popupPosition.y() + m_yRangePopup->height() > available.bottom() + 1)
        {
            popupPosition.setY(globalAnchor.y() - m_yRangePopup->height() - 8);
        }
        if (popupPosition.y() < available.top())
        {
            popupPosition.setY(globalAnchor.y() + 8);
        }

        const int maximumX = std::max(available.left(),
                                      available.right() - m_yRangePopup->width() + 1);
        const int maximumY = std::max(available.top(),
                                      available.bottom() - m_yRangePopup->height() + 1);
        popupPosition.setX(std::clamp(popupPosition.x(), available.left(), maximumX));
        popupPosition.setY(std::clamp(popupPosition.y(), available.top(), maximumY));
    }

    m_yRangePopup->move(popupPosition);
    m_yRangePopup->show();
    m_yRangePopup->raise();
    if (m_yRangeModeComboBox->currentData().toBool())
    {
        m_yRangeMinimumSpinBox->setFocus();
    }
    else
    {
        m_yRangeModeComboBox->setFocus();
    }
}

void PlotViewWidget::updateYRangePopupControls()
{
    if (m_yRangeModeComboBox == nullptr
        || m_yRangeMinimumSpinBox == nullptr
        || m_yRangeMaximumSpinBox == nullptr)
    {
        return;
    }

    const AxisRange range = axisRange();
    const QSignalBlocker modeBlocker(m_yRangeModeComboBox);
    const QSignalBlocker minimumBlocker(m_yRangeMinimumSpinBox);
    const QSignalBlocker maximumBlocker(m_yRangeMaximumSpinBox);

    const double minimum = m_manualYRangeActive ? m_manualYRange.minY : range.minY;
    const double maximum = m_manualYRangeActive ? m_manualYRange.maxY : range.maxY;
    m_yRangeModeComboBox->setCurrentIndex(m_manualYRangeActive ? 1 : 0);
    if (std::isfinite(minimum) && std::isfinite(maximum))
    {
        m_yRangeMinimumSpinBox->setValue(minimum);
        m_yRangeMaximumSpinBox->setValue(maximum);
    }
    updateYRangeModeControls();
}

void PlotViewWidget::updateYRangeModeControls()
{
    if (m_yRangeModeComboBox == nullptr
        || m_yRangeMinimumSpinBox == nullptr
        || m_yRangeMaximumSpinBox == nullptr)
    {
        return;
    }

    const bool manual = m_yRangeModeComboBox->currentData().toBool();
    m_yRangeMinimumSpinBox->setEnabled(manual);
    m_yRangeMaximumSpinBox->setEnabled(manual);

    const bool valid = !manual
        || (std::isfinite(m_yRangeMinimumSpinBox->value())
            && std::isfinite(m_yRangeMaximumSpinBox->value())
            && m_yRangeMinimumSpinBox->value() < m_yRangeMaximumSpinBox->value());
    const QString validationMessage = manual && !valid
        ? tr("Minimum must be less than maximum")
        : QString();
    m_yRangeMinimumSpinBox->setToolTip(validationMessage);
    m_yRangeMaximumSpinBox->setToolTip(validationMessage);
}

void PlotViewWidget::commitYRangeSettings()
{
    if (m_yRangeModeComboBox == nullptr
        || m_yRangeMinimumSpinBox == nullptr
        || m_yRangeMaximumSpinBox == nullptr)
    {
        return;
    }

    const bool manual = m_yRangeModeComboBox->currentData().toBool();
    const double minimum = m_yRangeMinimumSpinBox->value();
    const double maximum = m_yRangeMaximumSpinBox->value();
    if (manual
        && (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum >= maximum))
    {
        updateYRangeModeControls();
        return;
    }

    if (manual)
    {
        m_manualYRange = {minimum, maximum};
        m_manualYRangeActive = true;
        m_axisRangeDirty = true;
        if (m_viewRangeActive)
        {
            m_viewRange.minY = minimum;
            m_viewRange.maxY = maximum;
        }
    }
    else
    {
        m_manualYRangeActive = false;
        m_axisRangeDirty = true;
        if (m_viewRangeActive)
        {
            const AxisRange savedViewRange = m_viewRange;
            m_viewRangeActive = false;
            const AxisRange dataRange = axisRange();
            m_viewRange = savedViewRange;
            if (dataRange.valid)
            {
                m_viewRange.minY = dataRange.minY;
                m_viewRange.maxY = dataRange.maxY;
            }
            m_viewRangeActive = true;
        }
    }

    updateYRangePresentation();
    updateYRangePopupControls();
    if (m_yRangePopup != nullptr)
    {
        m_yRangePopup->adjustSize();
    }
    m_hoverIndex = -1;
    m_hoverX.reset();
    QToolTip::hideText();
    updateLineProfileControlGeometry();
    update();
}

void PlotViewWidget::updateYRangePresentation()
{
    if (m_fitButton == nullptr)
    {
        return;
    }

    m_fitButton->setToolTip(m_manualYRangeActive
                                ? tr("Fit X axis while keeping the manual Y-axis range")
                                : tr("Fit plot to data"));
}

bool PlotViewWidget::isYAxisRangeControlHit(const QPointF& position) const
{
    const LayoutMetrics layout = layoutMetrics();
    return layout.yAxisLabelRect.contains(position);
}

void PlotViewWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (m_rangeDragActive)
    {
        const QPoint position = event->position().toPoint();
        if (!m_rangeDragMoved
            && (position - m_rangeDragStartPosition).manhattanLength() >= QApplication::startDragDistance())
        {
            m_rangeDragMoved = true;
        }

        const QRectF plot = plotRect();
        const AxisRange range = axisRange();
        if (range.valid && plot.width() > 0.0)
        {
            m_rangeDragCurrentX = std::clamp(plotToX(position.x(), plot, range), range.minX, range.maxX);
        }
        m_hoverPosition = position;
        m_hoverIndex = -1;
        m_hoverX.reset();
        QToolTip::hideText();
        update();
        event->accept();
        return;
    }

    if (m_xPanActive)
    {
        const QPoint position = event->position().toPoint();
        if (!m_xPanMoved
            && (position - m_xPanStart).manhattanLength() >= QApplication::startDragDistance())
        {
            m_xPanMoved = true;
        }

        if (!m_xPanMoved)
        {
            updateHover(position);
            event->accept();
            return;
        }

        const QRectF plot = plotRect();
        const double deltaX = (position.x() - m_xPanStart.x())
            / plot.width() * (m_xPanRange.maxX - m_xPanRange.minX);
        AxisRange panned = m_xPanRange;
        panned.minX -= deltaX;
        panned.maxX -= deltaX;
        setViewRange(panned);
        event->accept();
        return;
    }

    updateHover(event->position().toPoint());
    QWidget::mouseMoveEvent(event);
}

void PlotViewWidget::mousePressEvent(QMouseEvent* event)
{
    if (hasProjectionAxisToggle() && event->button() == Qt::LeftButton)
    {
        const LayoutMetrics layout = layoutMetrics();
        if (layout.projectionXRect.contains(event->position()))
        {
            m_projectionAxis = Qt::Horizontal;
            m_hoverIndex = -1;
            m_hoverX.reset();
            m_comparisonReferenceX.reset();
            m_rangeSelections.clear();
            m_hoveredRangeIndex = -1;
            m_axisRangeDirty = true;
            m_viewRangeActive = false;
            QToolTip::hideText();
            updateInteractionModeControls();
            update();
            return;
        }
        if (layout.projectionYRect.contains(event->position()))
        {
            m_projectionAxis = Qt::Vertical;
            m_hoverIndex = -1;
            m_hoverX.reset();
            m_comparisonReferenceX.reset();
            m_rangeSelections.clear();
            m_hoveredRangeIndex = -1;
            m_axisRangeDirty = true;
            m_viewRangeActive = false;
            QToolTip::hideText();
            updateInteractionModeControls();
            update();
            return;
        }
    }

    if (event->button() == Qt::LeftButton && isYAxisRangeControlHit(event->position()))
    {
        toggleYRangePopup();
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton && plotRect().contains(event->position()))
    {
        if (m_interactionMode == InteractionMode::RangeCompare)
        {
            const QRectF plot = plotRect();
            const AxisRange range = axisRange();
            m_rangeDragActive = range.valid && plot.width() > 0.0;
            m_rangeDragMoved = false;
            m_rangeDragStartPosition = event->position().toPoint();
            if (m_rangeDragActive)
            {
                const double startX = plotToX(m_rangeDragStartPosition.x(), plot, range);
                m_rangeDragStartX = std::clamp(startX, range.minX, range.maxX);
                m_rangeDragCurrentX = m_rangeDragStartX;
            }
            else
            {
                m_rangeDragStartX.reset();
                m_rangeDragCurrentX.reset();
            }
            m_hoverIndex = -1;
            m_hoverX.reset();
            m_hoveredRangeIndex = -1;
            QToolTip::hideText();
            update();
            event->accept();
            return;
        }

        m_xPanStart = event->position().toPoint();
        m_xPanRange = axisRange();
        m_xPanActive = m_xPanRange.valid;
        m_xPanMoved = false;
        QToolTip::hideText();
        if (m_xPanActive)
        {
            setCursor(Qt::ClosedHandCursor);
        }
        if (m_xPanActive)
        {
            updateHover(m_xPanStart);
        }
        event->accept();
        return;
    }

    QWidget::mousePressEvent(event);
}

void PlotViewWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_rangeDragActive)
    {
        const bool wasDragged = m_rangeDragMoved;
        const std::optional<double> startX = m_rangeDragStartX;
        const std::optional<double> currentX = m_rangeDragCurrentX;
        m_rangeDragActive = false;
        m_rangeDragMoved = false;
        m_rangeDragStartX.reset();
        m_rangeDragCurrentX.reset();
        setCursor(Qt::IBeamCursor);

        if (wasDragged && startX.has_value() && currentX.has_value())
        {
            XRangeSelection selection;
            selection.minX = std::min(*startX, *currentX);
            selection.maxX = std::max(*startX, *currentX);
            if (m_rangeSelections.size() >= 2)
            {
                m_rangeSelections.remove(0);
            }
            m_rangeSelections.push_back(selection);
            updateInteractionModeControls();
        }

        updateHover(event->position().toPoint());
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton && m_xPanActive)
    {
        const bool wasDragged = m_xPanMoved;
        m_xPanActive = false;
        m_xPanMoved = false;
        setCursor(Qt::CrossCursor);
        updateHover(event->position().toPoint());
        if (!wasDragged && m_hoverX.has_value())
        {
            m_comparisonReferenceX = m_hoverX;
            updateHover(event->position().toPoint());
            updateInteractionModeControls();
        }
        event->accept();
        return;
    }

    QWidget::mouseReleaseEvent(event);
}

void PlotViewWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && plotRect().contains(event->position()))
    {
        m_xPanActive = false;
        m_xPanMoved = false;
        m_comparisonReferenceX.reset();
        updateInteractionModeControls();
        fitToData();
        event->accept();
        return;
    }

    QWidget::mouseDoubleClickEvent(event);
}

void PlotViewWidget::wheelEvent(QWheelEvent* event)
{
    const QRectF plot = plotRect();
    if (!plot.contains(event->position()))
    {
        QWidget::wheelEvent(event);
        return;
    }

    const AxisRange range = axisRange();
    if (!range.valid)
    {
        event->ignore();
        return;
    }

    const QPoint pixelDelta = event->pixelDelta();
    const QPoint angleDelta = event->angleDelta();
    const qreal horizontalDelta = !qFuzzyIsNull(static_cast<qreal>(pixelDelta.x()))
        ? static_cast<qreal>(pixelDelta.x())
        : static_cast<qreal>(angleDelta.x());
    const qreal verticalDelta = !qFuzzyIsNull(static_cast<qreal>(pixelDelta.y()))
        ? static_cast<qreal>(pixelDelta.y())
        : static_cast<qreal>(angleDelta.y());

    if (!qFuzzyIsNull(horizontalDelta)
        || (event->modifiers().testFlag(Qt::ShiftModifier) && !qFuzzyIsNull(verticalDelta)))
    {
        const qreal effectiveHorizontalDelta = !qFuzzyIsNull(horizontalDelta)
            ? horizontalDelta
            : verticalDelta;
        const bool usesPixelDelta = !qFuzzyIsNull(static_cast<qreal>(pixelDelta.x()))
            || (qFuzzyIsNull(horizontalDelta) && !qFuzzyIsNull(static_cast<qreal>(pixelDelta.y())));
        const double span = range.maxX - range.minX;
        const double shift = usesPixelDelta
            ? -static_cast<double>(effectiveHorizontalDelta) / plot.width() * span
            : -static_cast<double>(effectiveHorizontalDelta) / 120.0 * span * 0.1;
        AxisRange panned = range;
        panned.minX += shift;
        panned.maxX += shift;
        setViewRange(panned);
        event->accept();
        return;
    }

    if (qFuzzyIsNull(verticalDelta))
    {
        event->ignore();
        return;
    }

    const double scale = std::pow(1.2, static_cast<double>(verticalDelta) / 120.0);
    const double anchorX = plotToX(event->position().x(), plot, range);
    const double spanX = (range.maxX - range.minX) / scale;
    const double factorX = (anchorX - range.minX) / (range.maxX - range.minX);
    AxisRange zoomed = range;
    zoomed.minX = anchorX - (spanX * factorX);
    zoomed.maxX = zoomed.minX + spanX;

    setViewRange(zoomed);
    event->accept();
}

void PlotViewWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateLineProfileControlGeometry();
}

void PlotViewWidget::setViewRange(AxisRange range)
{
    if (!std::isfinite(range.minX) || !std::isfinite(range.maxX)
        || !std::isfinite(range.minY) || !std::isfinite(range.maxY)
        || range.maxX <= range.minX || range.maxY <= range.minY)
    {
        return;
    }

    range.valid = true;
    m_viewRange = range;
    m_viewRangeActive = true;
    m_hoverIndex = -1;
    m_hoverX.reset();
    QToolTip::hideText();
    update();
}

void PlotViewWidget::zoomX(const double scale)
{
    const AxisRange range = axisRange();
    if (!range.valid || scale <= 0.0)
    {
        return;
    }

    const double centerX = (range.minX + range.maxX) * 0.5;
    const double spanX = (range.maxX - range.minX) / scale;
    AxisRange zoomed = range;
    zoomed.minX = centerX - (spanX * 0.5);
    zoomed.maxX = centerX + (spanX * 0.5);
    setViewRange(zoomed);
}

void PlotViewWidget::leaveEvent(QEvent* event)
{
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_yAxisRangeHovered = false;
    m_hoveredRangeIndex = -1;
    QToolTip::hideText();
    setCursor(m_interactionMode == InteractionMode::RangeCompare
                  ? Qt::IBeamCursor
                  : Qt::CrossCursor);
    update();
    QWidget::leaveEvent(event);
}

void PlotViewWidget::updateLineProfileControls()
{
    const bool visible = hasLineProfileControls();
    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
    {
        spinBox->setVisible(visible);
    }
    for (QLabel* label : {m_lineStartLabel, m_lineEndLabel})
    {
        label->setVisible(visible);
    }

    if (!visible)
    {
        return;
    }

    m_updatingLineControls = true;
    m_lineX1->setValue(m_data.region.line.x1());
    m_lineY1->setValue(m_data.region.line.y1());
    m_lineX2->setValue(m_data.region.line.x2());
    m_lineY2->setValue(m_data.region.line.y2());
    const QString startTooltip = physicalEndpointTooltip(
        tr("P1"), m_data.lineStartCoordinate, m_data.lineCoordinateUnit);
    const QString endTooltip = physicalEndpointTooltip(
        tr("P2"), m_data.lineEndCoordinate, m_data.lineCoordinateUnit);
    m_lineStartLabel->setToolTip(startTooltip.isEmpty() ? tr("Start point") : startTooltip);
    m_lineEndLabel->setToolTip(endTooltip.isEmpty() ? tr("End point") : endTooltip);
    m_lineX1->setToolTip(tr("Pixel X coordinate editor"));
    m_lineY1->setToolTip(tr("Pixel Y coordinate editor"));
    m_lineX2->setToolTip(tr("Pixel X coordinate editor"));
    m_lineY2->setToolTip(tr("Pixel Y coordinate editor"));
    m_updatingLineControls = false;
}

void PlotViewWidget::updateLineProfileControlGeometry()
{
    const LayoutMetrics layout = layoutMetrics();
    const auto compactActionGeometry = [](const QRectF& rect)
    {
        const QPoint center(qRound(rect.center().x()), qRound(rect.center().y()));
        return QRect(center - QPoint(10, 10), QSize(20, 20));
    };
    m_zoomInButton->setGeometry(compactActionGeometry(layout.zoomInRect));
    m_zoomOutButton->setGeometry(compactActionGeometry(layout.zoomOutRect));
    m_fitButton->setGeometry(compactActionGeometry(layout.fitRect));
    m_moveModeButton->setGeometry(compactActionGeometry(layout.moveModeRect));
    m_rangeCompareModeButton->setGeometry(compactActionGeometry(layout.rangeCompareModeRect));
    m_clearComparisonButton->setGeometry(compactActionGeometry(layout.clearComparisonRect));

    const bool visible = hasLineProfileControls();
    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
    {
        spinBox->setVisible(visible);
    }
    for (QLabel* label : {m_lineStartLabel, m_lineEndLabel})
    {
        label->setVisible(visible);
    }
    if (!visible)
    {
        return;
    }

    const int minimumControlWidth = 54;
    const int preferredControlWidth = 64;
    const int controlHeight = 22;
    const int gap = 4;
    const int groupGap = 10;
    const int labelWidth = 24;
    const int controlY = static_cast<int>(std::round(layout.plotRect.bottom() +
                                                      QFontMetricsF(font()).height() + 10.0));
    const int left = static_cast<int>(std::ceil(layout.plotRect.left()));
    const int availableWidth = std::max(1, static_cast<int>(std::floor(layout.plotRect.width())));
    const int fixedWidth = (gap * 2) + groupGap + (labelWidth * 2);
    const int controlWidth = std::clamp((availableWidth - fixedWidth) / 4,
                                        minimumControlWidth,
                                        preferredControlWidth);
    const int totalWidth = fixedWidth + (controlWidth * 4);
    int x = left + std::max(0, (availableWidth - totalWidth) / 2);
    m_lineStartLabel->setGeometry(x, controlY, labelWidth, controlHeight);
    x += labelWidth;
    m_lineX1->setGeometry(x, controlY, controlWidth, controlHeight);
    x += controlWidth + gap;
    m_lineY1->setGeometry(x, controlY, controlWidth, controlHeight);
    x += controlWidth + groupGap;

    m_lineEndLabel->setGeometry(x, controlY, labelWidth, controlHeight);
    x += labelWidth;
    m_lineX2->setGeometry(x, controlY, controlWidth, controlHeight);
    x += controlWidth + gap;
    m_lineY2->setGeometry(x, controlY, controlWidth, controlHeight);
}

void PlotViewWidget::emitLineProfileLineEdited()
{
    if (m_updatingLineControls || !hasLineProfileControls())
    {
        return;
    }

    emit lineProfileLineEdited(QLine(m_lineX1->value(),
                                     m_lineY1->value(),
                                     m_lineX2->value(),
                                     m_lineY2->value()));
}

void PlotViewWidget::updateHover(const QPoint& position)
{
    m_hoverPosition = position;
    m_hoverIndex = -1;
    m_hoverX.reset();

    const bool yAxisRangeHovered = isYAxisRangeControlHit(position);
    if (m_yAxisRangeHovered != yAxisRangeHovered)
    {
        m_yAxisRangeHovered = yAxisRangeHovered;
        update();
    }
    if (!m_rangeDragActive && !m_xPanActive)
    {
        setCursor(yAxisRangeHovered
                      ? Qt::PointingHandCursor
                      : (m_interactionMode == InteractionMode::RangeCompare
                             ? Qt::IBeamCursor
                             : Qt::CrossCursor));
    }
    if (yAxisRangeHovered)
    {
        // The pointer cursor and hover panel are the affordance; a tooltip would
        // obscure the nearby series legend while the user is targeting the axis.
        m_hoveredRangeIndex = -1;
        QToolTip::hideText();
        return;
    }

    const QRectF plot = plotRect();
    const AxisRange range = axisRange();
    if (!range.valid || !plot.contains(position))
    {
        m_hoveredRangeIndex = -1;
        QToolTip::hideText();
        update();
        return;
    }

    if (m_interactionMode == InteractionMode::RangeCompare)
    {
        updateRangeComparisonHover(position);
        return;
    }

    const double xValue = plotToX(position.x(), plot, range);
    double bestDistance = std::numeric_limits<double>::max();

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    for (const AnalysisSeries* series : seriesList)
    {
        const int count = std::min(series->x.size(), series->y.size());
        for (int i = 0; i < count; ++i)
        {
            if (!std::isfinite(series->x[i]) || !std::isfinite(series->y[i]))
            {
                continue;
            }

            const double distance = std::abs(series->x[i] - xValue);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                m_hoverIndex = i;
                m_hoverX = series->x[i];
            }
        }
    }

    if (m_hoverIndex < 0)
    {
        QToolTip::hideText();
        update();
        return;
    }

    QStringList lines;
    const double anchorX = m_hoverX.value_or(xValue);
    const QString xValueLabel = xAxisLabel().isEmpty() ? tr("Value") : xAxisLabel();

    const auto valueLabelForSeries = [this, &seriesList](const AnalysisSeries* series)
    {
        const QString yValueLabel = yAxisLabel();
        if (yValueLabel.isEmpty())
        {
            return series->name;
        }

        if (seriesList.size() <= 1 || series->name.isEmpty() || series->name == yValueLabel)
        {
            return yValueLabel;
        }

        return QStringLiteral("%1 (%2)").arg(yValueLabel, series->name);
    };

    const auto comparisonLine = [this](const QString& label,
                                       const std::optional<double>& current,
                                       const std::optional<double>& reference)
    {
        QStringList values;
        if (current.has_value())
        {
            values.push_back(formatAxisValue(*current));
        }
        if (reference.has_value())
        {
            const QString referenceText = tr("ref %1").arg(formatAxisValue(*reference));
            // Match the orange reference comparison line in the custom plot.
            values.push_back(QStringLiteral("<span style=\"color:#D66600\">%1</span>")
                                 .arg(referenceText.toHtmlEscaped()));
        }
        if (current.has_value() && reference.has_value())
        {
            values.push_back(tr("delta %1").arg(formatAxisValue(*current - *reference)));
        }
        return QStringLiteral("%1: %2")
            .arg(label.toHtmlEscaped(), values.join(QStringLiteral(", ")));
    };

    if (m_comparisonReferenceX.has_value())
    {
        const double referenceX = *m_comparisonReferenceX;
        lines.push_back(comparisonLine(xValueLabel, anchorX, referenceX));

        for (const AnalysisSeries* series : seriesList)
        {
            const int referenceIndex = nearestFiniteSampleIndex(*series, referenceX);
            const int currentIndex = nearestFiniteSampleIndex(*series, anchorX);
            if (referenceIndex < 0 && currentIndex < 0)
            {
                continue;
            }

            const QString valueLabel = valueLabelForSeries(series);
            std::optional<double> referenceValue;
            if (referenceIndex >= 0)
            {
                referenceValue = series->y[referenceIndex];
            }

            std::optional<double> currentValue;
            if (currentIndex >= 0)
            {
                currentValue = series->y[currentIndex];
            }

            lines.push_back(comparisonLine(valueLabel, currentValue, referenceValue));
        }
    }
    else
    {
        lines.push_back(QStringLiteral("%1: %2")
                            .arg(xValueLabel.toHtmlEscaped(), formatAxisValue(anchorX)));
        for (const AnalysisSeries* series : seriesList)
        {
            const int nearest = nearestFiniteSampleIndex(*series, anchorX);
            if (nearest < 0)
            {
                continue;
            }

            lines.push_back(QStringLiteral("%1: %2")
                                .arg(valueLabelForSeries(series).toHtmlEscaped())
                                .arg(formatAxisValue(series->y[nearest])));
        }
    }

    const QString tooltipText = m_comparisonReferenceX.has_value()
        ? lines.join(QStringLiteral("<br>"))
        : lines.join(QLatin1Char('\n'));
    QToolTip::showText(mapToGlobal(position + QPoint(12, 12)), tooltipText, this);
    update();
}

void PlotViewWidget::updateRangeComparisonHover(const QPoint& position)
{
    int hoveredRangeIndex = -1;
    const int selectionCount = static_cast<int>(m_rangeSelections.size());
    if (selectionCount > 0)
    {
        const QRectF plot = plotRect();
        const AxisRange range = axisRange();
        if (range.valid && plot.contains(position))
        {
            const double xValue = plotToX(position.x(), plot, range);
            const int firstSelectionIndex = std::max(0, selectionCount - 2);
            const int displayCount = selectionCount - firstSelectionIndex;
            for (int displayIndex = displayCount - 1; displayIndex >= 0; --displayIndex)
            {
                const XRangeSelection& selection = m_rangeSelections[
                    firstSelectionIndex + displayIndex];
                if (xValue >= selection.minX && xValue <= selection.maxX)
                {
                    hoveredRangeIndex = displayIndex;
                    break;
                }
            }
        }
    }

    if (m_hoveredRangeIndex != hoveredRangeIndex)
    {
        m_hoveredRangeIndex = hoveredRangeIndex;
        update();
    }
    QToolTip::hideText();
}

QStringList PlotViewWidget::rangeComparisonSummaryLines() const
{
    if (m_rangeSelections.isEmpty())
    {
        return {};
    }

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        return {};
    }

    const auto valueLabelForSeries = [this, &seriesList](const AnalysisSeries* series)
    {
        const QString yValueLabel = yAxisLabel();
        if (yValueLabel.isEmpty())
        {
            return series->name.isEmpty() ? tr("Mean") : series->name;
        }

        if (seriesList.size() <= 1 || series->name.isEmpty() || series->name == yValueLabel)
        {
            return yValueLabel;
        }

        return QStringLiteral("%1 (%2)").arg(yValueLabel, series->name);
    };

    const QString xValueLabel = xAxisLabel().isEmpty() ? tr("X") : xAxisLabel();
    const auto rangeDistanceText = [this](const XRangeSelection& selection)
    {
        return formatAxisValue(std::abs(selection.maxX - selection.minX));
    };
    const auto rangeDeltaText = [this](const double value)
    {
        return formatAxisValue(value);
    };

    const auto rangeSummary = [&](const QString& label,
                                  const XRangeSelection& selection,
                                  const AnalysisSeries* series,
                                  const std::optional<double>& mean)
    {
        const QString value = mean.has_value() ? formatAxisValue(*mean) : tr("n/a");
        return QStringList{
            QStringLiteral("%1: distance (%2) %3")
                .arg(label)
                .arg(xValueLabel)
                .arg(rangeDistanceText(selection)),
            QStringLiteral("%1 average: %2")
                .arg(valueLabelForSeries(series))
                .arg(value)
        };
    };

    QStringList lines;
    if (m_rangeSelections.size() == 1)
    {
        const XRangeSelection& selection = m_rangeSelections.front();
        for (const AnalysisSeries* series : seriesList)
        {
            const std::optional<double> mean = meanValueInRange(*series, selection.minX, selection.maxX);
            lines.append(rangeSummary(QStringLiteral("A"), selection, series, mean));
        }
    }
    else
    {
        const XRangeSelection& rangeA = m_rangeSelections[m_rangeSelections.size() - 2];
        const XRangeSelection& rangeB = m_rangeSelections.back();

        for (const AnalysisSeries* series : seriesList)
        {
            const std::optional<double> meanA = meanValueInRange(
                *series, rangeA.minX, rangeA.maxX);
            const std::optional<double> meanB = meanValueInRange(
                *series, rangeB.minX, rangeB.maxX);
            lines.append(rangeSummary(QStringLiteral("A"), rangeA, series, meanA));
            lines.append(rangeSummary(QStringLiteral("B"), rangeB, series, meanB));
            if (meanA.has_value() && meanB.has_value())
            {
                lines.push_back(QStringLiteral("Delta (A - B): %1 %2")
                                    .arg(valueLabelForSeries(series))
                                    .arg(rangeDeltaText(*meanA - *meanB)));
            }
        }
    }

    return lines;
}

void PlotViewWidget::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const LayoutMetrics layout = layoutMetrics();
    const QRectF plot = layout.plotRect;

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(250, 251, 252));
    painter.drawRoundedRect(plot.adjusted(-0.5, -0.5, 0.5, 0.5), 3.0, 3.0);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(210, 216, 222), 1));
    painter.drawRoundedRect(plot.adjusted(-0.5, -0.5, 0.5, 0.5), 3.0, 3.0);

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        painter.setPen(QColor(120, 120, 120));
        painter.drawText(plot, Qt::AlignCenter, tr("No plot data"));
        return;
    }

    const AxisRange range = axisRange();
    if (!range.valid)
    {
        return;
    }

    painter.save();
    painter.setClipRect(plot.adjusted(1.0, 1.0, -1.0, -1.0));
    painter.setPen(QPen(QColor(232, 236, 240), 1));
    for (int i = 1; i <= kGridLineCount; ++i)
    {
        const double x = plot.left() + plot.width() * static_cast<double>(i) / static_cast<double>(kGridLineCount + 1);
        const double y = plot.top() + plot.height() * static_cast<double>(i) / static_cast<double>(kGridLineCount + 1);
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }

    const bool hasLiveRange = m_rangeDragActive && m_rangeDragMoved
        && m_rangeDragStartX.has_value() && m_rangeDragCurrentX.has_value();
    if (!m_rangeSelections.isEmpty() || hasLiveRange)
    {
        const auto drawRangeSelection = [&](const XRangeSelection& selection,
                                             const int selectionIndex,
                                             const bool showLabel)
        {
            painter.save();

            const double leftX = std::clamp(selection.minX, range.minX, range.maxX);
            const double rightX = std::clamp(selection.maxX, range.minX, range.maxX);
            const qreal left = mapToPlot(leftX, range.minY, plot, range).x();
            const qreal right = mapToPlot(rightX, range.minY, plot, range).x();
            const QColor color = selectionIndex == 0
                ? QColor(214, 102, 0, 220)
                : QColor(44, 62, 80, 210);
            const bool hovered = m_hoveredRangeIndex == selectionIndex;
            QColor fill = color;
            fill.setAlpha(hovered ? 50 : 28);
            painter.fillRect(QRectF(QPointF(left, plot.top()),
                                    QPointF(std::max(left, right), plot.bottom())),
                             fill);
            QPen border(color, hovered ? 1.5 : 1.0, Qt::DashLine);
            border.setDashPattern({4.0, 4.0});
            painter.setPen(border);
            painter.drawLine(QPointF(left, plot.top()), QPointF(left, plot.bottom()));
            painter.drawLine(QPointF(right, plot.top()), QPointF(right, plot.bottom()));

            if (showLabel)
            {
                const QString label = selectionIndex == 0 ? QStringLiteral("A") : QStringLiteral("B");
                const qreal labelCenter = std::clamp((left + right) * 0.5,
                                                     plot.left() + 10.0,
                                                     plot.right() - 10.0);
                const QRectF labelRect(labelCenter - 10.0, plot.top() + 5.0, 20.0, 18.0);
                QColor labelFill = color;
                labelFill.setAlpha(hovered ? 245 : 225);
                painter.setPen(Qt::NoPen);
                painter.setBrush(labelFill);
                painter.drawRoundedRect(labelRect, 4.0, 4.0);
                painter.setPen(Qt::white);
                painter.drawText(labelRect, Qt::AlignCenter, label);
            }

            painter.restore();
        };

        if (hasLiveRange)
        {
            if (!m_rangeSelections.isEmpty())
            {
                // While replacing the oldest range, the previous B becomes the new A.
                drawRangeSelection(m_rangeSelections.back(), 0, true);
            }

            drawRangeSelection({std::min(*m_rangeDragStartX, *m_rangeDragCurrentX),
                                std::max(*m_rangeDragStartX, *m_rangeDragCurrentX)},
                               m_rangeSelections.isEmpty() ? 0 : 1,
                               false);
        }
        else if (m_rangeSelections.size() == 1)
        {
            drawRangeSelection(m_rangeSelections.front(), 0, true);
        }
        else if (m_rangeSelections.size() >= 2)
        {
            drawRangeSelection(m_rangeSelections[m_rangeSelections.size() - 2], 0, true);
            drawRangeSelection(m_rangeSelections.back(), 1, true);
        }
    }

    QVector<MeanAnnotation> meanAnnotations;
    if (m_data.mode == AnalysisMode::LineProfile)
    {
        for (const AnalysisSeries* series : seriesList)
        {
            const std::optional<double> mean = meanValue(series->y);
            if (!mean.has_value())
            {
                continue;
            }

            const qreal y = mapToPlot(range.minX, *mean, plot, range).y();
            if (y < plot.top() || y > plot.bottom())
            {
                continue;
            }

            const QColor lineColor = softenedLineColor(plotLineColor(*series));
            QPen meanPen(plotStrokeColor(plotLineColor(*series)), 1.25, Qt::DashLine);
            meanPen.setDashPattern({8.0, 5.0});
            meanPen.setCapStyle(Qt::RoundCap);
            painter.setPen(meanPen);
            painter.drawLine(QPointF(plot.left() + 1.0, y), QPointF(plot.right() - 1.0, y));

            meanAnnotations.push_back({formatAxisValue(*mean),
                                       lineColor,
                                       y});
        }
    }

    for (const AnalysisSeries* series : seriesList)
    {
        const int count = std::min(series->x.size(), series->y.size());
        if (count <= 0)
        {
            continue;
        }

        QPainterPath path;
        bool hasPoint = false;
        for (int i = 0; i < count; ++i)
        {
            if (!std::isfinite(series->x[i]) || !std::isfinite(series->y[i]))
            {
                hasPoint = false;
                continue;
            }

            const QPointF point = mapToPlot(series->x[i], series->y[i], plot, range);
            if (!hasPoint)
            {
                path.moveTo(point);
                hasPoint = true;
            }
            else
            {
                path.lineTo(point);
            }
        }

        if (path.isEmpty())
        {
            continue;
        }

        QPen linePen(plotStrokeColor(plotLineColor(*series)), 1.8);
        linePen.setCapStyle(Qt::RoundCap);
        linePen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(linePen);
        painter.drawPath(path);
    }

    const auto drawComparisonMarkers = [&](const double targetX,
                                           const QColor& color,
                                           const bool filled)
    {
        for (const AnalysisSeries* series : seriesList)
        {
            const int index = nearestFiniteSampleIndex(*series, targetX);
            if (index < 0)
            {
                continue;
            }

            const QPointF point = mapToPlot(series->x[index], series->y[index], plot, range);
            painter.setPen(QPen(color, 1.25));
            painter.setBrush(filled ? color : QColor(250, 251, 252));
            const qreal markerRadius = 3.0;
            painter.drawEllipse(point, markerRadius, markerRadius);
        }
    };

    const auto drawComparisonLine = [&](const double targetX, const QColor& color)
    {
        const qreal x = mapToPlot(targetX, range.minY, plot, range).x();
        QPen linePen(color, 1, Qt::DashLine);
        linePen.setDashPattern({4.0, 4.0});
        painter.setPen(linePen);
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    };

    if (m_interactionMode == InteractionMode::Move && m_comparisonReferenceX.has_value())
    {
        drawComparisonLine(*m_comparisonReferenceX, QColor(214, 102, 0, 220));
        drawComparisonMarkers(*m_comparisonReferenceX, QColor(214, 102, 0, 230), false);
    }

    if (m_interactionMode == InteractionMode::Move
        && m_hoverX.has_value() && plot.contains(m_hoverPosition))
    {
        drawComparisonLine(*m_hoverX, QColor(44, 62, 80, 170));
        drawComparisonMarkers(*m_hoverX, QColor(44, 62, 80, 210), true);
    }

    painter.restore();

    const auto drawOverlayPanel = [&painter](const QRectF& rect)
    {
        // PlotViewWidget is a custom-painted surface; keep the overlay fallback
        // light and translucent so it remains legible over the plot.
        const QColor fill(255, 255, 255, 220);
        const QColor border(215, 222, 230, 190);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(rect, 9.0, 9.0);
    };

    drawOverlayPanel(layout.actionGroupRect);

    drawProjectionAxisToggle(painter, layout);

    const auto drawYAxisRangeLabelPanel = [&](const QRectF& rect)
    {
        const QColor fill = m_manualYRangeActive
            ? QColor(232, 242, 252, 175)
            : QColor(255, 255, 255, 155);
        const QColor border = m_manualYRangeActive
            ? QColor(150, 183, 214, 180)
            : QColor(215, 222, 230, 130);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(rect.adjusted(-4.0, -2.0, 4.0, 2.0), 6.0, 6.0);
    };
    if (m_manualYRangeActive || m_yAxisRangeHovered)
    {
        drawYAxisRangeLabelPanel(layout.yAxisLabelRect);
    }

    painter.setPen(QColor(86, 96, 106));
    painter.drawText(layout.minXRect,
                     Qt::AlignCenter,
                     formatAxisValue(range.minX));
    painter.drawText(layout.maxXRect,
                     Qt::AlignCenter,
                     formatAxisValue(range.maxX));
    painter.drawText(layout.xLabelRect,
                     Qt::AlignCenter,
                     xAxisLabel());
    painter.drawText(layout.maxYRect,
                     Qt::AlignRight | Qt::AlignVCenter,
                     formatAxisValue(range.maxY));
    painter.drawText(layout.minYRect,
                     Qt::AlignRight | Qt::AlignVCenter,
                     formatAxisValue(range.minY));
    for (const MeanAnnotation& annotation : meanAnnotations)
    {
        const QFontMetricsF labelMetrics(font());
        const qreal labelHeight = labelMetrics.height();
        const QRectF labelRect(layout.maxYRect.left(),
                               annotation.y - labelHeight / 2.0,
                               layout.maxYRect.width(),
                               labelHeight);
        painter.setPen(annotation.color);
        painter.drawText(labelRect,
                         Qt::AlignRight | Qt::AlignVCenter,
                         annotation.label);
    }
    painter.setPen(QColor(86, 96, 106));
    painter.save();
    painter.translate(18, plot.center().y());
    painter.rotate(-90);
    painter.drawText(QRectF(-plot.height() / 2.0, 0, plot.height(), 18),
                     Qt::AlignCenter,
                     yAxisLabel());
    painter.restore();

    constexpr qreal kLegendDotOffset = 5.0;
    constexpr qreal kLegendTextOffset = 16.0;
    constexpr qreal kLegendItemGap = 22.0;
    constexpr qreal kLegendPanelPadding = 6.0;
    qreal legendContentWidth = 0.0;
    const QFontMetricsF legendMetrics(font());
    for (const AnalysisSeries* series : seriesList)
    {
        legendContentWidth += kLegendTextOffset
            + legendMetrics.horizontalAdvance(series->name)
            + kLegendItemGap;
    }
    if (legendContentWidth > 0.0)
    {
        const qreal contentRight = legendContentWidth - kLegendItemGap;
        const qreal backgroundWidth = std::min(
            layout.legendRect.width() + 2.0 * kLegendPanelPadding,
            contentRight + 2.0 * kLegendPanelPadding);
        drawOverlayPanel(QRectF(layout.legendRect.left() - kLegendPanelPadding,
                                layout.legendRect.top() - 3.0,
                                backgroundWidth,
                                layout.legendRect.height() + 6.0));
    }

    painter.save();
    painter.setClipRect(layout.legendRect);
    qreal legendX = layout.legendRect.left();
    const qreal legendY = layout.legendRect.center().y();
    for (const AnalysisSeries* series : seriesList)
    {
        const QColor color = softenedLineColor(plotLineColor(*series));
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(legendX + kLegendDotOffset, legendY), 4.0, 4.0);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QColor(58, 65, 72));
        const qreal textWidth = QFontMetricsF(font()).horizontalAdvance(series->name);
        painter.drawText(QRectF(legendX + kLegendTextOffset,
                                layout.legendRect.top(),
                                textWidth + 4.0,
                                layout.legendRect.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         series->name);
        legendX += kLegendTextOffset + textWidth + kLegendItemGap;
    }
    painter.restore();

    if (!m_rangeDragActive)
    {
        const QStringList comparisonLines = rangeComparisonSummaryLines();
        if (!comparisonLines.isEmpty())
        {
            const QFontMetricsF comparisonMetrics(font());
            const auto isRangeHeader = [](const QString& line) {
                return line.startsWith(QStringLiteral("A:"))
                    || line.startsWith(QStringLiteral("B:"));
            };
            const auto isDeltaLine = [](const QString& line) {
                return line.startsWith(QStringLiteral("Delta (A - B):"));
            };
            constexpr qreal kComparisonGroupGap = 6.0;
            qreal maximumLineWidth = 0.0;
            for (const QString& line : comparisonLines)
            {
                const bool isDetail = !line.startsWith(QStringLiteral("A:"))
                    && !line.startsWith(QStringLiteral("B:"))
                    && !line.startsWith(QStringLiteral("Delta (A - B):"));
                maximumLineWidth = std::max(maximumLineWidth,
                                            comparisonMetrics.horizontalAdvance(line)
                                                + (isDetail ? 16.0 : 0.0));
            }
            int comparisonGroupGapCount = 0;
            for (int i = 1; i < comparisonLines.size(); ++i)
            {
                if (isRangeHeader(comparisonLines.at(i))
                    || isDeltaLine(comparisonLines.at(i)))
                {
                    ++comparisonGroupGapCount;
                }
            }

            const qreal availableWidth = std::max<qreal>(1.0, plot.width() - 16.0);
            const qreal panelWidth = std::min(
                availableWidth,
                std::max<qreal>(220.0, maximumLineWidth + 24.0));
            const qreal lineHeight = std::max<qreal>(16.0, comparisonMetrics.height());
            const qreal panelHeight = lineHeight * comparisonLines.size() + 12.0
                + comparisonGroupGapCount * kComparisonGroupGap;
            const qreal rightAlignedLeft = layout.actionGroupRect.right() - panelWidth;
            const qreal maximumPanelLeft = std::max(plot.left() + 8.0,
                                                     plot.right() - panelWidth - 5.0);
            const qreal panelLeft = std::clamp(rightAlignedLeft,
                                               plot.left() + 8.0,
                                               maximumPanelLeft);
            const qreal panelTop = std::min(layout.actionGroupRect.bottom() + 8.0,
                                            plot.bottom() - panelHeight - 8.0);
            const QRectF panelRect(panelLeft,
                                   panelTop,
                                   panelWidth,
                                   panelHeight);
            drawOverlayPanel(panelRect);

            const QFontMetrics comparisonTextMetrics(font());
            painter.save();
            const auto lineTopForIndex = [&](const int index) {
                qreal top = panelRect.top() + 6.0;
                for (int lineIndex = 1; lineIndex <= index; ++lineIndex)
                {
                    top += lineHeight;
                    if (isRangeHeader(comparisonLines.at(lineIndex))
                        || isDeltaLine(comparisonLines.at(lineIndex)))
                    {
                        top += kComparisonGroupGap;
                    }
                }
                return top;
            };

            for (int groupStart = 0; groupStart < comparisonLines.size(); ++groupStart)
            {
                const QString& groupLine = comparisonLines.at(groupStart);
                const int rangeIndex = groupLine.startsWith(QStringLiteral("A:"))
                    ? 0
                    : groupLine.startsWith(QStringLiteral("B:")) ? 1 : -1;
                if (rangeIndex < 0 || rangeIndex != m_hoveredRangeIndex)
                {
                    continue;
                }

                int groupEnd = groupStart + 1;
                while (groupEnd < comparisonLines.size()
                       && !isRangeHeader(comparisonLines.at(groupEnd))
                       && !isDeltaLine(comparisonLines.at(groupEnd)))
                {
                    ++groupEnd;
                }

                const qreal groupTop = lineTopForIndex(groupStart) - 1.0;
                const qreal groupHeight = (groupEnd - groupStart) * lineHeight + 2.0;
                const QRectF groupRect(panelRect.left() + 8.0,
                                       groupTop,
                                       panelRect.width() - 16.0,
                                       groupHeight);
                painter.setPen(Qt::NoPen);
                painter.setBrush(rangeIndex == 0
                                     ? QColor(214, 102, 0, 24)
                                     : QColor(44, 62, 80, 24));
                painter.drawRoundedRect(groupRect, 6.0, 6.0);
            }

            int currentRangeIndex = -1;
            for (int i = 0; i < comparisonLines.size(); ++i)
            {
                const QString& line = comparisonLines.at(i);
                const bool isA = line.startsWith(QStringLiteral("A:"));
                const bool isB = line.startsWith(QStringLiteral("B:"));
                const bool isDelta = line.startsWith(QStringLiteral("Delta (A - B):"));
                if (isA)
                {
                    currentRangeIndex = 0;
                }
                else if (isB)
                {
                    currentRangeIndex = 1;
                }
                else if (isDelta)
                {
                    currentRangeIndex = -1;
                }

                const bool isDetail = !isA && !isB && !isDelta && currentRangeIndex >= 0;
                const qreal lineLeft = panelRect.left() + (isDetail ? 28.0 : 12.0);
                const QRectF lineRect(lineLeft,
                                      lineTopForIndex(i),
                                      panelRect.right() - 12.0 - lineLeft,
                                      lineHeight);

                const QString displayLine = comparisonTextMetrics.elidedText(
                    line,
                    Qt::ElideRight,
                    std::max(1, qRound(lineRect.width())));
                painter.setPen(currentRangeIndex == 0
                                   ? QColor(180, 82, 0)
                                   : currentRangeIndex == 1
                                         ? QColor(44, 62, 80)
                                         : QColor(58, 65, 72));
                painter.setBrush(Qt::NoBrush);
                painter.drawText(lineRect,
                                 Qt::AlignLeft | Qt::AlignVCenter,
                                 displayLine);
            }
            painter.restore();
        }
    }
}
