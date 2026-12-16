#include "GraphicsSettingsPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QSizePolicy>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <climits>
#include <limits>
#include <cstdint>

namespace
{
constexpr int kGraphicsSettingsPanelMinimumWidth = 288;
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
        return QObject::tr("Scalar field (native)");
    case RainbowRangeKey::Intensity:
        return QObject::tr("Intensity (native)");
    case RainbowRangeKey::Confidence:
        return QObject::tr("Confidence (native)");
    }

    return QObject::tr("Scalar field (native)");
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
    setMinimumWidth(kGraphicsSettingsPanelMinimumWidth);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    m_updatingControls = true;

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setObjectName(QStringLiteral("GraphicsSettingsPanelRootLayout"));
    rootLayout->setProperty("layoutRole", "flush");

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("GraphicsSettingsPanelHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setObjectName(QStringLiteral("GraphicsSettingsPanelHeaderLayout"));
    headerLayout->setProperty("layoutRole", "header");

    auto* title = new QLabel(tr("Graphics Settings"), header);
    title->setObjectName(QStringLiteral("GraphicsSettingsPanelTitle"));
    headerLayout->addWidget(title);
    headerLayout->addStretch(1);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("GraphicsSettingsPanelCloseButton"));
    closeButton->setAutoRaise(true);
    closeButton->setFocusPolicy(Qt::NoFocus);
    QIcon closeIcon;
    closeIcon.addFile(QStringLiteral(":/DesignSystem/icon/close-window-outline-48.png"),
                      QSize(16, 16),
                      QIcon::Normal,
                      QIcon::Off);
    closeIcon.addFile(QStringLiteral(":/DesignSystem/icon/close-window-rounded-48.png"),
                      QSize(16, 16),
                      QIcon::Active,
                      QIcon::Off);
    closeButton->setIcon(closeIcon);
    if (closeIcon.isNull())
    {
        closeButton->setText(QStringLiteral("×"));
    }
    closeButton->setIconSize(QSize(16, 16));
    closeButton->setToolTip(tr("Close settings"));
    headerLayout->addWidget(closeButton);
    connect(closeButton, &QToolButton::clicked, this, &GraphicsSettingsPanel::closeRequested);
    rootLayout->addWidget(header);

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("GraphicsSettingsPanelTabs"));
    m_tabs->setTabPosition(QTabWidget::North);
    const auto addScrollablePage = [this](QWidget* page, const QString& title)
    {
        auto* scrollArea = new QScrollArea(m_tabs);
        scrollArea->setObjectName(QStringLiteral("GraphicsSettingsPageScrollArea"));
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
        m_imageScalarMin->setValue(m_displayOptions.imageScalarMinimum);
        m_imageScalarMax->setValue(m_displayOptions.imageScalarMaximum);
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
    m_pointRecenter->setChecked(m_pointCloudOptions.recenterCoordinates);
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

void GraphicsSettingsPanel::refreshFrameResourceReadback()
{
    const GraphicsFrameResourceSnapshot empty;
    const auto& snapshot = m_frameResourceSnapshot ? *m_frameResourceSnapshot : empty;

    // One caption replaces the readback rows only when every value is missing;
    // a partial snapshot keeps the aligned rows with a muted dash. Hidden rows
    // keep the "Unavailable" fallback text for programmatic readers.
    const bool hasAnyValue = snapshot.effectiveFrameCapacity.has_value() || snapshot.allocatedBuffers.has_value()
        || snapshot.availableBuffers.has_value() || snapshot.globalMemoryBudgetBytes.has_value()
        || snapshot.allocatedMemoryBytes.has_value();
    const bool showRows = m_frameResourcesApplicable && hasAnyValue;
    m_frameResourceNotApplicable->setVisible(!m_frameResourcesApplicable);
    m_frameResourceUnavailable->setVisible(m_frameResourcesApplicable && !hasAnyValue);
    if (m_frameResourcesApplicable && !hasAnyValue)
    {
        m_frameResourceUnavailable->setText(snapshot.scopeLabel.empty()
            ? tr("Values unavailable until the class binding is ready.")
            : tr("Scope: %1 — values unavailable until the binding is ready.")
                  .arg(QString::fromStdString(snapshot.scopeLabel)));
    }
    const QPair<QLabel*, QLabel*> rows[] = {
        {m_frameResourceScopeLabel, m_frameResourceScope},
        {m_effectiveFrameCapacityLabel, m_effectiveFrameCapacity},
        {m_allocatedFrameBuffersLabel, m_allocatedFrameBuffers},
        {m_availableFrameBuffersLabel, m_availableFrameBuffers},
        {m_globalFrameBudgetLabel, m_globalFrameBudget},
        {m_globalFrameChargeLabel, m_globalFrameCharge}};
    for (const auto& [label, value] : rows)
    {
        label->setVisible(showRows);
        value->setVisible(showRows);
    }

    const QString missing = showRows ? QStringLiteral("—") : tr("Unavailable");
    const QString missingTip = tr("Not yet reported by the bound class.");
    const auto setCount = [&](QLabel* label, QLabel* value, const std::optional<std::uint64_t> number,
                              const QString& tip) {
        value->setText(number ? QString::number(*number) : missing);
        const QString& toolTip = number ? tip : missingTip;
        value->setToolTip(toolTip);
        label->setToolTip(toolTip);
    };
    const auto setBytes = [&](QLabel* label, QLabel* value, const std::optional<std::uint64_t> bytes,
                              const QString& meaning) {
        value->setText(bytes ? formatAbbreviatedBytes(*bytes) : missing);
        const QString toolTip = bytes
            ? tr("%1: %2.").arg(meaning, tr("%L1 bytes").arg(static_cast<qulonglong>(*bytes)))
            : missingTip;
        value->setToolTip(toolTip);
        label->setToolTip(toolTip);
    };

    // The single-line value can clip a long scope label in a narrow panel, so
    // the tooltip always carries the full readback text.
    const QString scopeTip = snapshot.scopeLabel.empty()
        ? missingTip
        : tr("%1\n%2").arg(tr("Which binding the readback belongs to."),
                            QString::fromStdString(snapshot.scopeLabel));
    m_frameResourceScope->setText(snapshot.scopeLabel.empty() ? missing
                                                              : QString::fromStdString(snapshot.scopeLabel));
    m_frameResourceScope->setToolTip(scopeTip);
    m_frameResourceScopeLabel->setToolTip(m_frameResourceScope->toolTip());
    setCount(m_effectiveFrameCapacityLabel, m_effectiveFrameCapacity, snapshot.effectiveFrameCapacity,
             tr("Buffers this class may actually hold after the global budget is applied."));
    setCount(m_allocatedFrameBuffersLabel, m_allocatedFrameBuffers, snapshot.allocatedBuffers,
             tr("Buffers currently allocated for this class."));
    setCount(m_availableFrameBuffersLabel, m_availableFrameBuffers, snapshot.availableBuffers,
             tr("Allocated buffers not currently holding a frame."));
    setBytes(m_globalFrameBudgetLabel, m_globalFrameBudget, snapshot.globalMemoryBudgetBytes,
             tr("Global frame-memory budget for all classes"));
    setBytes(m_globalFrameChargeLabel, m_globalFrameCharge, snapshot.allocatedMemoryBytes,
             tr("Frame memory allocated across all classes"));
}

QWidget* GraphicsSettingsPanel::createFrameResourcesSection(QWidget* parent)
{
    auto* section = new QGroupBox(tr("Frame resources"), parent);
    section->setObjectName(QStringLiteral("GraphicsSettingsFrameResources"));
    auto* layout = createSectionLayout(section);
    // One aligned grid: single-line labels (full meaning in tooltips), the
    // input + Apply and every read-only value share the value column.
    auto* form = new QGridLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(8);
    form->setColumnStretch(1, 1);
    layout->addLayout(form);
    int row = 0;

    const auto fieldLabel = [&section](const QString& text, const QString& toolTip) {
        auto* label = new QLabel(text, section);
        label->setProperty("textRole", "fieldName");
        label->setWordWrap(false);
        label->setToolTip(toolTip);
        return label;
    };

    const QString capacityTip = tr("Requested number of frame buffers for this class. "
                                   "Whole number from 1 to %1; applies on Apply.")
                                    .arg(QStringLiteral("%L1").arg(static_cast<qulonglong>(kMaximumFrameCapacity)));
    auto* capacityRow = new QWidget(section);
    auto* capacityLayout = new QHBoxLayout(capacityRow);
    capacityLayout->setContentsMargins(0, 0, 0, 0);
    capacityLayout->setSpacing(8);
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
    m_applyFrameResources->setEnabled(false);
    capacityLayout->addWidget(m_applyFrameResources, 0);
    connect(m_applyFrameResources, &QPushButton::clicked, this, [this] { applySettings(true); });
    form->addWidget(fieldLabel(tr("Frame capacity"), capacityTip), row, 0);
    form->addWidget(capacityRow, row++, 1);

    m_frameResourceValidation = new QLabel(
        tr("Enter a whole number from 1 to %1.").arg(kMaximumFrameCapacity), section);
    m_frameResourceValidation->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceValidation"));
    m_frameResourceValidation->setProperty("textRole", "error");
    m_frameResourceValidation->setWordWrap(true);
    m_frameResourceValidation->hide();
    form->addWidget(m_frameResourceValidation, row++, 1);
    connect(m_requestedFrameCapacity, &QLineEdit::textEdited, m_frameResourceValidation, &QWidget::hide);

    m_frameResourceNotApplicable = new QLabel(tr("Not applicable"), section);
    m_frameResourceNotApplicable->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceNotApplicable"));
    m_frameResourceNotApplicable->setProperty("textRole", "caption");
    m_frameResourceNotApplicable->setWordWrap(true);
    form->addWidget(m_frameResourceNotApplicable, row++, 0, 1, 2);

    m_frameResourceUnavailable = new QLabel(section);
    m_frameResourceUnavailable->setObjectName(QStringLiteral("GraphicsSettingsFrameResourceUnavailable"));
    m_frameResourceUnavailable->setProperty("textRole", "caption");
    m_frameResourceUnavailable->setWordWrap(true);
    m_frameResourceUnavailable->setToolTip(tr("Effective capacity, buffer counts and global memory are reported here "
                                               "once the class binding exists."));
    form->addWidget(m_frameResourceUnavailable, row++, 0, 1, 2);

    const auto addReadback = [&section, form, &row](const QString& name, const QString& labelText,
                                                    QLabel*& labelOut) {
        labelOut = new QLabel(labelText, section);
        labelOut->setProperty("textRole", "fieldName");
        labelOut->setWordWrap(false);
        auto* value = new QLabel(section);
        value->setObjectName(name);
        value->setProperty("textRole", "caption");
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(false);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addWidget(labelOut, row, 0);
        form->addWidget(value, row++, 1);
        return value;
    };
    m_frameResourceScope = addReadback(QStringLiteral("GraphicsSettingsFrameResourceScope"), tr("Scope"),
                                       m_frameResourceScopeLabel);
    m_effectiveFrameCapacity = addReadback(QStringLiteral("GraphicsSettingsEffectiveFrameCapacity"),
                                           tr("Effective capacity"), m_effectiveFrameCapacityLabel);
    m_allocatedFrameBuffers = addReadback(QStringLiteral("GraphicsSettingsAllocatedFrameBuffers"),
                                          tr("Allocated buffers"), m_allocatedFrameBuffersLabel);
    m_availableFrameBuffers = addReadback(QStringLiteral("GraphicsSettingsAvailableFrameBuffers"),
                                          tr("Available buffers"), m_availableFrameBuffersLabel);
    m_globalFrameBudget = addReadback(QStringLiteral("GraphicsSettingsGlobalFrameBudget"), tr("Memory budget"),
                                      m_globalFrameBudgetLabel);
    m_globalFrameCharge = addReadback(QStringLiteral("GraphicsSettingsGlobalFrameCharge"), tr("Memory allocated"),
                                      m_globalFrameChargeLabel);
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
    m_imageScalarMin=createScalarSpinBox(scalarSection); m_imageScalarMax=createScalarSpinBox(scalarSection);
    m_imageScalarMin->setRange(GraphicsDisplayOptions::kMinimumScalarEditorValue, GraphicsDisplayOptions::kMaximumScalarEditorValue); m_imageScalarMax->setRange(GraphicsDisplayOptions::kMinimumScalarEditorValue, GraphicsDisplayOptions::kMaximumScalarEditorValue);
    m_imageScalarMin->setObjectName(QStringLiteral("GraphicsSettingsImageScalarMinimum"));
    m_imageScalarMax->setObjectName(QStringLiteral("GraphicsSettingsImageScalarMaximum"));
    scalarForm->addRow(m_imageScalarAuto); scalarForm->addRow(tr("Minimum"),m_imageScalarMin); scalarForm->addRow(tr("Maximum"),m_imageScalarMax);
    m_imageScalarAuto->setChecked(m_displayOptions.imageScalarAutoRange);
    m_imageScalarMin->setValue(m_displayOptions.imageScalarMinimum);
    m_imageScalarMax->setValue(m_displayOptions.imageScalarMaximum);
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
                                      RainbowRangeKey::Confidence})
    {
        m_rainbowRangeField->addItem(rainbowRangeFieldLabel(key), static_cast<int>(key));
    }
    m_rainbowRangeForm->addRow(tr("Field"), m_rainbowRangeField);

    m_rainbowRangeMin = createScalarSpinBox(rainbowSection);
    m_rainbowRangeMin->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeMinimum"));
    m_rainbowRangeMax = createScalarSpinBox(rainbowSection);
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
    addEnumItem(controls.rainbowField,
                tr("Height / Z"),
                static_cast<int>(ScalarFieldSource::Height));
    addEnumItem(controls.rainbowField,
                tr("Intensity"),
                static_cast<int>(ScalarFieldSource::Intensity));
    addEnumItem(controls.rainbowField,
                tr("Confidence"),
                static_cast<int>(ScalarFieldSource::Confidence));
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
    m_pointRecenter = new QCheckBox(tr("Recenter coordinates"), rendering);
    m_pointRecenter->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRecenterCoordinates"));
    m_pointRecenter->setToolTip(
        tr("Stops points far from the origin from jittering when the camera moves. "
           "Each new frame takes longer to upload, so leave it off for live streams near the origin."));
    m_pointRecenter->setChecked(m_pointCloudOptions.recenterCoordinates);
    form->addRow(m_pointRecenter);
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
    connect(m_pointRecenter, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    layout->addWidget(rendering);
    layout->addStretch(1);
    return page;
}

void GraphicsSettingsPanel::populateMappingControls(const GraphicsColorOptions& settings,
                                                    MappingControls& controls)
{
    setComboValue(controls.colorBy, colorByChoice(settings));
    setComboValue(controls.rainbowField, settings.scalarSource);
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
    m_rainbowRangeMin->setValue(range.minimum);
    m_rainbowRangeMax->setValue(range.maximum);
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
    scalarCandidate.imageScalarMinimum = m_imageScalarMin->value();
    scalarCandidate.imageScalarMaximum = m_imageScalarMax->value();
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
    }
    m_displayOptions.rainbowRangeMode = comboValue(
        m_rainbowRangeMode,
        GraphicsDisplayOptions::RainbowRangeMode::Automatic);
    m_selectedRainbowRangeKey = comboValue(m_rainbowRangeField,
                                           RainbowRangeKey::Height);
    auto& manualRange = m_displayOptions.rainbowManualRanges.at(m_selectedRainbowRangeKey);
    manualRange.minimum = m_rainbowRangeMin->value();
    manualRange.maximum = m_rainbowRangeMax->value();
    m_displayOptions.rainbowRangeFirstFrame = m_rainbowFirstFrame->isChecked();

    readMappingControls(m_colorMapping, m_displayOptions.colorOptions);
    const auto applyColorOptions = [this](ColorMappingSettings& options)
    {
        options.colorMode = m_displayOptions.colorOptions.colorMode;
        options.scalarSource = m_displayOptions.colorOptions.scalarSource;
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
    m_pointCloudOptions.recenterCoordinates = m_pointRecenter->isChecked();

    emit settingsApplied(m_displayOptions,
                          m_rangeOptions,
                          m_surfaceOptions,
                          m_pointCloudOptions);
}
