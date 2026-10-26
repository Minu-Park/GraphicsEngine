#pragma once

#include "GraphicsEnginePresentationExport.h"

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsPresentation.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QTabWidget;
class QTableWidget;
class QToolButton;

class GRAPHICSENGINEPRESENTATION_EXPORT GraphicsSettingsPanel final : public QWidget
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

    /** Selects the settings tab associated with the active display mode. */
    void setActiveDisplayMode(GraphicsDisplayMode mode);

    /** Updates read-only ingress counters on the GUI thread without applying settings. */
    void setPresentationStats(const GraphicsPresentationStats& stats);

signals:
    void settingsApplied(GraphicsDisplayOptions displayOptions,
                          RangeImageDisplayOptions rangeOptions,
                          SurfaceRenderOptions surfaceOptions,
                          PointCloudRenderOptions pointCloudOptions);
    /** @brief Requests resetting delivery counters through the owning engine command. */
    void presentationStatsResetRequested();
    void closeRequested();

private:
    struct MappingControls
    {
        QFormLayout* form = nullptr;
        QComboBox* colorBy = nullptr;
        QComboBox* rainbowField = nullptr;
    };

    QWidget* createMappingEditor(const QString& objectName,
                                 const GraphicsColorOptions& settings,
                                 MappingControls& controls,
                                 QWidget* parent);
    QWidget* createGeneralPage(QWidget* parent);
    /** Builds the shared color and display-range controls. */
    QWidget* createColorPage(QWidget* parent);
    /** Builds delivery counters without introducing another settings authority. */
    QWidget* createDiagnosticsPage(QWidget* parent);
    QWidget* createSurfacePage(QWidget* parent);
    QWidget* createPointCloudPage(QWidget* parent);
    void populateMappingControls(const GraphicsColorOptions& settings,
                                 MappingControls& controls);
    void readMappingControls(const MappingControls& controls,
                             GraphicsColorOptions& settings) const;
    void updateMappingControls(const MappingControls& controls) const;
    void populateRainbowRangeControls();
    void updateRainbowRangeEnabled() const;
    void applySettings();

    GraphicsDisplayOptions m_displayOptions;
    RangeImageDisplayOptions m_rangeOptions;
    SurfaceRenderOptions m_surfaceOptions;
    PointCloudRenderOptions m_pointCloudOptions;

    QComboBox* m_lengthDisplayUnit = nullptr;
    QCheckBox* m_limitToMonitorRefresh = nullptr;
    QTableWidget* m_statsTable = nullptr;
    QFormLayout* m_rainbowRangeForm = nullptr;
    QComboBox* m_rainbowRangeMode = nullptr;
    QComboBox* m_rainbowRangeField = nullptr;
    QDoubleSpinBox* m_rainbowRangeMin = nullptr;
    QDoubleSpinBox* m_rainbowRangeMax = nullptr;
    QLabel* m_rainbowRangeMinLabel = nullptr;
    QLabel* m_rainbowRangeMaxLabel = nullptr;
    QCheckBox* m_rainbowFirstFrame = nullptr;
    QCheckBox* m_imageScalarAuto = nullptr;
    QDoubleSpinBox* m_imageScalarMin = nullptr;
    QDoubleSpinBox* m_imageScalarMax = nullptr;
    RainbowRangeKey m_selectedRainbowRangeKey = RainbowRangeKey::Height;
    QTabWidget* m_tabs = nullptr;
    MappingControls m_colorMapping;
    QComboBox* m_surfaceShading = nullptr;
    QDoubleSpinBox* m_surfaceOpacity = nullptr;
    QCheckBox* m_surfaceShowEdges = nullptr;
    QCheckBox* m_surfaceWireframe = nullptr;
    QCheckBox* m_surfaceBackfaceCulling = nullptr;
    QDoubleSpinBox* m_pointSize = nullptr;
    QDoubleSpinBox* m_pointOpacity = nullptr;
    QCheckBox* m_pointSpheres = nullptr;
    QCheckBox* m_pointLighting = nullptr;
    QCheckBox* m_pointRecenter = nullptr;
    bool m_updatingControls = false;
};
