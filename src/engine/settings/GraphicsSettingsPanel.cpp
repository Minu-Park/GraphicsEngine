#include "GraphicsSettingsPanel.h"

#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
constexpr int kGraphicsSettingsPanelMinimumWidth = 288;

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

void setColorButton(QPushButton* button, const std::array<double, 3>& color)
{
    if (button == nullptr)
    {
        return;
    }

    const QColor value = QColor::fromRgbF(std::clamp(color[0], 0.0, 1.0),
                                          std::clamp(color[1], 0.0, 1.0),
                                          std::clamp(color[2], 0.0, 1.0));
    button->setProperty("colorValue", value);
    button->setText(value.name(QColor::HexRgb));
}

[[nodiscard]] std::array<double, 3> colorButtonValue(const QPushButton* button,
                                                      const std::array<double, 3>& fallback)
{
    if (button == nullptr)
    {
        return fallback;
    }

    const QColor value = button->property("colorValue").value<QColor>();
    if (!value.isValid())
    {
        return fallback;
    }
    return {value.redF(), value.greenF(), value.blueF()};
}

void addEnumItem(QComboBox* combo, const QString& label, const int value)
{
    combo->addItem(label, value);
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
    addScrollablePage(createRangePage(m_tabs), tr("Range 2D"));
    addScrollablePage(createSurfacePage(m_tabs), tr("Surface"));
    addScrollablePage(createPointCloudPage(m_tabs), tr("Point Cloud"));
    rootLayout->addWidget(m_tabs, 1);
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
    m_fitOnUpdate->setChecked(m_displayOptions.fitOnUpdate);
    populateMappingControls(m_surfaceOptions, m_surfaceMapping);
    setComboValue(m_surfaceShading, m_surfaceOptions.shadingMode);
    m_surfaceOpacity->setValue(m_surfaceOptions.opacity);
    m_surfaceShowEdges->setChecked(m_surfaceOptions.showEdges);
    m_surfaceWireframe->setChecked(m_surfaceOptions.wireframe);
    populateMappingControls(m_pointCloudOptions, m_pointCloudMapping);
    m_pointSize->setValue(m_pointCloudOptions.pointSize);
    m_pointOpacity->setValue(m_pointCloudOptions.opacity);
    populateMappingControls(m_rangeOptions, m_rangeMapping);
    updateMappingEnabled(m_surfaceMapping);
    updateMappingEnabled(m_pointCloudMapping);
    updateMappingEnabled(m_rangeMapping);
    m_updatingControls = false;
}

QWidget* GraphicsSettingsPanel::createGeneralPage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsDisplayPage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsDisplayPageLayout"));
    m_fitOnUpdate = new QCheckBox(tr("Fit view when data updates"), page);
    m_fitOnUpdate->setObjectName(QStringLiteral("GraphicsSettingsFitOnUpdate"));
    m_fitOnUpdate->setChecked(m_displayOptions.fitOnUpdate);
    connect(m_fitOnUpdate, &QCheckBox::toggled,
            this, [this](bool) { applySettings(); });
    layout->addWidget(m_fitOnUpdate);
    layout->addStretch(1);
    return page;
}

QWidget* GraphicsSettingsPanel::createMappingEditor(const QString& objectName,
                                                    const ColorMappingSettings& settings,
                                                    MappingControls& controls,
                                                    QWidget* parent)
{
    auto* section = new QWidget(parent);
    section->setObjectName(objectName);
    auto* layout = new QVBoxLayout(section);
    layout->setObjectName(objectName + QStringLiteral("Layout"));
    auto* sectionTitle = new QLabel(tr("Color mapping"), section);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    layout->addWidget(sectionTitle);
    auto* form = new QFormLayout();
    form->setObjectName(objectName + QStringLiteral("FormLayout"));
    controls.form = form;
    layout->addLayout(form);

    controls.colorSource = new QComboBox(section);
    controls.colorSource->setObjectName(objectName + QStringLiteral("ColorSource"));
    addEnumItem(controls.colorSource, tr("Automatic"), static_cast<int>(ColorSource::Auto));
    addEnumItem(controls.colorSource, tr("RGB"), static_cast<int>(ColorSource::Rgb));
    addEnumItem(controls.colorSource, tr("Scalar"), static_cast<int>(ColorSource::Scalar));
    addEnumItem(controls.colorSource, tr("Height"), static_cast<int>(ColorSource::Height));
    addEnumItem(controls.colorSource, tr("Solid"), static_cast<int>(ColorSource::Solid));
    form->addRow(tr("Color source"), controls.colorSource);

    controls.scalarSource = new QComboBox(section);
    controls.scalarSource->setObjectName(objectName + QStringLiteral("ScalarSource"));
    addEnumItem(controls.scalarSource, tr("Selected scalar"), static_cast<int>(ScalarFieldSource::Scalar));
    addEnumItem(controls.scalarSource, tr("Intensity"), static_cast<int>(ScalarFieldSource::Intensity));
    addEnumItem(controls.scalarSource, tr("Confidence"), static_cast<int>(ScalarFieldSource::Confidence));
    form->addRow(tr("Scalar field"), controls.scalarSource);

    controls.colorMap = new QComboBox(section);
    controls.colorMap->setObjectName(objectName + QStringLiteral("ColorMap"));
    addEnumItem(controls.colorMap, tr("Rainbow"), static_cast<int>(ColorMap::Rainbow));
    addEnumItem(controls.colorMap, tr("Turbo"), static_cast<int>(ColorMap::Turbo));
    addEnumItem(controls.colorMap, tr("Viridis"), static_cast<int>(ColorMap::Viridis));
    addEnumItem(controls.colorMap, tr("Grayscale"), static_cast<int>(ColorMap::Grayscale));
    form->addRow(tr("Color map"), controls.colorMap);

    controls.scalarRangeMode = new QComboBox(section);
    controls.scalarRangeMode->setObjectName(objectName + QStringLiteral("ScalarRangeMode"));
    addEnumItem(controls.scalarRangeMode, tr("Per frame"), static_cast<int>(ScalarRangeMode::FrameAuto));
    addEnumItem(controls.scalarRangeMode, tr("First frame"), static_cast<int>(ScalarRangeMode::FirstFrame));
    addEnumItem(controls.scalarRangeMode, tr("Fixed"), static_cast<int>(ScalarRangeMode::Fixed));
    form->addRow(tr("Scalar range"), controls.scalarRangeMode);

    controls.fixedMin = createScalarSpinBox(section);
    controls.fixedMin->setObjectName(objectName + QStringLiteral("FixedMin"));
    controls.fixedMax = createScalarSpinBox(section);
    controls.fixedMax->setObjectName(objectName + QStringLiteral("FixedMax"));
    form->addRow(tr("Fixed minimum"), controls.fixedMin);
    form->addRow(tr("Fixed maximum"), controls.fixedMax);

    controls.missingDataFallback = new QComboBox(section);
    controls.missingDataFallback->setObjectName(objectName + QStringLiteral("MissingDataFallback"));
    addEnumItem(controls.missingDataFallback, tr("Automatic"), static_cast<int>(MissingColorDataFallback::Auto));
    addEnumItem(controls.missingDataFallback, tr("Height"), static_cast<int>(MissingColorDataFallback::Height));
    addEnumItem(controls.missingDataFallback, tr("Solid color"), static_cast<int>(MissingColorDataFallback::Solid));
    addEnumItem(controls.missingDataFallback, tr("Invalid color"), static_cast<int>(MissingColorDataFallback::Invalid));
    form->addRow(tr("Missing data fallback"), controls.missingDataFallback);

    controls.solidColor = new QPushButton(section);
    controls.solidColor->setObjectName(objectName + QStringLiteral("SolidColor"));
    controls.invalidColor = new QPushButton(section);
    controls.invalidColor->setObjectName(objectName + QStringLiteral("InvalidColor"));
    form->addRow(tr("Solid color"), controls.solidColor);
    form->addRow(tr("Invalid color"), controls.invalidColor);

    populateMappingControls(settings, controls);
    connect(controls.colorSource,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                if (comboValue(controls.colorSource, ColorSource::Auto) == ColorSource::Scalar
                    && controls.scalarSourceValue == ScalarFieldSource::Height)
                {
                    controls.scalarSourceValue = ScalarFieldSource::Scalar;
                }
                updateMappingEnabled(controls);
                applySettings();
            });
    connect(controls.scalarSource,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                controls.scalarSourceValue = comboValue(controls.scalarSource,
                                                        controls.scalarSourceValue);
                updateMappingEnabled(controls);
                applySettings();
            });
    connect(controls.colorMap,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applySettings(); });
    connect(controls.scalarRangeMode,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                updateMappingEnabled(controls);
                applySettings();
            });
    connect(controls.fixedMin,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(controls.fixedMax,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(controls.missingDataFallback,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this, &controls](int)
            {
                updateMappingEnabled(controls);
                applySettings();
            });
    connect(controls.solidColor, &QPushButton::clicked, this,
            [this, button = controls.solidColor]() { chooseColor(button); });
    connect(controls.invalidColor, &QPushButton::clicked, this,
            [this, button = controls.invalidColor]() { chooseColor(button); });
    updateMappingEnabled(controls);
    return section;
}

QWidget* GraphicsSettingsPanel::createSurfacePage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsSurfacePage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsSurfacePageLayout"));
    layout->addWidget(createMappingEditor(QStringLiteral("GraphicsSettingsSurfaceMapping"),
                                           m_surfaceOptions,
                                           m_surfaceMapping,
                                           page));

    auto* rendering = new QWidget(page);
    rendering->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRendering"));
    auto* renderingLayout = new QVBoxLayout(rendering);
    renderingLayout->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRenderingLayout"));
    auto* sectionTitle = new QLabel(tr("Surface rendering"), rendering);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    renderingLayout->addWidget(sectionTitle);
    auto* form = new QFormLayout();
    form->setObjectName(QStringLiteral("GraphicsSettingsSurfaceRenderingFormLayout"));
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
    layout->addWidget(createMappingEditor(QStringLiteral("GraphicsSettingsPointCloudMapping"),
                                           m_pointCloudOptions,
                                           m_pointCloudMapping,
                                           page));

    auto* rendering = new QWidget(page);
    rendering->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRendering"));
    auto* renderingLayout = new QVBoxLayout(rendering);
    renderingLayout->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRenderingLayout"));
    auto* sectionTitle = new QLabel(tr("Point cloud rendering"), rendering);
    sectionTitle->setObjectName(QStringLiteral("GraphicsSettingsSectionTitle"));
    renderingLayout->addWidget(sectionTitle);
    auto* form = new QFormLayout();
    form->setObjectName(QStringLiteral("GraphicsSettingsPointCloudRenderingFormLayout"));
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
    connect(m_pointSize,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    connect(m_pointOpacity,
            qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { applySettings(); });
    layout->addWidget(rendering);
    layout->addStretch(1);
    return page;
}

QWidget* GraphicsSettingsPanel::createRangePage(QWidget* parent)
{
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("GraphicsSettingsRangePage"));
    auto* layout = new QVBoxLayout(page);
    layout->setObjectName(QStringLiteral("GraphicsSettingsRangePageLayout"));
    layout->addWidget(createMappingEditor(QStringLiteral("GraphicsSettingsRangeMapping"),
                                           m_rangeOptions,
                                           m_rangeMapping,
                                           page));
    auto* note = new QLabel(tr("The active Range, Intensity, or Confidence channel is selected from the view menu."),
                            page);
    note->setObjectName(QStringLiteral("GraphicsSettingsRangeChannelNote"));
    note->setWordWrap(true);
    layout->addWidget(note);
    layout->addStretch(1);
    return page;
}

void GraphicsSettingsPanel::populateMappingControls(const ColorMappingSettings& settings,
                                                    MappingControls& controls)
{
    setComboValue(controls.colorSource, settings.colorMode);
    setComboValue(controls.scalarSource, settings.scalarSource);
    controls.scalarSourceValue = settings.scalarSource;
    setComboValue(controls.colorMap, settings.colorMap);
    setComboValue(controls.scalarRangeMode, settings.scalarRangeMode);
    controls.fixedMin->setValue(settings.fixedScalarMin);
    controls.fixedMax->setValue(settings.fixedScalarMax);
    setComboValue(controls.missingDataFallback, settings.missingDataFallback);
    setColorButton(controls.solidColor, settings.solidColor);
    setColorButton(controls.invalidColor, settings.invalidColor);
}

void GraphicsSettingsPanel::readMappingControls(const MappingControls& controls,
                                                ColorMappingSettings& settings) const
{
    settings.colorMode = comboValue(controls.colorSource, settings.colorMode);
    settings.scalarSource = controls.scalarSourceValue;
    settings.colorMap = comboValue(controls.colorMap, settings.colorMap);
    settings.scalarRangeMode = comboValue(controls.scalarRangeMode, settings.scalarRangeMode);
    settings.fixedScalarMin = controls.fixedMin->value();
    settings.fixedScalarMax = controls.fixedMax->value();
    settings.missingDataFallback = comboValue(controls.missingDataFallback,
                                              settings.missingDataFallback);
    settings.solidColor = colorButtonValue(controls.solidColor, settings.solidColor);
    settings.invalidColor = colorButtonValue(controls.invalidColor, settings.invalidColor);
}

void GraphicsSettingsPanel::updateMappingEnabled(const MappingControls& controls) const
{
    const ColorSource source = comboValue(controls.colorSource, ColorSource::Auto);
    const ScalarRangeMode rangeMode = comboValue(controls.scalarRangeMode, ScalarRangeMode::FrameAuto);
    const MissingColorDataFallback fallback = comboValue(
        controls.missingDataFallback,
        MissingColorDataFallback::Auto);
    controls.scalarSource->setEnabled(source != ColorSource::Rgb && source != ColorSource::Solid);
    setFormRowVisible(controls.form, controls.fixedMin, rangeMode == ScalarRangeMode::Fixed);
    setFormRowVisible(controls.form, controls.fixedMax, rangeMode == ScalarRangeMode::Fixed);
    setFormRowVisible(controls.form,
                      controls.solidColor,
                      source == ColorSource::Solid || fallback == MissingColorDataFallback::Solid);
    setFormRowVisible(controls.form,
                      controls.invalidColor,
                      fallback == MissingColorDataFallback::Invalid);
    controls.colorMap->setEnabled(source != ColorSource::Rgb && source != ColorSource::Solid);
}

void GraphicsSettingsPanel::chooseColor(QPushButton* button)
{
    if (button == nullptr)
    {
        return;
    }

    const QColor current = button->property("colorValue").value<QColor>();
    const QColor selected = QColorDialog::getColor(current,
                                                   this,
                                                   tr("Select color"),
                                                   QColorDialog::ShowAlphaChannel);
    if (selected.isValid())
    {
        button->setProperty("colorValue", selected);
        button->setText(selected.name(QColor::HexRgb));
        applySettings();
    }
}

void GraphicsSettingsPanel::applySettings()
{
    if (m_updatingControls)
    {
        return;
    }

    m_displayOptions.fitOnUpdate = m_fitOnUpdate->isChecked();
    readMappingControls(m_surfaceMapping, m_surfaceOptions);
    m_surfaceOptions.shadingMode = comboValue(m_surfaceShading, m_surfaceOptions.shadingMode);
    m_surfaceOptions.opacity = m_surfaceOpacity->value();
    m_surfaceOptions.showEdges = m_surfaceShowEdges->isChecked();
    m_surfaceOptions.wireframe = m_surfaceWireframe->isChecked();
    readMappingControls(m_pointCloudMapping, m_pointCloudOptions);
    m_pointCloudOptions.pointSize = m_pointSize->value();
    m_pointCloudOptions.opacity = m_pointOpacity->value();

    readMappingControls(m_rangeMapping, m_rangeOptions);
    emit settingsApplied(m_displayOptions,
                          m_rangeOptions,
                          m_surfaceOptions,
                          m_pointCloudOptions);
}
