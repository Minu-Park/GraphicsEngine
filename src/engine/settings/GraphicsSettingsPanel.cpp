#include "GraphicsSettingsPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QScrollArea>
#include <QSizePolicy>
#include <QTabWidget>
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

    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
}

QDoubleSpinBox* createScalarSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(-1.0e12, 1.0e12);
    spinBox->setDecimals(3);
    spinBox->setSingleStep(0.1);
    spinBox->setMinimumWidth(112);
    return spinBox;
}

QDoubleSpinBox* createUnitSpinBox(QWidget* parent)
{
    auto* spinBox = new QDoubleSpinBox(parent);
    spinBox->setRange(0.0, 1.0);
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
        return 0;
    case GraphicsDisplayMode::Surface3D:
        return 1;
    case GraphicsDisplayMode::PointCloud3D:
        return 2;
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

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("GraphicsSettingsPanelHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setObjectName(QStringLiteral("GraphicsSettingsPanelHeaderLayout"));

    auto* title = new QLabel(tr("Graphics Settings"), header);
    title->setObjectName(QStringLiteral("GraphicsSettingsPanelTitle"));
    headerLayout->addWidget(title);
    headerLayout->addStretch(1);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("GraphicsSettingsPanelCloseButton"));
    closeButton->setAutoRaise(true);
    closeButton->setFocusPolicy(Qt::NoFocus);
    QIcon closeIcon;
    closeIcon.addFile(QStringLiteral(":/Resources/Icons/icons8-close-window-48.png"),
                      QSize(16, 16),
                      QIcon::Normal,
                      QIcon::Off);
    closeIcon.addFile(QStringLiteral(":/Resources/Icons/icons8-close-window-48-hover.png"),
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
    addScrollablePage(createGeneralPage(m_tabs), tr("Display"));
    addScrollablePage(createSurfacePage(m_tabs), tr("Surface"));
    addScrollablePage(createPointCloudPage(m_tabs), tr("Point Cloud"));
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
    m_statsInput->setText(QString::number(stats.input));
    m_statsCoalesced->setText(QString::number(stats.coalesced));
    m_statsPresented->setText(QString::number(stats.presented));
    m_statsStale->setText(QString::number(stats.staleDiscarded));
    m_statsCancelled->setText(QString::number(stats.cancelled));
    m_statsSkipped->setText(QString::number(stats.skipped));
    m_statsQueueDepth->setText(QString::number(stats.queueDepth));
    m_statsMaxQueueDepth->setText(QString::number(stats.maxQueueDepth));
}

QWidget* GraphicsSettingsPanel::createGeneralPage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsDisplayPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsDisplayPageLayout"));

    auto* presentationSection = new QWidget(page);
    presentationSection->setObjectName(QStringLiteral("GraphicsSettingsPresentation"));
    auto* presentationLayout = new QVBoxLayout(presentationSection);
    auto* presentationTitle = new QLabel(tr("Presentation"), presentationSection);
    presentationTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    presentationLayout->addWidget(presentationTitle);
    m_limitToMonitorRefresh = new QCheckBox(tr("Limit to monitor refresh rate"), presentationSection);
    m_limitToMonitorRefresh->setObjectName(QStringLiteral("GraphicsSettingsLimitToMonitorRefresh"));
    m_limitToMonitorRefresh->setToolTip(tr("Pace 2D image and range updates to the monitor refresh rate. "
                                         "Turn off to apply updates without the refresh-rate delay. "
                                         "Acquisition is unchanged."));
    m_limitToMonitorRefresh->setChecked(m_displayOptions.limitToMonitorRefresh);
    presentationLayout->addWidget(m_limitToMonitorRefresh);
    connect(m_limitToMonitorRefresh, &QCheckBox::toggled, this, [this](bool) { applySettings(); });
    layout->addWidget(presentationSection);

    auto* measurementSection = new QWidget(page);
    measurementSection->setObjectName(QStringLiteral("GraphicsSettingsMeasurementUnit"));
    auto* measurementLayout = new QVBoxLayout(measurementSection);
    measurementLayout->setObjectName(QStringLiteral("GraphicsSettingsMeasurementUnitLayout"));
    auto* measurementTitle = new QLabel(tr("Measurement unit"), measurementSection);
    measurementTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    measurementLayout->addWidget(measurementTitle);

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

    layout->addWidget(createMappingEditor(QStringLiteral("GraphicsSettingsColorMapping"),
                                           m_displayOptions.colorOptions,
                                           m_colorMapping,
                                           page));

    auto* scalarSection=new QWidget(page);
    scalarSection->setObjectName(QStringLiteral("GraphicsSettingsImageScalarRange"));
    auto* scalarLayout=new QVBoxLayout(scalarSection);
    auto* scalarTitle=new QLabel(tr("32-bit image display range"),scalarSection);
    scalarTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle")); scalarLayout->addWidget(scalarTitle);
    auto* scalarForm=new QFormLayout(); configureFormLayout(scalarForm); scalarLayout->addLayout(scalarForm);
    m_imageScalarAuto=new QCheckBox(tr("Automatic finite range"),scalarSection);
    m_imageScalarAuto->setObjectName(QStringLiteral("GraphicsSettingsImageScalarAuto"));
    m_imageScalarMin=createScalarSpinBox(scalarSection); m_imageScalarMax=createScalarSpinBox(scalarSection);
    m_imageScalarMin->setRange(-1e38,1e38); m_imageScalarMax->setRange(-1e38,1e38);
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

    auto* rainbowSection = new QWidget(page);
    rainbowSection->setObjectName(QStringLiteral("GraphicsSettingsRainbowRange"));
    auto* rainbowLayout = new QVBoxLayout(rainbowSection);
    rainbowLayout->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeLayout"));
    auto* title = new QLabel(tr("Rainbow range"), rainbowSection);
    title->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    rainbowLayout->addWidget(title);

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

    auto* note = new QLabel(tr("Ranges are stored per field; Height / Z uses mm, other fields use native units."),
                            rainbowSection);
    note->setObjectName(QStringLiteral("GraphicsSettingsRainbowRangeNote"));
    note->setWordWrap(true);
    rainbowLayout->addWidget(note);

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
    auto* diagnosticsSection = new QWidget(page);
    diagnosticsSection->setObjectName(QStringLiteral("GraphicsSettingsPresentationDiagnostics"));
    auto* diagnosticsLayout = new QVBoxLayout(diagnosticsSection);
    auto* diagnosticsTitle = new QLabel(tr("Presentation diagnostics"), diagnosticsSection);
    diagnosticsTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    diagnosticsLayout->addWidget(diagnosticsTitle);
    auto* diagnosticsDescription = new QLabel(tr("Frame delivery counters. Applied frames are not GPU render counts."), diagnosticsSection);
    diagnosticsDescription->setWordWrap(true);
    diagnosticsLayout->addWidget(diagnosticsDescription);
    auto* diagnosticsForm = new QFormLayout();
    configureFormLayout(diagnosticsForm);
    diagnosticsLayout->addLayout(diagnosticsForm);
    const auto addCounter = [&](const QString& title, const QString& objectName)
    {
        auto* value = new QLabel(QStringLiteral("0"), diagnosticsSection);
        value->setObjectName(objectName);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        diagnosticsForm->addRow(title, value);
        return value;
    };
    m_statsInput = addCounter(tr("Input"), QStringLiteral("GraphicsSettingsStatsInput"));
    m_statsCoalesced = addCounter(tr("Coalesced"), QStringLiteral("GraphicsSettingsStatsCoalesced"));
    m_statsPresented = addCounter(tr("Applied"), QStringLiteral("GraphicsSettingsStatsPresented"));
    m_statsStale = addCounter(tr("Dropped: stale"), QStringLiteral("GraphicsSettingsStatsStale"));
    m_statsCancelled = addCounter(tr("Dropped: cancelled"), QStringLiteral("GraphicsSettingsStatsCancelled"));
    m_statsSkipped = addCounter(tr("Skipped"), QStringLiteral("GraphicsSettingsStatsSkipped"));
    m_statsQueueDepth = addCounter(tr("Pending"), QStringLiteral("GraphicsSettingsStatsQueueDepth"));
    m_statsMaxQueueDepth = addCounter(tr("Peak pending"), QStringLiteral("GraphicsSettingsStatsMaxQueueDepth"));
    layout->addWidget(diagnosticsSection);
    layout->addStretch(1);
    populateRainbowRangeControls();
    updateRainbowRangeEnabled();
    return page;
}

QWidget* GraphicsSettingsPanel::createMappingEditor(const QString& objectName,
                                                    const GraphicsColorOptions& settings,
                                                    MappingControls& controls,
                                                    QWidget* parent)
{
    auto* section = new QWidget(parent);
    section->setObjectName(objectName);
    auto* layout = new QVBoxLayout(section);
    layout->setObjectName(objectName + QStringLiteral("Layout"));
    auto* sectionTitle = new QLabel(tr("Color"), section);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    layout->addWidget(sectionTitle);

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

    auto* note = new QLabel(
        tr("Shared by Range 2D, Surface, and Point Cloud. Automatic uses RGB when available; otherwise it uses the selected Rainbow field."),
        section);
    note->setObjectName(objectName + QStringLiteral("Note"));
    note->setWordWrap(true);
    layout->addWidget(note);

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
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsSurfacePage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsSurfacePageLayout"));

    auto* rendering = new QWidget(page);
    rendering->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRendering"));
    auto* renderingLayout = new QVBoxLayout(rendering);
    renderingLayout->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRenderingLayout"));
    auto* sectionTitle = new QLabel(tr("Surface rendering"), rendering);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    renderingLayout->addWidget(sectionTitle);
    auto* form = new QFormLayout();
    form->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRenderingFormLayout"));
    configureFormLayout(form);
    renderingLayout->addLayout(form);
    m_surfaceShading = new QComboBox(rendering);
    m_surfaceShading->setObjectName(QStringLiteral("GraphicsSettingsSurfaceShading"));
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
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsPointCloudPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsPointCloudPageLayout"));

    auto* rendering = new QWidget(page);
    rendering->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRendering"));
    auto* renderingLayout = new QVBoxLayout(rendering);
    renderingLayout->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRenderingLayout"));
    auto* sectionTitle = new QLabel(tr("Point cloud rendering"), rendering);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    renderingLayout->addWidget(sectionTitle);
    auto* form = new QFormLayout();
    form->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRenderingFormLayout"));
    configureFormLayout(form);
    renderingLayout->addLayout(form);
    m_pointSize = createScalarSpinBox(rendering);
    m_pointSize->setObjectName(QStringLiteral("GraphicsSettingsPointCloudPointSize"));
    m_pointSize->setRange(1.0, 100.0);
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
