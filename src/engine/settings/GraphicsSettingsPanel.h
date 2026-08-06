#pragma once

#include "engine/GraphicsSceneTypes.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QPushButton;
class QTabWidget;

class GraphicsSettingsPanel final : public QWidget
{
    Q_OBJECT

public:
    GraphicsSettingsPanel(const GraphicsDisplayOptions& displayOptions,
                          const RangeImageDisplayOptions& rangeOptions,
                          const SurfaceRenderOptions& surfaceOptions,
                          const PointCloudRenderOptions& pointCloudOptions,
                          QWidget* parent = nullptr);

    void setOptions(const GraphicsDisplayOptions& displayOptions,
                    const RangeImageDisplayOptions& rangeOptions,
                    const SurfaceRenderOptions& surfaceOptions,
                    const PointCloudRenderOptions& pointCloudOptions);

signals:
    void settingsApplied(GraphicsDisplayOptions displayOptions,
                          RangeImageDisplayOptions rangeOptions,
                          SurfaceRenderOptions surfaceOptions,
                          PointCloudRenderOptions pointCloudOptions);
    void closeRequested();

private:
    struct MappingControls
    {
        QFormLayout* form = nullptr;
        QComboBox* colorSource = nullptr;
        QComboBox* scalarSource = nullptr;
        ScalarFieldSource scalarSourceValue = ScalarFieldSource::Scalar;
        QComboBox* colorMap = nullptr;
        QComboBox* scalarRangeMode = nullptr;
        QDoubleSpinBox* fixedMin = nullptr;
        QDoubleSpinBox* fixedMax = nullptr;
        QComboBox* missingDataFallback = nullptr;
        QPushButton* solidColor = nullptr;
        QPushButton* invalidColor = nullptr;
    };

    QWidget* createMappingEditor(const QString& objectName,
                                 const ColorMappingSettings& settings,
                                 MappingControls& controls,
                                 QWidget* parent);
    QWidget* createGeneralPage(QWidget* parent);
    QWidget* createSurfacePage(QWidget* parent);
    QWidget* createPointCloudPage(QWidget* parent);
    QWidget* createRangePage(QWidget* parent);
    void populateMappingControls(const ColorMappingSettings& settings,
                                 MappingControls& controls);
    void readMappingControls(const MappingControls& controls,
                             ColorMappingSettings& settings) const;
    void updateMappingEnabled(const MappingControls& controls) const;
    void chooseColor(QPushButton* button);
    void applySettings();

    GraphicsDisplayOptions m_displayOptions;
    RangeImageDisplayOptions m_rangeOptions;
    SurfaceRenderOptions m_surfaceOptions;
    PointCloudRenderOptions m_pointCloudOptions;

    QCheckBox* m_fitOnUpdate = nullptr;
    QTabWidget* m_tabs = nullptr;
    MappingControls m_surfaceMapping;
    MappingControls m_pointCloudMapping;
    MappingControls m_rangeMapping;
    QComboBox* m_surfaceShading = nullptr;
    QDoubleSpinBox* m_surfaceOpacity = nullptr;
    QCheckBox* m_surfaceShowEdges = nullptr;
    QCheckBox* m_surfaceWireframe = nullptr;
    QDoubleSpinBox* m_pointSize = nullptr;
    QDoubleSpinBox* m_pointOpacity = nullptr;
    bool m_updatingControls = false;
};
