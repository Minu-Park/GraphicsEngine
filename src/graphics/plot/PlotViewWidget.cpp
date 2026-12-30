#include "PlotViewWidget.h"

#include "PlotReadoutWidget.h"
#include "PlotSeriesSummary.h"
#include "graphics/data/MeasurementIdentity.h"
#include "graphics/LengthReadout.h"

#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QCheckBox>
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
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace
{
constexpr int kGridLineCount = 4;
constexpr int kYAxisTickPrecision = 4;
constexpr qreal kYAxisTitleInset = 18.0;
constexpr qreal kYAxisColumnGap = 6.0;
constexpr qreal kYAxisScaleGap = 2.0;
constexpr qreal kPlotVerticalStrokeInset = 2.0;

struct MeanAnnotation
{
    QString label;
    QColor color;
    qreal y = 0.0;
};

using SeriesRangeSummary = PlotSeriesSummary::RangeSummary;
using PlotSeriesSummary::hasAuthoritativeHistogramCounts;

[[nodiscard]] bool hasOnlyEmptyHistogramStatistics(const AnalysisDataset& data)
{
    return data.series.isEmpty() && !data.statistics.isEmpty()
        && std::all_of(data.statistics.cbegin(), data.statistics.cend(),
                       [](const AnalysisStatistics& statistic)
                       { return statistic.count == 0; });
}

[[nodiscard]] bool sameHistogramFields(const AnalysisDataset& left,
                                       const AnalysisDataset& right)
{
    if (left.mode != AnalysisMode::Histogram || right.mode != AnalysisMode::Histogram
        || (left.series.isEmpty() && !hasOnlyEmptyHistogramStatistics(left))
        || (right.series.isEmpty() && !hasOnlyEmptyHistogramStatistics(right)))
    {
        return false;
    }

    const int leftCount = left.series.isEmpty() ? left.statistics.size() : left.series.size();
    const int rightCount = right.series.isEmpty() ? right.statistics.size() : right.series.size();
    if (leftCount != rightCount)
    {
        return false;
    }

    for (int index = 0; index < leftCount; ++index)
    {
        if (!left.series.isEmpty() && !right.series.isEmpty()
            && left.series[index].role != right.series[index].role)
        {
            return false;
        }
        if (left.series.isEmpty() && !right.series.isEmpty()
            && right.series[index].role != AnalysisSeriesRole::Default)
        {
            return false;
        }
        if (!left.series.isEmpty() && right.series.isEmpty()
            && left.series[index].role != AnalysisSeriesRole::Default)
        {
            return false;
        }
        const QString leftName = left.series.isEmpty()
            ? left.statistics[index].name : left.series[index].name;
        const QString rightName = right.series.isEmpty()
            ? right.statistics[index].name : right.series[index].name;
        const MeasurementFieldIdentity& leftField = left.series.isEmpty()
            ? left.statistics[index].field : left.series[index].field;
        const MeasurementFieldIdentity& rightField = right.series.isEmpty()
            ? right.statistics[index].field : right.series[index].field;
        if (leftName != rightName || !sameMeasurementNumericIdentity(leftField, rightField))
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool sameHistogramDomain(const AnalysisDataset& left,
                                       const AnalysisDataset& right)
{
    return left.mode == AnalysisMode::Histogram && right.mode == AnalysisMode::Histogram
        && left.region.key() == right.region.key()
        && left.region.shape == right.region.shape
        && left.xUnit == right.xUnit && left.yUnit == right.yUnit
        && left.xLabel == right.xLabel && left.yLabel == right.yLabel
        && sameMeasurementNumericIdentity(left.xField, right.xField)
        && sameMeasurementNumericIdentity(left.yField, right.yField)
        && sameHistogramFields(left, right);
}

[[nodiscard]] int seriesValueCount(const AnalysisSeries& series)
{
    return PlotSeriesSummary::valueCount(series);
}

[[nodiscard]] double seriesOrdinate(const AnalysisSeries& series, const int index)
{
    return PlotSeriesSummary::ordinate(series, index);
}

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

/** @brief Returns the shared Inspect/Interval Compare reference color. */
[[nodiscard]] QColor inspectionReferenceColor()
{
    return QColor(214, 102, 0, 230);
}

/** @brief Returns the shared Inspect/Interval Compare live color. */
[[nodiscard]] QColor inspectionLiveColor()
{
    return QColor(44, 62, 80, 210);
}


[[nodiscard]] int nearestFiniteSampleIndex(const AnalysisSeries& series, const double x)
{
    const int count = seriesValueCount(series);
    int nearest = -1;
    double nearestDistance = std::numeric_limits<double>::max();
    for (int index = 0; index < count; ++index)
    {
        if (!std::isfinite(series.x[index]) || !std::isfinite(seriesOrdinate(series, index)))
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

/** @brief Returns the nearest finite X sample while allowing an explicit NaN Y gap. */
[[nodiscard]] int nearestSampleIndexByX(const AnalysisSeries& series, const double x)
{
    const int count = seriesValueCount(series);
    int nearest = -1;
    double nearestDistance = std::numeric_limits<double>::max();
    for (int index = 0; index < count; ++index)
    {
        if (!std::isfinite(series.x[index]))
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

/**
 * @brief Returns the exact histogram bin containing an X value.
 * @param series Histogram series with authoritative bin edges.
 * @param x X value to locate using half-open bins; the final right edge belongs to the last bin.
 * @return Zero-based bin index, or -1 when exact bin metadata or a containing bin is unavailable.
 */
[[nodiscard]] int histogramBinIndexAtX(const AnalysisSeries& series, const double x)
{
    const int count = seriesValueCount(series);
    if (!PlotSeriesSummary::hasExactBinEdges(series)
        || !std::isfinite(x) || !std::isfinite(series.binEdges.front())
        || !std::isfinite(series.binEdges.back())
        || x < series.binEdges.front() || x > series.binEdges.back())
    {
        return -1;
    }

    if (x == series.binEdges.back())
    {
        return count - 1;
    }

    const auto upper = std::upper_bound(series.binEdges.cbegin(), series.binEdges.cend(), x);
    const int index = static_cast<int>(std::distance(series.binEdges.cbegin(), upper)) - 1;
    if (index < 0 || index >= count || !std::isfinite(series.binEdges[index])
        || !std::isfinite(series.binEdges[index + 1])
        || x < series.binEdges[index] || x >= series.binEdges[index + 1])
    {
        return -1;
    }
    return index;
}

/**
 * @brief Returns the display anchor at the center of an exact histogram bin.
 * @param series Histogram series with authoritative bin edges.
 * @param index Zero-based bin index.
 * @return Finite bin center, or no value when the bin metadata is invalid.
 */
[[nodiscard]] std::optional<double> histogramBinCenter(const AnalysisSeries& series,
                                                       const int index)
{
    if (index < 0 || index + 1 >= series.binEdges.size()
        || !std::isfinite(series.binEdges[index])
        || !std::isfinite(series.binEdges[index + 1]))
    {
        return std::nullopt;
    }
    return series.binEdges[index]
        + (series.binEdges[index + 1] - series.binEdges[index]) * 0.5;
}

[[nodiscard]] QString axisLabelWithUnit(const QString& label,
                                         const std::optional<GraphicsLengthUnit>& unit)
{
    if (!unit.has_value() || label.isEmpty())
    {
        return label;
    }
    const QString symbol = QString::fromUtf8(graphicsLengthUnitSymbol(*unit));
    if (symbol.isEmpty())
    {
        return label;
    }

    return QStringLiteral("%1 (%2)").arg(label, symbol);
}

[[nodiscard]] QString measurementFieldLabel(
    const MeasurementFieldDescriptor& field,
    const QString& fallback,
    const std::optional<GraphicsLengthUnit>& displayUnit = std::nullopt)
{
    const QString label = field.isValid()
        ? QString::fromStdString(field.displayName)
        : fallback;
    if (displayUnit.has_value())
    {
        return axisLabelWithUnit(label, displayUnit);
    }
    if (!field.unitSymbol.empty() && !label.isEmpty())
    {
        return QStringLiteral("%1 (%2)")
            .arg(label, QString::fromStdString(field.unitSymbol));
    }
    return label;
}

/**
 * @brief Formats a readout, tooltip, comparison or endpoint value.
 *
 * Ordinary values have four decimals, very small ones scientific notation. @p decimals asks for
 * more, for example to tell two ends of a narrow axis apart. Digits that a double cannot hold, or
 * that a Float32 value does not need, are not shown. Zeros without information are dropped.
 */
[[nodiscard]] QString formatAdaptiveValue(const double value, const int decimals = 0)
{
    if (!std::isfinite(value))
    {
        return QString::number(value);
    }
    const double magnitude = std::abs(value);
    if (magnitude > 0.0 && magnitude < 1.0e-5)
    {
        const int exponent = static_cast<int>(std::floor(std::log10(magnitude)));
        const int digits = std::clamp(decimals + exponent + 1, 6, 15);
        return QString::number(value, 'g', graphics::isFloat32Value(value)
            ? graphics::float32Precision(value, 'g', 6, digits) : digits);
    }
    const int adaptiveDecimals = magnitude >= 1000.0 ? 0
        : magnitude >= 100.0 ? 1
        : magnitude >= 10.0 ? 2
        : magnitude >= 1.0 ? 3
        : magnitude >= 0.1 ? 4
        : magnitude >= 0.01 ? 5
        : 6;
    constexpr int kMinimumPrecision = 4;
    int precision = std::max(adaptiveDecimals, kMinimumPrecision);
    if (decimals > precision && magnitude > 0.0)
    {
        const int exponent = static_cast<int>(std::floor(std::log10(magnitude)));
        precision = graphics::isFloat32Value(value)
            ? graphics::float32Precision(value, 'f', precision, decimals)
            : std::clamp(14 - exponent, precision, decimals);
    }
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

/** @brief Decimals that show a thousandth of an axis span. */
[[nodiscard]] int decimalsForSpan(const double span)
{
    if (!std::isfinite(span) || span <= 0.0) return 0;
    // The formatter limits the digits to what the value can hold, so a tiny span needs no limit here.
    return std::max(0, static_cast<int>(std::ceil(-std::log10(span))) + 3);
}

/** @brief Decimals that show 1 nm in @p unit; zero for a value that is not a declared length. */
[[nodiscard]] int decimalsForNanometre(const std::optional<GraphicsLengthUnit>& unit)
{
    if (!unit.has_value() || *unit == GraphicsLengthUnit::Unspecified) return 0;
    const double nanometre = convertGraphicsLength(1.0, GraphicsLengthUnit::Nanometer, *unit);
    return std::max(0, static_cast<int>(std::ceil(-std::log10(nanometre) - 1.0e-9)));
}

/**
 * @brief Formats a value read from an axis: a length down to 1 nm, any other value to a thousandth of
 *        the visible span.
 */
[[nodiscard]] QString formatAxisReadout(const double value, const double minimum, const double maximum,
                                        const std::optional<GraphicsLengthUnit>& unit)
{
    return formatAdaptiveValue(value, std::max(decimalsForSpan(maximum - minimum), decimalsForNanometre(unit)));
}

/** @brief Zero for a difference of two axis values that is only their double rounding. */
[[nodiscard]] double withoutAxisRounding(const double difference, const double minimum, const double maximum)
{
    const double rounding = 1.0e-13 * std::max(std::abs(minimum), std::abs(maximum));
    return std::abs(difference) <= rounding ? 0.0 : difference;
}

/** @brief Chooses decimal places that can represent a span without collapsing distinct bounds. */
[[nodiscard]] int precisionForSpan(const double span, const int minimumDecimals)
{
    if (!std::isfinite(span) || span <= 0.0)
    {
        return minimumDecimals;
    }
    const int needed = static_cast<int>(std::ceil(-std::log10(span))) + 1;
    return std::clamp(std::max(minimumDecimals, needed), minimumDecimals, 15);
}

/** @brief Chooses decimal places that show a positive width or resolution value to at least three digits. */
[[nodiscard]] int precisionForMagnitude(const double value, const int minimumDecimals)
{
    if (!std::isfinite(value) || value <= 0.0)
    {
        return minimumDecimals;
    }
    const int needed = static_cast<int>(std::ceil(-std::log10(value))) + 2;
    return std::clamp(std::max(minimumDecimals, needed), minimumDecimals, 15);
}

[[nodiscard]] bool sameAnalysisDomain(const AnalysisDataset& left, const AnalysisDataset& right)
{
    bool same = left.mode == right.mode
        && left.region.key() == right.region.key()
        && left.region.shape == right.region.shape
        && left.xUnit == right.xUnit && left.yUnit == right.yUnit
        && left.xLabel == right.xLabel && left.yLabel == right.yLabel
        && sameMeasurementNumericIdentity(left.xField, right.xField)
        && sameMeasurementNumericIdentity(left.yField, right.yField)
        && sameMeasurementNumericIdentity(left.projectionYField, right.projectionYField);
    if (same && right.mode == AnalysisMode::Histogram)
    {
        return sameHistogramFields(left, right);
    }
    if (same)
    {
        same = left.series.size() == right.series.size();
        for (int index = 0; same && index < right.series.size(); ++index)
        {
            same = sameMeasurementNumericIdentity(left.series.at(index).field,
                                                  right.series[index].field)
                && left.series.at(index).role == right.series[index].role;
        }
    }
    return same;
}

[[nodiscard]] QString physicalTooltipNumber(const double value)
{
    return std::isfinite(value) ? QString::number(value, 'g', 15) : QString::number(value);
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
    if (symbol.isEmpty())
    {
        return QObject::tr("%1 physical endpoint: X %2, Y %3. Pixel coordinates remain editable.")
            .arg(pointName,
                 physicalTooltipNumber(point->x()),
                 physicalTooltipNumber(point->y()));
    }
    return QObject::tr("%1 physical endpoint: X %2 %3, Y %4 %3. Pixel coordinates remain editable.")
        .arg(pointName,
             physicalTooltipNumber(point->x()),
             symbol,
             physicalTooltipNumber(point->y()));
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
        const auto uiColor = [this](const char* role, QPalette::ColorRole fallback) {
            const QColor color = parentWidget()->property(role).value<QColor>();
            return color.isValid() ? color : parentWidget()->palette().color(fallback);
        };
        painter.setPen(QPen(uiColor("plotBorderColor", QPalette::Mid), 1.0));
        painter.setBrush(uiColor("plotSurfaceColor", QPalette::Base));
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
    , m_inspectModeButton(new QToolButton(this))
    , m_intervalCompareModeButton(new QToolButton(this))
    , m_clearComparisonButton(new QToolButton(this))
    , m_projectionAxisXButton(new QToolButton(this))
    , m_projectionAxisYButton(new QToolButton(this))
    , m_projectionAxisButtonGroup(new QButtonGroup(this))
{
    setMinimumSize(420, 210);
    setAttribute(Qt::WA_TranslucentBackground);
    setAutoFillBackground(false);
    setMouseTracking(true);

    // The coordinate group lives in a plain child container whose own bounds
    // clip it before the first tool action (see geometry update).
    m_lineProfileGroup = new QWidget(this);
    m_lineProfileGroup->setObjectName(QStringLiteral("PlotLineProfileCoordinateGroup"));
    m_lineProfileGroup->setVisible(false);
    for (QWidget* coordinate : {static_cast<QWidget*>(m_lineX1), static_cast<QWidget*>(m_lineY1),
                                static_cast<QWidget*>(m_lineX2), static_cast<QWidget*>(m_lineY2),
                                static_cast<QWidget*>(m_lineStartLabel), static_cast<QWidget*>(m_lineEndLabel)})
    {
        coordinate->setParent(m_lineProfileGroup);
    }

    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
    {
        spinBox->setObjectName(QStringLiteral("PlotLineProfileCoordinateSpinBox"));
        spinBox->setRange(0, 1000000);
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
                          QStringLiteral(":/DesignSystem/icon/zoomIn-48.png"),
                          tr("Zoom In"));
    configureActionButton(m_zoomOutButton,
                          QStringLiteral(":/DesignSystem/icon/zoomOut-48.png"),
                          tr("Zoom Out"));
    configureActionButton(m_fitButton,
                          QStringLiteral(":/DesignSystem/icon/full-page-view-48.png"),
                          tr("Fit plot to data"));
    connect(m_zoomInButton, &QToolButton::clicked, this, [this]() { zoomX(1.2); });
    connect(m_zoomOutButton, &QToolButton::clicked, this, [this]() { zoomX(1.0 / 1.2); });
    connect(m_fitButton, &QToolButton::clicked, this, &PlotViewWidget::fitToData);

    m_yRangePopup = new YRangePopupFrame(this);
    m_yRangePopup->setObjectName(QStringLiteral("PlotViewYRangePopup"));
    m_yRangePopup->installEventFilter(this);
    m_yRangePopup->setFrameShape(QFrame::NoFrame);
    m_yRangePopup->setFrameShadow(QFrame::Plain);
    m_yRangePopup->setAttribute(Qt::WA_TranslucentBackground, true);
    m_yRangePopup->setFocusPolicy(Qt::StrongFocus);
    m_yRangePopup->setAccessibleName(tr("Y-axis range editor"));

    auto* popupLayout = new QVBoxLayout(m_yRangePopup);
    popupLayout->setProperty("layoutRole", "content");
    auto* popupTitle = new QLabel(tr("Y-axis range"), m_yRangePopup);
    popupTitle->setObjectName(QStringLiteral("PlotViewYRangePopupTitle"));
    popupLayout->addWidget(popupTitle);

    auto* rangeForm = new QFormLayout;
    rangeForm->setProperty("layoutRole", "compact-form");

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
        // An applied value is written back to the field, so apply a number only once it is typed completely.
        spinBox->setKeyboardTracking(false);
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

    m_histogramBinPopup = new YRangePopupFrame(this);
    m_histogramBinPopup->setObjectName(QStringLiteral("PlotViewHistogramBinPopup"));
    m_histogramBinPopup->installEventFilter(this);
    m_histogramBinPopup->setFrameShape(QFrame::NoFrame);
    m_histogramBinPopup->setFrameShadow(QFrame::Plain);
    m_histogramBinPopup->setAttribute(Qt::WA_TranslucentBackground, true);
    m_histogramBinPopup->setFocusPolicy(Qt::StrongFocus);
    m_histogramBinPopup->setAccessibleName(tr("Histogram bin editor"));

    auto* histogramPopupLayout = new QVBoxLayout(m_histogramBinPopup);
    histogramPopupLayout->setProperty("layoutRole", "content");
    auto* histogramPopupTitle = new QLabel(tr("Histogram bins"), m_histogramBinPopup);
    histogramPopupTitle->setObjectName(QStringLiteral("PlotViewHistogramBinPopupTitle"));
    histogramPopupLayout->addWidget(histogramPopupTitle);

    auto* histogramForm = new QFormLayout;
    histogramForm->setProperty("layoutRole", "compact-form");

    m_histogramBinModeComboBox = new QComboBox(m_histogramBinPopup);
    m_histogramBinModeComboBox->setObjectName(QStringLiteral("PlotViewHistogramBinModeComboBox"));
    m_histogramBinModeComboBox->addItem(tr("Automatic"), static_cast<int>(HistogramBinMode::Automatic));
    m_histogramBinModeComboBox->addItem(tr("Exact (1 code)"), static_cast<int>(HistogramBinMode::Exact));
    m_histogramBinModeComboBox->addItem(tr("Custom width"), static_cast<int>(HistogramBinMode::Width));
    m_histogramBinModeComboBox->addItem(tr("Fixed count"), static_cast<int>(HistogramBinMode::FixedCount));
    m_histogramBinModeComboBox->setFixedWidth(150);
    histogramForm->addRow(tr("Mode"), m_histogramBinModeComboBox);

    m_histogramBinWidthSpinBox = new QDoubleSpinBox(m_histogramBinPopup);
    m_histogramBinWidthSpinBox->setObjectName(QStringLiteral("PlotViewHistogramBinWidthSpinBox"));
    m_histogramBinWidthSpinBox->setRange(1.0e-12, 1.0e12);
    m_histogramBinWidthSpinBox->setDecimals(6);
    m_histogramBinWidthSpinBox->setSingleStep(1.0);
    m_histogramBinWidthSpinBox->setAlignment(Qt::AlignRight);
    m_histogramBinWidthSpinBox->setFixedWidth(150);
    histogramForm->addRow(tr("Bin width"), m_histogramBinWidthSpinBox);

    m_histogramBinCountSpinBox = new QSpinBox(m_histogramBinPopup);
    m_histogramBinCountSpinBox->setObjectName(QStringLiteral("PlotViewHistogramBinCountSpinBox"));
    m_histogramBinCountSpinBox->setRange(1, 65536);
    m_histogramBinCountSpinBox->setAlignment(Qt::AlignRight);
    m_histogramBinCountSpinBox->setFixedWidth(150);
    histogramForm->addRow(tr("Bin count"), m_histogramBinCountSpinBox);
    histogramPopupLayout->addLayout(histogramForm);

    m_histogramBinSummaryLabel = new QLabel(m_histogramBinPopup);
    m_histogramBinSummaryLabel->setObjectName(QStringLiteral("PlotViewHistogramBinSummaryLabel"));
    m_histogramBinSummaryLabel->setWordWrap(true);
    m_histogramBinSummaryLabel->setProperty("messageState", QStringLiteral("info"));
    histogramPopupLayout->addWidget(m_histogramBinSummaryLabel);

    connect(m_histogramBinModeComboBox,
            qOverload<int>(&QComboBox::currentIndexChanged),
            this,
            [this]()
            {
                updateHistogramBinModeControls();
                commitHistogramBinSettings();
            });
    connect(m_histogramBinWidthSpinBox,
            &QDoubleSpinBox::editingFinished,
            this,
            [this]() { commitHistogramBinSettings(); });
    connect(m_histogramBinCountSpinBox,
            &QSpinBox::editingFinished,
            this,
            [this]() { commitHistogramBinSettings(); });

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
    configureModeButton(m_inspectModeButton,
                        QStringLiteral("PlotViewInspectModeButton"),
                        QStringLiteral("I"),
                        QStringLiteral(":/DesignSystem/icon/cursor-48.png"),
                        tr("Inspect"),
                        tr("Inspect one X location; click to pin it and drag to pan the X axis"));
    configureModeButton(m_intervalCompareModeButton,
                        QStringLiteral("PlotViewIntervalCompareModeButton"),
                        QStringLiteral("C"),
                        QStringLiteral(":/DesignSystem/icon/text-cursor-48.png"),
                        tr("Interval Compare"),
                        tr("Interval Compare: drag to select intervals A and B"));

    m_clearComparisonButton->setObjectName(QStringLiteral("PlotViewClearComparisonButton"));
    m_clearComparisonButton->setProperty("plotActionRole", QStringLiteral("action"));
    m_clearComparisonButton->setText(QStringLiteral("C"));
    const QIcon clearIcon(QStringLiteral(":/DesignSystem/icon/clear-48.png"));
    m_clearComparisonButton->setIcon(clearIcon);
    m_clearComparisonButton->setIconSize(QSize(14, 14));
    m_clearComparisonButton->setAccessibleName(tr("Clear Plot Selections"));
    m_clearComparisonButton->setToolTip(tr("Clear the pinned inspection point and interval selections"));
    m_clearComparisonButton->setToolButtonStyle(clearIcon.isNull()
                                                    ? Qt::ToolButtonTextOnly
                                                    : Qt::ToolButtonIconOnly);
    m_clearComparisonButton->setAutoRaise(true);
    m_clearComparisonButton->setFocusPolicy(Qt::NoFocus);
    m_clearComparisonButton->setCursor(Qt::ArrowCursor);

    m_liveToggle = new QCheckBox(tr("Live"), this);
    m_liveToggle->setObjectName(QStringLiteral("PlotViewLiveToggle"));
    m_liveToggle->setProperty("controlRole", QStringLiteral("switch"));
    m_liveToggle->setAccessibleName(tr("Live measurement"));
    m_liveToggle->setCursor(Qt::ArrowCursor);
    m_liveToggle->setToolTip(tr("On: update this analysis as frames arrive. Off: keep the displayed result static."));
    m_liveToggle->hide();

    for (const auto& axisButton : {
             qMakePair(m_projectionAxisXButton, Qt::Horizontal),
             qMakePair(m_projectionAxisYButton, Qt::Vertical)})
    {
        QToolButton* const button = axisButton.first;
        const bool horizontal = axisButton.second == Qt::Horizontal;
        button->setObjectName(horizontal
                                  ? QStringLiteral("PlotViewProjectionXAxisButton")
                                  : QStringLiteral("PlotViewProjectionYAxisButton"));
        button->setProperty("plotActionRole", QStringLiteral("action"));
        button->setText(horizontal ? tr("X") : tr("Y"));
        button->setAccessibleName(horizontal ? tr("Projection X axis")
                                             : tr("Projection Y axis"));
        button->setToolTip(horizontal ? tr("Show the horizontal Projection")
                                     : tr("Show the vertical Projection"));
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setCursor(Qt::ArrowCursor);
        button->setFixedSize(20, 20);
        button->hide();
        m_projectionAxisButtonGroup->addButton(button);
    }
    m_projectionAxisButtonGroup->setExclusive(true);
    m_projectionAxisXButton->setChecked(true);
    connect(m_projectionAxisXButton, &QToolButton::clicked, this, [this]()
    {
        setProjectionAxis(Qt::Horizontal);
    });
    connect(m_projectionAxisYButton, &QToolButton::clicked, this, [this]()
    {
        setProjectionAxis(Qt::Vertical);
    });

    connect(m_inspectModeButton, &QToolButton::clicked, this, [this]()
    {
        setInteractionMode(InteractionMode::Inspect);
    });
    connect(m_intervalCompareModeButton, &QToolButton::clicked, this, [this]()
    {
        setInteractionMode(InteractionMode::IntervalCompare);
    });
    connect(m_clearComparisonButton, &QToolButton::clicked, this, &PlotViewWidget::clearComparisons);
    connect(m_liveToggle, &QCheckBox::clicked, this, &PlotViewWidget::liveModeRequested);

    m_readout = new PlotReadoutWidget(this);
    updateYRangeModeControls();
    updateYRangePresentation();
    updateInteractionModeControls();
}

void PlotViewWidget::setLiveControlVisible(const bool visible)
{
    m_liveToggle->setVisible(visible);
    updateLineProfileControlGeometry();
    update();
}

void PlotViewWidget::setLiveControlState(const bool live, const bool available)
{
    const QSignalBlocker blocker(m_liveToggle);
    m_liveToggle->setChecked(live);
    m_liveToggle->setEnabled(available);
}

void PlotViewWidget::setAnalysisDataset(const AnalysisDataset& analysisData)
{
    const bool preserveHistogramSelections = sameHistogramDomain(m_sourceData, analysisData);
    const std::optional<double> previousPinnedInspectX = m_pinnedInspectX;
    const QVector<XRangeSelection> previousRanges = m_rangeSelections;
    m_sourceData = analysisData;
    m_yAxisRangeHovered = false;
    m_xAxisHistogramHovered = false;
    if (!m_hasAnalysisRequest)
    {
        m_analysisRequest.mode = analysisData.mode;
        m_analysisRequest.region = analysisData.region;
    }
    rebuildDisplayedData();
    clearDomainInteraction();
    if (preserveHistogramSelections)
    {
        m_pinnedInspectX = previousPinnedInspectX;
        m_rangeSelections = previousRanges;
    }
    m_projectionAxis = Qt::Horizontal;
    m_projectionAxisXButton->setChecked(true);
    m_projectionAxisYButton->setChecked(false);
    refreshDomainPresentation();
}

AnalysisDataset PlotViewWidget::analysisData() const
{
    return m_sourceData;
}

void PlotViewWidget::refreshAnalysisDataset(const AnalysisDataset& analysisData)
{
    // A Live recalculation after a display-unit change returns the same domain
    // expressed in the new display unit. Accept either the native-unit dataset
    // or the already-displayed one without discarding the user's zoom and Y range.
    const bool sameSourceDomain = sameAnalysisDomain(m_sourceData, analysisData);
    const bool sameDisplayDomain = !sameSourceDomain && sameAnalysisDomain(m_data, analysisData);
    if (!sameSourceDomain && !sameDisplayDomain)
    {
        m_viewRangeActive = false;
        m_manualYRangeActive = false;
        setAnalysisDataset(analysisData);
        return;
    }
    m_sourceData = analysisData;
    rebuildDisplayedData();
    refreshAxisRange();
    updateLineProfileControls();
    updateHistogramBinPopupControls();
    updateYRangePresentation();
    updateLineProfileControlGeometry();
    if (!m_rangeDragActive && !m_xPanActive)
    {
        updateHover(m_hoverPosition);
    }
    updateReadout();
    update();
}

void PlotViewWidget::setAnalysisResultId(const QUuid& resultId)
{
    m_analysisResultId = resultId;
}

QUuid PlotViewWidget::analysisResultId() const
{
    return m_analysisResultId;
}

void PlotViewWidget::setLengthDisplayUnit(const GraphicsLengthDisplayUnit unit)
{
    if (m_lengthDisplayUnit == unit)
    {
        return;
    }

    const std::optional<GraphicsLengthUnit> previousXUnit = m_data.xUnit;
    const std::optional<GraphicsLengthUnit> previousYUnit = m_data.yUnit;
    m_lengthDisplayUnit = unit;
    rebuildDisplayedData();
    // The manual Y range and the zoom are kept in the new unit; selections are cleared.
    const auto convert = [](double& value,
                            const std::optional<GraphicsLengthUnit>& from,
                            const std::optional<GraphicsLengthUnit>& to)
    {
        if (from.has_value() && to.has_value() && from != to)
        {
            value = convertGraphicsLength(value, *from, *to);
        }
    };
    if (m_manualYRangeActive)
    {
        convert(m_manualYRange.minY, previousYUnit, m_data.yUnit);
        convert(m_manualYRange.maxY, previousYUnit, m_data.yUnit);
    }
    if (m_viewRangeActive)
    {
        convert(m_viewRange.minX, previousXUnit, m_data.xUnit);
        convert(m_viewRange.maxX, previousXUnit, m_data.xUnit);
        convert(m_viewRange.minY, previousYUnit, m_data.yUnit);
        convert(m_viewRange.maxY, previousYUnit, m_data.yUnit);
    }
    clearDomainInteraction();
    refreshDomainPresentation();
}

void PlotViewWidget::clearDomainInteraction()
{
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_pinnedInspectX.reset();
    m_rangeSelections.clear();
    m_projectionXSelections = {};
    m_projectionYSelections = {};
    m_hoveredRangeIndex = -1;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    m_readout->clearReadout();
}

void PlotViewWidget::refreshDomainPresentation()
{
    refreshAxisRange();
    updateYRangePresentation();
    updateHistogramBinPopupControls();
    updateLineProfileControls();
    updateLineProfileControlGeometry();
    updateInteractionModeControls();
    update();
}

void PlotViewWidget::rebuildDisplayedData()
{
    // Every summary cache is keyed by this revision.
    ++m_dataRevision;
    // A mutable series iteration detaches the shared vector, even without a write.
    m_data = m_sourceData;

    if (m_sourceData.xUnit.has_value())
    {
        const GraphicsLengthUnit sourceUnit = *m_sourceData.xUnit;
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit, sourceUnit);
        if (targetUnit != sourceUnit)
        {
            for (AnalysisSeries& series : m_data.series)
            {
                for (double& value : series.x)
                {
                    value = convertGraphicsLength(value, sourceUnit, targetUnit);
                }
                for (double& edge : series.binEdges)
                {
                    edge = convertGraphicsLength(edge, sourceUnit, targetUnit);
                }
            }
            if (m_sourceData.hasXRange)
            {
                m_data.minX = convertGraphicsLength(m_sourceData.minX, sourceUnit, targetUnit);
                m_data.maxX = convertGraphicsLength(m_sourceData.maxX, sourceUnit, targetUnit);
            }
        }
        const std::string oldSymbol = graphicsLengthUnitSymbol(sourceUnit);
        const std::string newSymbol = graphicsLengthUnitSymbol(targetUnit);
        if (oldSymbol != newSymbol)
        {
            const auto updateFieldSymbol = [&](MeasurementFieldDescriptor& field)
            {
                if (field.unitSymbol == oldSymbol) field.unitSymbol = newSymbol;
            };
            updateFieldSymbol(m_data.xField);
            updateFieldSymbol(m_data.projectionYField);
            for (AnalysisStatistics& statistic : m_data.statistics)
                updateFieldSymbol(statistic.field);
            // The series of a Histogram describe the measured field, which is its X axis.
            if (m_data.mode == AnalysisMode::Histogram)
            {
                for (AnalysisSeries& series : m_data.series) updateFieldSymbol(series.field);
            }
        }
        m_data.xUnit = targetUnit;
    }

    if (m_sourceData.yUnit.has_value())
    {
        const GraphicsLengthUnit sourceUnit = *m_sourceData.yUnit;
        const GraphicsLengthUnit targetUnit = resolveGraphicsLengthUnit(
            m_lengthDisplayUnit, sourceUnit);
        if (targetUnit != sourceUnit)
        {
            for (AnalysisSeries& series : m_data.series)
            {
                for (double& value : series.y)
                {
                    value = convertGraphicsLength(value, sourceUnit, targetUnit);
                }
            }
        }
        const std::string oldSymbol = graphicsLengthUnitSymbol(sourceUnit);
        const std::string newSymbol = graphicsLengthUnitSymbol(targetUnit);
        if (oldSymbol != newSymbol)
        {
            if (m_data.yField.unitSymbol == oldSymbol) m_data.yField.unitSymbol = newSymbol;
            for (AnalysisSeries& series : m_data.series)
            {
                if (series.field.unitSymbol == oldSymbol) series.field.unitSymbol = newSymbol;
            }
            for (AnalysisStatistics& statistic : m_data.statistics)
            {
                if (statistic.field.unitSymbol == oldSymbol) statistic.field.unitSymbol = newSymbol;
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
    m_readout->clearReadout();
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

namespace analysisBand {
inline constexpr qreal kRowHeight = 30.0;
inline constexpr qreal kLegendLineHeight = 18.0;
inline constexpr qreal kRowLeftInset = 9.0;
inline constexpr qreal kSeparatorGap = 9.0;
inline constexpr qreal kRowProjectionGap = 26.0;
// Line Profile coordinate group layout inside its band container.
inline constexpr int kCoordinateLabelWidth = 24;
inline constexpr int kCoordinateEditorGap = 4;
inline constexpr int kCoordinateGroupGap = 10;
} // namespace analysisBand

namespace {
constexpr qreal kLegendTextOffset = 16.0;
constexpr qreal kLegendItemGap = 22.0;
}

PlotViewWidget::LayoutMetrics PlotViewWidget::layoutMetrics() const
{
    const QFontMetricsF metrics(font());
    const qreal bottomAxisHeight = metrics.height() + 8.0;
    const AxisRange range = axisRange();
    const QString minXText = formatAxisValue(range.minX, range.maxX - range.minX);
    const QString maxXText = formatAxisValue(range.maxX, range.maxX - range.minX);
    const qreal yValueWidth = yAxisValueWidth();
    const QFont axisTitleFont = axisLabelFont();
    const QFontMetricsF axisTitleMetrics(axisTitleFont);
    const qreal yTitleWidth = std::ceil(axisTitleMetrics.height());
    // Balance the title's outer breathing room with the adjacent numeric column.
    const qreal yTitleInset = std::max(kYAxisTitleInset, yTitleWidth);
    const qreal yValueLeft = yTitleInset + yTitleWidth + kYAxisColumnGap;
    const qreal left = std::ceil(yValueLeft + yValueWidth + kYAxisColumnGap);
    const qreal right = 26.0;
    constexpr qreal kActionButtonSize = 20.0;
    constexpr qreal kActionButtonGap = 2.0;
    constexpr qreal kPlotOverlayInset = 8.0;
    constexpr qreal kOverlayPanelPadding = 5.0;
    constexpr qreal kProjectionToggleGap = 8.0;
    constexpr qreal kComparisonActionGap = 8.0;
    // Always reserve the scale row so exponent transitions do not move the plot.
    const bool hasBand = !m_liveToggle->isHidden();
    LayoutMetrics layout;
    qreal bandHeight = analysisBand::kRowHeight;
    if (hasBand)
    {
        const qreal actionsRight = std::floor(static_cast<qreal>(width()) - right)
            - kPlotOverlayInset - kOverlayPanelPadding;
        const qreal inspectLeft = actionsRight - 6.0 * kActionButtonSize
            - 4.0 * kActionButtonGap - kComparisonActionGap;
        const qreal legendRight = hasProjectionAxisToggle()
            ? inspectLeft - analysisBand::kRowProjectionGap - 2.0 * kActionButtonSize
                - kActionButtonGap - kProjectionToggleGap
            : inspectLeft - kProjectionToggleGap;
        const qreal legendLeft = analysisBand::kRowLeftInset + m_liveToggle->sizeHint().width()
            + 2.0 * analysisBand::kSeparatorGap;
        const qreal available = std::max<qreal>(1.0, legendRight - legendLeft);
        layout.legendLineHeight = std::max(analysisBand::kLegendLineHeight, metrics.height() + 2.0);
        int legendRow = 0;
        qreal lineWidth = 0.0;
        for (const AnalysisSeries* series : activeSeries())
        {
            const qreal itemWidth = kLegendTextOffset + metrics.horizontalAdvance(series->name);
            if (lineWidth > 0.0 && lineWidth + itemWidth > available)
            {
                ++legendRow;
                lineWidth = 0.0;
            }
            layout.legendRowForItem.push_back(legendRow);
            lineWidth += itemWidth + kLegendItemGap;
        }
        if (legendRow > 0)
            bandHeight = (legendRow + 1) * layout.legendLineHeight + 6.0;
    }
    const qreal top = std::ceil(metrics.height()) + 4.0
        + (hasBand ? bandHeight : 0.0);
    // Line Profile coordinate editors live in the toolbar band (see
    // updateLineProfileControlGeometry), so the canvas keeps the bottom row.
    const qreal bottom = bottomAxisHeight + 8.0;

    layout.plotRect = QRectF(left,
                             top,
                             std::max<qreal>(1.0, width() - left - right),
                             std::max<qreal>(1.0, height() - top - bottom));
    layout.titleRect = QRectF();
    // Keep the action set at one right anchor for every plot mode. Projection's
    // X/Y selector is a left-hand extension of that same overlay, so the
    // Readout can use one right-alignment rule for Histogram, Projection, and
    // Line Profile.
    const qreal actionsRight = std::floor(layout.plotRect.right()) - kPlotOverlayInset
        - kOverlayPanelPadding;
    layout.analysisBandHeight = hasBand ? bandHeight : 0.0;
    const qreal actionY = hasBand
        ? (bandHeight - kActionButtonSize) / 2.0
        : layout.plotRect.top() + kPlotOverlayInset;
    layout.fitRect = QRectF(actionsRight - kActionButtonSize,
                            actionY,
                            kActionButtonSize,
                            kActionButtonSize);
    layout.zoomOutRect = layout.fitRect.translated(-(kActionButtonSize + kActionButtonGap), 0.0);
    layout.zoomInRect = layout.zoomOutRect.translated(-(kActionButtonSize + kActionButtonGap), 0.0);

    // Keep the mode/clear actions in the same compact action group as zoom.
    // The larger gap separates comparison state from view navigation.
    layout.clearComparisonRect = QRectF(
        layout.zoomInRect.left() - kComparisonActionGap - kActionButtonSize,
        actionY,
        kActionButtonSize,
        kActionButtonSize);
    layout.intervalCompareModeRect = layout.clearComparisonRect.translated(
        -(kActionButtonSize + kActionButtonGap), 0.0);
    layout.inspectModeRect = layout.intervalCompareModeRect.translated(
        -(kActionButtonSize + kActionButtonGap), 0.0);
    const qreal liveLeft = layout.inspectModeRect.left() - kOverlayPanelPadding;
    const qreal actionLeft = hasProjectionAxisToggle()
        ? (hasBand ? layout.inspectModeRect.left() - analysisBand::kRowProjectionGap
                   - 2.0 * 20.0 - 2.0 - kOverlayPanelPadding
                   : liveLeft - kProjectionToggleGap - 2.0 * 20.0 - 2.0)
        : liveLeft;
    layout.actionGroupRect = QRectF(actionLeft,
                                    actionY - 3.0,
                                    layout.fitRect.right() - actionLeft + 5.0,
                                    26.0);
    if (!m_liveToggle->isHidden())
        layout.liveToggleRect = QRectF(analysisBand::kRowLeftInset,
                     (bandHeight - 24.0) / 2.0 - 1.0,
                     m_liveToggle->sizeHint().width(),
                     24.0);
    if (hasProjectionAxisToggle())
    {
        const qreal toggleRight = hasBand
            ? layout.inspectModeRect.left() - analysisBand::kRowProjectionGap
            : layout.inspectModeRect.left() - kProjectionToggleGap;
        layout.projectionYRect = QRectF(toggleRight - 20.0, actionY, 20.0, 20.0);
        layout.projectionXRect = QRectF(layout.projectionYRect.left() - 22.0, actionY, 20.0, 20.0);
    }

    const qreal minWidth = metrics.horizontalAdvance(minXText) + 12.0;
    const qreal maxWidth = metrics.horizontalAdvance(maxXText) + 12.0;
    const qreal axisY = layout.plotRect.bottom() + 5.0;
    layout.minXRect = QRectF(layout.plotRect.left(),
                             axisY,
                             minWidth,
                             metrics.height());
    layout.maxXRect = QRectF(layout.plotRect.right() - maxWidth,
                             axisY,
                             maxWidth,
                             metrics.height());
    layout.xLabelRect = QRectF(layout.minXRect.right() + 8.0,
                               axisY,
                               std::max<qreal>(1.0, layout.maxXRect.left() - layout.minXRect.right() - 16.0),
                               metrics.height());
    layout.maxYRect = QRectF(layout.plotRect.left() - yValueWidth - kYAxisColumnGap,
                             layout.plotRect.top(),
                             yValueWidth,
                             metrics.height());
    layout.minYRect = QRectF(layout.plotRect.left() - yValueWidth - kYAxisColumnGap,
                             layout.plotRect.bottom() - metrics.height(),
                             yValueWidth,
                             metrics.height());
    layout.yScaleRect = QRectF(layout.plotRect.left(),
                               layout.plotRect.top() - kYAxisScaleGap - metrics.height(),
                               layout.plotRect.width(), metrics.height());
    for (int i = 0; i <= kGridLineCount + 1; ++i)
    {
        const qreal fraction = qreal(i) / qreal(kGridLineCount + 1);
        const qreal y = layout.plotRect.bottom() - fraction * layout.plotRect.height();
        const qreal topY = i == 0 ? y - metrics.height()
            : i == kGridLineCount + 1 ? y : y - metrics.height() / 2.0;
        layout.yTickRects.append(QRectF(layout.maxYRect.left(), topY, yValueWidth, metrics.height()));
    }
    const qreal yAxisTitleExtent = std::max<qreal>(
        axisTitleMetrics.height(), axisTitleMetrics.horizontalAdvance(yAxisLabel()));
    layout.yAxisLabelRect = QRectF(
        layout.maxYRect.left() - kYAxisColumnGap - yTitleWidth,
        layout.plotRect.center().y() - yAxisTitleExtent / 2.0 - 8.0,
        yTitleWidth,
        yAxisTitleExtent + 16.0);
    // Keep the legend panel close to the plot edge while retaining enough room
    // for the series labels before the action group begins.
    const qreal legendLeft = hasBand
        ? layout.liveToggleRect.right() + 2.0 * analysisBand::kSeparatorGap
        : layout.plotRect.left() + 12.0;
    const qreal legendRight = hasProjectionAxisToggle()
        ? layout.projectionXRect.left() - 8.0
        : layout.inspectModeRect.left() - 8.0;
    layout.legendRect = QRectF(legendLeft,
                               layout.zoomInRect.top(),
                               std::max<qreal>(1.0, legendRight - legendLeft),
                               layout.zoomInRect.height());
    // Give the legend its own row when the action overlay consumes a narrow pane.
    if (!hasBand && layout.legendRect.width() < 100.0)
    {
        for (QRectF* action : {&layout.actionGroupRect, &layout.fitRect, &layout.zoomOutRect,
                              &layout.zoomInRect, &layout.clearComparisonRect,
                              &layout.intervalCompareModeRect, &layout.inspectModeRect,
                              &layout.liveToggleRect, &layout.projectionXRect, &layout.projectionYRect})
            action->translate(0, 28.0);
        layout.legendRect.setWidth(std::max<qreal>(1.0, layout.plotRect.right() - legendLeft - 12.0));
    }
    return layout;
}

PlotViewWidget::AxisRange PlotViewWidget::axisRange() const
{
    // refreshAxisRange() keeps the cache current, so reading the range changes no state.
    Q_ASSERT(m_cachedAxisRevision == m_dataRevision && m_cachedAxisRole == activeSeriesRole());
    AxisRange range = m_viewRangeActive ? m_viewRange : m_cachedAxisRange;
    if (!m_viewRangeActive && m_manualYRangeActive && range.valid)
    {
        range.minY = m_manualYRange.minY;
        range.maxY = m_manualYRange.maxY;
    }
    return range;
}

PlotViewWidget::AxisRange PlotViewWidget::dataAxisRange() const
{
    AxisRange range;
    range.minX = std::numeric_limits<double>::max();
    range.maxX = std::numeric_limits<double>::lowest();
    range.minY = std::numeric_limits<double>::max();
    range.maxY = std::numeric_limits<double>::lowest();

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    for (const AnalysisSeries* series : seriesList)
    {
        const int count = seriesValueCount(*series);
        for (int i = 0; i < count; ++i)
        {
            const double ordinate = seriesOrdinate(*series, i);
            if (!std::isfinite(series->x[i]))
            {
                continue;
            }
            range.minX = std::min(range.minX, series->x[i]);
            range.maxX = std::max(range.maxX, series->x[i]);
            if (std::isfinite(ordinate))
            {
                range.minY = std::min(range.minY, ordinate);
                range.maxY = std::max(range.maxY, ordinate);
            }
        }
    }

    if (range.minX == std::numeric_limits<double>::max())
    {
        return {};
    }
    if (range.minY == std::numeric_limits<double>::max())
    {
        range.minY = 0.0;
        range.maxY = 1.0;
    }
    if (m_data.hasXRange)
    {
        range.minX = m_data.minX;
        range.maxX = m_data.maxX;
    }
    if (m_data.mode == AnalysisMode::Histogram)
    {
        // Histogram bars are counts above an explicit zero baseline. Keeping
        // zero in the visible range makes all-zero and sparse data observable.
        range.minY = std::min(0.0, range.minY);
        range.maxY = std::max(0.0, range.maxY);
    }
    if (!(range.maxX > range.minX))
    {
        range.maxX = range.minX + 1.0;
    }
    if (!(range.maxY > range.minY))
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
    return range;
}

void PlotViewWidget::refreshAxisRange()
{
    const AnalysisSeriesRole activeRole = activeSeriesRole();
    const AxisRange range = dataAxisRange();
    if (range.valid)
    {
        m_cachedAxisRange = range;
    }
    else
    {
        // An empty histogram keeps the user's zoom and manual Y range for the same fields.
        const bool preserveUserRange = m_data.mode == AnalysisMode::Histogram
            && m_data.series.isEmpty()
            && ((m_viewRangeActive && m_viewRange.valid)
                || (m_manualYRangeActive && m_cachedAxisRange.valid
                    && m_cachedAxisRole == activeRole));
        if (!preserveUserRange)
        {
            m_cachedAxisRange = {};
            m_viewRangeActive = false;
        }
    }
    m_cachedAxisRole = activeRole;
    m_cachedAxisRevision = m_dataRevision;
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

double PlotViewWidget::snapHistogramX(const double x) const
{
    if (m_data.mode != AnalysisMode::Histogram)
    {
        return x;
    }

    double nearest = x;
    double nearestDistance = std::numeric_limits<double>::max();
    for (const AnalysisSeries* series : activeSeries())
    {
        if (!PlotSeriesSummary::hasExactBinEdges(*series))
        {
            continue;
        }
        for (const double edge : series->binEdges)
        {
            if (!std::isfinite(edge))
            {
                continue;
            }
            const double distance = std::abs(edge - x);
            if (distance < nearestDistance)
            {
                nearestDistance = distance;
                nearest = edge;
            }
        }
    }
    return nearest;
}

double PlotViewWidget::plotToY(const double plotY, const QRectF& plot, const AxisRange& range) const
{
    const qreal verticalInset = std::min(kPlotVerticalStrokeInset, plot.height() / 4.0);
    const qreal dataTop = plot.top() + verticalInset;
    const qreal dataBottom = plot.bottom() - verticalInset;
    const qreal boundedPlotY = std::clamp(static_cast<qreal>(plotY), dataTop, dataBottom);
    return range.minY + (dataBottom - boundedPlotY) / (dataBottom - dataTop) * (range.maxY - range.minY);
}

QString PlotViewWidget::formatAxisValue(const double value, const double span) const
{
    return formatAdaptiveValue(value, decimalsForSpan(span));
}

QString PlotViewWidget::formatXReadout(const double value) const
{
    const AxisRange range = axisRange();
    return formatAxisReadout(value, range.minX, range.maxX, m_data.xUnit);
}

QString PlotViewWidget::formatYReadout(const double value) const
{
    const AxisRange range = axisRange();
    return formatAxisReadout(value, range.minY, range.maxY, m_data.yUnit);
}

QString PlotViewWidget::formatXDifference(const double difference) const
{
    const AxisRange range = axisRange();
    return formatXReadout(withoutAxisRounding(difference, range.minX, range.maxX));
}

QString PlotViewWidget::formatYDifference(const double difference) const
{
    const AxisRange range = axisRange();
    return formatYReadout(withoutAxisRounding(difference, range.minY, range.maxY));
}

QString PlotViewWidget::formatSourceCodeValue(const double value) const
{
    if (!std::isfinite(value))
    {
        return tr("n/a");
    }

    const double rounded = std::round(value);
    const double tolerance = 1.0e-9 * std::max(1.0, std::abs(value));
    if (std::abs(value - rounded) <= tolerance
        && rounded >= static_cast<double>((std::numeric_limits<qlonglong>::min)())
        && rounded <= static_cast<double>((std::numeric_limits<qlonglong>::max)()))
    {
        return QString::number(static_cast<qlonglong>(rounded));
    }

    return formatXReadout(value);
}

QString PlotViewWidget::formatCountValue(const double value) const
{
    if (!std::isfinite(value))
    {
        return tr("n/a");
    }

    const double rounded = std::round(value);
    const double tolerance = 1.0e-9 * std::max(1.0, std::abs(value));
    if (std::abs(value - rounded) <= tolerance
        && rounded >= static_cast<double>((std::numeric_limits<qlonglong>::min)())
        && rounded <= static_cast<double>((std::numeric_limits<qlonglong>::max)()))
    {
        return QString::number(static_cast<qlonglong>(rounded));
    }

    return QString::number(value, 'g', 8);
}

qreal PlotViewWidget::yAxisValueWidth() const
{
    const QFontMetricsF metrics(font());
    qreal digitWidth = 0.0;
    for (QChar digit : QStringLiteral("0123456789"))
        digitWidth = std::max(digitWidth, metrics.horizontalAdvance(digit));
    const qreal ordinaryWidth = kYAxisTickPrecision * digitWidth
        + metrics.horizontalAdvance(QStringLiteral("-."));
    const qreal scientificWidth = 4.0 * digitWidth
        + metrics.horizontalAdvance(QStringLiteral("--e"));
    return std::max(ordinaryWidth, scientificWidth) + 4.0;
}

QString PlotViewWidget::formatYAxisTick(double value, int exponent, double offset) const
{
    const double scaled = (value - offset) / std::pow(10.0, exponent);
    if (scaled == 0.0) return QStringLiteral("0");
    const QFontMetricsF metrics(font());
    const qreal available = yAxisValueWidth() - 4.0;
    for (int precision = kYAxisTickPrecision; precision >= 2; --precision)
    {
        const QString label = QString::number(scaled, 'g', precision);
        if (metrics.horizontalAdvance(label) <= available) return label;
    }
    return QString::number(scaled, 'e', 0);
}

PlotViewWidget::YAxisTicks PlotViewWidget::yAxisTicks(const AxisRange& range) const
{
    const double magnitude = std::max(std::abs(range.minY), std::abs(range.maxY));
    const double span = range.maxY - range.minY;
    const auto build = [&](const double offset)
    {
        YAxisTicks ticks;
        ticks.offset = offset;
        const double scaleMagnitude = ticks.offset != 0.0 ? span : magnitude;
        if (scaleMagnitude > 0.0 && std::isfinite(scaleMagnitude))
        {
            const int exponent = std::clamp(int(std::floor(std::log10(scaleMagnitude))), -308, 308);
            if (exponent >= 4 || exponent <= -3) ticks.exponent = exponent;
        }
        if (ticks.exponent != 0)
        {
            const QString superscripts = QString::fromUtf8("⁰¹²³⁴⁵⁶⁷⁸⁹");
            QString power;
            for (QChar c : QString::number(ticks.exponent))
                power += c == QLatin1Char('-') ? QChar(0x207b) : superscripts.at(c.digitValue());
            ticks.scaleLabel = QString::fromUtf8("×10") + power;
        }
        if (ticks.offset != 0.0)
        {
            if (!ticks.scaleLabel.isEmpty()) ticks.scaleLabel += QLatin1Char(' ');
            ticks.scaleLabel += (ticks.offset < 0.0 ? QStringLiteral("- ") : QStringLiteral("+ "))
                + QString::number(std::abs(ticks.offset), 'g', 17);
        }
        for (int i = 0; i <= kGridLineCount + 1; ++i)
        {
            const double fraction = double(i) / double(kGridLineCount + 1);
            const double value = i == 0 ? range.minY : i == kGridLineCount + 1 ? range.maxY
                : (1.0 - fraction) * range.minY + fraction * range.maxY;
            ticks.values.append(value);
            ticks.labels.append(formatYAxisTick(value, ticks.exponent, ticks.offset));
        }
        return ticks;
    };
    const auto labelsAreDistinct = [](const QStringList& labels)
    {
        for (int i = 0; i < labels.size(); ++i)
            for (int j = i + 1; j < labels.size(); ++j)
                if (labels.at(i) == labels.at(j)) return false;
        return true;
    };

    // A shared additive offset preserves distinct ticks when a small interval lies
    // on a large baseline, as with a tightly bounded physical measurement.
    const bool narrow = std::isfinite(span) && span > 0.0 && magnitude > 0.0
        && span < magnitude * 1e-4;
    YAxisTicks ticks = build(narrow ? range.minY : 0.0);
    if (labelsAreDistinct(ticks.labels) || ticks.offset == range.minY)
    {
        return ticks;
    }
    const YAxisTicks offsetTicks = build(range.minY);
    return labelsAreDistinct(offsetTicks.labels) ? offsetTicks : ticks;
}

QString PlotViewWidget::formatYValue(const double value) const
{
    return m_data.mode == AnalysisMode::Histogram
        ? formatCountValue(value)
        : formatYReadout(value);
}

QString PlotViewWidget::xAxisLabel() const
{
    if (hasProjectionAxisToggle())
    {
        const MeasurementFieldDescriptor& field = m_projectionAxis == Qt::Horizontal
            ? m_data.xField
            : m_data.projectionYField;
        const QString fallback = m_projectionAxis == Qt::Horizontal
            ? (m_data.xUnit.has_value() ? tr("Coordinate X") : tr("Pixel X"))
            : (m_data.xUnit.has_value() ? tr("Coordinate Y") : tr("Pixel Y"));
        return measurementFieldLabel(field, fallback, m_data.xUnit);
    }

    return measurementFieldLabel(
        m_data.xField,
        m_data.xLabel.isEmpty() ? QStringLiteral("X") : m_data.xLabel,
        m_data.xUnit);
}

QString PlotViewWidget::yAxisLabel() const
{
    return measurementFieldLabel(m_data.yField, m_data.yLabel, m_data.yUnit);
}

QString PlotViewWidget::compactXAxisValueLabel() const
{
    QString unit;
    if (m_data.xUnit.has_value())
    {
        unit = QString::fromUtf8(graphicsLengthUnitSymbol(*m_data.xUnit));
    }
    else
    {
        const MeasurementFieldDescriptor& field = hasProjectionAxisToggle()
                && m_projectionAxis == Qt::Vertical
            ? m_data.projectionYField
            : m_data.xField;
        unit = QString::fromStdString(field.unitSymbol);
    }
    return unit.isEmpty() ? QStringLiteral("X") : QStringLiteral("X (%1)").arg(unit);
}

QString PlotViewWidget::compactYAxisValueLabel(const AnalysisSeries& series,
                                               const bool mean,
                                               const bool includeSeries) const
{
    if (m_data.mode == AnalysisMode::Histogram)
    {
        if (mean)
        {
            return tr("Mean bin count");
        }
        return QStringLiteral("Y (%1)").arg(yAxisLabel());
    }

    QString unit;
    if (m_data.yUnit.has_value())
    {
        unit = QString::fromUtf8(graphicsLengthUnitSymbol(*m_data.yUnit));
    }
    else if (series.field.isValid() && !series.field.unitSymbol.empty())
    {
        unit = QString::fromStdString(series.field.unitSymbol);
    }
    else
    {
        unit = QString::fromStdString(m_data.yField.unitSymbol);
    }

    QString label = QStringLiteral("Y");
    if (mean)
    {
        label.append(QStringLiteral(" (Mean)"));
    }
    if (!unit.isEmpty())
    {
        label.append(QStringLiteral(" (%1)").arg(unit));
    }

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (includeSeries && seriesList.size() > 1)
    {
        const QString identity = !series.name.isEmpty()
            ? series.name
            : (series.field.isValid()
                   ? QString::fromStdString(series.field.displayName)
                   : QString());
        if (!identity.isEmpty())
        {
            label.append(QStringLiteral(" [%1]").arg(identity));
        }
    }
    return label;
}

QVector<QRectF> PlotViewWidget::dataAnnotationCandidates(const QPointF& anchor,
                                                         const qreal width,
                                                         const qreal height,
                                                         const QRectF& plot) const
{
    const qreal minLeft = plot.left() + 5.0;
    const qreal maxLeft = plot.right() - width - 5.0;
    const qreal minTop = plot.top() + 5.0;
    const qreal maxTop = plot.bottom() - height - 5.0;
    const auto clampedRect = [&](const qreal left, const qreal top)
    {
        return QRectF(std::clamp(left, minLeft, maxLeft),
                      std::clamp(top, minTop, maxTop),
                      width,
                      height);
    };
    const qreal upper = anchor.y() - height - 8.0;
    const qreal lower = anchor.y() + 8.0;
    const qreal right = anchor.x() + 8.0;
    const qreal left = anchor.x() - width - 8.0;
    if (m_data.mode == AnalysisMode::ProjectionProfile)
    {
        const qreal centered = anchor.x() - width * 0.5;
        return {clampedRect(centered, upper),
                clampedRect(centered, lower),
                clampedRect(left, upper),
                clampedRect(right, upper)};
    }
    return {clampedRect(right, upper),
            clampedRect(right, lower),
            clampedRect(left, upper),
            clampedRect(left, lower)};
}

QString PlotViewWidget::formatXRangeAnnotation(const XRangeSelection& selection,
                                               const bool exactHistogramBins,
                                               const bool discreteSource) const
{
    const auto formatXValue = [this, discreteSource](const double value)
    {
        return discreteSource ? formatSourceCodeValue(value) : formatXReadout(value);
    };
    const QString lessThanOrEqual = QString(QChar(0x2264));
    const QString upperBoundary = exactHistogramBins
        ? QStringLiteral("<")
        : lessThanOrEqual;
    return QStringLiteral("%1: %2 %3 x %4 %5")
        .arg(compactXAxisValueLabel())
        .arg(formatXValue(selection.minX))
        .arg(lessThanOrEqual)
        .arg(upperBoundary)
        .arg(formatXValue(selection.maxX));
}

bool PlotViewWidget::isYRangeClipped(const AxisRange& range) const
{
    if (!range.valid)
    {
        return false;
    }

    const AnalysisSeriesRole role = activeSeriesRole();
    if (m_yClipCache.valid
        && m_yClipCache.revision == m_dataRevision
        && m_yClipCache.role == role
        && m_yClipCache.range.minX == range.minX
        && m_yClipCache.range.maxX == range.maxX
        && m_yClipCache.range.minY == range.minY
        && m_yClipCache.range.maxY == range.maxY)
    {
        return m_yClipCache.clipped;
    }

    bool clipped = false;
    for (const AnalysisSeries* series : activeSeries())
    {
        const int count = seriesValueCount(*series);
        for (int index = 0; index < count && !clipped; ++index)
        {
            const double xValue = series->x[index];
            const double value = seriesOrdinate(*series, index);
            clipped = std::isfinite(xValue) && std::isfinite(value)
                && xValue >= range.minX && xValue <= range.maxX
                && (value < range.minY || value > range.maxY);
        }
        if (clipped)
        {
            break;
        }
    }
    m_yClipCache = {m_dataRevision, role, range, true, clipped};
    return clipped;
}

AnalysisSeriesRole PlotViewWidget::activeSeriesRole() const noexcept
{
    if (!hasProjectionAxisToggle())
    {
        return AnalysisSeriesRole::Default;
    }
    return m_projectionAxis == Qt::Horizontal
        ? AnalysisSeriesRole::ProjectionX
        : AnalysisSeriesRole::ProjectionY;
}

QVector<std::optional<double>> PlotViewWidget::activeSeriesMeans() const
{
    const AnalysisSeriesRole role = activeSeriesRole();
    if (!m_seriesMeanCache.valid
        || m_seriesMeanCache.revision != m_dataRevision
        || m_seriesMeanCache.role != role)
    {
        QVector<std::optional<double>> means;
        for (const AnalysisSeries* series : activeSeries())
        {
            means.push_back(PlotSeriesSummary::finiteMean(series->y));
        }
        m_seriesMeanCache = {m_dataRevision, role, true, std::move(means)};
    }
    return m_seriesMeanCache.means;
}

QVector<PlotSeriesSummary::RangeSummary> PlotViewWidget::activeRangeSummaries(
    const double minX,
    const double maxX) const
{
    // Two A/B selections, a live drag, and the whole-series total are the
    // intervals one paint or readout update asks for.
    constexpr int kRangeSummarySlots = 4;
    const AnalysisSeriesRole role = activeSeriesRole();
    for (const RangeSummaryCacheEntry& entry : m_rangeSummaryCache)
    {
        if (entry.revision == m_dataRevision && entry.role == role
            && entry.minX == minX && entry.maxX == maxX)
        {
            return entry.summaries; // implicitly shared, not copied
        }
    }

    RangeSummaryCacheEntry entry{m_dataRevision, role, minX, maxX, {}};
    for (const AnalysisSeries* series : activeSeries())
    {
        entry.summaries.push_back(PlotSeriesSummary::summarizeRange(*series, minX, maxX));
    }
    const QVector<PlotSeriesSummary::RangeSummary> summaries = entry.summaries;
    if (m_rangeSummaryCache.size() < kRangeSummarySlots)
    {
        m_rangeSummaryCache.push_back(std::move(entry));
    }
    else
    {
        m_rangeSummaryCache[m_nextRangeSummarySlot] = std::move(entry);
        m_nextRangeSummarySlot = (m_nextRangeSummarySlot + 1) % kRangeSummarySlots;
    }
    return summaries;
}

bool PlotViewWidget::hasProjectionAxisToggle() const noexcept
{
    return m_data.mode == AnalysisMode::ProjectionProfile;
}

void PlotViewWidget::setProjectionAxis(const Qt::Orientation axis)
{
    if (!hasProjectionAxisToggle() || axis == m_projectionAxis)
    {
        return;
    }

    ProjectionSelectionState& current = m_projectionAxis == Qt::Horizontal
        ? m_projectionXSelections
        : m_projectionYSelections;
    current.pinnedInspectX = m_pinnedInspectX;
    current.ranges = m_rangeSelections;

    m_projectionAxis = axis;
    m_projectionAxisXButton->setChecked(axis == Qt::Horizontal);
    m_projectionAxisYButton->setChecked(axis == Qt::Vertical);
    const ProjectionSelectionState& next = m_projectionAxis == Qt::Horizontal
        ? m_projectionXSelections
        : m_projectionYSelections;
    m_pinnedInspectX = next.pinnedInspectX;
    m_rangeSelections = next.ranges;
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_hoveredRangeIndex = -1;
    m_viewRangeActive = false;
    refreshAxisRange();
    updateInteractionModeControls();
    updateReadout(); // Restored completed intervals already have a comparison, without any new hover.
    update();
}

bool PlotViewWidget::hasLineProfileControls() const noexcept
{
    return m_data.mode == AnalysisMode::LineProfile && !m_data.region.line.isNull();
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
    m_hoveredRangeIndex = -1;
    m_hoverIndex = -1;
    m_hoverX.reset();
    updateInteractionModeControls();
    updateReadout();
    update();
}

void PlotViewWidget::updateInteractionModeControls()
{
    const bool intervalCompare = m_interactionMode == InteractionMode::IntervalCompare;
    m_inspectModeButton->setChecked(!intervalCompare);
    m_intervalCompareModeButton->setChecked(intervalCompare);
    m_clearComparisonButton->setVisible(true);
    m_clearComparisonButton->setEnabled(m_pinnedInspectX.has_value()
                                       || !m_rangeSelections.isEmpty());
    setCursor(intervalCompare ? Qt::IBeamCursor : Qt::CrossCursor);
}

void PlotViewWidget::clearComparisons()
{
    m_pinnedInspectX.reset();
    m_rangeSelections.clear();
    m_projectionXSelections = {};
    m_projectionYSelections = {};
    m_hoveredRangeIndex = -1;
    m_rangeDragActive = false;
    m_rangeDragMoved = false;
    m_rangeDragStartX.reset();
    m_rangeDragCurrentX.reset();
    m_hoverIndex = -1;
    m_hoverX.reset();
    m_readout->clearReadout();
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

void PlotViewWidget::setAnalysisRequest(const AnalysisRequest& request)
{
    m_analysisRequest = request;
    m_hasAnalysisRequest = true;
    updateHistogramBinPopupControls();
}

bool PlotViewWidget::isXAxisHistogramControlHit(const QPointF& position,
                                                const LayoutMetrics& layout) const
{
    return m_data.mode == AnalysisMode::Histogram && layout.xLabelRect.contains(position);
}

void PlotViewWidget::toggleHistogramBinPopup()
{
    if (m_histogramBinPopup == nullptr)
    {
        return;
    }

    if (m_histogramBinPopup->isVisible())
    {
        m_histogramBinPopup->hide();
        return;
    }

    updateHistogramBinPopupControls();
    m_histogramBinPopup->adjustSize();

    const LayoutMetrics layout = layoutMetrics();
    const QRectF trigger = layout.xLabelRect;
    const QPoint globalAnchor = mapToGlobal(
        QPoint(qRound(trigger.center().x()), qRound(trigger.top() - 8.0)));
    QPoint popupPosition(globalAnchor.x() - m_histogramBinPopup->width() / 2,
                         globalAnchor.y() - m_histogramBinPopup->height());

    QScreen* screen = QGuiApplication::screenAt(globalAnchor);
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen != nullptr)
    {
        const QRect available = screen->availableGeometry();
        if (popupPosition.y() < available.top())
        {
            popupPosition.setY(globalAnchor.y() + 8);
        }

        const int maximumX = std::max(available.left(),
                                      available.right() - m_histogramBinPopup->width() + 1);
        const int maximumY = std::max(available.top(),
                                      available.bottom() - m_histogramBinPopup->height() + 1);
        popupPosition.setX(std::clamp(popupPosition.x(), available.left(), maximumX));
        popupPosition.setY(std::clamp(popupPosition.y(), available.top(), maximumY));
    }

    m_histogramBinPopup->move(popupPosition);
    m_histogramBinPopup->show();
    m_histogramBinPopup->raise();
    m_histogramBinModeComboBox->setFocus();
}

void PlotViewWidget::updateHistogramBinPopupControls()
{
    if (m_histogramBinModeComboBox == nullptr
        || m_histogramBinWidthSpinBox == nullptr
        || m_histogramBinCountSpinBox == nullptr
        || m_histogramBinSummaryLabel == nullptr)
    {
        return;
    }

    m_updatingHistogramBinControls = true;
    const QSignalBlocker modeBlocker(m_histogramBinModeComboBox);
    const QSignalBlocker widthBlocker(m_histogramBinWidthSpinBox);
    const QSignalBlocker countBlocker(m_histogramBinCountSpinBox);

    const HistogramBinMode mode = m_hasAnalysisRequest
        ? m_analysisRequest.histogramBinMode
        : HistogramBinMode::Automatic;
    const int modeIndex = m_histogramBinModeComboBox->findData(static_cast<int>(mode));
    m_histogramBinModeComboBox->setCurrentIndex(modeIndex >= 0 ? modeIndex : 0);

    int binCount = 0;
    double binWidth = 0.0;
    bool discrete = false;
    bool integralSource = false;
    bool observedDomain = false;
    for (const AnalysisSeries* series : activeSeries())
    {
        if (!PlotSeriesSummary::hasExactBinEdges(*series))
        {
            continue;
        }
        const int count = seriesValueCount(*series);
        binCount = count;
        integralSource = series->hasIntegralSourceValues;
        discrete = series->hasDiscreteUnitBins;
        observedDomain = series->hasObservedDomain;
        if (std::isfinite(series->binEdges[0]) && std::isfinite(series->binEdges[1]))
        {
            const double first = series->binEdges[0];
            const double last = series->binEdges[static_cast<std::size_t>(count)];
            binWidth = std::abs(series->binEdges[1] - first);
            // Far from zero one edge difference carries the rounding of both edges. Equal
            // bins average it out; bins of different widths keep the first width.
            const double mean = std::abs(last - first) / count;
            const double edgeRounding = 4.0 * std::numeric_limits<double>::epsilon()
                * std::max(std::abs(first), std::abs(last));
            if (std::isfinite(mean) && std::abs(binWidth - mean) <= edgeRounding)
            {
                binWidth = mean;
            }
        }
        break;
    }
    // A Live result must not replace a number that the user is still editing in the open popup.
    const bool popupVisible = m_histogramBinPopup->isVisible();
    if (!popupVisible || m_histogramBinCountSpinBox->cleanText() == m_confirmedHistogramBinCountText)
    {
        if (binCount > 0)
        {
            m_histogramBinCountSpinBox->setValue(binCount);
        }
        m_confirmedHistogramBinCountText = m_histogramBinCountSpinBox->cleanText();
    }
    if (!popupVisible || m_histogramBinWidthSpinBox->cleanText() == m_confirmedHistogramBinWidthText)
    {
        if (std::isfinite(binWidth) && binWidth > 0.0)
        {
            m_histogramBinWidthSpinBox->setDecimals(precisionForMagnitude(binWidth, 6));
            m_histogramBinWidthSpinBox->setValue(binWidth);
        }
        m_confirmedHistogramBinWidthText = m_histogramBinWidthSpinBox->cleanText();
    }

    updateHistogramBinModeControls();
    const QString unitSymbol = m_data.xUnit.has_value()
        ? QString::fromUtf8(graphicsLengthUnitSymbol(*m_data.xUnit))
        : QString();
    const QString unit = unitSymbol.isEmpty()
        ? QString()
        : QStringLiteral(" %1").arg(unitSymbol);
    const QString effectiveMode = discrete
        ? tr("Exact source code")
        : (integralSource ? tr("Integer source, aggregate bins") : tr("Range aggregate"));
    // The domain says whether the bins cover the field's declared range or
    // only the values observed in the ROI (for example float data outside [0, 1]).
    const QString domain = binCount <= 0
        ? tr("n/a")
        : (observedDomain ? tr("Observed values") : tr("Declared field range"));
    m_histogramBinSummaryLabel->setText(
        tr("Effective: %1\nBins: %2\nWidth: %3%4\nDomain: %5")
            .arg(effectiveMode,
                 binCount > 0 ? QString::number(binCount) : tr("n/a"),
                 binWidth > 0.0 ? formatXReadout(binWidth) : tr("n/a"),
                 unit,
                 domain));
    m_updatingHistogramBinControls = false;
}

void PlotViewWidget::updateHistogramBinModeControls()
{
    if (m_histogramBinModeComboBox == nullptr
        || m_histogramBinWidthSpinBox == nullptr
        || m_histogramBinCountSpinBox == nullptr)
    {
        return;
    }

    const auto mode = static_cast<HistogramBinMode>(
        m_histogramBinModeComboBox->currentData().toInt());
    m_histogramBinWidthSpinBox->setEnabled(mode == HistogramBinMode::Width);
    m_histogramBinCountSpinBox->setEnabled(mode == HistogramBinMode::FixedCount);
}

void PlotViewWidget::commitHistogramBinSettings()
{
    if (m_updatingHistogramBinControls
        || m_histogramBinModeComboBox == nullptr
        || m_histogramBinWidthSpinBox == nullptr
        || m_histogramBinCountSpinBox == nullptr
        || m_data.mode != AnalysisMode::Histogram)
    {
        return;
    }

    AnalysisRequest request = m_analysisRequest;
    request.mode = AnalysisMode::Histogram;
    request.histogramBinMode = static_cast<HistogramBinMode>(
        m_histogramBinModeComboBox->currentData().toInt());
    request.histogramBinWidth = 0.0;
    request.histogramBinUnit.reset();
    if (request.histogramBinMode == HistogramBinMode::Width)
    {
        const double width = m_histogramBinWidthSpinBox->value();
        if (!std::isfinite(width) || width <= 0.0)
        {
            return;
        }
        request.histogramBinWidth = width;
        if (m_data.xUnit.has_value())
        {
            request.histogramBinUnit = m_data.xUnit;
        }
    }
    else if (request.histogramBinMode == HistogramBinMode::FixedCount)
    {
        request.bins = m_histogramBinCountSpinBox->value();
    }

    m_confirmedHistogramBinWidthText = m_histogramBinWidthSpinBox->cleanText();
    m_confirmedHistogramBinCountText = m_histogramBinCountSpinBox->cleanText();
    emit histogramBinSettingsRequested(std::move(request));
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
        const int decimals = precisionForSpan(maximum - minimum, 3);
        m_yRangeMinimumSpinBox->setDecimals(decimals);
        m_yRangeMaximumSpinBox->setDecimals(decimals);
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
    if (!setViewSettings({0, manual, minimum, maximum}))
    {
        updateYRangeModeControls();
    }
}

PlotViewSettings PlotViewWidget::viewSettings() const
{
    const auto range = axisRange();
    return {m_dataRevision, m_manualYRangeActive, range.minY, range.maxY,
        m_data.yUnit ? QString::fromUtf8(graphicsLengthUnitSymbol(*m_data.yUnit)) : QString::fromStdString(m_data.yField.unitSymbol)};
}

bool PlotViewWidget::setViewSettings(const PlotViewSettings& settings)
{
    if ((settings.dataRevision && settings.dataRevision != m_dataRevision)
        || (settings.manualY && (!std::isfinite(settings.minimum) || !std::isfinite(settings.maximum)
            || settings.minimum >= settings.maximum || settings.minimum < -1e12 || settings.maximum > 1e12)))
        return false;
    const bool manual = settings.manualY;
    const double minimum = settings.minimum, maximum = settings.maximum;

    if (manual)
    {
        m_manualYRange = {minimum, maximum};
        m_manualYRangeActive = true;
        refreshAxisRange();
        if (m_viewRangeActive)
        {
            m_viewRange.minY = minimum;
            m_viewRange.maxY = maximum;
        }
    }
    else
    {
        m_manualYRangeActive = false;
        refreshAxisRange();
        if (m_viewRangeActive)
        {
            const AxisRange dataRange = dataAxisRange();
            if (dataRange.valid)
            {
                m_viewRange.minY = dataRange.minY;
                m_viewRange.maxY = dataRange.maxY;
            }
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
    m_readout->clearReadout();
    updateLineProfileControlGeometry();
    update();
    return true;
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
            m_rangeDragCurrentX = snapHistogramX(std::clamp(
                plotToX(position.x(), plot, range), range.minX, range.maxX));
        }
        m_hoverPosition = position;
        m_hoverIndex = -1;
        m_hoverX.reset();
        m_readout->clearReadout();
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
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mousePressEvent(event);
        return;
    }

    const LayoutMetrics layout = layoutMetrics();
    if (layout.yAxisLabelRect.contains(event->position()))
    {
        toggleYRangePopup();
        event->accept();
        return;
    }

    if (isXAxisHistogramControlHit(event->position(), layout))
    {
        toggleHistogramBinPopup();
        event->accept();
        return;
    }

    const QRectF& plot = layout.plotRect;
    if (plot.contains(event->position()))
    {
        if (m_interactionMode == InteractionMode::IntervalCompare)
        {
            const AxisRange range = axisRange();
            m_rangeDragActive = range.valid && plot.width() > 0.0;
            m_rangeDragMoved = false;
            m_rangeDragStartPosition = event->position().toPoint();
            if (m_rangeDragActive)
            {
                const double startX = plotToX(m_rangeDragStartPosition.x(), plot, range);
                m_rangeDragStartX = snapHistogramX(std::clamp(startX, range.minX, range.maxX));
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
            m_readout->clearReadout();
            update();
            event->accept();
            return;
        }

        m_xPanStart = event->position().toPoint();
        m_xPanRange = axisRange();
        m_xPanActive = m_xPanRange.valid;
        m_xPanMoved = false;
        m_readout->clearReadout();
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
            appendComparedRange(m_rangeSelections,
                                {std::min(*startX, *currentX), std::max(*startX, *currentX)});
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
            m_pinnedInspectX = m_hoverX;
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
        m_pinnedInspectX.reset();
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

void PlotViewWidget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (m_liveToggle && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
        updateLineProfileControlGeometry();
}

void PlotViewWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateLineProfileControlGeometry();
    updateReadoutGeometry();
}

void PlotViewWidget::updateReadoutGeometry()
{
    if (m_readout == nullptr || !m_readout->hasContent())
    {
        return;
    }

    const LayoutMetrics layout = layoutMetrics();
    const QRectF plot = layout.plotRect;
    const int availableWidth = std::max(1, qRound(plot.width() - 16.0));
    const int preferredWidth = m_readout->sizeHint().width();
    const int minimumReadoutWidth = std::min(220, availableWidth);
    const int readoutWidth = std::clamp(
        preferredWidth, minimumReadoutWidth, std::max(minimumReadoutWidth, availableWidth));
    m_readout->setFixedWidth(readoutWidth);
    m_readout->adjustSize();

    const int readoutHeight = m_readout->sizeHint().height();
    const int maximumLeft = std::max(
        qRound(plot.left() + 8.0), qRound(plot.right() - readoutWidth - 8.0));
    const int preferredLeft = qRound(layout.actionGroupRect.right() - readoutWidth);
    const int left = std::clamp(preferredLeft, qRound(plot.left() + 8.0), maximumLeft);
    const int preferredTop = qRound(layout.actionGroupRect.bottom() + 8.0);
    const int maximumTop = qRound(plot.bottom() - readoutHeight - 8.0);
    const int top = std::clamp(preferredTop, qRound(plot.top() + 8.0),
                               std::max(qRound(plot.top() + 8.0), maximumTop));
    m_readout->setGeometry(left, top, readoutWidth, readoutHeight);
    m_readout->raise();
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
    m_readout->clearReadout();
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
    m_xAxisHistogramHovered = false;
    m_hoveredRangeIndex = -1;
    m_readout->clearReadout();
    setCursor(m_interactionMode == InteractionMode::IntervalCompare
                  ? Qt::IBeamCursor
                  : Qt::CrossCursor);
    update();
    QWidget::leaveEvent(event);
}

void PlotViewWidget::updateLineProfileControls()
{
    const bool hasControls = hasLineProfileControls();
    // All-or-nothing: the whole group shows only when its full natural width
    // fits before the first tool action; otherwise it stays hidden (and out
    // of the focus chain). Values still sync while hidden so a later widen
    // shows current coordinates.
    const bool visible = hasControls && lineProfileGroupFits();
    m_lineProfileGroup->setVisible(visible);
    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
    {
        spinBox->setVisible(visible);
    }
    for (QLabel* label : {m_lineStartLabel, m_lineEndLabel})
    {
        label->setVisible(visible);
    }

    if (!hasControls)
    {
        updateReadoutGeometry();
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

QSize PlotViewWidget::lineProfileEditorSize() const
{
    QSize size;
    for (QSpinBox* spinBox : {m_lineX1, m_lineY1, m_lineX2, m_lineY2})
        size = size.expandedTo(spinBox->sizeHint());
    return size;
}

qreal PlotViewWidget::lineProfileLegendRight(const LayoutMetrics& layout) const
{
    const QFontMetricsF legendMetrics(font());
    qreal legendRight = layout.legendRect.left();
    int legendIndex = 0;
    for (const AnalysisSeries* series : activeSeries())
    {
        const int row = legendIndex < layout.legendRowForItem.size() ? layout.legendRowForItem.at(legendIndex) : 0;
        ++legendIndex;
        if (row == 0)
        {
            legendRight += kLegendTextOffset + legendMetrics.horizontalAdvance(series->name) + kLegendItemGap;
        }
    }
    if (legendIndex > 0)
    {
        legendRight -= kLegendItemGap;
    }
    return legendRight;
}

int PlotViewWidget::lineProfileFirstToolLeft(const LayoutMetrics& layout) const
{
    int firstToolLeft = width();
    const auto compactLeft = [](const QRectF& rect) { return qRound(rect.center().x()) - 10; };
    for (const QRectF& rect : {layout.zoomInRect, layout.zoomOutRect, layout.fitRect,
                               layout.inspectModeRect, layout.intervalCompareModeRect,
                               layout.clearComparisonRect})
    {
        firstToolLeft = std::min(firstToolLeft, compactLeft(rect));
    }
    if (hasProjectionAxisToggle())
    {
        firstToolLeft = std::min({firstToolLeft, qRound(layout.projectionXRect.left()),
                                  qRound(layout.projectionYRect.left())});
    }
    return firstToolLeft;
}

bool PlotViewWidget::lineProfileGroupFits() const
{
    const LayoutMetrics layout = layoutMetrics();
    // A wrapped (multi-row) legend grows the band; the group would sit across
    // rows rather than on row 0, so it hides instead (all-or-nothing).
    if (!layout.legendRowForItem.isEmpty() && layout.legendRowForItem.last() > 0)
    {
        return false;
    }
    // The separator segment (legend -> separator -> P1, same gaps as Live ->
    // separator -> legend) is part of the group's natural width.
    const int groupX = static_cast<int>(std::ceil(lineProfileLegendRight(layout)
                                                  + 2 * analysisBand::kSeparatorGap));
    const int naturalWidth = 2 * analysisBand::kCoordinateLabelWidth
        + 4 * lineProfileEditorSize().width()
        + 2 * analysisBand::kCoordinateEditorGap + analysisBand::kCoordinateGroupGap;
    // Reserve the second separator (same spacing as the Projection band's
    // separator before the tools): group right + gap <= separator2 - gap,
    // with separator2 itself one standard gap before the first tool.
    const int separator2X = lineProfileFirstToolLeft(layout) - analysisBand::kSeparatorGap;
    return groupX + naturalWidth + analysisBand::kSeparatorGap <= separator2X;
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
    m_inspectModeButton->setGeometry(compactActionGeometry(layout.inspectModeRect));
    m_intervalCompareModeButton->setGeometry(compactActionGeometry(layout.intervalCompareModeRect));
    m_clearComparisonButton->setGeometry(compactActionGeometry(layout.clearComparisonRect));
    const bool projectionVisible = hasProjectionAxisToggle();
    m_projectionAxisXButton->setVisible(projectionVisible);
    m_projectionAxisYButton->setVisible(projectionVisible);
    if (projectionVisible)
    {
        m_projectionAxisXButton->setGeometry(layout.projectionXRect.toAlignedRect());
        m_projectionAxisYButton->setGeometry(layout.projectionYRect.toAlignedRect());
    }
    if (!m_liveToggle->isHidden())
    {
        const QRectF rect = layout.liveToggleRect;
        m_liveToggle->setGeometry(qRound(rect.left()), qRound(rect.top()), qRound(rect.width()), qRound(rect.height()));
    }

    // All-or-nothing: show the whole group only when its full natural width
    // fits before the first tool action; otherwise hide it entirely (hidden
    // widgets leave the focus chain naturally). It reappears on widen.
    const bool visible = hasLineProfileControls() && lineProfileGroupFits();
    m_lineProfileGroup->setVisible(visible);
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

    const QSize editorSize = lineProfileEditorSize();
    const int controlWidth = editorSize.width();
    const int controlHeight = editorSize.height();
    const int gap = analysisBand::kCoordinateEditorGap;
    const int groupGap = analysisBand::kCoordinateGroupGap;
    const int labelWidth = analysisBand::kCoordinateLabelWidth;
    const int controlY = layout.analysisBandHeight > 0.0
        ? static_cast<int>(std::round((layout.analysisBandHeight - controlHeight) / 2.0))
        : static_cast<int>(std::round(layout.inspectModeRect.center().y() - controlHeight / 2.0));
    // The container starts at the P1 label; the painted separator sits one
    // standard gap before it in the uncovered strip after the legend text.
    const int groupX = static_cast<int>(std::ceil(lineProfileLegendRight(layout)
                                                  + 2 * analysisBand::kSeparatorGap));
    const int groupWidth = 2 * labelWidth + 4 * controlWidth + 2 * gap + groupGap;
    m_lineProfileGroup->setGeometry(groupX, controlY, groupWidth, controlHeight);
    const auto placeSpin = [controlWidth, controlHeight](QSpinBox* spin, const int relX)
    {
        spin->setGeometry(relX, 0, controlWidth, controlHeight);
        spin->setFocusPolicy(Qt::StrongFocus);
    };
    int x = 0;
    m_lineStartLabel->setGeometry(x, 0, labelWidth, controlHeight);
    x += labelWidth;
    placeSpin(m_lineX1, x);
    x += controlWidth + gap;
    placeSpin(m_lineY1, x);
    x += controlWidth + groupGap;
    m_lineEndLabel->setGeometry(x, 0, labelWidth, controlHeight);
    x += labelWidth;
    placeSpin(m_lineX2, x);
    x += controlWidth + gap;
    placeSpin(m_lineY2, x);
    updateReadoutGeometry();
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

void PlotViewWidget::selectHoverAtX(double xValue)
{
    m_hoverIndex = -1;
    m_hoverX.reset();
    double bestDistance = std::numeric_limits<double>::max();

    // Each series answers with the same index inspection uses; the nearest anchor across series wins.
    for (const AnalysisSeries* series : activeSeries())
    {
        const int index = inspectIndexAtX(*series, xValue);
        if (index < 0)
        {
            continue;
        }
        std::optional<double> anchor = series->x[index];
        if (m_data.mode == AnalysisMode::Histogram && series->hasExactBins)
        {
            // An exact bin hovers at its center, and only when it holds a value.
            anchor = histogramBinCenter(*series, index);
            if (!anchor.has_value() || !std::isfinite(seriesOrdinate(*series, index)))
            {
                continue;
            }
        }

        const double distance = std::abs(*anchor - xValue);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            m_hoverIndex = index;
            m_hoverX = *anchor;
        }
    }
}

int PlotViewWidget::inspectIndexAtX(const AnalysisSeries& series, double x) const
{
    if (m_data.mode == AnalysisMode::Histogram && series.hasExactBins)
        return histogramBinIndexAtX(series, x);
    // Both profiles preserve a sample's X even when its Y measurement is
    // unavailable. Skipping an explicit gap would borrow another position.
    if (m_data.mode == AnalysisMode::ProjectionProfile || m_data.mode == AnalysisMode::LineProfile)
        return nearestSampleIndexByX(series, x);
    return nearestFiniteSampleIndex(series, x);
}

PlotInteractionState PlotViewWidget::interactionState() const
{
    PlotInteractionState state;
    state.dataRevision = m_dataRevision; state.mode = m_interactionMode; state.axis = activeSeriesRole();
    state.pinnedX = m_pinnedInspectX; state.liveX = m_hoverX;
    for (const auto& range : m_rangeSelections) state.intervals.append({range.minX, range.maxX});
    state.xField = state.axis == AnalysisSeriesRole::ProjectionY ? m_data.projectionYField : m_data.xField;
    const auto selected = activeSeries();
    const auto points = [&](const std::optional<double>& x) {
        QVector<PlotPointReadout> values;
        if (!x) return values;
        for (const auto* series : selected) {
            PlotPointReadout value; value.label = series->name;
            value.field = m_data.mode == AnalysisMode::Histogram ? m_data.yField : series->field;
            const int index = inspectIndexAtX(*series, *x); const int count = seriesValueCount(*series);
            if (index >= 0) {
                value.x = series->x[index]; const double y = seriesOrdinate(*series, index);
                if (std::isfinite(y)) value.y = y;
                if (hasAuthoritativeHistogramCounts(*series)) value.exactBinCount = series->binCounts[index];
                value.sampleCount = series->sampleCounts.size() == count ? series->sampleCounts[index] : (value.y ? 1U : 0U);
                value.totalSampleCount = series->totalSampleCounts.size() == count ? series->totalSampleCounts[index] : value.sampleCount;
            }
            values.append(std::move(value));
        }
        return values;
    };
    state.pinnedValues = points(state.pinnedX); state.liveValues = points(state.liveX);
    for (qsizetype i = 0; i < state.intervals.size(); ++i) {
        const auto summaries = activeRangeSummaries(state.intervals[i].first, state.intervals[i].second);
        for (qsizetype j = 0; j < selected.size(); ++j) {
            const auto& summary = summaries[j];
            state.intervalValues.append({int(i), selected[j]->name,
                m_data.mode == AnalysisMode::Histogram ? m_data.yField : selected[j]->field,
                summary.pointCount, summary.sampleCount, summary.totalSampleCount, summary.mean(), double(summary.sum)});
        }
    }
    return state;
}

bool PlotViewWidget::setInteractionState(const PlotInteractionState& state)
{
    if ((state.dataRevision && state.dataRevision != m_dataRevision)
        || (state.mode != InteractionMode::Inspect && state.mode != InteractionMode::IntervalCompare)
        || state.intervals.size() > 2
        || (state.pinnedX && !std::isfinite(*state.pinnedX)) || (state.liveX && !std::isfinite(*state.liveX))) return false;
    if (hasProjectionAxisToggle()) {
        if (state.axis != AnalysisSeriesRole::ProjectionX && state.axis != AnalysisSeriesRole::ProjectionY) return false;
    } else if (state.axis != AnalysisSeriesRole::Default) return false;
    for (const auto& range : state.intervals) if (!std::isfinite(range.first) || !std::isfinite(range.second) || range.first > range.second) return false;
    setProjectionAxis(state.axis == AnalysisSeriesRole::ProjectionY ? Qt::Vertical : Qt::Horizontal);
    setInteractionMode(state.mode);
    m_pinnedInspectX.reset();
    if (state.pinnedX) { selectHoverAtX(*state.pinnedX); m_pinnedInspectX = m_hoverX; }
    m_hoverIndex = -1; m_hoverX.reset();
    if (state.liveX) selectHoverAtX(*state.liveX);
    m_rangeSelections.clear();
    for (const auto& range : state.intervals) {
        const double minimum = m_data.mode == AnalysisMode::Histogram ? snapHistogramX(range.first) : range.first;
        const double maximum = m_data.mode == AnalysisMode::Histogram ? snapHistogramX(range.second) : range.second;
        m_rangeSelections.append({minimum, maximum});
    }
    m_rangeDragActive = false; m_rangeDragMoved = false; m_xPanActive = false; m_xPanMoved = false;
    m_rangeDragStartX.reset(); m_rangeDragCurrentX.reset(); m_hoveredRangeIndex = -1;
    updateInteractionModeControls(); updateReadout(); update();
    return true;
}

void PlotViewWidget::clearInteractionState() { clearComparisons(); }

void PlotViewWidget::updateHover(const QPoint& position)
{
    m_hoverPosition = position;
    m_hoverIndex = -1;
    m_hoverX.reset();

    const LayoutMetrics layout = layoutMetrics();
    const bool yAxisRangeHovered = layout.yAxisLabelRect.contains(position);
    const bool xAxisHistogramHovered = isXAxisHistogramControlHit(position, layout);
    const bool modeControlHovered = layout.liveToggleRect.contains(position)
        || layout.projectionXRect.contains(position)
        || layout.projectionYRect.contains(position);
    if (m_yAxisRangeHovered != yAxisRangeHovered || m_xAxisHistogramHovered != xAxisHistogramHovered)
    {
        m_yAxisRangeHovered = yAxisRangeHovered;
        m_xAxisHistogramHovered = xAxisHistogramHovered;
        update();
    }
    if (!m_rangeDragActive && !m_xPanActive)
    {
        setCursor(modeControlHovered
                      ? Qt::ArrowCursor
                      : yAxisRangeHovered || xAxisHistogramHovered
                      ? Qt::PointingHandCursor
                      : (m_interactionMode == InteractionMode::IntervalCompare
                             ? Qt::IBeamCursor
                             : Qt::CrossCursor));
    }
    if (yAxisRangeHovered || xAxisHistogramHovered || modeControlHovered)
    {
        m_hoveredRangeIndex = -1;
        m_readout->clearReadout();
        return;
    }

    // setCursor() can synchronously deliver CursorChange and resize the plot.
    const QRectF plot = plotRect();
    const AxisRange range = axisRange();
    if (!range.valid || !plot.contains(position))
    {
        m_hoveredRangeIndex = -1;
        m_readout->clearReadout();
        update();
        return;
    }

    const double xValue = plotToX(position.x(), plot, range);
    if (m_interactionMode == InteractionMode::IntervalCompare)
    {
        updateRangeComparisonHover(xValue);
        return;
    }

    selectHoverAtX(xValue);

    if (m_hoverIndex < 0)
    {
        m_readout->clearReadout();
        update();
        return;
    }

    updateReadout();
    update();
}

void PlotViewWidget::updateReadout()
{
    if (m_readout == nullptr)
    {
        return;
    }

    if (m_interactionMode == InteractionMode::IntervalCompare)
    {
        m_readout->setLines(rangeComparisonDeltaLines());
        updateReadoutGeometry();
        return;
    }

    m_readout->setLines(inspectComparisonDeltaLines());
    updateReadoutGeometry();
}

QString PlotViewWidget::inspectXAnnotation(const double x) const
{
    const QString label = compactXAxisValueLabel();
    if (m_data.mode == AnalysisMode::Histogram)
    {
        for (const AnalysisSeries* series : activeSeries())
        {
            // A found bin already has exact, finite edges on both sides.
            const int index = histogramBinIndexAtX(*series, x);
            if (index < 0)
            {
                continue;
            }

            if (series->hasDiscreteUnitBins)
            {
                const std::optional<double> center = histogramBinCenter(*series, index);
                return QStringLiteral("%1: %2")
                    .arg(tr("X (center)"),
                         center.has_value() ? formatSourceCodeValue(*center) : tr("n/a"));
            }

            const std::optional<double> center = histogramBinCenter(*series, index);
            if (center.has_value())
            {
                return QStringLiteral("%1: %2")
                    .arg(label, formatXReadout(*center));
            }
        }
    }

    return QStringLiteral("%1: %2").arg(label, formatXReadout(x));
}

QString PlotViewWidget::inspectYAnnotation(const AnalysisSeries& series, const double x) const
{
    const int index = inspectIndexAtX(series, x);
    if (index < 0)
    {
        return {};
    }

    const double ordinate = seriesOrdinate(series, index);
    const QString value = !std::isfinite(ordinate)
        ? tr("n/a")
        : (m_data.mode == AnalysisMode::Histogram
               ? formatCountValue(ordinate)
               : formatYReadout(ordinate));
    return QStringLiteral("%1: %2")
        .arg(compactYAxisValueLabel(series,
                                    m_data.mode == AnalysisMode::ProjectionProfile),
             value);
}

QString PlotViewWidget::inspectXYAnnotation(const AnalysisSeries& series,
                                            const double x,
                                            const QString& prefix) const
{
    const QString xAnnotation = inspectXAnnotation(x);
    const QString yAnnotation = inspectYAnnotation(series, x);
    if (xAnnotation.isEmpty() && yAnnotation.isEmpty())
    {
        return {};
    }

    QStringList lines;
    if (!xAnnotation.isEmpty())
    {
        lines.push_back(prefix.isEmpty()
                            ? xAnnotation
                            : QStringLiteral("%1\t%2").arg(prefix, xAnnotation));
    }
    if (!yAnnotation.isEmpty())
    {
        lines.push_back(prefix.isEmpty()
                            ? yAnnotation
                            : QStringLiteral("\t%1").arg(yAnnotation));
    }
    const int index = inspectIndexAtX(series, x);
    if (m_data.mode == AnalysisMode::Histogram
        && index >= 0
        && index + 1 < series.binEdges.size())
    {
        QString binLine;
        if (series.hasDiscreteUnitBins)
        {
            // Exact integer bins are source-code bins. Their internal half-code
            // edges are needed for hit testing, but are not user-facing bin values.
            const std::optional<double> center = histogramBinCenter(series, index);
            binLine = QStringLiteral("Bin: %1")
                .arg(center.has_value() ? formatSourceCodeValue(*center) : tr("n/a"));
        }
        else
        {
            const QString lessThanOrEqual = QString(QChar(0x2264));
            binLine = QStringLiteral("Bin: %1 %2 X < %3")
                .arg(formatXReadout(series.binEdges[index]),
                     lessThanOrEqual,
                     formatXReadout(series.binEdges[index + 1]));
        }
        lines.insert(lines.isEmpty() ? 0 : 1,
                     prefix.isEmpty() ? binLine
                                      : QStringLiteral("\t%1").arg(binLine));
    }
    if (m_data.mode == AnalysisMode::ProjectionProfile
        && index >= 0
        && series.sampleCounts.size() == seriesValueCount(series)
        && series.totalSampleCounts.size() == seriesValueCount(series))
    {
        const QString supportLine = QStringLiteral("N (valid/total): %1/%2")
            .arg(QString::number(static_cast<qulonglong>(series.sampleCounts[index])),
                 QString::number(static_cast<qulonglong>(series.totalSampleCounts[index])));
        lines.push_back(prefix.isEmpty()
                            ? supportLine
                            : QStringLiteral("\t%1").arg(supportLine));
    }
    return lines.join('\n');
}

QStringList PlotViewWidget::inspectComparisonDeltaLines() const
{
    if (!m_pinnedInspectX.has_value() || !m_hoverX.has_value())
    {
        return {};
    }

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        return {};
    }

    const double referenceX = *m_pinnedInspectX;
    const double currentX = *m_hoverX;
    const QString xLabel = compactXAxisValueLabel();
    const bool usesDiscreteUnitBins = m_data.mode == AnalysisMode::Histogram
        && std::all_of(seriesList.cbegin(),
                       seriesList.cend(),
                       [](const AnalysisSeries* series)
                       {
                           return series != nullptr && series->hasDiscreteUnitBins;
                       });
    const QString xDelta = usesDiscreteUnitBins
        ? formatSourceCodeValue(currentX - referenceX)
        : formatXDifference(currentX - referenceX);

    QStringList lines{tr("Delta (B - A)"),
                      QStringLiteral("%1: %2").arg(xLabel, xDelta)};
    const bool multipleSeries = seriesList.size() > 1;
    const auto seriesIdentity = [](const AnalysisSeries& series)
    {
        return !series.name.isEmpty()
            ? series.name
            : (series.field.isValid()
                   ? QString::fromStdString(series.field.displayName)
                   : QString());
    };
    for (const AnalysisSeries* series : seriesList)
    {
        const int referenceIndex = inspectIndexAtX(*series, referenceX);
        const int currentIndex = inspectIndexAtX(*series, currentX);

        QString deltaText = tr("n/a");
        if (referenceIndex >= 0 && currentIndex >= 0)
        {
            const double delta = seriesOrdinate(*series, currentIndex)
                - seriesOrdinate(*series, referenceIndex);
            if (std::isfinite(delta))
            {
                deltaText = m_data.mode == AnalysisMode::Histogram
                    ? formatCountValue(delta)
                    : formatYDifference(delta);
            }
        }
        if (multipleSeries && !seriesIdentity(*series).isEmpty())
        {
            lines.push_back(seriesIdentity(*series));
        }
        lines.push_back(QStringLiteral("%1%2: %3")
                            .arg(multipleSeries ? QStringLiteral("  ") : QString(),
                                  compactYAxisValueLabel(
                                      *series,
                                      m_data.mode == AnalysisMode::ProjectionProfile,
                                      false),
                                  deltaText));
    }
    return lines;
}

QVector<PlotViewWidget::XRangeSelection> PlotViewWidget::comparedRanges(
    const QVector<XRangeSelection>& selections)
{
    return selections.mid(std::max<qsizetype>(0, selections.size() - 2));
}

void PlotViewWidget::appendComparedRange(QVector<XRangeSelection>& selections,
                                         const XRangeSelection& selection)
{
    selections.push_back(selection);
    if (selections.size() > 2)
    {
        selections.remove(0, selections.size() - 2);
    }
}

void PlotViewWidget::updateRangeComparisonHover(const double xValue)
{
    int hoveredRangeIndex = -1;
    const QVector<XRangeSelection> compared = comparedRanges(m_rangeSelections);
    for (int displayIndex = static_cast<int>(compared.size()) - 1; displayIndex >= 0; --displayIndex)
    {
        const XRangeSelection& selection = compared[displayIndex];
        if (xValue >= selection.minX && xValue <= selection.maxX)
        {
            hoveredRangeIndex = displayIndex;
            break;
        }
    }

    if (m_hoveredRangeIndex != hoveredRangeIndex)
    {
        m_hoveredRangeIndex = hoveredRangeIndex;
        update();
    }
    updateReadout();
}

QStringList PlotViewWidget::rangeAnnotationLines(const XRangeSelection& selection,
                                                 const QString& label) const
{
    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        return {};
    }

    QStringList lines;
    lines.push_back(label);
    const bool usesExactHistogramBins = m_data.mode == AnalysisMode::Histogram
        && std::all_of(seriesList.cbegin(),
                       seriesList.cend(),
                       [](const AnalysisSeries* series)
                       {
                           return series != nullptr
                               && PlotSeriesSummary::hasExactBinEdges(*series);
                       });
    bool usesDiscreteUnitBins = false;
    if (m_data.mode == AnalysisMode::Histogram)
    {
        const QVector<const AnalysisSeries*> histogramSeries = activeSeries();
        usesDiscreteUnitBins = !histogramSeries.isEmpty()
            && std::all_of(histogramSeries.cbegin(),
                           histogramSeries.cend(),
                           [](const AnalysisSeries* series)
                           {
                               return series != nullptr && series->hasDiscreteUnitBins;
                           });
    }
    lines.push_back(formatXRangeAnnotation(selection,
                                            usesExactHistogramBins,
                                            usesDiscreteUnitBins));
    const QVector<SeriesRangeSummary> summaries = activeRangeSummaries(selection.minX, selection.maxX);
    for (int seriesIndex = 0; seriesIndex < seriesList.size(); ++seriesIndex)
    {
        const AnalysisSeries* series = seriesList[seriesIndex];
        const SeriesRangeSummary& selected = summaries[seriesIndex];
        const std::optional<double> mean = selected.mean();
        if (m_data.mode == AnalysisMode::Histogram)
        {
            lines.push_back(QStringLiteral("%1: %2")
                                .arg(yAxisLabel(), formatCountValue(
                                    static_cast<double>(selected.sum))));
            lines.push_back(QStringLiteral("%1: %2")
                                .arg(tr("Bin count"),
                                     QString::number(static_cast<qulonglong>(
                                         selected.pointCount))));
            lines.push_back(QStringLiteral("%1: %2")
                                .arg(tr("Mean bin count"),
                                     mean.has_value() ? formatAxisValue(*mean) : tr("n/a")));
        }
        else
        {
            lines.push_back(QStringLiteral("%1: %2")
                                .arg(compactYAxisValueLabel(*series, true),
                                     mean.has_value() ? formatYReadout(*mean) : tr("n/a")));
            if (m_data.mode == AnalysisMode::ProjectionProfile
                && series->totalSampleCounts.size() == seriesValueCount(*series))
            {
                lines.push_back(QStringLiteral("N (valid/total): %1/%2")
                                    .arg(QString::number(static_cast<qulonglong>(
                                             selected.sampleCount)),
                                         QString::number(static_cast<qulonglong>(
                                             selected.totalSampleCount))));
            }
        }
    }
    return lines;
}

QString PlotViewWidget::rangeXYAnnotation(const XRangeSelection& selection,
                                          const QString& label) const
{
    const QStringList valueLines = rangeAnnotationLines(selection, label);
    if (valueLines.size() < 2)
    {
        return {};
    }

    QStringList combinedLines;
    const QString xLine = valueLines.at(1);
    combinedLines.push_back(label.isEmpty()
                                ? xLine
                                : QStringLiteral("%1\t%2").arg(label, xLine));
    for (int lineIndex = 2; lineIndex < valueLines.size(); ++lineIndex)
    {
        const QString yLine = valueLines.at(lineIndex);
        combinedLines.push_back(label.isEmpty()
                                    ? yLine
                                    : QStringLiteral("\t%1").arg(yLine));
    }
    return combinedLines.join('\n');
}

QStringList PlotViewWidget::rangeComparisonDeltaLines() const
{
    const QVector<XRangeSelection> compared = comparedRanges(m_rangeSelections);
    if (compared.size() < 2)
    {
        return {};
    }

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        return {};
    }

    const XRangeSelection& rangeA = compared[0];
    const XRangeSelection& rangeB = compared[1];
    QStringList lines{tr("Delta (B - A)")};
    const bool multipleSeries = seriesList.size() > 1;
    const auto seriesIdentity = [](const AnalysisSeries& series)
    {
        return !series.name.isEmpty()
            ? series.name
            : (series.field.isValid()
                   ? QString::fromStdString(series.field.displayName)
                   : QString());
    };
    const auto appendMetric = [&lines, multipleSeries](const QString& label,
                                                        const QString& value)
    {
        lines.push_back(QStringLiteral("%1%2: %3")
                            .arg(multipleSeries ? QStringLiteral("  ") : QString(),
                                 label,
                                 value));
    };
    const QVector<SeriesRangeSummary> summariesA = activeRangeSummaries(rangeA.minX, rangeA.maxX);
    const QVector<SeriesRangeSummary> summariesB = activeRangeSummaries(rangeB.minX, rangeB.maxX);
    const QVector<SeriesRangeSummary> totals = m_data.mode == AnalysisMode::Histogram
        ? activeRangeSummaries(-std::numeric_limits<double>::infinity(),
                               std::numeric_limits<double>::infinity())
        : QVector<SeriesRangeSummary>();
    for (int seriesIndex = 0; seriesIndex < seriesList.size(); ++seriesIndex)
    {
        const AnalysisSeries* series = seriesList[seriesIndex];
        const SeriesRangeSummary& summaryA = summariesA[seriesIndex];
        const SeriesRangeSummary& summaryB = summariesB[seriesIndex];

        if (m_data.mode == AnalysisMode::Histogram)
        {
            const SeriesRangeSummary& total = totals[seriesIndex];
            const QString shareDelta = total.sum > 0.0L
                ? QString::number(
                      static_cast<double>((summaryB.sum - summaryA.sum) / total.sum * 100.0L),
                      'g',
                      6)
                : QStringLiteral("n/a");
            const std::optional<double> meanA = summaryA.mean();
            const std::optional<double> meanB = summaryB.mean();
            const QString meanDelta = meanA.has_value() && meanB.has_value()
                ? formatAxisValue(*meanB - *meanA)
                : tr("n/a");
            if (multipleSeries && !seriesIdentity(*series).isEmpty())
            {
                lines.push_back(seriesIdentity(*series));
            }
            appendMetric(yAxisLabel(),
                         formatCountValue(static_cast<double>(summaryB.sum - summaryA.sum)));
            appendMetric(tr("Mean bin count"), meanDelta);
            appendMetric(tr("Share (pp)"), shareDelta);
            continue;
        }

        const std::optional<double> meanA = summaryA.mean();
        const std::optional<double> meanB = summaryB.mean();
        if (multipleSeries && !seriesIdentity(*series).isEmpty())
        {
            lines.push_back(seriesIdentity(*series));
        }
        appendMetric(compactYAxisValueLabel(*series, true, false),
                     meanA.has_value() && meanB.has_value()
                         ? formatYDifference(*meanB - *meanA)
                         : tr("n/a"));
    }

    return lines;
}

bool PlotViewWidget::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == m_yRangePopup || watched == m_histogramBinPopup)
        && (event->type() == QEvent::Show || event->type() == QEvent::Hide)) update();
    return QWidget::eventFilter(watched, event);
}

QFont PlotViewWidget::axisLabelFont() const
{
    QFont titleFont = font();
    titleFont.setBold(true);
    return titleFont;
}

void PlotViewWidget::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const LayoutMetrics layout = layoutMetrics();
    const QRectF plot = layout.plotRect;
    const QColor surface = m_plotSurfaceColor.isValid() ? m_plotSurfaceColor : palette().color(QPalette::Base);
    const QColor borderColor = m_plotBorderColor.isValid() ? m_plotBorderColor : palette().color(QPalette::Mid);
    const QColor secondaryText = m_plotSecondaryTextColor.isValid() ? m_plotSecondaryTextColor : palette().color(QPalette::Text);
    const QColor warningColor = m_plotWarningColor.isValid() ? m_plotWarningColor : palette().color(QPalette::Text);
    const auto translucent = [](QColor color, int alpha) { color.setAlpha(alpha); return color; };

    painter.setPen(Qt::NoPen);
    painter.setBrush(surface);
    painter.drawRoundedRect(plot.adjusted(-0.5, -0.5, 0.5, 0.5), 3.0, 3.0);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(borderColor, 1));
    painter.drawRoundedRect(plot.adjusted(-0.5, -0.5, 0.5, 0.5), 3.0, 3.0);

    const QVector<const AnalysisSeries*> seriesList = activeSeries();
    if (seriesList.isEmpty())
    {
        painter.setPen(secondaryText);
        painter.drawText(plot, Qt::AlignCenter, tr("No plot data"));
        return;
    }

    const AxisRange range = axisRange();
    if (!range.valid)
    {
        return;
    }

    const YAxisTicks yTicks = yAxisTicks(range);
    painter.save();
    painter.setClipRect(plot.adjusted(1.0, 1.0, -1.0, -1.0));
    painter.setPen(QPen(translucent(borderColor, 100), 1));
    for (int i = 1; i <= kGridLineCount; ++i)
    {
        const double x = plot.left() + plot.width() * static_cast<double>(i) / static_cast<double>(kGridLineCount + 1);
        const double y = plot.top() + plot.height() * static_cast<double>(i) / static_cast<double>(kGridLineCount + 1);
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }

    const bool hasLiveRange = m_rangeDragActive && m_rangeDragMoved
        && m_rangeDragStartX.has_value() && m_rangeDragCurrentX.has_value();
    if (m_interactionMode == InteractionMode::IntervalCompare
        && (!m_rangeSelections.isEmpty() || hasLiveRange))
    {
        const auto drawRangeSelection = [&](const XRangeSelection& selection,
                                             const int selectionIndex)
        {
            painter.save();

            const double leftX = std::clamp(selection.minX, range.minX, range.maxX);
            const double rightX = std::clamp(selection.maxX, range.minX, range.maxX);
            const qreal left = mapToPlot(leftX, range.minY, plot, range).x();
            const qreal right = mapToPlot(rightX, range.minY, plot, range).x();
            const QColor color = selectionIndex == 0
                ? inspectionReferenceColor()
                : inspectionLiveColor();
            const bool hovered = m_hoveredRangeIndex == selectionIndex;
            QColor fill = color;
            fill.setAlpha(hovered ? 50 : 28);
            if (!qFuzzyCompare(left, right))
            {
                painter.fillRect(QRectF(QPointF(left, plot.top()),
                                        QPointF(right, plot.bottom())),
                                 fill);
            }
            QPen border(color, hovered ? 1.5 : 1.0, Qt::DashLine);
            border.setDashPattern({4.0, 4.0});
            painter.setPen(border);
            painter.drawLine(QPointF(left, plot.top()), QPointF(left, plot.bottom()));
            if (!qFuzzyCompare(left, right))
            {
                painter.drawLine(QPointF(right, plot.top()), QPointF(right, plot.bottom()));
            }

            painter.restore();
        };

        if (hasLiveRange)
        {
            if (!m_rangeSelections.isEmpty())
            {
                // While replacing the oldest range, the previous B becomes the new A.
                drawRangeSelection(m_rangeSelections.back(), 0);
            }

            drawRangeSelection({std::min(*m_rangeDragStartX, *m_rangeDragCurrentX),
                                std::max(*m_rangeDragStartX, *m_rangeDragCurrentX)},
                               m_rangeSelections.isEmpty() ? 0 : 1);
        }
        else
        {
            const QVector<XRangeSelection> compared = comparedRanges(m_rangeSelections);
            for (int index = 0; index < compared.size(); ++index)
            {
                drawRangeSelection(compared[index], index);
            }
        }
    }

    QVector<MeanAnnotation> meanAnnotations;
    if (m_data.mode == AnalysisMode::LineProfile)
    {
        const QVector<std::optional<double>> means = activeSeriesMeans();
        for (int seriesIndex = 0; seriesIndex < seriesList.size(); ++seriesIndex)
        {
            const AnalysisSeries* series = seriesList[seriesIndex];
            const std::optional<double>& mean = means[seriesIndex];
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

            meanAnnotations.push_back({formatYAxisTick(*mean, yTicks.exponent, yTicks.offset),
                                       lineColor,
                                       y});
        }
    }

    for (const AnalysisSeries* series : seriesList)
    {
        const int count = seriesValueCount(*series);
        if (count <= 0)
        {
            continue;
        }

        if (m_data.mode == AnalysisMode::Histogram
            && PlotSeriesSummary::hasExactBinEdges(*series)
            && series->binCounts.size() == count)
        {
            const QColor barColor = plotLineColor(*series);
            QColor fillColor = barColor;
            fillColor.setAlpha(145);
            painter.setPen(QPen(plotStrokeColor(barColor), 1.0));
            painter.setBrush(fillColor);
            for (int i = 0; i < count; ++i)
            {
                if (!std::isfinite(series->binEdges[i])
                    || !std::isfinite(series->binEdges[i + 1])
                    || !std::isfinite(seriesOrdinate(*series, i)))
                {
                    continue;
                }
                const double binCount = static_cast<double>(series->binCounts[i]);
                const QPointF topLeft = mapToPlot(series->binEdges[i], binCount, plot, range);
                const QPointF bottomRight = mapToPlot(series->binEdges[i + 1], 0.0, plot, range);
                painter.drawRect(QRectF(topLeft, bottomRight).normalized());
            }
            continue;
        }

        QPainterPath path;
        bool hasPoint = false;
        for (int i = 0; i < count; ++i)
        {
            const double ordinate = seriesOrdinate(*series, i);
            if (!std::isfinite(series->x[i]) || !std::isfinite(ordinate))
            {
                hasPoint = false;
                continue;
            }

            const QPointF point = mapToPlot(series->x[i], ordinate, plot, range);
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

    const QFontMetricsF annotationMetrics(font());
    const auto drawDataAnnotation = [&](const QString& text,
                                        QPointF anchor,
                                        const QColor& annotationColor,
                                        QVector<QRectF>* occupied)
    {
        if (text.isEmpty())
        {
            return;
        }
        const QStringList textLines = text.split('\n');
        QVector<QString> identityLines;
        QVector<QString> valueLines;
        identityLines.reserve(textLines.size());
        valueLines.reserve(textLines.size());
        qreal identityWidth = 0.0;
        qreal valueWidth = 0.0;
        for (const QString& line : textLines)
        {
            const qsizetype separator = line.indexOf(QLatin1Char('\t'));
            const QString identity = separator >= 0 ? line.left(separator) : QString();
            const QString value = separator >= 0 ? line.mid(separator + 1) : line;
            identityLines.push_back(identity);
            valueLines.push_back(value);
            identityWidth = std::max(identityWidth,
                                     annotationMetrics.horizontalAdvance(identity));
            valueWidth = std::max(valueWidth, annotationMetrics.horizontalAdvance(value));
        }
        const qreal columnGap = identityWidth > 0.0 ? 10.0 : 0.0;
        const qreal width = std::min(plot.width() - 12.0,
                                     identityWidth + columnGap + valueWidth + 16.0);
        const qreal height = annotationMetrics.lineSpacing() * textLines.size() + 8.0;
        const QVector<QRectF> candidates = dataAnnotationCandidates(
            anchor, width, height, plot);
        QRectF rect = candidates.front();
        if (occupied != nullptr)
        {
            bool foundFreeCandidate = false;
            for (const QRectF& candidate : candidates)
            {
                bool intersects = false;
                for (const QRectF& existing : *occupied)
                {
                    if (candidate.adjusted(-2.0, -2.0, 2.0, 2.0).intersects(existing))
                    {
                        intersects = true;
                        break;
                    }
                }
                if (!intersects)
                {
                    rect = candidate;
                    foundFreeCandidate = true;
                    break;
                }
            }

            if (!foundFreeCandidate)
            {
                for (int attempt = 0; attempt < 8; ++attempt)
                {
                    const QRectF shifted = QRectF(
                        rect.left(),
                        std::clamp(rect.top() + (height + 3.0) * (attempt + 1),
                                   plot.top() + 5.0,
                                   plot.bottom() - height - 5.0),
                        width,
                        height);
                    bool intersects = false;
                    for (const QRectF& existing : *occupied)
                    {
                        if (shifted.adjusted(-2.0, -2.0, 2.0, 2.0).intersects(existing))
                        {
                            intersects = true;
                            break;
                        }
                    }
                    if (!intersects)
                    {
                        rect = shifted;
                        break;
                    }
                }
            }
            occupied->push_back(rect);
        }

        QColor fill = annotationColor;
        fill.setAlpha(225);
        painter.setPen(QPen(annotationColor, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(rect, 5.0, 5.0);
        painter.setPen(Qt::white);
        const QRectF content = rect.adjusted(8.0, 4.0, -8.0, -4.0);
        const qreal textTop = content.center().y()
            - annotationMetrics.lineSpacing() * valueLines.size() * 0.5;
        for (int lineIndex = 0; lineIndex < valueLines.size(); ++lineIndex)
        {
            const QRectF lineRect(content.left(),
                                  textTop + annotationMetrics.lineSpacing() * lineIndex,
                                  content.width(),
                                  annotationMetrics.lineSpacing());
            if (!identityLines.at(lineIndex).isEmpty())
            {
                painter.drawText(QRectF(lineRect.left(),
                                        lineRect.top(),
                                        identityWidth,
                                        lineRect.height()),
                                 Qt::AlignLeft | Qt::AlignVCenter,
                                 identityLines.at(lineIndex));
            }
            painter.drawText(QRectF(lineRect.left() + identityWidth + columnGap,
                                    lineRect.top(),
                                    std::max<qreal>(0.0,
                                                    lineRect.width()
                                                        - identityWidth - columnGap),
                                    lineRect.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             valueLines.at(lineIndex));
        }
    };

    if (m_interactionMode == InteractionMode::IntervalCompare
        && (!m_rangeSelections.isEmpty() || hasLiveRange))
    {
        QVector<QRectF> occupied;
        const auto drawRangeAnnotations = [&](const XRangeSelection& selection,
                                              const int selectionIndex)
        {
            const QString selectionLabel = selectionIndex == 0
                ? QStringLiteral("A")
                : QStringLiteral("B");
            const QColor color = selectionIndex == 0
                ? inspectionReferenceColor()
                : inspectionLiveColor();
            QStringList annotationLines = rangeXYAnnotation(selection, selectionLabel).split('\n');
            if (annotationLines.isEmpty() || annotationLines.front().isEmpty())
            {
                return;
            }

            const double leftX = std::clamp(selection.minX, range.minX, range.maxX);
            const double rightX = std::clamp(selection.maxX, range.minX, range.maxX);
            const qreal left = mapToPlot(leftX, range.minY, plot, range).x();
            const qreal right = mapToPlot(rightX, range.minY, plot, range).x();
            if (selection.minX < range.minX)
            {
                annotationLines.front().prepend(QStringLiteral("< "));
            }
            if (selection.maxX > range.maxX)
            {
                annotationLines.front().append(QStringLiteral(" >"));
            }

            std::optional<qreal> annotationY;
            // Same cached interval summaries that rangeXYAnnotation() used.
            const QVector<SeriesRangeSummary> selectedSummaries =
                activeRangeSummaries(selection.minX, selection.maxX);
            for (const SeriesRangeSummary& selected : selectedSummaries)
            {
                const std::optional<double> mean = selected.mean();
                if (!mean.has_value())
                {
                    continue;
                }

                const qreal y = mapToPlot((leftX + rightX) * 0.5,
                                          *mean,
                                          plot,
                                          range).y();
                if (y < plot.top() || y > plot.bottom())
                {
                    continue;
                }

                QPen meanPen(color, 1.35, Qt::DashLine);
                meanPen.setDashPattern({6.0, 4.0});
                meanPen.setCapStyle(Qt::RoundCap);
                painter.setPen(meanPen);
                painter.drawLine(QPointF(left, y), QPointF(right, y));
                if (!annotationY.has_value())
                {
                    annotationY = y;
                }
            }

            drawDataAnnotation(annotationLines.join('\n'),
                               QPointF(right, annotationY.value_or(plot.bottom())),
                               color,
                               &occupied);
        };

        if (hasLiveRange)
        {
            if (!m_rangeSelections.isEmpty())
            {
                drawRangeAnnotations(m_rangeSelections.back(), 0);
            }
        }
        else
        {
            const QVector<XRangeSelection> compared = comparedRanges(m_rangeSelections);
            for (int index = 0; index < compared.size(); ++index)
            {
                drawRangeAnnotations(compared[index], index);
            }
        }
    }

    if (m_interactionMode == InteractionMode::Inspect)
    {
        QVector<QRectF> occupied;
        const auto drawInspection = [&](const double inspectedX,
                                        const QString& prefix,
                                        const QColor& annotationColor)
        {
            const qreal guideX = mapToPlot(inspectedX, range.minY, plot, range).x();
            QPen linePen(annotationColor, 1, Qt::DashLine);
            linePen.setDashPattern({4.0, 4.0});
            painter.setPen(linePen);
            painter.drawLine(QPointF(guideX, plot.top()), QPointF(guideX, plot.bottom()));

            for (const AnalysisSeries* series : seriesList)
            {
                const int index = inspectIndexAtX(*series, inspectedX);
                if (index < 0)
                {
                    continue;
                }
                const double markerX = m_data.mode == AnalysisMode::Histogram
                    ? histogramBinCenter(*series, index).value_or(series->x[index])
                    : series->x[index];
                const double ordinate = seriesOrdinate(*series, index);
                const QPointF point = mapToPlot(
                    markerX, std::isfinite(ordinate) ? ordinate : range.minY, plot, range);
                if (std::isfinite(ordinate))
                {
                    painter.setPen(linePen);
                    painter.drawLine(QPointF(plot.left(), point.y()), QPointF(plot.right(), point.y()));
                    painter.setPen(QPen(annotationColor, 1.25));
                    painter.setBrush(annotationColor);
                    painter.drawEllipse(point, 3.0, 3.0);
                }
                drawDataAnnotation(inspectXYAnnotation(*series, inspectedX, prefix),
                                   point,
                                   annotationColor,
                                   &occupied);
            }
        };

        const std::optional<double> liveX = m_hoverX.has_value() && plot.contains(m_hoverPosition)
            ? m_hoverX
            : std::nullopt;
        if (m_pinnedInspectX.has_value())
        {
            drawInspection(*m_pinnedInspectX,
                           QStringLiteral("A"),
                           inspectionReferenceColor());
            if (liveX.has_value()
                && !qFuzzyCompare(*liveX + 1.0, *m_pinnedInspectX + 1.0))
            {
                drawInspection(*liveX,
                               QStringLiteral("B"),
                               inspectionLiveColor());
            }
        }
        else if (liveX.has_value())
        {
            drawInspection(*liveX, {}, inspectionLiveColor());
        }
    }

    painter.restore();

    const auto drawOverlayPanel = [&](const QRectF& rect)
    {
        const QColor fill = translucent(surface, 220);
        const QColor border = translucent(borderColor, 190);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(rect, 9.0, 9.0);
    };

    if (isYRangeClipped(range))
    {
        const QString warning = tr("Y clipped");
        const QFontMetricsF warningMetrics(font());
        const QRectF warningRect(plot.left() + 8.0,
                                 plot.bottom() - warningMetrics.height() - 15.0,
                                 warningMetrics.horizontalAdvance(warning) + 18.0,
                                 warningMetrics.height() + 8.0);
        painter.setPen(QPen(translucent(warningColor, 190), 1.0));
        painter.setBrush(surface);
        painter.drawRoundedRect(warningRect, 6.0, 6.0);
        painter.setPen(warningColor);
        painter.setBrush(Qt::NoBrush);
        painter.drawText(warningRect, Qt::AlignCenter, warning);
    }

    if (m_liveToggle->isHidden())
        drawOverlayPanel(layout.actionGroupRect);


    const QColor hoverColor = m_plotHoverColor.isValid()
        ? m_plotHoverColor : palette().color(QPalette::Highlight).lighter(150);
    const QColor activeColor = m_plotActiveColor.isValid()
        ? m_plotActiveColor : palette().color(QPalette::Highlight);
    const auto axisTextColor = [&](bool hovered, bool active) {
        return active ? activeColor : hovered ? hoverColor : secondaryText;
    };

    painter.setPen(secondaryText);
    painter.drawText(layout.minXRect,
                     Qt::AlignLeft | Qt::AlignVCenter,
                     formatAxisValue(range.minX, range.maxX - range.minX));
    painter.drawText(layout.maxXRect,
                     Qt::AlignRight | Qt::AlignVCenter,
                     formatAxisValue(range.maxX, range.maxX - range.minX));
    const QFont axisTitleFont = axisLabelFont();
    painter.save();
    painter.setFont(axisTitleFont);
    painter.setPen(axisTextColor(m_xAxisHistogramHovered,
        m_histogramBinPopup && m_histogramBinPopup->isVisible()));
    painter.drawText(layout.xLabelRect,
                     Qt::AlignCenter,
                     xAxisLabel());
    painter.restore();
    painter.setPen(secondaryText);
    painter.drawText(layout.yScaleRect, Qt::AlignLeft | Qt::AlignVCenter, yTicks.scaleLabel);
    for (int i = 0; i < yTicks.labels.size(); ++i)
        painter.drawText(layout.yTickRects[i], Qt::AlignRight | Qt::AlignVCenter, yTicks.labels[i]);
    for (const MeanAnnotation& annotation : meanAnnotations)
    {
        const QFontMetricsF labelMetrics(font());
        const qreal labelHeight = labelMetrics.height();
        const QRectF labelRect(layout.maxYRect.left(),
                               annotation.y - labelHeight / 2.0,
                               layout.maxYRect.width(),
                               labelHeight);
        // Keep all six scale ticks readable; a coincident mean still has its
        // dashed data line and precise inspection/readout values.
        const bool overlapsTick = std::any_of(layout.yTickRects.cbegin(), layout.yTickRects.cend(),
            [&](const QRectF& tick) { return tick.intersects(labelRect); });
        if (overlapsTick) continue;
        painter.setPen(annotation.color);
        painter.drawText(labelRect,
                         Qt::AlignRight | Qt::AlignVCenter,
                         annotation.label);
    }
    painter.setPen(axisTextColor(m_yAxisRangeHovered,
        m_manualYRangeActive || (m_yRangePopup && m_yRangePopup->isVisible())));
    painter.save();
    painter.setFont(axisTitleFont);
    painter.translate(layout.yAxisLabelRect.center());
    painter.rotate(-90);
    painter.drawText(QRectF(-layout.yAxisLabelRect.height() / 2.0,
                           -layout.yAxisLabelRect.width() / 2.0,
                           layout.yAxisLabelRect.height(), layout.yAxisLabelRect.width()),
                     Qt::AlignCenter,
                     yAxisLabel());
    painter.restore();

    constexpr qreal kLegendDotOffset = 5.0;
    constexpr qreal kLegendPanelPadding = 6.0;
    qreal legendContentWidth = 0.0;
    const QFontMetricsF legendMetrics(font());
    for (const AnalysisSeries* series : seriesList)
    {
        legendContentWidth += kLegendTextOffset
            + legendMetrics.horizontalAdvance(series->name)
            + kLegendItemGap;
    }
    if (legendContentWidth > 0.0 && m_liveToggle->isHidden())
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
    const qreal bandHeight = layout.analysisBandHeight;
    const int lastLegendRow = layout.legendRowForItem.isEmpty() ? 0 : layout.legendRowForItem.last();
    const bool legendWrapped = lastLegendRow > 0;
    if (legendWrapped)
        painter.setClipRect(QRectF(layout.legendRect.left(), -4.0,
                                   layout.legendRect.width(), bandHeight + 4.0));
    else
        painter.setClipRect(layout.legendRect);
    qreal legendX = layout.legendRect.left();
    const qreal legendY = layout.legendRect.center().y();
    int legendPrevLine = 0;
    int legendItem = 0;
    for (const AnalysisSeries* series : seriesList)
    {
        const qreal textWidth = legendMetrics.horizontalAdvance(series->name);
        const int line = legendWrapped ? layout.legendRowForItem.at(legendItem) : 0;
        ++legendItem;
        if (legendWrapped && line != legendPrevLine)
            legendX = layout.legendRect.left();
        legendPrevLine = line;
        const qreal itemY = legendWrapped
            ? bandHeight / 2.0 + (line - lastLegendRow / 2.0) * layout.legendLineHeight
            : legendY;
        const QColor color = softenedLineColor(plotLineColor(*series));
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(legendX + kLegendDotOffset, itemY), 4.0, 4.0);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(QRectF(legendX + kLegendTextOffset,
                                itemY - layout.legendRect.height() / 2.0,
                                textWidth + 4.0,
                                layout.legendRect.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         series->name);
        legendX += kLegendTextOffset + textWidth + kLegendItemGap;
    }
    painter.restore();

    if (!m_liveToggle->isHidden())
    {
        const qreal bandH = bandHeight > 0.0 ? bandHeight : analysisBand::kRowHeight;
        const qreal separatorTop = (bandH - 16.0) / 2.0;
        const qreal separatorBottom = (bandH + 16.0) / 2.0;
        painter.setPen(QPen(borderColor, 1.0));
        painter.drawLine(QPointF(0.0, bandH - 0.5),
                         QPointF(width(), bandH - 0.5));
        const qreal separatorX = layout.legendRect.left() - analysisBand::kSeparatorGap;
        painter.drawLine(QPointF(separatorX, separatorTop),
                         QPointF(separatorX, separatorBottom));
        if (hasProjectionAxisToggle())
        {
            const qreal separatorX =
                layout.projectionYRect.right() + analysisBand::kSeparatorGap;
            painter.drawLine(QPointF(separatorX, separatorTop),
                             QPointF(separatorX, separatorBottom));
        }
        if (hasLineProfileControls() && lineProfileGroupFits())
        {
            const qreal coordinateSeparatorX =
                static_cast<int>(std::ceil(lineProfileLegendRight(layout) + analysisBand::kSeparatorGap));
            painter.drawLine(QPointF(coordinateSeparatorX, separatorTop),
                             QPointF(coordinateSeparatorX, separatorBottom));
        }
        // The pre-tool separator belongs to the tool row, not the coordinate
        // group: it shows for Line Profile plots even when the group hides.
        if (hasLineProfileControls())
        {
            const qreal toolSeparatorX =
                static_cast<qreal>(lineProfileFirstToolLeft(layout) - analysisBand::kSeparatorGap);
            painter.drawLine(QPointF(toolSeparatorX, separatorTop),
                             QPointF(toolSeparatorX, separatorBottom));
        }
    }
    else if (hasLineProfileControls())
    {
        painter.setPen(QPen(borderColor, 1.0));
        const qreal centerY = layout.inspectModeRect.center().y();
        if (lineProfileGroupFits())
        {
            const qreal coordinateSeparatorX =
                static_cast<int>(std::ceil(lineProfileLegendRight(layout) + analysisBand::kSeparatorGap));
            painter.drawLine(QPointF(coordinateSeparatorX, centerY - 8.0),
                             QPointF(coordinateSeparatorX, centerY + 8.0));
        }
        const qreal toolSeparatorX =
            static_cast<qreal>(lineProfileFirstToolLeft(layout) - analysisBand::kSeparatorGap);
        painter.drawLine(QPointF(toolSeparatorX, centerY - 8.0),
                         QPointF(toolSeparatorX, centerY + 8.0));
    }

}
