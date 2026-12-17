#pragma once

#include "WorkbenchFixtures.h"
#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsViewerTypes.h"

#include <QString>

#include <functional>
#include <memory>
#include <optional>

class GraphicsViewer;
class QWidget;

namespace ge::workbench {

// GUI-thread adapter for the standalone synthetic Workbench. The Viewer remains
// the authority for roots, source revisions, tabs, Grid and detached views.
class WorkbenchAdapter final
{
public:
    struct ImageStatistics
    {
        std::uint64_t count;
        double minimum, maximum, mean;
        std::size_t bins;
    };

    struct Status
    {
        FixtureKind selected = FixtureKind::Image;
        GraphicsSourceLayout layout = GraphicsSourceLayout::Tabs;
        GraphicsDisplayMode mode = GraphicsDisplayMode::Image2D;
        std::uint64_t generation = 0;
        bool pending = false;
        bool hasDetachedView = false;
        std::optional<GraphicsFrameOutcome> lastOutcome;
        std::optional<GraphicsSourceRevision> lastApplied;
        std::size_t lastImportCopyBytes = 0;
        QString message;
        QString analysis;
        std::optional<ImageStatistics> imageStatistics;
    };

    explicit WorkbenchAdapter(QWidget* viewerParent);
    ~WorkbenchAdapter();
    WorkbenchAdapter(const WorkbenchAdapter&) = delete;
    WorkbenchAdapter& operator=(const WorkbenchAdapter&) = delete;

    [[nodiscard]] GraphicsViewer* viewer() const;
    [[nodiscard]] bool ready() const;
    [[nodiscard]] Status status() const;
    // Called on the GUI thread, immediately with the current state and after changes.
    void setStatusCallback(std::function<void(const QString&)> callback);

    bool selectSource(FixtureKind kind);
    bool setGrid(bool grid);
    bool setRangeSurface(bool surface);
    bool detach();
    bool restore();

    // The one pending synthetic receive is replaced by a newer request or a
    // selection change. No pixel access, producer, or widget runs off-thread.
    bool requestSyntheticFrame(FixtureKind kind, std::uint64_t sequence);
    void cancelPending();
    // Re-submit the exact retained root of the selected committed revision.
    bool rerun();
    bool composite();

private:
    class Impl;
    std::unique_ptr<Impl> _impl;
};

} // namespace ge::workbench
