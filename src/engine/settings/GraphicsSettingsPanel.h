#pragma once

#include "GraphicsEnginePresentationExport.h"

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsViewerTypes.h"
#include "engine/GraphicsPresentation.h"
#include "engine/GraphicsPresentationConfig.h"
#include "graphics/data/GraphicsRenderOptions.h"

#include <QWidget>

#include <string>
#include <vector>

class GraphicsFrameBufferBar;
class GraphicsDisplayRangeSpinBox;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QEvent;
class QShowEvent;
class QTabWidget;
class QTableWidget;
class QVBoxLayout;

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

    /** Names the scalar fields of the current frame, which can be chosen for the Rainbow colors. GUI thread. */
    void setScalarFields(std::vector<std::string> names);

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
    void populateRainbowFields(const ScalarFieldChoice& choice, const MappingControls& controls);
    void populateMappingControls(const GraphicsColorOptions& settings,
                                 MappingControls& controls);
    void readMappingControls(const MappingControls& controls,
                             GraphicsColorOptions& settings) const;
    void updateMappingControls(const MappingControls& controls) const;
    void populateRainbowRangeControls();
    void updateRainbowRangeEnabled() const;
    struct SourceResourceGroup
    {
        QFrame* divider = nullptr;
        QWidget* container = nullptr;
        QLabel* nameLabel = nullptr;
        QGridLayout* grid = nullptr;
        QLabel* receptionLabel = nullptr;
        QLabel* receptionValue = nullptr;
        QLabel* buffersLabel = nullptr;
        QLabel* buffersValue = nullptr;
        GraphicsFrameBufferBar* bufferBar = nullptr;
        QLabel* copiedLabel = nullptr;
        QLabel* copiedValue = nullptr;
    };

    QWidget* createFrameResourcesSection(QWidget* parent);
    SourceResourceGroup createSourceResourceGroup(QWidget* parent);
    void syncFrameResourceColumnWidths();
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
    QGridLayout* m_frameResourceCapacityGrid = nullptr;
    QLabel* m_frameResourceCapacityLabel = nullptr;
    QLineEdit* m_requestedFrameCapacity = nullptr;
    QPushButton* m_applyFrameResources = nullptr;
    QLabel* m_frameResourceValidation = nullptr;
    QLabel* m_frameResourceRequestStatus = nullptr;
    QLabel* m_frameResourceNotApplicable = nullptr;
    QWidget* m_frameResourceReadback = nullptr;
    QWidget* m_frameResourceSourcesContainer = nullptr;
    QVBoxLayout* m_frameResourceSourcesLayout = nullptr;
    std::vector<SourceResourceGroup> m_frameResourceSources;
    QFrame* m_frameResourceMemoryDivider = nullptr;
    QGridLayout* m_frameResourceMemoryGrid = nullptr;
    QLabel* m_globalMemoryLabel = nullptr;
    QLabel* m_globalMemoryValue = nullptr;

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
    GraphicsDisplayRangeSpinBox* m_rainbowRangeMin = nullptr;
    GraphicsDisplayRangeSpinBox* m_rainbowRangeMax = nullptr;
    QLabel* m_rainbowRangeMinLabel = nullptr;
    QLabel* m_rainbowRangeMaxLabel = nullptr;
    QCheckBox* m_rainbowFirstFrame = nullptr;
    QCheckBox* m_imageScalarAuto = nullptr;
    GraphicsDisplayRangeSpinBox* m_imageScalarMin = nullptr;
    GraphicsDisplayRangeSpinBox* m_imageScalarMax = nullptr;
    RainbowRangeKey m_selectedRainbowRangeKey = RainbowRangeKey::Height;
    QTabWidget* m_tabs = nullptr;
    MappingControls m_colorMapping;
    std::vector<std::string> m_scalarFields;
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
