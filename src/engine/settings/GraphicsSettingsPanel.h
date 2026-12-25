#pragma once

#include "GraphicsEnginePresentationExport.h"

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsViewerTypes.h"
#include "engine/GraphicsPresentation.h"
#include "engine/GraphicsPresentationConfig.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QEvent;
class QShowEvent;
class QTabWidget;
class QTableWidget;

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

    [[nodiscard]] QSize sizeHint() const override;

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

    /** Sets acquisition applicability and seeds the requested capacity when the binding identity changes. GUI thread. */
    void setFrameResourceBinding(bool applicable, std::uint64_t bindingGeneration,
        std::optional<std::uint64_t> peerEpoch, std::uint32_t initialCapacity = 16U);

    /** Applies a copied observation for the current binding and request if its observation revision is newer. */
    bool setFrameResourceSnapshot(const GraphicsFrameResourceSnapshot& snapshot);

signals:
    /** Emitted once for a changed capacity committed by the Frame resources Apply button. */
    void frameResourceRequestApplied(GraphicsFrameResourceRequest request);
    void settingsApplied(GraphicsDisplayOptions displayOptions,
                          RangeImageDisplayOptions rangeOptions,
                          SurfaceRenderOptions surfaceOptions,
                          PointCloudRenderOptions pointCloudOptions);
    /** @brief Requests resetting delivery counters through the owning engine command. */
    void presentationStatsResetRequested();

protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;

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
    QWidget* createFrameResourcesSection(QWidget* parent);
    void refreshFrameResourceReadback();
    void applySettings(bool applyFrameResources = false);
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

    GraphicsFrameResourceRequest m_frameResourceRequest;
    std::optional<GraphicsFrameResourceSnapshot> m_frameResourceSnapshot;
    bool m_frameResourcesApplicable = false;
    QLineEdit* m_requestedFrameCapacity = nullptr;
    QPushButton* m_applyFrameResources = nullptr;
    QLabel* m_frameResourceValidation = nullptr;
    QLabel* m_frameResourceNotApplicable = nullptr;
    QLabel* m_frameResourceUnavailable = nullptr;
    QLabel* m_frameResourceScopeLabel = nullptr;
    QLabel* m_effectiveFrameCapacityLabel = nullptr;
    QLabel* m_allocatedFrameBuffersLabel = nullptr;
    QLabel* m_availableFrameBuffersLabel = nullptr;
    QLabel* m_globalFrameBudgetLabel = nullptr;
    QLabel* m_globalFrameChargeLabel = nullptr;
    QLabel* m_frameResourceScope = nullptr;
    QLabel* m_effectiveFrameCapacity = nullptr;
    QLabel* m_allocatedFrameBuffers = nullptr;
    QLabel* m_availableFrameBuffers = nullptr;
    QLabel* m_globalFrameBudget = nullptr;
    QLabel* m_globalFrameCharge = nullptr;

    QComboBox* m_lengthDisplayUnit = nullptr;
    QCheckBox* m_limitToMonitorRefresh = nullptr;
    QComboBox* m_presentationPolicy = nullptr;
    QSpinBox* m_maxPendingFrames = nullptr;
    QSpinBox* m_maxPendingMiB = nullptr;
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
    bool m_updatingControls = false;
};
