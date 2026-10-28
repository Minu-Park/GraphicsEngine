#include "GraphicsSettingsPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QFormLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QScrollArea>
#include <QSizePolicy>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
constexpr int kGraphicsSettingsPanelMinimumWidth = 288;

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

QDoubleSpinBox* createScalarSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(RainbowRange::kMinimumBound, RainbowRange::kMaximumBound);
    spinBox->setDecimals(3);
    spinBox->setSingleStep(0.1);
    spinBox->setMinimumWidth(112);
    return spinBox;
}

QDoubleSpinBox* createUnitSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(GraphicsOpacity::kMinimum, GraphicsOpacity::kMaximum);
    spinBox->setDecimals(3);
    spinBox->setSingleStep(0.05);
    spinBox->setMinimumWidth(112);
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

[[nodiscard]] int displayModeTabIndex(const GraphicsDisplayMode mode)
{
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
    case GraphicsDisplayMode::Range2D:
        return 1;
    case GraphicsDisplayMode::Surface3D:
        return 2;
    case GraphicsDisplayMode::PointCloud3D:
        return 3;
    }

    return 0;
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
    closeIcon.addFile(QStringLiteral(":/Resources/icon/close-window-outline-48.png"),
                      QSize(16, 16),
                      QIcon::Normal,
                      QIcon::Off);
    closeIcon.addFile(QStringLiteral(":/Resources/icon/close-window-rounded-48.png"),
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
    m_displayOptions = displayOptions;
    m_rangeOptions = rangeOptions;
    m_surfaceOptions = surfaceOptions;
    m_pointCloudOptions = pointCloudOptions;

    m_updatingControls = true;
    m_limitToMonitorRefresh->setChecked(m_displayOptions.limitToMonitorRefresh);
    setComboValue(m_lengthDisplayUnit, m_displayOptions.lengthDisplayUnit);
    setComboValue(m_rainbowRangeMode, m_displayOptions.rainbowRangeMode);
    setComboValue(m_rainbowRangeField, m_selectedRainbowRangeKey);
    populateRainbowRangeControls();
    m_rainbowFirstFrame->setChecked(m_displayOptions.rainbowRangeFirstFrame);
    m_imageScalarAuto->setChecked(m_displayOptions.imageScalarAutoRange);
    m_imageScalarMin->setValue(m_displayOptions.imageScalarMinimum);
    m_imageScalarMax->setValue(m_displayOptions.imageScalarMaximum);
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

void GraphicsSettingsPanel::setActiveDisplayMode(const GraphicsDisplayMode mode)
{
    if (m_tabs == nullptr)
    {
        return;
    }

    const int tabIndex = displayModeTabIndex(mode);
    if (m_tabs->currentIndex() != tabIndex)
    {
        m_tabs->setCurrentIndex(tabIndex);
    }
}

void GraphicsSettingsPanel::setPresentationStats(const GraphicsPresentationStats& stats)
{
    const std::uint64_t values[] = {stats.input, stats.coalesced, stats.presented,
        stats.staleDiscarded, stats.cancelled, stats.skipped, stats.queueDepth, stats.maxQueueDepth};
    for (int row = 0; row < 8; ++row)
        m_statsTable->item(row, 1)->setText(QString::number(values[row]));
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
    layout->addWidget(presentationSection);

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
    m_statsTable = new QTableWidget(8, 2, diagnosticsSection);
    m_statsTable->setObjectName(QStringLiteral("GraphicsSettingsPresentationStatsTable"));
    m_statsTable->setHorizontalHeaderLabels({tr("Counter"), tr("Value")});
    m_statsTable->setToolTip(diagnosticsHelp);
    m_statsTable->horizontalHeaderItem(0)->setToolTip(diagnosticsHelp);
    m_statsTable->verticalHeader()->hide();
    m_statsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_statsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_statsTable->horizontalHeader()->setMinimumSectionSize(0);
    m_statsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_statsTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_statsTable->setFocusPolicy(Qt::NoFocus);
    m_statsTable->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_statsTable->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_statsTable->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_statsTable->setMinimumWidth(0);
    const QStringList counterNames = {tr("Input"), tr("Coalesced"), tr("Applied"),
        tr("Dropped: stale"), tr("Dropped: cancelled"), tr("Skipped"), tr("Pending"), tr("Peak pending")};
    for (int row = 0; row < counterNames.size(); ++row) {
        auto* label = new QTableWidgetItem(counterNames[row]);
        label->setToolTip(counterNames[row]);
        label->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        m_statsTable->setItem(row, 0, label);
        auto* value = new QTableWidgetItem(QStringLiteral("0"));
        value->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_statsTable->setItem(row, 1, value);
    }
    m_statsTable->setFixedHeight(m_statsTable->horizontalHeader()->sizeHint().height()
        + m_statsTable->verticalHeader()->length() + 2 * m_statsTable->frameWidth());
    diagnosticsLayout->addWidget(m_statsTable);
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

void GraphicsSettingsPanel::applySettings()
{
    if (m_updatingControls)
    {
        return;
    }

    if(!m_imageScalarAuto->isChecked() && m_imageScalarMin->value()>=m_imageScalarMax->value()) return;

    m_displayOptions.limitToMonitorRefresh = m_limitToMonitorRefresh->isChecked();
    m_displayOptions.lengthDisplayUnit = comboValue(
        m_lengthDisplayUnit,
        GraphicsLengthDisplayUnit::Automatic);
    m_displayOptions.imageScalarAutoRange=m_imageScalarAuto->isChecked();
    m_displayOptions.imageScalarMinimum=m_imageScalarMin->value();
    m_displayOptions.imageScalarMaximum=m_imageScalarMax->value();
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
