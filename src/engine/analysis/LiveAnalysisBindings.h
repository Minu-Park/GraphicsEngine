#pragma once

/**
 * @file LiveAnalysisBindings.h
 * @brief GUI-thread owner of the Live plot and Measure bindings of one GraphicsViewer.
 *
 * A binding connects one displayed plot or Measure row to the source it was
 * measured from, so that it can follow new frames. This class owns the bindings,
 * the epochs that decide whether they still match their source and region, their
 * Live controls, and their recalculation in place.
 *
 * It is internal and knows no slots, tabs, hosts or presentation work. Source
 * data, regions and calculation reach it through the callbacks fixed at
 * construction. Traversal across Detached GVs, the Live presentation cycle and
 * user-facing error results stay in GraphicsViewer.
 *
 * Updating a view can run callbacks that add or remove bindings or destroy the
 * owner. A binding reference is valid only until such a call.
 */

#include "engine/analysis/AnalysisResult.h"
#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/MeasurementSnapshot.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QUuid>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class AnalysisPanelManager;
class GraphicsFrame;
class PlotViewWidget;

/** One displayed plot or Measure row that can follow its source. */
struct LiveAnalysisBinding
{
    QUuid bindingId = QUuid::createUuid();
    AnalysisRequest request;
    AnalysisRequest displayedRequest;
    QString sourceId;
    AnalysisSourceKind sourceKind = AnalysisSourceKind::Image;
    std::optional<RangeFrameChannel> rangeChannel;
    QString fieldId;
    QVector<QString> fieldIds;
    QPointer<PlotViewWidget> plot;
    /** Exact retained result this plot represents between Live recalculations. */
    QUuid plotResultId;
    int statisticsRow = -1;
    QUuid statisticsEntryId;
    std::uint64_t sourceEpoch = 0;
    std::uint64_t regionEpoch = 0;
    std::uint64_t sourceRegistryEpoch = 0;
    std::uint64_t displayedGeneration = 0;
    bool fieldUnavailable = false;
    bool live = false;
    bool refreshPending = false;
    /** Bumped by this binding's own request/ROI/Live edits; fences only its in-flight jobs. */
    std::uint64_t requestGeneration = 0;
};

class LiveAnalysisBindings final : public QObject
{
    Q_OBJECT

public:
    /** Diagnostic events counted by the owner; durations are zero for plain counts. */
    enum class Diagnostic
    {
        Calculated,
        Applied,
        Requested,
        Skipped
    };

    /** Callbacks into the owning viewer, fixed at construction. */
    struct Callbacks
    {
        /** Current root of one source page, or null; the resource ID inside it is empty for the default source. */
        std::function<std::shared_ptr<const GraphicsFrame>(const QString& sourceId, QString* resourceId)> sourceFrame;
        /** Current analysis regions of one source page. */
        std::function<QVector<AnalysisRegion>(const QString& sourceId)> regions;
        /** Captures the current payload of one source for a calculation. */
        std::function<std::optional<MeasurementSnapshot>(const QString& sourceId, AnalysisSourceKind kind,
                                                         const std::optional<RangeFrameChannel>& rangeChannel)> captureSnapshot;
        /** Calculates one Live request and normalizes it; may throw. */
        std::function<AnalysisDataset(const MeasurementSnapshot& snapshot, AnalysisRequest& request)> calculate;
        /** Current diagnostic capture state of the owner. */
        std::function<bool()> diagnosticsEnabled;
        /** Records one event; called only while diagnostics are enabled. */
        std::function<void(Diagnostic event, quint64 wallUs)> recordDiagnostic;
    };

    /** State of one binding captured before its view closes on a departing host. */
    struct Transferred
    {
        QUuid bindingId;
        QUuid plotResultId;
        bool live = false;
        bool statistics = false;
        AnalysisMode mode = AnalysisMode::Histogram;
        AnalysisRegionKey regionKey;
        QString fieldId;
        QVector<QString> fieldIds;
        std::uint64_t requestGeneration = 0;
    };

    /** The panel manager must outlive this object. */
    LiveAnalysisBindings(Callbacks callbacks, AnalysisPanelManager& panel);

    LiveAnalysisBindings(const LiveAnalysisBindings&) = delete;
    LiveAnalysisBindings& operator=(const LiveAnalysisBindings&) = delete;
    LiveAnalysisBindings(LiveAnalysisBindings&&) = delete;
    LiveAnalysisBindings& operator=(LiveAnalysisBindings&&) = delete;

    /** Bindings in creation order. */
    [[nodiscard]] const QVector<LiveAnalysisBinding>& all() const noexcept { return m_bindings; }
    [[nodiscard]] qsizetype size() const noexcept { return m_bindings.size(); }
    [[nodiscard]] bool isEmpty() const noexcept { return m_bindings.isEmpty(); }
    [[nodiscard]] LiveAnalysisBinding& operator[](const qsizetype index) { return m_bindings[index]; }
    [[nodiscard]] const LiveAnalysisBinding& operator[](const qsizetype index) const { return m_bindings[index]; }
    [[nodiscard]] LiveAnalysisBinding& front() { return m_bindings.front(); }
    [[nodiscard]] LiveAnalysisBinding& back() { return m_bindings.back(); }
    [[nodiscard]] auto begin() { return m_bindings.begin(); }
    [[nodiscard]] auto end() { return m_bindings.end(); }
    [[nodiscard]] auto begin() const { return m_bindings.cbegin(); }
    [[nodiscard]] auto end() const { return m_bindings.cend(); }
    [[nodiscard]] auto cbegin() const { return m_bindings.cbegin(); }
    [[nodiscard]] auto cend() const { return m_bindings.cend(); }

    /** Returns the matching binding, or null. */
    [[nodiscard]] LiveAnalysisBinding* find(const QUuid& bindingId);
    [[nodiscard]] LiveAnalysisBinding* findPlot(const PlotViewWidget* plot);
    [[nodiscard]] LiveAnalysisBinding* findStatisticsRow(int row);
    [[nodiscard]] bool anyLive() const;
    [[nodiscard]] int pendingCount() const;

    /** Remembers the epochs a published result was measured under until a view presents it. */
    void recordResult(const AnalysisResult& result);
    /** Drops one removed result's stored epochs so retired work does not accumulate. */
    void forgetResult(const QUuid& resultId);
    /** Binds one plot to the ready result it shows; a plot that is already bound keeps its Live state. */
    void bindPlot(PlotViewWidget& plot, const AnalysisResult& result);
    /** Adds one binding per Measure row of a ready result, starting at `firstRow`. */
    void bindStatistics(int firstRow, const AnalysisResult& result);
    /** Follows moved Measure rows and drops the bindings of removed ones. */
    void reindexStatistics(const QHash<QUuid, int>& rows);
    /** Drops every binding and epoch and hides the Measure Live controls. */
    void clear();

    /** True while the binding's source, region and source registration are the ones it was measured from. */
    [[nodiscard]] bool isCurrent(const LiveAnalysisBinding& binding) const;
    /** True when the binding is current and its source and region can be measured now. */
    [[nodiscard]] bool isAvailable(const LiveAnalysisBinding& binding) const;
    /** Turns Live off for unavailable bindings and updates every Live control. */
    void refreshAvailability();
    /** Makes every binding of one source stale. */
    void invalidateSource(const QString& sourceId);
    /** Makes every binding stale because the source registration is replaced. */
    void invalidateRegistration();

    /** Applies a user's Live choice to an available binding; turning Live on recalculates it. */
    void setLive(LiveAnalysisBinding& binding, bool live);
    /** Follows an edited region; Live bindings recalculate. */
    void changeRegion(const AnalysisRegion& region);
    /** Makes the bindings of a removed region stale and turns their Live state off. */
    void removeRegion(const AnalysisRegionKey& regionKey);

    /** Marks the Live bindings of one source for the next refresh. */
    void requestRefresh(const QString& sourceId);
    /** Recalculates every marked binding. */
    void flushPending();
    /** Recalculates one Live binding from the current source; a failure keeps its last data. */
    void recalculate(LiveAnalysisBinding& binding);
    /** Updates the bound view in place without retaining a history record. */
    void apply(LiveAnalysisBinding& binding, AnalysisRequest request, AnalysisDataset data, std::uint64_t generation);

    /** Copies the bindings of one tab before its views close. */
    [[nodiscard]] QVector<Transferred> capture(const QString& tabId) const;
    /** Restores captured identity and Live state onto the bindings recreated by result presentation. */
    void restore(const QString& tabId, const QVector<Transferred>& captured);
    /** Restores cleared result IDs on one tab's plots so that closing its views enumerates them. */
    void restorePlotResultIds(const QString& tabId, const QVector<AnalysisResultPtr>& results);

    /** Appends every displayed binding, or only those of `pages`, in the public JSON schema. */
    void appendJson(QJsonArray& target, const QSet<QString>* pages = nullptr) const;

private:
    friend class AnalysisPanelManagerTests;
    friend class GraphicsEngineFrameRoutingTests;
    struct Epochs
    {
        std::uint64_t source = 0;
        std::uint64_t region = 0;
        std::uint64_t registration = 0;
    };
    struct RecordedEpochs
    {
        QString sourceId;
        AnalysisRegionKey regionKey;
        Epochs epochs;
    };

    [[nodiscard]] Epochs currentEpochs(const QString& sourceId, const AnalysisRegionKey& regionKey) const;
    /** Takes the epochs recorded for a result; an unrecorded result gets the current ones. */
    [[nodiscard]] Epochs takeResultEpochs(const AnalysisResult& result, const QString& sourceId);
    static void setEpochs(LiveAnalysisBinding& binding, const Epochs& epochs);
    void pruneEpochs();
    void showState(const LiveAnalysisBinding& binding, bool live, bool available);
    void record(Diagnostic event, quint64 wallUs = 0) const;
    [[nodiscard]] QJsonObject toJson(const LiveAnalysisBinding& binding) const;

    Callbacks m_callbacks;
    AnalysisPanelManager& m_panel;
    QVector<LiveAnalysisBinding> m_bindings;
    QHash<QString, std::uint64_t> m_sourceEpochs;
    QHash<AnalysisRegionKey, std::uint64_t> m_regionEpochs;
    QHash<QUuid, RecordedEpochs> m_resultEpochs;
    std::uint64_t m_registrationEpoch = 0;
};
