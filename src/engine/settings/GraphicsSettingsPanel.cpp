#include "GraphicsSettingsPanel.h"
#include "GraphicsFrameBufferBar.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QStandardItemModel>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QEvent>
#include <QFrame>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QSizePolicy>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <climits>
#include <limits>
#include <cstdint>

// Display ranges are native measurement bounds, not rounded appearance sliders.
// Keep the accepted model value while the projected editor value is unedited.
class GraphicsDisplayRangeSpinBox final : public QDoubleSpinBox
{
public:
    explicit GraphicsDisplayRangeSpinBox(QWidget* parent) : QDoubleSpinBox(parent)
    {
        setDecimals(std::numeric_limits<double>::max_exponent10 + std::numeric_limits<double>::digits10);
        // A typed exponent or fine decimal must be committed as a complete
        // value; an accepted-settings echo must not interrupt composing it.
        setKeyboardTracking(false);
    }

    void populate(double sourceValue)
    {
        setValue(sourceValue);
        acceptDisplayed();
    }

    [[nodiscard]] double read(double sourceValue) const noexcept
    {
        return value() == m_acceptedDisplay ? sourceValue : value();
    }

    void acceptDisplayed() noexcept { m_acceptedDisplay = value(); }

protected:
    QString textFromValue(double value) const override
    {
        auto displayLocale = locale();
        if (!isGroupSeparatorShown())
            displayLocale.setNumberOptions(displayLocale.numberOptions() | QLocale::OmitGroupSeparator);
        return displayLocale.toString(value, 'g', QLocale::FloatingPointShortest);
    }

    double valueFromText(const QString& text) const override
    {
        bool ok = false;
        const double parsed = locale().toDouble(text, &ok);
        return ok ? parsed : value();
    }

    QValidator::State validate(QString& text, int& position) const override
    {
        QDoubleValidator validator(minimum(), maximum(), decimals());
        validator.setLocale(locale());
        validator.setNotation(QDoubleValidator::ScientificNotation);
        return validator.validate(text, position);
    }

private:
    double m_acceptedDisplay = 0.0;
};

namespace
{
constexpr int kGraphicsSettingsDialogMinimumWidth = 380;
/** Largest accepted requested frame capacity; tooltip and validation derive from it. */
constexpr std::uint32_t kMaximumFrameCapacity = (std::numeric_limits<std::uint32_t>::max)();
constexpr std::uint64_t kMiB = 1ull << 20;
constexpr std::uint64_t kGiB = 1ull << 30;
/** Pending-byte cap range in MiB, from GraphicsPresentationConfig. */
constexpr int kMinPendingMiB = static_cast<int>(GraphicsPresentationConfig::kMinimumPendingBytes / kMiB);
constexpr int kMaxPendingMiB = static_cast<int>(GraphicsPresentationConfig::kMaximumPendingBytes / kMiB);
static_assert(GraphicsPresentationConfig::kMinimumPendingBytes % kMiB == 0U
              && GraphicsPresentationConfig::kMaximumPendingBytes % kMiB == 0U);
constexpr int kStatsCounterCount = 17;
constexpr int kPerSourceColumnCount = 5;

/** Rounds bytes to whole MiB for a spin box, saturating at the int range. */
[[nodiscard]] int bytesToMiB(const std::uint64_t bytes)
{
    const std::uint64_t mib = bytes / kMiB + (bytes % kMiB >= kMiB / 2U ? 1U : 0U);
    return static_cast<int>(std::min<std::uint64_t>(mib, static_cast<std::uint64_t>(INT_MAX)));
}

/**
 * Converts a spin box value back to bytes. A value the box would display for
 * `current` (rounded and clamped) keeps `current` exactly, so a host value that
 * is not a whole MiB or lies outside the box range round-trips unchanged.
 */
[[nodiscard]] std::uint64_t spinToBytes(const QSpinBox* spin, const int mib, const std::uint64_t current)
{
    const int shown = std::clamp(bytesToMiB(current), spin->minimum(), spin->maximum());
    return shown == mib ? current : static_cast<std::uint64_t>(mib) * kMiB;
}

/** Applies the `spinToBytes` round-trip rule to a plain count. */
[[nodiscard]] std::uint32_t spinToCount(const QSpinBox* spin, const std::uint32_t current)
{
    const auto shown = std::clamp<std::int64_t>(current, spin->minimum(), spin->maximum());
    return shown == spin->value() ? current : static_cast<std::uint32_t>(spin->value());
}

[[nodiscard]] QString formatMiB(const std::uint64_t bytes, const int decimals)
{
    return QString::number(static_cast<double>(bytes) / static_cast<double>(kMiB), 'f', decimals);
}

/** Abbreviated byte count (largest binary unit, one decimal); exact bytes stay in tooltips. */
[[nodiscard]] QString formatAbbreviatedBytes(const std::uint64_t bytes)
{
    const auto scaled = [](const std::uint64_t value, const std::uint64_t unit, const char* suffix) {
        return QStringLiteral("%1 %2").arg(static_cast<double>(value) / static_cast<double>(unit), 0, 'f', 1)
                                     .arg(QString::fromLatin1(suffix));
    };
    if (bytes >= kGiB)
    {
        return scaled(bytes, kGiB, "GiB");
    }
    if (bytes >= kMiB)
    {
        return scaled(bytes, kMiB, "MiB");
    }
    if (bytes >= 1024U)
    {
        return scaled(bytes, 1024U, "KiB");
    }
    return QObject::tr("%L1 bytes").arg(static_cast<qulonglong>(bytes));
}

/** Whole GiB without decimals, otherwise one decimal. */
[[nodiscard]] QString formatGiB(const std::uint64_t bytes)
{
    if (bytes % kGiB == 0U)
    {
        return QStringLiteral("%1 GiB").arg(bytes / kGiB);
    }
    return QStringLiteral("%1 GiB").arg(static_cast<double>(bytes) / static_cast<double>(kGiB), 0, 'f', 1);
}

/** Reads a committed or currently typed spin box value without applying it. */
[[nodiscard]] int previewValue(const QSpinBox* spin)
{
    bool ok = false;
    const int typed = spin->cleanText().toInt(&ok);
    return ok ? std::clamp(typed, spin->minimum(), spin->maximum()) : spin->value();
}

void repolish(QWidget* widget)
{
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

/**
 * Configures a read-only diagnostics table. `tableRole=diagnostics` lets an
 * optional consumer theme draw the shared diagnostics grid.
 */
void configureDiagnosticsTable(QTableWidget* table)
{
    table->setProperty("tableRole", "diagnostics");
    table->verticalHeader()->hide();
    table->horizontalHeader()->setMinimumSectionSize(0);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setFocusPolicy(Qt::NoFocus);
    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    table->setMinimumWidth(0);
}

void fitTableHeight(QTableWidget* table)
{
    table->setFixedHeight(table->horizontalHeader()->sizeHint().height()
        + table->verticalHeader()->length() + 2 * table->frameWidth());
}

[[nodiscard]] QTableWidgetItem* valueItem(const QString& text)
{
    auto* item = new QTableWidgetItem(text);
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return item;
}

/** The name of a scalar field in the list of Rainbow fields. */
constexpr int kScalarFieldRole = Qt::UserRole + 1;

enum class ColorByChoice
{
    Automatic,
    OriginalRgb,
    Rainbow
};

template <typename Enum>
void setComboValue(QComboBox* combo, const Enum value)
{
    if (combo == nullptr)
    {
        return;
    }
    const int index = combo->findData(static_cast<int>(value));
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

template <typename Enum>
[[nodiscard]] Enum comboValue(const QComboBox* combo, const Enum fallback)
{
    if (combo == nullptr)
    {
        return fallback;
    }
    const QVariant value = combo->currentData();
    return value.isValid() ? static_cast<Enum>(value.toInt()) : fallback;
}

void addEnumItem(QComboBox* combo, const QString& label, const int value)
{
    combo->addItem(label, value);
}

/**
 * @brief Configures a form combo box to consume the available horizontal width.
 * @param combo Combo box whose size policy and content sizing are configured.
 * @note The form layout controls the final width so long labels do not widen the scroll page.
 */
void configureFormCombo(QComboBox* combo)
{
    if (combo == nullptr)
    {
        return;
    }

    // A long item label must not become the minimum width of the scroll page.
    // The form gives the combo the available width instead.
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(0);
    QSizePolicy policy = combo->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Expanding);
    combo->setSizePolicy(policy);
}

/**
 * @brief Configures a form layout to grow non-fixed field widgets horizontally.
 * @param form Form layout whose field growth policy is configured.
 */
void configureFormLayout(QFormLayout* form)
{
    if (form == nullptr)
    {
        return;
    }

    form->setProperty("layoutRole", "label-form");
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
}

/** @brief Creates a section layout recognized by an optional consumer theme. */
QVBoxLayout* createSectionLayout(QWidget* section)
{
    auto* layout = new QVBoxLayout(section);
    layout->setObjectName(section->objectName() + QStringLiteral("Layout"));
    layout->setProperty("layoutRole", "section");
    return layout;
}

struct RenderingPage
{
    QWidget* page;
    QVBoxLayout* layout;
    QWidget* rendering;
    QFormLayout* form;
};

/** @brief Creates matching rendering-page scaffolding with stable object names. */
[[nodiscard]] RenderingPage createRenderingPage(QWidget* parent,
                                                 const QString& prefix,
                                                 const QString& title)
{
    auto* page = new QWidget(parent);
    page->setObjectName(prefix + QStringLiteral("Page"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(prefix + QStringLiteral("PageLayout"));
    layout->setProperty("layoutRole", "page");
    auto* rendering = new QGroupBox(title, page);
    rendering->setObjectName(prefix + QStringLiteral("Rendering"));
    auto* renderingLayout = createSectionLayout(rendering);
    auto* form = new QFormLayout();
    form->setObjectName(prefix + QStringLiteral("RenderingFormLayout"));
    configureFormLayout(form);
    renderingLayout->addLayout(form);
    return {page, layout, rendering, form};
}

/**
 * Narrow-panel floor for numeric fields. With the widest form label
 * ("Maximum (mm)") and section insets, this keeps every page inside the
 * minimum panel width without horizontal scrolling; verified with the offscreen
 * test platform and macOS plain-Qt styling at 1x and 2x.
 */
constexpr int kNumericFieldMinimumWidth = 80;

QDoubleSpinBox* createScalarSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(RainbowRange::kMinimumBound, RainbowRange::kMaximumBound);
    spinBox->setDecimals(3);
    spinBox->setSingleStep(0.1);
    spinBox->setMinimumWidth(kNumericFieldMinimumWidth);
    return spinBox;
}

GraphicsDisplayRangeSpinBox* createDisplayRangeSpinBox(QWidget* parent, double minimum, double maximum)
{
    auto* spinBox = new GraphicsDisplayRangeSpinBox(parent);
    spinBox->setRange(minimum, maximum);
    spinBox->setSingleStep(0.1);
    spinBox->setMinimumWidth(kNumericFieldMinimumWidth);
    return spinBox;
}

QDoubleSpinBox* createUnitSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(GraphicsOpacity::kMinimum, GraphicsOpacity::kMaximum);
    spinBox->setDecimals(3);
    spinBox->setSingleStep(0.05);
    spinBox->setMinimumWidth(kNumericFieldMinimumWidth);
    return spinBox;
}

void setFormRowVisible(QFormLayout* form, QWidget* field, const bool visible)
{
    if (form == nullptr || field == nullptr)
    {
        return;
    }

    field->setVisible(visible);
    if (auto* label = form->labelForField(field))
    {
        label->setVisible(visible);
    }
}

[[nodiscard]] ColorByChoice colorByChoice(const GraphicsColorOptions& settings)
{
    switch (settings.colorMode)
    {
    case ColorMode::Automatic:
        return ColorByChoice::Automatic;
    case ColorMode::Original:
        return ColorByChoice::OriginalRgb;
    case ColorMode::Rainbow:
        return ColorByChoice::Rainbow;
    }

    return ColorByChoice::Automatic;
}

[[nodiscard]] QString rainbowRangeFieldLabel(const RainbowRangeKey key)
{
    switch (key)
    {
    case RainbowRangeKey::Height:
        return QObject::tr("Height / Z (mm)");
    case RainbowRangeKey::Scalar:
        return QObject::tr("Other fields (native)");
    case RainbowRangeKey::Intensity:
        return QObject::tr("Intensity (native)");
    case RainbowRangeKey::Confidence:
        return QObject::tr("Confidence (native)");
    }

    return QObject::tr("Other fields (native)");
}

[[nodiscard]] QString rainbowRangeUnit(const RainbowRangeKey key)
{
    return key == RainbowRangeKey::Height
        ? QObject::tr("mm")
        : QObject::tr("native");
}

}

GraphicsSettingsPanel::GraphicsSettingsPanel(
    const GraphicsDisplayOptions& displayOptions,
    const RangeImageDisplayOptions& rangeOptions,
    const SurfaceRenderOptions& surfaceOptions,
    const PointCloudRenderOptions& pointCloudOptions,
    QWidget* parent)
    : QWidget(parent)
    , m_displayOptions(displayOptions)
    , m_rangeOptions(rangeOptions)
    , m_surfaceOptions(surfaceOptions)
    , m_pointCloudOptions(pointCloudOptions)
{
    setObjectName(QStringLiteral("GraphicsSettingsPanel"));
    setMinimumWidth(kGraphicsSettingsDialogMinimumWidth);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    m_updatingControls = true;

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setObjectName(QStringLiteral("GraphicsSettingsPanelRootLayout"));
    rootLayout->setProperty("layoutRole", "flush");

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("GraphicsSettingsPanelTabs"));
    m_tabs->setAccessibleName(tr("Settings categories"));
    m_tabs->setTabPosition(QTabWidget::North);
    const auto addScrollablePage = [this](QWidget* page, const QString& title)
    {
        auto* scrollArea = new QScrollArea(m_tabs);
        scrollArea->setObjectName(QStringLiteral("GraphicsSettingsPageScrollArea"));
        scrollArea->setFocusPolicy(Qt::NoFocus);
        scrollArea->setFrameShape(QFrame::NoFrame);
        scrollArea->setWidgetResizable(true);
        scrollArea->viewport()->setObjectName(QStringLiteral("GraphicsSettingsPageViewport"));
        scrollArea->viewport()->setAttribute(Qt::WA_StyledBackground, true);
        page->setAttribute(Qt::WA_StyledBackground, true);
        scrollArea->setWidget(page);
        m_tabs->addTab(scrollArea, title);
    };
    addScrollablePage(createGeneralPage(m_tabs), tr("General"));
    addScrollablePage(createColorPage(m_tabs), tr("Color"));
    addScrollablePage(createSurfacePage(m_tabs), tr("Surface"));
    addScrollablePage(createPointCloudPage(m_tabs), tr("Point Cloud"));
    addScrollablePage(createDiagnosticsPage(m_tabs), tr("Diagnostics"));
    rootLayout->addWidget(m_tabs, 1);
    m_updatingControls = false;
}

QSize GraphicsSettingsPanel::sizeHint() const
{
    return QSize(480, 660);
}

void GraphicsSettingsPanel::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange
        || event->type() == QEvent::Polish)
    {
        if (m_statsTable != nullptr)
        {
            fitTableHeight(m_statsTable);
        }
        if (m_perSourceTable != nullptr && m_perSourceTable->rowCount() > 0)
        {
            fitTableHeight(m_perSourceTable);
        }
        syncFrameResourceColumnWidths();
    }
}

void GraphicsSettingsPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_statsTable != nullptr)
    {
        fitTableHeight(m_statsTable);
    }
    if (m_perSourceTable != nullptr && m_perSourceTable->rowCount() > 0)
    {
        fitTableHeight(m_perSourceTable);
    }
    syncFrameResourceColumnWidths();
}

void GraphicsSettingsPanel::setOptions(
    const GraphicsDisplayOptions& displayOptions,
    const RangeImageDisplayOptions& rangeOptions,
    const SurfaceRenderOptions& surfaceOptions,
    const PointCloudRenderOptions& pointCloudOptions)
{
    const bool preserveScalarDraft = m_imageScalarMin->property("invalid").toBool()
        && displayOptions.imageScalarAutoRange == m_displayOptions.imageScalarAutoRange
        && displayOptions.imageScalarMinimum == m_displayOptions.imageScalarMinimum
        && displayOptions.imageScalarMaximum == m_displayOptions.imageScalarMaximum;
    m_displayOptions = displayOptions;
    m_rangeOptions = rangeOptions;
    m_surfaceOptions = surfaceOptions;
    m_pointCloudOptions = pointCloudOptions;

    m_updatingControls = true;
    m_limitToMonitorRefresh->setChecked(m_displayOptions.limitToMonitorRefresh);
    populatePresentationControls();
    setComboValue(m_lengthDisplayUnit, m_displayOptions.lengthDisplayUnit);
    setComboValue(m_rainbowRangeMode, m_displayOptions.rainbowRangeMode);
    setComboValue(m_rainbowRangeField, m_selectedRainbowRangeKey);
    populateRainbowRangeControls();
    m_rainbowFirstFrame->setChecked(m_displayOptions.rainbowRangeFirstFrame);
    if (!preserveScalarDraft)
    {
        m_imageScalarAuto->setChecked(m_displayOptions.imageScalarAutoRange);
        m_imageScalarMin->populate(m_displayOptions.imageScalarMinimum);
        m_imageScalarMax->populate(m_displayOptions.imageScalarMaximum);
        m_imageScalarMin->setProperty("invalid", false);
        m_imageScalarMax->setProperty("invalid", false);
        m_imageScalarMin->setToolTip({});
        m_imageScalarMax->setToolTip({});
    }
    populateMappingControls(m_displayOptions.colorOptions, m_colorMapping);
    setComboValue(m_surfaceShading, m_surfaceOptions.shadingMode);
    m_surfaceOpacity->setValue(m_surfaceOptions.opacity);
    m_surfaceShowEdges->setChecked(m_surfaceOptions.showEdges);
    m_surfaceWireframe->setChecked(m_surfaceOptions.wireframe);
    m_surfaceBackfaceCulling->setChecked(m_surfaceOptions.backfaceCulling);
    m_pointSize->setValue(m_pointCloudOptions.pointSize);
    m_pointOpacity->setValue(m_pointCloudOptions.opacity);
    m_pointSpheres->setChecked(m_pointCloudOptions.renderPointsAsSpheres);
    m_pointLighting->setChecked(m_pointCloudOptions.lighting);
    updateMappingControls(m_colorMapping);
    updateRainbowRangeEnabled();
    m_updatingControls = false;
}

void GraphicsSettingsPanel::showGeneralPage()
{
    if (m_tabs != nullptr)
    {
        m_tabs->setCurrentIndex(0);
    }
}

void GraphicsSettingsPanel::setPresentationStats(const GraphicsPresentationStats& stats)
{
    const auto count = [](const std::uint64_t value) { return QString::number(value); };
    const auto mib = [](const std::uint64_t bytes) { return formatMiB(bytes, 1); };
    const QString values[kStatsCounterCount] = {
        count(stats.input), count(stats.coalesced), count(stats.presented),
        count(stats.staleDiscarded), count(stats.cancelled), count(stats.skipped),
        count(stats.queueDepth), count(stats.maxQueueDepth),
        count(stats.rejectedCapacity), count(stats.oversize),
        mib(stats.pendingBytes), mib(stats.peakPendingBytes),
        mib(stats.peakTransientPendingBytes), mib(stats.retainedBytes),
        count(stats.oldestPendingAgeNs / 1000000U),
        count(stats.admissionWaitCount),
        QString::number(static_cast<double>(stats.admissionWaitMaxNs) / 1.0e6, 'f', 1)};
    for (int row = 0; row < kStatsCounterCount; ++row)
        m_statsTable->item(row, 1)->setText(values[row]);

    const int rows = static_cast<int>(stats.perSource.size());
    m_perSourceSection->setVisible(rows > 0);
    if (m_perSourceTable->rowCount() != rows)
    {
        m_perSourceTable->setRowCount(rows);
        fitTableHeight(m_perSourceTable);
    }
    for (int row = 0; row < rows; ++row)
    {
        const GraphicsSourcePresentationStats& source = stats.perSource[static_cast<std::size_t>(row)];
        const QString name = source.sourceId.empty()
            ? tr("Default") : QString::fromStdString(source.sourceId);
        const QString cells[kPerSourceColumnCount] = {
            name, count(source.input), count(source.coalesced),
            count(source.rejected), count(source.presented)};
        for (int column = 0; column < kPerSourceColumnCount; ++column)
        {
            QTableWidgetItem* item = m_perSourceTable->item(row, column);
            if (item == nullptr)
            {
                item = column == 0 ? new QTableWidgetItem : valueItem({});
                if (column == 0)
                    item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
                m_perSourceTable->setItem(row, column, item);
            }
            item->setText(cells[column]);
            if (column == 0)
                item->setToolTip(cells[column]);
        }
    }
}

void GraphicsSettingsPanel::setPresentationConfigState(const GraphicsPresentationConfigState& state)
{
    m_presentationState = state;
    updatePresentationControls();
}

void GraphicsSettingsPanel::populatePresentationControls()
{
    const GraphicsPresentationConfig& presentation = m_displayOptions.presentation;
    const QSignalBlocker policyBlocker(m_presentationPolicy);
    const QSignalBlocker framesBlocker(m_maxPendingFrames);
    const QSignalBlocker pendingBlocker(m_maxPendingMiB);
    setComboValue(m_presentationPolicy, presentation.policy);
    m_maxPendingFrames->setValue(static_cast<int>(presentation.maxPendingFrames));
    m_maxPendingMiB->setValue(bytesToMiB(presentation.maxPendingBytes));
    updatePresentationControls();
}

void GraphicsSettingsPanel::readPresentationControls(GraphicsPresentationConfig& presentation) const
{
    presentation.policy = comboValue(m_presentationPolicy, presentation.policy);
    // Unedited fields keep the host value exactly, so an invalid host config is
    // still rejected by the engine instead of being silently repaired here.
    presentation.maxPendingFrames = spinToCount(m_maxPendingFrames, presentation.maxPendingFrames);
    presentation.maxPendingBytes = spinToBytes(
        m_maxPendingMiB, m_maxPendingMiB->value(), presentation.maxPendingBytes);

}

void GraphicsSettingsPanel::updatePresentationControls()
{
    const bool ordered = comboValue(m_presentationPolicy, GraphicsDisplayQueuePolicy::LatestOnly)
        == GraphicsDisplayQueuePolicy::Ordered;
    m_maxPendingFrames->setEnabled(ordered);
    const std::uint64_t capBytes = spinToBytes(m_maxPendingMiB, previewValue(m_maxPendingMiB),
                                               m_displayOptions.presentation.maxPendingBytes);
    const std::uint64_t lastBytes = m_presentationState.lastFrameBytes;
    const QString lastMiB = formatMiB(lastBytes, lastBytes < 10U * kMiB ? 1 : 0);
    // Preview with the same band rule the scheduler admits by.
    GraphicsPresentationConfig preview;
    preview.maxPendingFrames = static_cast<std::uint32_t>(m_maxPendingFrames->value());
    preview.maxPendingBytes = capBytes;
    const GraphicsFrameAdmissionBand band = graphicsFrameAdmissionBand(preview, lastBytes);
    const bool exclusive = band == GraphicsFrameAdmissionBand::Exclusive;
    // LatestOnly holds one pending frame per source.
    const std::uint64_t policyDepth = ordered
        ? static_cast<std::uint64_t>(m_maxPendingFrames->value()) : 1U;
    if (lastBytes > 0U)
    {
        const std::uint64_t depth = std::min<std::uint64_t>(
            policyDepth, graphicsEffectiveDepth(preview, lastBytes));
        m_presentationEffective->setText(
            (exclusive
                ? tr("Effective depth %1 (exclusive) for the last frame (%2 MiB) · worst-case retained %3")
                : tr("Effective depth %1 for the last frame (%2 MiB) · worst-case retained %3"))
                .arg(depth)
                .arg(lastMiB)
                .arg(formatGiB(graphicsWorstCaseRetainedBytes(preview, lastBytes))));
    }
    else
    {
        m_presentationEffective->setText(
            tr("Effective depth %1 · worst-case retained %2 before the first frame")
                .arg(policyDepth)
                .arg(formatGiB(capBytes)));
    }

    m_presentationByteCapWarning->setVisible(exclusive);
    if (exclusive)
    {
        // LatestOnly replaces its own only pending slot; Ordered admits alone.
        m_presentationByteCapWarning->setText(
            (ordered
                ? tr("Frames of %1 MiB exceed the pending cap: each is admitted alone and is "
                     "rejected while another frame is pending.")
                : tr("Frames of %1 MiB exceed the pending cap: each replaces its source's pending "
                     "frame and is rejected while another source has a frame pending."))
                .arg(lastMiB));
    }
    QString status;
    QString role = QStringLiteral("caption");
    if (m_presentationState.pending)
    {
        status = m_presentationState.pendingReason.empty()
            ? tr("Pending")
            : tr("Pending: %1").arg(QString::fromStdString(m_presentationState.pendingReason));
    }
    else
    {
        status = tr("Effective");
    }
    m_presentationStatus->setText(status);
    if (m_presentationStatus->property("textRole").toString() != role)
    {
        m_presentationStatus->setProperty("textRole", role);
        repolish(m_presentationStatus);
    }
}

void GraphicsSettingsPanel::setFrameResourceBinding(
    const bool applicable, const std::uint64_t bindingGeneration, const std::optional<std::uint64_t> peerEpoch,
    const std::uint32_t initialCapacity)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_frameResourcesApplicable == applicable && m_frameResourceRequest.bindingGeneration == bindingGeneration
        && m_frameResourceRequest.peerEpoch == peerEpoch)
    {
        return;
    }
    m_frameResourcesApplicable = applicable;
    m_frameResourceRequest = {initialCapacity == 0U ? 16U : initialCapacity, 0U, bindingGeneration, peerEpoch};
    m_frameResourceSnapshot.reset();
    m_requestedFrameCapacity->setText(QString::number(m_frameResourceRequest.requestedFrameCapacity));
    m_requestedFrameCapacity->setEnabled(applicable);
    m_applyFrameResources->setEnabled(applicable);
    m_frameResourceValidation->hide();
    refreshFrameResourceReadback();
}

bool GraphicsSettingsPanel::setFrameResourceSnapshot(const GraphicsFrameResourceSnapshot& snapshot)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!m_frameResourcesApplicable || snapshot.bindingGeneration != m_frameResourceRequest.bindingGeneration
        || snapshot.peerEpoch != m_frameResourceRequest.peerEpoch
        || snapshot.requestRevision != m_frameResourceRequest.requestRevision
        || (m_frameResourceSnapshot && snapshot.observationRevision <= m_frameResourceSnapshot->observationRevision))
    {
        return false;
    }
    m_frameResourceSnapshot = snapshot;
    refreshFrameResourceReadback();
    return true;
}

namespace
{
QFrame* createSectionDivider(QWidget* parent)
{
    auto* divider = new QFrame(parent);
    divider->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceDivider"));
    divider->setFrameShape(QFrame::HLine);
    divider->setFrameShadow(QFrame::Plain);
    divider->setFixedHeight(1);
    divider->setProperty("dividerRole", "section");
    return divider;
}

QLabel* createFrameFieldLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setProperty("textRole", "fieldName");
    label->setWordWrap(false);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return label;
}

QLabel* createFrameValueLabel(const QString& objectName, QWidget* parent)
{
    auto* value = new QLabel(parent);
    value->setObjectName(objectName);
    value->setProperty("textRole", "caption");
    value->setTextFormat(Qt::PlainText);
    value->setWordWrap(false);
    value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return value;
}

void setReadbackText(QLabel* label, const QString& text, const bool muted,
                     const QString& toolTip, const bool tabular = false)
{
    if (label->text() != text)
    {
        label->setText(text);
    }
    if (label->toolTip() != toolTip)
    {
        label->setToolTip(toolTip);
    }
    const QString role = muted ? QStringLiteral("caption") : QStringLiteral("body");
    const QString valueRole = (!muted && tabular) ? QStringLiteral("tabular") : QString();
    bool needsRepolish = false;
    if (label->property("textRole").toString() != role)
    {
        label->setProperty("textRole", role);
        needsRepolish = true;
    }
    if (label->property("valueRole").toString() != valueRole)
    {
        label->setProperty("valueRole", valueRole);
        needsRepolish = true;
    }
    if (needsRepolish)
    {
        repolish(label);
    }
}
void setStatusLine(QLabel* label, const QString& text, const QString& role)
{
    if (label->text() != text)
    {
        label->setText(text);
    }
    if (label->property("textRole").toString() != role)
    {
        label->setProperty("textRole", role);
        repolish(label);
    }
}
} // namespace

GraphicsSettingsPanel::SourceResourceGroup GraphicsSettingsPanel::createSourceResourceGroup(QWidget* parent)
{
    SourceResourceGroup group;
    group.divider = createSectionDivider(parent);
    group.divider->hide();

    group.container = new QWidget(parent);
    group.container->setObjectName(QStringLiteral("GraphicsSettingsSourceGroup"));
    auto* groupLayout = new QVBoxLayout(group.container);
    groupLayout->setContentsMargins(0, 0, 0, 0);
    groupLayout->setSpacing(6);
    groupLayout->setProperty("layoutRole", "actions");

    group.nameLabel = new QLabel(group.container);
    group.nameLabel->setObjectName(QStringLiteral("GraphicsSettingsSourceName"));
    group.nameLabel->setProperty("textRole", "sectionTitle");
    group.nameLabel->setTextFormat(Qt::PlainText);
    group.nameLabel->setWordWrap(false);
    group.nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    group.nameLabel->hide();
    groupLayout->addWidget(group.nameLabel);

    group.grid = new QGridLayout;
    group.grid->setContentsMargins(0, 0, 0, 0);
    group.grid->setHorizontalSpacing(8);
    group.grid->setVerticalSpacing(8);
    group.grid->setProperty("layoutRole", "row");
    group.grid->setColumnStretch(1, 1);

    group.receptionLabel = createFrameFieldLabel(tr("Reception"), group.container);
    group.receptionValue = createFrameValueLabel(
        QStringLiteral("GraphicsSettingsSourceReception"), group.container);
    group.grid->addWidget(group.receptionLabel, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    group.grid->addWidget(group.receptionValue, 0, 1, Qt::AlignVCenter);

    group.buffersLabel = createFrameFieldLabel(tr("Buffers"), group.container);
    group.buffersValue = createFrameValueLabel(
        QStringLiteral("GraphicsSettingsSourceBuffers"), group.container);
    group.grid->addWidget(group.buffersLabel, 1, 0, Qt::AlignLeft | Qt::AlignVCenter);
    group.grid->addWidget(group.buffersValue, 1, 1, Qt::AlignVCenter);

    group.bufferBar = new GraphicsFrameBufferBar(group.container);
    group.bufferBar->hide();
    group.grid->addWidget(group.bufferBar, 2, 0, 1, 2);

    group.copiedLabel = createFrameFieldLabel(tr("Copied frames"), group.container);
    group.copiedValue = createFrameValueLabel(
        QStringLiteral("GraphicsSettingsSourceCopiedFrames"), group.container);
    group.grid->addWidget(group.copiedLabel, 3, 0, Qt::AlignLeft | Qt::AlignVCenter);
    group.grid->addWidget(group.copiedValue, 3, 1, Qt::AlignVCenter);

    groupLayout->addLayout(group.grid);
    return group;
}

void GraphicsSettingsPanel::syncFrameResourceColumnWidths()
{
    if (m_frameResourceCapacityLabel == nullptr)
    {
        return;
    }
    const QFontMetrics metrics = m_frameResourceCapacityLabel->fontMetrics();
    int labelWidth = 0;
    for (const QString& text : {tr("Frame capacity"), tr("Reception"), tr("Buffers"),
                                tr("Copied frames"), tr("Memory"),
                                tr("Minimum (mm)"), tr("Maximum (mm)")})
    {
        labelWidth = (std::max)(labelWidth, metrics.horizontalAdvance(text) + 2);
    }
    const int rowHeight = metrics.height();

    if (m_frameResourceCapacityGrid != nullptr)
    {
        m_frameResourceCapacityGrid->setColumnMinimumWidth(0, labelWidth);
    }
    for (const auto& group : m_frameResourceSources)
    {
        if (group.grid != nullptr)
        {
            group.grid->setColumnMinimumWidth(0, labelWidth);
            group.grid->setRowMinimumHeight(0, rowHeight);
            group.grid->setRowMinimumHeight(1, rowHeight);
            const bool copiedVisible = group.copiedValue != nullptr
                && !group.copiedValue->isHidden();
            group.grid->setRowMinimumHeight(3, copiedVisible ? rowHeight : 0);
        }
    }
    if (m_frameResourceMemoryGrid != nullptr)
    {
        m_frameResourceMemoryGrid->setColumnMinimumWidth(0, labelWidth);
        m_frameResourceMemoryGrid->setRowMinimumHeight(0, rowHeight);
    }
}

void GraphicsSettingsPanel::refreshFrameResourceReadback()
{
    const GraphicsFrameResourceSnapshot empty;
    const auto& snapshot = m_frameResourceSnapshot ? *m_frameResourceSnapshot : empty;

    m_frameResourceNotApplicable->setVisible(!m_frameResourcesApplicable);
    m_frameResourceReadback->setVisible(m_frameResourcesApplicable);

    if (!m_frameResourcesApplicable)
    {
        m_frameResourceRequestStatus->hide();
    }
    else if (snapshot.requestRefused)
    {
        setStatusLine(m_frameResourceRequestStatus, tr("Not accepted by the device"),
                      QStringLiteral("error"));
        m_frameResourceRequestStatus->show();
    }
    else if (snapshot.appliedFrameCapacity.has_value()
             && *snapshot.appliedFrameCapacity < m_frameResourceRequest.requestedFrameCapacity)
    {
        setStatusLine(m_frameResourceRequestStatus,
                      tr("Applied %1 of %2")
                          .arg(*snapshot.appliedFrameCapacity)
                          .arg(m_frameResourceRequest.requestedFrameCapacity),
                      QStringLiteral("caption"));
        m_frameResourceRequestStatus->show();
    }
    else
    {
        m_frameResourceRequestStatus->hide();
    }

    const std::size_t sourceCount = snapshot.sources.size();
    const std::size_t groupCount = (std::max<std::size_t>)(1U, sourceCount);
    const bool showSourceNames = sourceCount > 1U;

    while (m_frameResourceSources.size() > groupCount)
    {
        SourceResourceGroup extra = m_frameResourceSources.back();
        m_frameResourceSources.pop_back();
        m_frameResourceSourcesLayout->removeWidget(extra.divider);
        m_frameResourceSourcesLayout->removeWidget(extra.container);
        delete extra.divider;
        delete extra.container;
    }
    bool addedGroup = false;
    while (m_frameResourceSources.size() < groupCount)
    {
        SourceResourceGroup group = createSourceResourceGroup(m_frameResourceSourcesContainer);
        m_frameResourceSourcesLayout->addWidget(group.divider);
        m_frameResourceSourcesLayout->addWidget(group.container);
        m_frameResourceSources.push_back(group);
        addedGroup = true;
    }
    if (addedGroup)
    {
        syncFrameResourceColumnWidths();
    }

    const QString dash = QStringLiteral("—");
    const QString receptionTip = tr("How delivered frames for this source were received.");
    const QString missingBuffersTip = tr("Buffer count and size are reported once buffers are allocated.");
    const QString copiedTip = tr("Frames copied into ordinary memory because fixed buffers were short, out of delivered frames.");

    const GraphicsFrameSourceSnapshot emptySource;
    for (std::size_t i = 0; i < groupCount; ++i)
    {
        auto& group = m_frameResourceSources[i];
        const GraphicsFrameSourceSnapshot& src = i < sourceCount ? snapshot.sources[i] : emptySource;

        group.divider->setVisible(i > 0U);
        group.nameLabel->setVisible(showSourceNames);
        if (showSourceNames)
        {
            const QString name = src.sourceName.empty()
                ? tr("Source %1").arg(static_cast<qulonglong>(src.sourceIndex) + 1ULL)
                : QString::fromStdString(src.sourceName);
            if (group.nameLabel->text() != name)
            {
                group.nameLabel->setText(name);
                group.nameLabel->setToolTip(name);
            }
        }

        // 1. Reception
        switch (src.receptionKind)
        {
        case GraphicsFrameReceptionKind::Direct:
            setReadbackText(group.receptionValue, tr("Direct, no copy"), false, receptionTip);
            break;
        case GraphicsFrameReceptionKind::Copy:
            setReadbackText(group.receptionValue, tr("One copy"), false, receptionTip);
            break;
        case GraphicsFrameReceptionKind::Unknown:
            setReadbackText(group.receptionValue, dash, true, receptionTip);
            break;
        }
        group.receptionLabel->setToolTip(receptionTip);

        // 2. Buffers (count x size)
        if (src.bufferCount > 0U)
        {
            const QString buffersText = src.bufferBytes > 0U
                ? QStringLiteral("%1 \u00d7 %2").arg(src.bufferCount).arg(formatAbbreviatedBytes(src.bufferBytes))
                : QString::number(src.bufferCount);
            const QString buffersToolTip = src.bufferBytes > 0U
                ? tr("%1 buffers of %2 bytes each (%3 bytes total).")
                      .arg(src.bufferCount)
                      .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(src.bufferBytes)))
                      .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(src.bufferCount * src.bufferBytes)))
                : tr("%1 buffers allocated for this source.").arg(src.bufferCount);
            setReadbackText(group.buffersValue, buffersText, false, buffersToolTip, true);
            group.buffersLabel->setToolTip(buffersToolTip);
        }
        else
        {
            setReadbackText(group.buffersValue, dash, true, missingBuffersTip, true);
            group.buffersLabel->setToolTip(missingBuffersTip);
        }

        // 3. Buffer occupancy bar (Camera / In use / Free; unknown parts omitted)
        group.bufferBar->setCounts(src.withDevice, src.inUseByReaders, src.freeBuffers);
        group.bufferBar->setVisible(group.bufferBar->hasKnownParts());

        // 4. Copied frames (shortage copies out of delivered frames; hidden in One copy mode)
        const bool showCopied = src.receptionKind != GraphicsFrameReceptionKind::Copy;
        group.copiedLabel->setVisible(showCopied);
        group.copiedValue->setVisible(showCopied);
        if (group.grid != nullptr && m_frameResourceCapacityLabel != nullptr)
        {
            group.grid->setRowMinimumHeight(3, showCopied ? m_frameResourceCapacityLabel->fontMetrics().height() : 0);
        }
        if (src.receptionKind == GraphicsFrameReceptionKind::Direct)
        {
            const QString copiedText = tr("%1 of %2")
                .arg(src.copiedOnShortageFrames)
                .arg(src.deliveredFrames);
            setReadbackText(group.copiedValue, copiedText, false, copiedTip, true);
            group.copiedLabel->setToolTip(copiedTip);
        }
        else if (showCopied)
        {
            setReadbackText(group.copiedValue, dash, true, copiedTip, true);
            group.copiedLabel->setToolTip(copiedTip);
        }
    }

    // 5. Global memory: one line, used of budget.
    const bool hasUsed = snapshot.allocatedMemoryBytes.has_value();
    const bool hasBudget = snapshot.globalMemoryBudgetBytes.has_value();
    if (hasUsed && hasBudget)
    {
        const QString text = tr("%1 of %2")
            .arg(formatAbbreviatedBytes(*snapshot.allocatedMemoryBytes),
                 formatAbbreviatedBytes(*snapshot.globalMemoryBudgetBytes));
        const QString tip = tr("Global frame memory across all sessions: %1 bytes of %2 bytes budget.")
            .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(*snapshot.allocatedMemoryBytes)),
                 QStringLiteral("%L1").arg(static_cast<qulonglong>(*snapshot.globalMemoryBudgetBytes)));
        setReadbackText(m_globalMemoryValue, text, false, tip, true);
        m_globalMemoryLabel->setToolTip(tip);
    }
    else if (hasBudget)
    {
        const QString text = tr("— of %1").arg(formatAbbreviatedBytes(*snapshot.globalMemoryBudgetBytes));
        const QString tip = tr("Global frame-memory budget across all sessions: %1 bytes.")
            .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(*snapshot.globalMemoryBudgetBytes)));
        setReadbackText(m_globalMemoryValue, text, false, tip, true);
        m_globalMemoryLabel->setToolTip(tip);
    }
    else if (hasUsed)
    {
        const QString text = formatAbbreviatedBytes(*snapshot.allocatedMemoryBytes);
        const QString tip = tr("Global frame memory allocated across all sessions: %1 bytes.")
            .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(*snapshot.allocatedMemoryBytes)));
        setReadbackText(m_globalMemoryValue, text, false, tip, true);
        m_globalMemoryLabel->setToolTip(tip);
    }
    else
    {
        const QString tip = tr("Global frame memory used out of the global budget.");
        setReadbackText(m_globalMemoryValue, dash, true, tip, true);
        m_globalMemoryLabel->setToolTip(tip);
    }
}

QWidget* GraphicsSettingsPanel::createFrameResourcesSection(QWidget* parent)
{
    auto* section = new QGroupBox(tr("Frame resources"), parent);
    section->setObjectName(QStringLiteral("GraphicsSettingsFrameResources"));
    auto* layout = createSectionLayout(section);

    m_frameResourceCapacityGrid = new QGridLayout;
    m_frameResourceCapacityGrid->setContentsMargins(0, 0, 0, 0);
    m_frameResourceCapacityGrid->setHorizontalSpacing(8);
    m_frameResourceCapacityGrid->setVerticalSpacing(8);
    m_frameResourceCapacityGrid->setProperty("layoutRole", "row");
    m_frameResourceCapacityGrid->setColumnStretch(1, 1);
    layout->addLayout(m_frameResourceCapacityGrid);

    const QString capacityTip = tr("Requested number of frame buffers for this source. "
                                   "Whole number from 1 to %1; applies on Apply.")
                                    .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(kMaximumFrameCapacity)));
    auto* capacityRow = new QWidget(section);
    auto* capacityLayout = new QHBoxLayout(capacityRow);
    capacityLayout->setContentsMargins(0, 0, 0, 0);
    capacityLayout->setSpacing(8);
    capacityLayout->setProperty("layoutRole", "row");
    m_requestedFrameCapacity = new QLineEdit(QString::number(m_frameResourceRequest.requestedFrameCapacity), capacityRow);
    m_requestedFrameCapacity->setObjectName(QStringLiteral("GraphicsSettingsRequestedFrameCapacity"));
    m_requestedFrameCapacity->setInputMethodHints(Qt::ImhDigitsOnly);
    m_requestedFrameCapacity->setToolTip(capacityTip);
    m_requestedFrameCapacity->setMinimumWidth(0);
    m_requestedFrameCapacity->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_requestedFrameCapacity->setEnabled(false);
    capacityLayout->addWidget(m_requestedFrameCapacity, 1);
    m_applyFrameResources = new QPushButton(tr("Apply"), capacityRow);
    m_applyFrameResources->setObjectName(QStringLiteral("GraphicsSettingsApplyFrameResources"));
    m_applyFrameResources->setAutoDefault(false);
    m_applyFrameResources->setDefault(false);
    m_applyFrameResources->setEnabled(false);
    capacityLayout->addWidget(m_applyFrameResources, 0);
    connect(m_applyFrameResources, &QPushButton::clicked, this, [this] { applySettings(true); });
    m_frameResourceCapacityLabel = createFrameFieldLabel(tr("Frame capacity"), section);
    m_frameResourceCapacityLabel->setToolTip(capacityTip);
    m_frameResourceCapacityLabel->setBuddy(m_requestedFrameCapacity);
    m_frameResourceCapacityGrid->addWidget(m_frameResourceCapacityLabel, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    m_frameResourceCapacityGrid->addWidget(capacityRow, 0, 1);

    m_frameResourceValidation = new QLabel(
        tr("Enter a whole number from 1 to %1.").arg(kMaximumFrameCapacity), section);
    m_frameResourceValidation->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceValidation"));
    m_frameResourceValidation->setProperty("textRole", "error");
    m_frameResourceValidation->setWordWrap(true);
    m_frameResourceValidation->hide();
    m_frameResourceCapacityGrid->addWidget(m_frameResourceValidation, 1, 1);
    connect(m_requestedFrameCapacity, &QLineEdit::textEdited, m_frameResourceValidation, &QWidget::hide);

    m_frameResourceRequestStatus = new QLabel(section);
    m_frameResourceRequestStatus->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceRequestStatus"));
    m_frameResourceRequestStatus->setProperty("textRole", "caption");
    m_frameResourceRequestStatus->setTextFormat(Qt::PlainText);
    m_frameResourceRequestStatus->setWordWrap(true);
    m_frameResourceRequestStatus->hide();
    m_frameResourceCapacityGrid->addWidget(m_frameResourceRequestStatus, 2, 1);

    m_frameResourceNotApplicable = new QLabel(tr("Not applicable"), section);
    m_frameResourceNotApplicable->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceNotApplicable"));
    m_frameResourceNotApplicable->setProperty("textRole", "caption");
    m_frameResourceNotApplicable->setWordWrap(true);
    layout->addWidget(m_frameResourceNotApplicable);

    m_frameResourceReadback = new QWidget(section);
    m_frameResourceReadback->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceReadback"));
    auto* readbackLayout = new QVBoxLayout(m_frameResourceReadback);
    readbackLayout->setContentsMargins(0, 0, 0, 0);
    readbackLayout->setSpacing(8);
    readbackLayout->setProperty("layoutRole", "row");

    m_frameResourceSourcesContainer = new QWidget(m_frameResourceReadback);
    m_frameResourceSourcesLayout = new QVBoxLayout(m_frameResourceSourcesContainer);
    m_frameResourceSourcesLayout->setContentsMargins(0, 0, 0, 0);
    m_frameResourceSourcesLayout->setSpacing(8);
    m_frameResourceSourcesLayout->setProperty("layoutRole", "row");
    readbackLayout->addWidget(m_frameResourceSourcesContainer);

    m_frameResourceMemoryDivider = createSectionDivider(m_frameResourceReadback);
    readbackLayout->addWidget(m_frameResourceMemoryDivider);

    m_frameResourceMemoryGrid = new QGridLayout;
    m_frameResourceMemoryGrid->setContentsMargins(0, 0, 0, 0);
    m_frameResourceMemoryGrid->setHorizontalSpacing(8);
    m_frameResourceMemoryGrid->setVerticalSpacing(8);
    m_frameResourceMemoryGrid->setProperty("layoutRole", "row");
    m_frameResourceMemoryGrid->setColumnStretch(1, 1);
    m_globalMemoryLabel = createFrameFieldLabel(tr("Memory"), m_frameResourceReadback);
    m_globalMemoryValue = createFrameValueLabel(
        QStringLiteral("GraphicsSettingsGlobalMemory"), m_frameResourceReadback);
    m_frameResourceMemoryGrid->addWidget(m_globalMemoryLabel, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    m_frameResourceMemoryGrid->addWidget(m_globalMemoryValue, 0, 1, Qt::AlignVCenter);
    readbackLayout->addLayout(m_frameResourceMemoryGrid);

    layout->addWidget(m_frameResourceReadback);
    syncFrameResourceColumnWidths();
    refreshFrameResourceReadback();
    return section;
}

QWidget* GraphicsSettingsPanel::createGeneralPage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsGeneralPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsGeneralPageLayout"));
    layout->setProperty("layoutRole", "page");

    auto* presentationSection = new QGroupBox(tr("Presentation"), page);
    presentationSection->setObjectName(QStringLiteral("GraphicsSettingsPresentation"));
    auto* presentationLayout = createSectionLayout(presentationSection);
    m_limitToMonitorRefresh = new QCheckBox(tr("Limit to monitor refresh"), presentationSection);
    m_limitToMonitorRefresh->setObjectName(QStringLiteral("GraphicsSettingsLimitToMonitorRefresh"));
    m_limitToMonitorRefresh->setToolTip(tr("Pace 2D image and range updates to the monitor refresh rate. "
                                         "Turn off to apply updates without the refresh-rate delay. "
                                         "Acquisition is unchanged."));
    m_limitToMonitorRefresh->setChecked(m_displayOptions.limitToMonitorRefresh);
    presentationLayout->addWidget(m_limitToMonitorRefresh);
    connect(m_limitToMonitorRefresh, &QCheckBox::toggled, this, [this](bool) { applySettings(); });

    // Display scope only: these caps bound frames waiting to be shown in this
    // view and never change how a producer or other consumer selects input.
    const QString queueScope = tr("Applies only to frames waiting for display in this view; "
                                  "it does not change how producers or other consumers select input frames.");
    auto* queueTitle = new QLabel(tr("Display frame queue"), presentationSection);
    queueTitle->setProperty("textRole", "sectionTitle");
    queueTitle->setToolTip(queueScope);
    presentationLayout->addWidget(queueTitle);
    auto* queueForm = new QFormLayout();
    queueForm->setObjectName(QStringLiteral("GraphicsSettingsPresentationFormLayout"));
    configureFormLayout(queueForm);
    queueForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    presentationLayout->addLayout(queueForm);

    m_presentationPolicy = new QComboBox(presentationSection);
    m_presentationPolicy->setObjectName(QStringLiteral("GraphicsSettingsPresentationPolicy"));
    configureFormCombo(m_presentationPolicy);
    addEnumItem(m_presentationPolicy, tr("Latest only (live)"),
                static_cast<int>(GraphicsDisplayQueuePolicy::LatestOnly));
    addEnumItem(m_presentationPolicy, tr("Ordered"),
                static_cast<int>(GraphicsDisplayQueuePolicy::Ordered));
    m_presentationPolicy->setToolTip(
        tr("Latest only keeps the newest frame waiting for display. Ordered preserves source order "
           "within the caps.") + QLatin1Char(' ') + queueScope);
    queueForm->addRow(tr("Policy"), m_presentationPolicy);

    m_maxPendingFrames = new QSpinBox(presentationSection);
    m_maxPendingFrames->setObjectName(QStringLiteral("GraphicsSettingsMaxPendingFrames"));
    m_maxPendingFrames->setRange(static_cast<int>(GraphicsPresentationConfig::kMinimumPendingFrames),
                                 static_cast<int>(GraphicsPresentationConfig::kMaximumPendingFrames));
    m_maxPendingFrames->setKeyboardTracking(false);
    m_maxPendingFrames->setToolTip(tr("Ordered queue depth. The value is ignored by Latest only."));
    queueForm->addRow(tr("Queue depth"), m_maxPendingFrames);

    m_maxPendingMiB = new QSpinBox(presentationSection);
    m_maxPendingMiB->setObjectName(QStringLiteral("GraphicsSettingsMaxPendingMiB"));
    m_maxPendingMiB->setRange(kMinPendingMiB, kMaxPendingMiB);
    m_maxPendingMiB->setSingleStep(64);
    m_maxPendingMiB->setSuffix(QStringLiteral(" MiB"));
    m_maxPendingMiB->setKeyboardTracking(false);
    m_maxPendingMiB->setToolTip(
        tr("Advanced. Total bytes of frames waiting for display across sources; 64 MiB to 16 GiB. "
           "A larger frame is admitted alone."));
    auto* pendingBytesRow = new QWidget(presentationSection);
    auto* pendingBytesLayout = new QVBoxLayout(pendingBytesRow);
    pendingBytesLayout->setProperty("layoutRole", "actions");
    pendingBytesLayout->addWidget(m_maxPendingMiB);
    m_presentationByteCapWarning = new QLabel(pendingBytesRow);
    m_presentationByteCapWarning->setObjectName(
        QStringLiteral("GraphicsSettingsPresentationByteCapWarning"));
    m_presentationByteCapWarning->setProperty("textRole", "warning");
    m_presentationByteCapWarning->setWordWrap(true);
    m_presentationByteCapWarning->setVisible(false);
    pendingBytesLayout->addWidget(m_presentationByteCapWarning);
    queueForm->addRow(tr("Pending bytes"), pendingBytesRow);

    m_presentationEffective = new QLabel(presentationSection);
    m_presentationEffective->setObjectName(QStringLiteral("GraphicsSettingsPresentationEffective"));
    m_presentationEffective->setProperty("textRole", "caption");
    m_presentationEffective->setWordWrap(true);
    m_presentationEffective->setTextInteractionFlags(Qt::TextSelectableByMouse);
    presentationLayout->addWidget(m_presentationEffective);

    auto* statusRow = new QHBoxLayout();
    auto* statusCaption = new QLabel(tr("Status"), presentationSection);
    statusCaption->setProperty("textRole", "caption");
    m_presentationStatus = new QLabel(presentationSection);
    m_presentationStatus->setObjectName(QStringLiteral("GraphicsSettingsPresentationStatus"));
    m_presentationStatus->setProperty("textRole", "caption");
    statusRow->addWidget(statusCaption);
    statusRow->addWidget(m_presentationStatus);
    statusRow->addStretch(1);
    presentationLayout->addLayout(statusRow);

    // Every committed change applies through applySettings(); typing only
    // previews the byte-cap warning so it is visible before the value applies.
    const auto changed = [this]()
    {
        updatePresentationControls();
        applySettings();
    };
    connect(m_presentationPolicy, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [changed](int) { changed(); });
    connect(m_maxPendingFrames, qOverload<int>(&QSpinBox::valueChanged),
            this, [changed](int) { changed(); });
    connect(m_maxPendingMiB, qOverload<int>(&QSpinBox::valueChanged),
            this, [changed](int) { changed(); });
    // Keyboard tracking is off, so the spin box reports typed text only through
    // its line edit; preview the warning from it without applying.
    if (auto* editor = m_maxPendingMiB->findChild<QLineEdit*>())
        connect(editor, &QLineEdit::textEdited,
                this, [this](const QString&) { updatePresentationControls(); });
    populatePresentationControls();
    layout->addWidget(presentationSection);
    layout->addWidget(createFrameResourcesSection(page));

    auto* measurementSection = new QGroupBox(tr("Measurement unit"), page);
    measurementSection->setObjectName(QStringLiteral("GraphicsSettingsMeasurementUnit"));
    auto* measurementLayout = createSectionLayout(measurementSection);

    auto* measurementForm = new QFormLayout();
    measurementForm->setObjectName(QStringLiteral("GraphicsSettingsMeasurementUnitFormLayout"));
    configureFormLayout(measurementForm);
    measurementLayout->addLayout(measurementForm);
    m_lengthDisplayUnit = new QComboBox(measurementSection);
    m_lengthDisplayUnit->setObjectName(QStringLiteral("GraphicsSettingsLengthDisplayUnit"));
    configureFormCombo(m_lengthDisplayUnit);
    addEnumItem(m_lengthDisplayUnit,
                tr("Automatic"),
                static_cast<int>(GraphicsLengthDisplayUnit::Automatic));
    addEnumItem(m_lengthDisplayUnit,
                tr("Millimeter (mm)"),
                static_cast<int>(GraphicsLengthDisplayUnit::Millimeter));
    addEnumItem(m_lengthDisplayUnit,
                tr("Micrometer (µm)"),
                static_cast<int>(GraphicsLengthDisplayUnit::Micrometer));
    addEnumItem(m_lengthDisplayUnit,
                tr("Nanometer (nm)"),
                static_cast<int>(GraphicsLengthDisplayUnit::Nanometer));
    connect(m_lengthDisplayUnit,
            qOverload<int>(&QComboBox::currentIndexChanged),
            this,
            [this](int) { applySettings(); });
    measurementForm->addRow(tr("Unit"), m_lengthDisplayUnit);
    layout->addWidget(measurementSection);

    layout->addStretch(1);
    return page;
}

QWidget* GraphicsSettingsPanel::createColorPage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsColorPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsColorPageLayout"));
    layout->setProperty("layoutRole", "page");

    layout->addWidget(createMappingEditor(QStringLiteral("GraphicsSettingsColorMapping"),
                                           m_displayOptions.colorOptions,
                                           m_colorMapping,
                                           page));

    auto* scalarSection = new QGroupBox(tr("32-bit image display range"), page);
    scalarSection->setObjectName(QStringLiteral("GraphicsSettingsImageScalarRange"));
    auto* scalarLayout=createSectionLayout(scalarSection);
    auto* scalarForm=new QFormLayout();
    scalarForm->setObjectName(QStringLiteral("GraphicsSettingsImageScalarRangeFormLayout"));
    configureFormLayout(scalarForm); scalarLayout->addLayout(scalarForm);
    m_imageScalarAuto=new QCheckBox(tr("Automatic finite range"),scalarSection);
    m_imageScalarAuto->setObjectName(QStringLiteral("GraphicsSettingsImageScalarAuto"));
    m_imageScalarMin = createDisplayRangeSpinBox(scalarSection, GraphicsDisplayOptions::kMinimumScalarEditorValue,
                                                GraphicsDisplayOptions::kMaximumScalarEditorValue);
    m_imageScalarMax = createDisplayRangeSpinBox(scalarSection, GraphicsDisplayOptions::kMinimumScalarEditorValue,
                                                GraphicsDisplayOptions::kMaximumScalarEditorValue);
    m_imageScalarMin->setObjectName(QStringLiteral("GraphicsSettingsImageScalarMinimum"));
    m_imageScalarMax->setObjectName(QStringLiteral("GraphicsSettingsImageScalarMaximum"));
    scalarForm->addRow(m_imageScalarAuto); scalarForm->addRow(tr("Minimum"),m_imageScalarMin); scalarForm->addRow(tr("Maximum"),m_imageScalarMax);
    m_imageScalarAuto->setChecked(m_displayOptions.imageScalarAutoRange);
    m_imageScalarMin->populate(m_displayOptions.imageScalarMinimum);
    m_imageScalarMax->populate(m_displayOptions.imageScalarMaximum);
    connect(m_imageScalarAuto,&QCheckBox::toggled,this,[this](bool automatic) {
        m_imageScalarMin->setEnabled(!automatic); m_imageScalarMax->setEnabled(!automatic); applySettings();
    });
    m_imageScalarMin->setEnabled(!m_displayOptions.imageScalarAutoRange); m_imageScalarMax->setEnabled(!m_displayOptions.imageScalarAutoRange);
    connect(m_imageScalarMin,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double) { applySettings(); });
    connect(m_imageScalarMax,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double) { applySettings(); });
    layout->addWidget(scalarSection);

    auto* rainbowSection = new QGroupBox(tr("Rainbow range"), page);
    rainbowSection->setObjectName(QStringLiteral("GraphicsSettingsRainbowRange"));
    auto* rainbowLayout = createSectionLayout(rainbowSection);

    m_rainbowRangeForm = new QFormLayout();
    m_rainbowRangeForm->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeFormLayout"));
    configureFormLayout(m_rainbowRangeForm);
    rainbowLayout->addLayout(m_rainbowRangeForm);
    m_rainbowRangeMode = new QComboBox(rainbowSection);
    m_rainbowRangeMode->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeMode"));
    configureFormCombo(m_rainbowRangeMode);
    addEnumItem(m_rainbowRangeMode,
                tr("Automatic"),
                static_cast<int>(GraphicsDisplayOptions::RainbowRangeMode::Automatic));
    addEnumItem(m_rainbowRangeMode,
                tr("Manual"),
                static_cast<int>(GraphicsDisplayOptions::RainbowRangeMode::Manual));
    m_rainbowRangeForm->addRow(tr("Range"), m_rainbowRangeMode);

    m_rainbowRangeField = new QComboBox(rainbowSection);
    m_rainbowRangeField->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeField"));
    configureFormCombo(m_rainbowRangeField);
    for (const RainbowRangeKey key : {RainbowRangeKey::Height,
                                      RainbowRangeKey::Intensity,
                                      RainbowRangeKey::Confidence,
                                      RainbowRangeKey::Scalar})
    {
        m_rainbowRangeField->addItem(rainbowRangeFieldLabel(key), static_cast<int>(key));
    }
    m_rainbowRangeForm->addRow(tr("Field"), m_rainbowRangeField);

    m_rainbowRangeMin = createDisplayRangeSpinBox(rainbowSection, RainbowRange::kMinimumBound,
                                                 RainbowRange::kMaximumBound);
    m_rainbowRangeMin->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeMinimum"));
    m_rainbowRangeMax = createDisplayRangeSpinBox(rainbowSection, RainbowRange::kMinimumBound,
                                                 RainbowRange::kMaximumBound);
    m_rainbowRangeMax->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeMaximum"));
    m_rainbowRangeMinLabel = new QLabel(rainbowSection);
    m_rainbowRangeMaxLabel = new QLabel(rainbowSection);
    m_rainbowRangeForm->addRow(m_rainbowRangeMinLabel, m_rainbowRangeMin);
    m_rainbowRangeForm->addRow(m_rainbowRangeMaxLabel, m_rainbowRangeMax);

    const QString rangeHelp = tr("Ranges are stored per field; Height / Z uses mm, other fields use native units.");
    rainbowSection->setToolTip(rangeHelp);
    m_rainbowRangeMode->setToolTip(rangeHelp);
    m_rainbowRangeField->setToolTip(rangeHelp);
    m_rainbowRangeMin->setToolTip(rangeHelp);
    m_rainbowRangeMax->setToolTip(rangeHelp);

    m_rainbowFirstFrame = new QCheckBox(tr("Lock range to first frame"),
                                        rainbowSection);
    m_rainbowFirstFrame->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeFirstFrame"));
    rainbowLayout->addWidget(m_rainbowFirstFrame);

    connect(m_rainbowRangeMode,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int)
            {
                updateRainbowRangeEnabled();
                applySettings();
            });
    connect(m_rainbowRangeMin,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_rainbowRangeMax,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_rainbowRangeField,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int)
            {
                m_selectedRainbowRangeKey = comboValue(m_rainbowRangeField,
                                                        RainbowRangeKey::Height);
                m_updatingControls = true;
                populateRainbowRangeControls();
                m_updatingControls = false;
                applySettings();
            });
    connect(m_rainbowFirstFrame, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });

    layout->addWidget(rainbowSection);
    layout->addStretch(1);
    populateRainbowRangeControls();
    updateRainbowRangeEnabled();
    return page;
}

QWidget* GraphicsSettingsPanel::createDiagnosticsPage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsDiagnosticsPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsDiagnosticsPageLayout"));
    layout->setProperty("layoutRole", "page");

    auto* diagnosticsSection = new QGroupBox(tr("Presentation diagnostics"), page);
    diagnosticsSection->setObjectName(QStringLiteral("GraphicsSettingsPresentationDiagnostics"));
    auto* diagnosticsLayout = createSectionLayout(diagnosticsSection);
    const QString diagnosticsHelp = tr("Frame delivery counters. Applied frames are not GPU render counts.");
    diagnosticsSection->setToolTip(diagnosticsHelp);
    const QStringList counterNames = {tr("Input"), tr("Coalesced"), tr("Applied"),
        tr("Dropped: stale"), tr("Dropped: cancelled"), tr("Skipped"), tr("Pending"), tr("Peak pending"),
        tr("Rejected: capacity"), tr("Rejected: oversize"), tr("Pending MiB"), tr("Peak MiB"),
        tr("Peak transient MiB"), tr("Retained MiB"), tr("Oldest pending age (ms)"),
        tr("Admission wait (count)"), tr("Admission wait (max ms)")};
    Q_ASSERT(counterNames.size() == kStatsCounterCount);
    m_statsTable = new QTableWidget(kStatsCounterCount, 2, diagnosticsSection);
    m_statsTable->setObjectName(QStringLiteral("GraphicsSettingsPresentationStatsTable"));
    m_statsTable->setHorizontalHeaderLabels({tr("Counter"), tr("Value")});
    m_statsTable->setToolTip(diagnosticsHelp);
    m_statsTable->horizontalHeaderItem(0)->setToolTip(diagnosticsHelp);
    configureDiagnosticsTable(m_statsTable);
    m_statsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_statsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    for (int row = 0; row < counterNames.size(); ++row) {
        auto* label = new QTableWidgetItem(counterNames[row]);
        label->setToolTip(counterNames[row]);
        label->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        m_statsTable->setItem(row, 0, label);
        m_statsTable->setItem(row, 1, valueItem(QStringLiteral("0")));
    }
    fitTableHeight(m_statsTable);
    diagnosticsLayout->addWidget(m_statsTable);

    m_perSourceSection = new QWidget(diagnosticsSection);
    m_perSourceSection->setObjectName(QStringLiteral("GraphicsSettingsPresentationPerSource"));
    auto* perSourceLayout = new QVBoxLayout(m_perSourceSection);
    perSourceLayout->setProperty("layoutRole", "actions");
    auto* perSourceTitle = new QLabel(tr("Per source"), m_perSourceSection);
    perSourceTitle->setProperty("textRole", "sectionTitle");
    perSourceLayout->addWidget(perSourceTitle);
    m_perSourceTable = new QTableWidget(0, kPerSourceColumnCount, m_perSourceSection);
    m_perSourceTable->setObjectName(QStringLiteral("GraphicsSettingsPresentationPerSourceTable"));
    m_perSourceTable->setHorizontalHeaderLabels(
        {tr("Source"), tr("Input"), tr("Coalesced"), tr("Rejected"), tr("Presented")});
    configureDiagnosticsTable(m_perSourceTable);
    m_perSourceTable->horizontalHeader()->setStretchLastSection(false);
    m_perSourceTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < kPerSourceColumnCount; ++column)
        m_perSourceTable->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    m_perSourceTable->setWordWrap(false);
    m_perSourceTable->setTextElideMode(Qt::ElideRight);
    fitTableHeight(m_perSourceTable);
    perSourceLayout->addWidget(m_perSourceTable);
    m_perSourceSection->setVisible(false);
    diagnosticsLayout->addWidget(m_perSourceSection);
    auto* resetCounters = new QPushButton(tr("Reset counters"), diagnosticsSection);
    resetCounters->setObjectName(QStringLiteral("GraphicsSettingsResetPresentationStats"));
    resetCounters->setAutoDefault(false);
    resetCounters->setDefault(false);
    resetCounters->setToolTip(tr("Reset delivery counters without clearing frames or analysis results. Pending frames remain queued."));
    diagnosticsLayout->addWidget(resetCounters, 0, Qt::AlignRight);
    connect(resetCounters, &QPushButton::clicked, this, &GraphicsSettingsPanel::presentationStatsResetRequested);
    layout->addWidget(diagnosticsSection);
    layout->addStretch(1);
    return page;
}

QWidget* GraphicsSettingsPanel::createMappingEditor(const QString& objectName,
                                                    const GraphicsColorOptions& settings,
                                                    MappingControls& controls,
                                                    QWidget* parent)
{
    auto* section = new QGroupBox(tr("Color"), parent);
    section->setObjectName(objectName);
    auto* layout = createSectionLayout(section);

    auto* colorForm = new QFormLayout();
    colorForm->setObjectName(objectName + QStringLiteral("FormLayout"));
    configureFormLayout(colorForm);
    layout->addLayout(colorForm);
    controls.form = colorForm;
    controls.colorBy = new QComboBox(section);
    controls.colorBy->setObjectName(objectName + QStringLiteral("ColorBy"));
    configureFormCombo(controls.colorBy);
    addEnumItem(controls.colorBy,
                tr("Automatic"),
                static_cast<int>(ColorByChoice::Automatic));
    addEnumItem(controls.colorBy,
                tr("Original RGB"),
                static_cast<int>(ColorByChoice::OriginalRgb));
    addEnumItem(controls.colorBy,
                tr("Rainbow"),
                static_cast<int>(ColorByChoice::Rainbow));
    controls.colorBy->setToolTip(
        tr("Automatic uses RGB when available; otherwise it uses the selected Rainbow field."));
    colorForm->addRow(tr("Color by"), controls.colorBy);

    controls.rainbowField = new QComboBox(section);
    controls.rainbowField->setObjectName(objectName + QStringLiteral("RainbowField"));
    configureFormCombo(controls.rainbowField);
    colorForm->addRow(tr("Rainbow field"), controls.rainbowField);

    const QString mappingHelp = tr("Shared by Range 2D, Surface, and Point Cloud. Automatic uses RGB when available; otherwise it uses the selected Rainbow field.");
    section->setToolTip(mappingHelp);
    controls.colorBy->setToolTip(mappingHelp);
    controls.rainbowField->setToolTip(mappingHelp);

    populateMappingControls(settings, controls);
    connect(controls.colorBy,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                updateMappingControls(controls);
                applySettings();
            });
    connect(controls.rainbowField,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                updateMappingControls(controls);
                applySettings();
            });
    updateMappingControls(controls);
    return section;
}

QWidget* GraphicsSettingsPanel::createSurfacePage(QWidget* parent)
{
    const auto [page, layout, rendering, form] = createRenderingPage(
        parent, QStringLiteral("GraphicsSettingsSurface"), tr("Surface rendering"));
    m_surfaceShading = new QComboBox(rendering);
    m_surfaceShading->setObjectName(QStringLiteral("GraphicsSettingsSurfaceShading"));
    configureFormCombo(m_surfaceShading);
    addEnumItem(m_surfaceShading, tr("Flat"), static_cast<int>(SurfaceShadingMode::Flat));
    addEnumItem(m_surfaceShading, tr("Gouraud"), static_cast<int>(SurfaceShadingMode::Gouraud));
    addEnumItem(m_surfaceShading, tr("Phong"), static_cast<int>(SurfaceShadingMode::Phong));
    setComboValue(m_surfaceShading, m_surfaceOptions.shadingMode);
    form->addRow(tr("Shading"), m_surfaceShading);

    m_surfaceOpacity = createUnitSpinBox(rendering);
    m_surfaceOpacity->setObjectName(QStringLiteral("GraphicsSettingsSurfaceOpacity"));
    m_surfaceOpacity->setValue(m_surfaceOptions.opacity);
    form->addRow(tr("Opacity"), m_surfaceOpacity);
    m_surfaceShowEdges = new QCheckBox(tr("Show edges"), rendering);
    m_surfaceShowEdges->setObjectName(QStringLiteral("GraphicsSettingsSurfaceShowEdges"));
    m_surfaceShowEdges->setChecked(m_surfaceOptions.showEdges);
    form->addRow(m_surfaceShowEdges);
    m_surfaceWireframe = new QCheckBox(tr("Wireframe"), rendering);
    m_surfaceWireframe->setObjectName(QStringLiteral("GraphicsSettingsSurfaceWireframe"));
    m_surfaceWireframe->setChecked(m_surfaceOptions.wireframe);
    form->addRow(m_surfaceWireframe);
    m_surfaceBackfaceCulling = new QCheckBox(tr("Backface culling"), rendering);
    m_surfaceBackfaceCulling->setObjectName(QStringLiteral("GraphicsSettingsSurfaceBackfaceCulling"));
    m_surfaceBackfaceCulling->setChecked(m_surfaceOptions.backfaceCulling);
    form->addRow(m_surfaceBackfaceCulling);
    connect(m_surfaceShading,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applySettings(); });
    connect(m_surfaceOpacity,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_surfaceShowEdges, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    connect(m_surfaceWireframe, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    connect(m_surfaceBackfaceCulling, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    layout->addWidget(rendering);
    layout->addStretch(1);
    return page;
}

QWidget* GraphicsSettingsPanel::createPointCloudPage(QWidget* parent)
{
    const auto [page, layout, rendering, form] = createRenderingPage(
        parent, QStringLiteral("GraphicsSettingsPointCloud"), tr("Point cloud rendering"));
    m_pointSize = createScalarSpinBox(rendering);
    m_pointSize->setObjectName(QStringLiteral("GraphicsSettingsPointCloudPointSize"));
    m_pointSize->setRange(PointCloudAppearance::kMinimumPointSize, PointCloudAppearance::kMaximumPointSize);
    m_pointSize->setValue(m_pointCloudOptions.pointSize);
    form->addRow(tr("Point size"), m_pointSize);
    m_pointOpacity = createUnitSpinBox(rendering);
    m_pointOpacity->setObjectName(QStringLiteral("GraphicsSettingsPointCloudOpacity"));
    m_pointOpacity->setValue(m_pointCloudOptions.opacity);
    form->addRow(tr("Opacity"), m_pointOpacity);
    m_pointSpheres = new QCheckBox(tr("Render points as spheres"), rendering);
    m_pointSpheres->setObjectName(QStringLiteral("GraphicsSettingsPointCloudSpheres"));
    m_pointSpheres->setChecked(m_pointCloudOptions.renderPointsAsSpheres);
    form->addRow(m_pointSpheres);
    m_pointLighting = new QCheckBox(tr("Lighting"), rendering);
    m_pointLighting->setObjectName(QStringLiteral("GraphicsSettingsPointCloudLighting"));
    m_pointLighting->setChecked(m_pointCloudOptions.lighting);
    form->addRow(m_pointLighting);
    connect(m_pointSize,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_pointOpacity,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_pointSpheres, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    connect(m_pointLighting, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    layout->addWidget(rendering);
    layout->addStretch(1);
    return page;
}

void GraphicsSettingsPanel::populateMappingControls(const GraphicsColorOptions& settings,
                                                    MappingControls& controls)
{
    setComboValue(controls.colorBy, colorByChoice(settings));
    populateRainbowFields(settings, controls);
}

void GraphicsSettingsPanel::populateRainbowFields(const ScalarFieldChoice& choice, const MappingControls& controls)
{
    const QSignalBlocker blocker(controls.rainbowField);
    controls.rainbowField->clear();
    const auto add = [&](const QString& label, const ScalarFieldChoice& item) {
        const int index = controls.rainbowField->count();
        addEnumItem(controls.rainbowField, label, static_cast<int>(item.scalarSource));
        controls.rainbowField->setItemData(index, QString::fromStdString(item.scalarField), kScalarFieldRole);
        if (item == choice) controls.rainbowField->setCurrentIndex(index);
        return item == choice;
    };
    bool isListed = add(tr("Height / Z"), {ScalarFieldSource::Height, {}});
    isListed = add(tr("Intensity"), {ScalarFieldSource::Intensity, {}}) || isListed;
    isListed = add(tr("Confidence"), {ScalarFieldSource::Confidence, {}}) || isListed;
    for (const std::string& name : m_scalarFields)
        isListed = add(QString::fromStdString(name), {ScalarFieldSource::Scalar, name}) || isListed;
    // The choice stays chosen although the current frame does not have the field.
    if (!isListed)
    {
        const int index = controls.rainbowField->count();
        add(choice.scalarField.empty() ? tr("Selected channel") : QString::fromStdString(choice.scalarField), choice);
        if (auto* model = qobject_cast<QStandardItemModel*>(controls.rainbowField->model()))
            if (QStandardItem* item = model->item(index))
            {
                item->setEnabled(false);
                item->setToolTip(tr("Not present in the shown frame"));
            }
    }
}

void GraphicsSettingsPanel::setScalarFields(std::vector<std::string> names)
{
    // An open list must not change under the pointer.
    if (names == m_scalarFields || m_colorMapping.rainbowField->view()->isVisible()) return;
    m_scalarFields = std::move(names);
    populateRainbowFields(m_displayOptions.colorOptions, m_colorMapping);
}

void GraphicsSettingsPanel::readMappingControls(const MappingControls& controls,
                                                GraphicsColorOptions& settings) const
{
    const ColorByChoice choice = comboValue(controls.colorBy, ColorByChoice::Automatic);
    switch (choice)
    {
    case ColorByChoice::Automatic:
        settings.colorMode = ColorMode::Automatic;
        break;
    case ColorByChoice::OriginalRgb:
        settings.colorMode = ColorMode::Original;
        break;
    case ColorByChoice::Rainbow:
        settings.colorMode = ColorMode::Rainbow;
        settings.scalarSource = comboValue(controls.rainbowField, settings.scalarSource);
        settings.scalarField = controls.rainbowField->currentData(kScalarFieldRole).toString().toStdString();
        break;
    }
}

void GraphicsSettingsPanel::updateMappingControls(const MappingControls& controls) const
{
    const bool rainbow = comboValue(controls.colorBy, ColorByChoice::Automatic)
        == ColorByChoice::Rainbow;
    setFormRowVisible(controls.form, controls.rainbowField, rainbow);
}

void GraphicsSettingsPanel::populateRainbowRangeControls()
{
    if (m_rainbowRangeField == nullptr || m_rainbowRangeMin == nullptr
        || m_rainbowRangeMax == nullptr)
    {
        return;
    }

    m_selectedRainbowRangeKey = comboValue(m_rainbowRangeField,
                                           RainbowRangeKey::Height);
    const auto& range = m_displayOptions.rainbowManualRanges.at(m_selectedRainbowRangeKey);
    m_rainbowRangeMin->populate(range.minimum);
    m_rainbowRangeMax->populate(range.maximum);
    if (m_rainbowRangeMinLabel != nullptr)
    {
        m_rainbowRangeMinLabel->setText(tr("Minimum (%1)")
                                            .arg(rainbowRangeUnit(m_selectedRainbowRangeKey)));
    }
    if (m_rainbowRangeMaxLabel != nullptr)
    {
        m_rainbowRangeMaxLabel->setText(tr("Maximum (%1)")
                                            .arg(rainbowRangeUnit(m_selectedRainbowRangeKey)));
    }
}

void GraphicsSettingsPanel::updateRainbowRangeEnabled() const
{
    const auto mode = comboValue(m_rainbowRangeMode,
                                 GraphicsDisplayOptions::RainbowRangeMode::Automatic);
    const bool manual = mode == GraphicsDisplayOptions::RainbowRangeMode::Manual;
    setFormRowVisible(m_rainbowRangeForm, m_rainbowRangeField, manual);
    setFormRowVisible(m_rainbowRangeForm, m_rainbowRangeMin, manual);
    setFormRowVisible(m_rainbowRangeForm, m_rainbowRangeMax, manual);
    if (m_rainbowFirstFrame != nullptr)
    {
        m_rainbowFirstFrame->setEnabled(!manual);
    }
}

void GraphicsSettingsPanel::applySettings(const bool applyFrameResources)
{
    if (m_updatingControls)
    {
        return;
    }

    if (applyFrameResources)
    {
        if (!m_frameResourcesApplicable) return;
        const auto text = m_requestedFrameCapacity->text();
        const bool decimal = !text.isEmpty() && std::all_of(text.begin(), text.end(), [](const QChar digit) {
            return digit >= u'0' && digit <= u'9';
        });
        bool converted = false;
        const auto capacity = text.toULongLong(&converted, 10);
        const bool valid = decimal && converted && capacity > 0U
            && capacity <= kMaximumFrameCapacity;
        m_frameResourceValidation->setVisible(!valid);
        if (!valid)
        {
            m_frameResourceRequestStatus->hide();
        }
        if (!valid || capacity == m_frameResourceRequest.requestedFrameCapacity
            || m_frameResourceRequest.requestRevision == (std::numeric_limits<std::uint64_t>::max)())
        {
            return;
        }
        m_frameResourceRequest.requestedFrameCapacity = static_cast<std::uint32_t>(capacity);
        ++m_frameResourceRequest.requestRevision;
        m_frameResourceSnapshot.reset();
        refreshFrameResourceReadback();
        emit frameResourceRequestApplied(m_frameResourceRequest);
        return;
    }

    auto scalarCandidate = m_displayOptions;
    scalarCandidate.imageScalarAutoRange = m_imageScalarAuto->isChecked();
    scalarCandidate.imageScalarMinimum = m_imageScalarMin->read(m_displayOptions.imageScalarMinimum);
    scalarCandidate.imageScalarMaximum = m_imageScalarMax->read(m_displayOptions.imageScalarMaximum);
    const bool scalarValid = graphicsDisplayOptionsInvalidField(scalarCandidate) == nullptr
        && (scalarCandidate.imageScalarAutoRange
            || (m_imageScalarMin->hasAcceptableInput() && m_imageScalarMax->hasAcceptableInput()));
    const QString scalarError = scalarValid ? QString() : tr("Minimum must be less than maximum.");
    m_imageScalarMin->setToolTip(scalarError);
    m_imageScalarMax->setToolTip(scalarError);
    m_imageScalarMin->setProperty("invalid", !scalarValid);
    m_imageScalarMax->setProperty("invalid", !scalarValid);

    m_displayOptions.limitToMonitorRefresh = m_limitToMonitorRefresh->isChecked();
    readPresentationControls(m_displayOptions.presentation);
    m_displayOptions.lengthDisplayUnit = comboValue(
        m_lengthDisplayUnit,
        GraphicsLengthDisplayUnit::Automatic);
    if (scalarValid)
    {
        m_displayOptions.imageScalarAutoRange = scalarCandidate.imageScalarAutoRange;
        m_displayOptions.imageScalarMinimum = scalarCandidate.imageScalarMinimum;
        m_displayOptions.imageScalarMaximum = scalarCandidate.imageScalarMaximum;
        m_imageScalarMin->acceptDisplayed();
        m_imageScalarMax->acceptDisplayed();
    }
    m_displayOptions.rainbowRangeMode = comboValue(
        m_rainbowRangeMode,
        GraphicsDisplayOptions::RainbowRangeMode::Automatic);
    m_selectedRainbowRangeKey = comboValue(m_rainbowRangeField,
                                           RainbowRangeKey::Height);
    auto& manualRange = m_displayOptions.rainbowManualRanges.at(m_selectedRainbowRangeKey);
    manualRange.minimum = m_rainbowRangeMin->read(manualRange.minimum);
    manualRange.maximum = m_rainbowRangeMax->read(manualRange.maximum);
    m_rainbowRangeMin->acceptDisplayed();
    m_rainbowRangeMax->acceptDisplayed();
    m_displayOptions.rainbowRangeFirstFrame = m_rainbowFirstFrame->isChecked();

    readMappingControls(m_colorMapping, m_displayOptions.colorOptions);
    const auto applyColorOptions = [this](ColorMappingSettings& options)
    {
        static_cast<GraphicsColorOptions&>(options) = m_displayOptions.colorOptions;
    };
    applyColorOptions(m_rangeOptions);
    applyColorOptions(m_surfaceOptions);
    applyColorOptions(m_pointCloudOptions);

    m_surfaceOptions.shadingMode = comboValue(m_surfaceShading, m_surfaceOptions.shadingMode);
    m_surfaceOptions.opacity = m_surfaceOpacity->value();
    m_surfaceOptions.showEdges = m_surfaceShowEdges->isChecked();
    m_surfaceOptions.wireframe = m_surfaceWireframe->isChecked();
    m_surfaceOptions.backfaceCulling = m_surfaceBackfaceCulling->isChecked();

    m_pointCloudOptions.pointSize = m_pointSize->value();
    m_pointCloudOptions.opacity = m_pointOpacity->value();
    m_pointCloudOptions.renderPointsAsSpheres = m_pointSpheres->isChecked();
    m_pointCloudOptions.lighting = m_pointLighting->isChecked();

    emit settingsApplied(m_displayOptions,
                          m_rangeOptions,
                          m_surfaceOptions,
                          m_pointCloudOptions);
}
