#pragma once

#include "GraphicsEnginePresentationExport.h"

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsPresentation.h"
#include "engine/GraphicsPresentationConfig.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QSpinBox;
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

    /** Selects the General tab, the panel's entry page regardless of display mode. */
    void showGeneralPage();

    /** Updates read-only ingress counters on the GUI thread without applying settings. */
    void setPresentationStats(const GraphicsPresentationStats& stats);

    /**
     * Updates the read-only presentation readback (last frame size, drain
     * state) used by the effective-depth line, the byte-cap warning and the
     * status line. GUI thread; never applies settings.
     */
    void setPresentationConfigState(const GraphicsPresentationConfigState& state);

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
    /** Loads the presentation controls from the stored display options without applying. */
    void populatePresentationControls();
    /** Reads the presentation controls into `presentation` without changing other fields. */
    void readPresentationControls(GraphicsPresentationConfig& presentation) const;
    /** Enables, clamps and describes the presentation controls from their current values. */
    void updatePresentationControls();

    GraphicsDisplayOptions m_displayOptions;
    RangeImageDisplayOptions m_rangeOptions;
    SurfaceRenderOptions m_surfaceOptions;
    PointCloudRenderOptions m_pointCloudOptions;

    QComboBox* m_lengthDisplayUnit = nullptr;
    QCheckBox* m_limitToMonitorRefresh = nullptr;
    QComboBox* m_presentationPolicy = nullptr;
    QSpinBox* m_maxPendingFrames = nullptr;
    QSpinBox* m_maxPendingMiB = nullptr;
    QSpinBox* m_hardFrameCeilingMiB = nullptr;
    QCheckBox* m_unlimitedFrameCeiling = nullptr;
    QLabel* m_presentationByteCapWarning = nullptr;
    QLabel* m_presentationEffective = nullptr;
    QLabel* m_presentationStatus = nullptr;
    GraphicsPresentationConfigState m_presentationState;
    QTableWidget* m_statsTable = nullptr;
    QWidget* m_perSourceSection = nullptr;
    QTableWidget* m_perSourceTable = nullptr;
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
