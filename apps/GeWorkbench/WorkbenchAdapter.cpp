#include "WorkbenchAdapter.h"

#include "backend/GraphicsEngine.h"
#include "data/GraphicsCpuProcessing.h"
#include "data/GraphicsRenderSource.h"
#include "engine/GraphicsFrameBuilder.h"
#include "engine/GraphicsViewer.h"

#include <QCloseEvent>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <array>
#include <utility>

namespace ge::workbench {
namespace {

constexpr std::array<FixtureKind, 2> kSources{FixtureKind::Image, FixtureKind::Range};

const char* sourceId(FixtureKind kind)
{
    return kind == FixtureKind::Image ? "image" : "range";
}

QString sourceName(FixtureKind kind)
{
    return kind == FixtureKind::Image ? QStringLiteral("Synthetic Image") : QStringLiteral("Synthetic Range");
}

QString modeName(GraphicsDisplayMode mode)
{
    switch (mode) {
    case GraphicsDisplayMode::Image2D: return QStringLiteral("Image 2D");
    case GraphicsDisplayMode::Range2D: return QStringLiteral("Range 2D");
    case GraphicsDisplayMode::Surface3D: return QStringLiteral("Surface 3D");
    case GraphicsDisplayMode::PointCloud3D: return QStringLiteral("Point Cloud 3D");
    }
    return {};
}

} // namespace

class WorkbenchAdapter::Impl final : public QObject
{
public:
    explicit Impl(QWidget* parent)
    {
        auto producer = _engine.registerProducer({"workbench"});
        if (!producer) {
            _status.message = QStringLiteral("Could not create the fixture producer.");
            return;
        }
        _producer = std::move(producer).value();
        _viewer = new GraphicsViewer(_producer.context(), parent);
        _delivery.setSingleShot(true);
        _statusUpdate.setSingleShot(true);
        connect(&_delivery, &QTimer::timeout, this, [this] { deliverPending(); });
        connect(&_statusUpdate, &QTimer::timeout, this, [this] { emitStatus(); });

        _viewer->setDetachedViewPlacement([this](GraphicsViewer* detached, const QString& title) {
            return placeDetached(detached, title);
        });
        if (!_viewer->setSources({
            {0U, sourceId(FixtureKind::Image), "Synthetic Image"},
            {1U, sourceId(FixtureKind::Range), "Synthetic Range"}
        })) {
            notify(QStringLiteral("Could not register fixture sources."));
            return;
        }

        // Seed both sources at one generation before publishing a selection.
        const auto token = nextGeneration();
        for (FixtureKind kind : kSources)
            deliver(Request{kind, 0U, token, {}, {}});
        if (const auto image = binding(FixtureKind::Image)) _viewer->activateSource(*image);

        connect(_viewer, &GraphicsViewer::primaryFrameCommitted, this, [this](const GraphicsPrimaryCommit& commit) {
            if (commit.change == GraphicsPrimaryChange::Selection && commit.snapshot) {
                for (FixtureKind kind : kSources) {
                    const auto b = binding(kind);
                    if (b && commit.snapshot->revision.source == *b && kind != _status.selected) {
                        nextGeneration();
                        _status.selected = kind;
                        break;
                    }
                }
            }
            notify();
        });
        connect(_viewer, &GraphicsViewer::displayModeChanged, this, [this] { notify(); });
    }

    ~Impl() override
    {
        _closing = true;
        _callback = {};
        _statusUpdate.stop();
        nextGeneration();
        if (_viewer) {
            _viewer->beginPresentationShutdown();
            // All detached top-level widgets are still QObject children of
            // the originating viewer and die before the producer context.
            delete _viewer.data();
        }
        _engine.beginShutdown();
    }

    GraphicsViewer* viewer() const { return _viewer.data(); }

    bool ready() const
    {
        for (FixtureKind kind : kSources) {
            const auto b = binding(kind);
            if (!b || !_viewer->sourceSnapshot(*b)) return false;
        }
        return true;
    }

    Status status() const
    {
        auto result = _status;
        if (result.selected == FixtureKind::Image) {
            result.analysis = _imageAnalysis;
            result.imageStatistics = _imageStatistics;
        }
        result.hasDetachedView = !_detached.isNull();
        if (const auto view = selectedHost()) {
            const auto state = view->viewState();
            result.layout = state.sourceLayout;
            result.mode = state.mode;
        }
        return result;
    }

    void setStatusCallback(std::function<void(const QString&)> callback)
    {
        _callback = std::move(callback);
        emitStatus();
    }

    bool selectSource(FixtureKind kind)
    {
        const auto b = binding(kind);
        if (!b) return false;
        nextGeneration();
        _status.selected = kind;
        if (!_viewer->sourceSnapshot(*b))
            return requestSyntheticFrame(kind, 0U);

        if (auto* host = selectedHost(); host && host != _viewer.data()) {
            host->raise();
            host->activateWindow();
        } else if (!_viewer->activateSource(*b)) {
            return false;
        }
        notify(QStringLiteral("Source selected."));
        return true;
    }

    bool setGrid(bool grid)
    {
        if (!_viewer) return false;
        const bool accepted = _viewer->setSourceLayout(grid ? GraphicsSourceLayout::Grid : GraphicsSourceLayout::Tabs);
        notify(accepted ? QStringLiteral("Layout changed.") : QStringLiteral("Layout is unavailable."));
        return accepted;
    }

    bool setRangeSurface(bool surface)
    {
        if (!selectSource(FixtureKind::Range)) return false;
        auto* host = selectedHost();
        if (!host) return false;
        const auto mode = surface ? GraphicsDisplayMode::Surface3D : GraphicsDisplayMode::Range2D;
        host->setDisplayMode(mode);
        const bool accepted = host->displayMode() == mode;
        notify(accepted ? QStringLiteral("Display mode changed.") : QStringLiteral("Display mode is unavailable."));
        return accepted;
    }

    bool detach()
    {
        const auto b = binding(_status.selected);
        if (!b || _detached) return false;
        const auto pages = _viewer->pageIdsForSource(*b);
        for (auto* button : _viewer->findChildren<QToolButton*>(QStringLiteral("GraphicsSourceTabDetachButton"))) {
            if (button->isEnabled() && pages.contains(button->property("detachedTabId").toString())) {
                // The actual control queues the canonical GE action; placement
                // will confirm a transfer or GE will keep the origin unchanged.
                button->click();
                return true;
            }
        }
        notify(QStringLiteral("Select an attached tab that supports Detach."));
        return false;
    }

    bool restore()
    {
        return _detached && !_detachedClosePending && _detached->attachBack();
    }

    bool requestSyntheticFrame(FixtureKind kind, std::uint64_t sequence)
    {
        if (!binding(kind)) return false;
        _status.selected = kind;
        return queue(Request{kind, sequence, nextGeneration(), {}, {}});
    }

    void cancelPending()
    {
        const bool hadPending = _status.pending;
        nextGeneration();
        notify(hadPending ? QStringLiteral("Pending delivery cancelled.") : QString{});
    }

    bool rerun()
    {
        const auto b = binding(_status.selected);
        const auto snapshot = b ? _viewer->sourceSnapshot(*b) : std::nullopt;
        if (!snapshot || !snapshot->root) return false;
        return queue(Request{_status.selected, snapshot->root->metadata().frameIndex, nextGeneration(),
                             snapshot->root, snapshot->revision});
    }

    bool composite()
    {
        if (_status.selected != FixtureKind::Image || _status.pending) return false;
        const auto b = binding(FixtureKind::Image);
        const auto current = b ? _viewer->sourceSnapshot(*b) : std::nullopt;
        if (!current || !current->root) return false;

        // Always compose bounded fixtures. A previous composite is not fed
        // back as an input and cannot grow the new result on repeated use.
        const auto sequence = current->root->metadata().frameIndex;
        auto first = makeSyntheticFrame(FixtureKind::Image, sequence);
        auto second = makeSyntheticFrame(FixtureKind::Image, sequence + 1U);
        if (!first || !second || first.value().images().empty() || second.value().images().empty()) {
            notify(QStringLiteral("Could not construct the two composite fixtures."));
            return false;
        }
        const auto& a = first.value().images().front().payload;
        const auto& bImage = second.value().images().front().payload;
        auto image = GraphicsCpu::compose(_producer.context(),
            a.width + bImage.width, (std::max)(a.height, bImage.height),
            a, {{0, 0, a.width, a.height}, 0, 0},
            bImage, {{0, 0, bImage.width, bImage.height}, a.width, 0});
        if (!image) {
            notify(QStringLiteral("Engine refused the composite."));
            return false;
        }
        image.value().frameSequence = sequence + 1U;
        GraphicsFrameBuilder builder(_producer.context());
        auto metadata = first.value().metadata();
        metadata.frameId = "synthetic-composite";
        metadata.frameIndex = sequence + 1U;
        builder.setMetadata(metadata);
        // Keep the image resource ID so the existing view and detached tab
        // keep their state on a content-only replacement.
        builder.addImage(first.value().images().front().descriptor.id, std::move(image).value(), "Image Composite");
        auto result = std::move(builder).publish();
        if (!result || !selectSource(FixtureKind::Image)) return false;
        return queue(Request{FixtureKind::Image, sequence + 1U, nextGeneration(),
            std::make_shared<const GraphicsFrame>(std::move(result).value()), current->revision});
    }

private:
    struct Request
    {
        FixtureKind kind;
        std::uint64_t sequence;
        GraphicsPresentationRouteToken token;
        std::shared_ptr<const GraphicsFrame> retained;
        std::optional<GraphicsSourceRevision> expected;
    };

    std::optional<GraphicsSourceBinding> binding(FixtureKind kind) const
    {
        Q_ASSERT(QThread::currentThread() == thread());
        return _viewer ? _viewer->sourceBinding(sourceId(kind)) : std::nullopt;
    }

    GraphicsViewer* selectedHost() const
    {
        if (const auto b = binding(_status.selected))
            if (auto* host = _viewer->hostViewerForSource(*b)) return host;
        return _viewer.data();
    }

    GraphicsPresentationRouteToken nextGeneration()
    {
        _delivery.stop();
        _request.reset();
        _status.pending = false;
        _status.generation = _route->advanceGeneration();
        return {_route, _status.generation};
    }

    bool queue(Request request)
    {
        _request = std::move(request);
        _status.pending = true;
        _status.lastOutcome.reset();
        _delivery.start(0);
        notify(QStringLiteral("Fixture delivery queued."));
        return true;
    }

    void deliverPending()
    {
        if (!_request) return;
        Request request = std::move(*_request);
        _request.reset();
        deliver(request);
    }

    void deliver(const Request& request)
    {
        if (!request.token.isCurrent()) return;
        const auto b = binding(request.kind);
        if (!b) {
            _status.pending = false;
            notify(QStringLiteral("Source no longer exists."));
            return;
        }
        GraphicsFrame frame;
        if (request.retained) {
            frame = *request.retained;
        } else {
            auto fixture = makeSyntheticFrame(request.kind, request.sequence);
            if (!fixture) {
                _status.pending = false;
                notify(QStringLiteral("Could not construct a synthetic frame."));
                return;
            }
            frame = std::move(fixture).value();
        }

        auto packet = GraphicsRenderSource::make(
            sourceId(request.kind), {request.token.generation, request.sequence}, std::move(frame));
        if (!packet) {
            _status.pending = false;
            notify(QStringLiteral("Render source rejected its fixture."));
            return;
        }
        GraphicsImportReport report;
        auto admitted = _producer.importFrame(packet->frame(), {}, &report);
        if (!admitted) {
            _status.pending = false;
            notify(QStringLiteral("Engine refused the fixture backing."));
            return;
        }
        _status.lastImportCopyBytes = report.copyBytes;
        const QPointer<Impl> guard(this);
        GraphicsSubmitOptions options;
        options.source = b;
        options.expectedRevision = request.expected;
        options.routeToken = request.token;
        options.onOutcome = [guard, token = request.token, kind = request.kind](const GraphicsFrameEvent& event) {
            if (!guard || guard->_closing || !token.isCurrent()) return;
            guard->_status.pending = false;
            guard->_status.lastOutcome = event.outcome;
            if (event.outcome == GraphicsFrameOutcome::Applied) {
                guard->_status.lastApplied = event.committed;
                if (kind == FixtureKind::Image) guard->analyzeImage(event.root);
                guard->notify(QStringLiteral("Fixture committed."));
            } else {
                guard->notify(QStringLiteral("Fixture did not commit."));
            }
        };
        const auto result = _viewer->setFrame(std::move(admitted).value(), std::move(options));
        if (guard && request.token.isCurrent() && !result.admitted()) {
            _status.pending = false;
            notify(QStringLiteral("Viewer refused the fixture submission."));
        }
    }

    void analyzeImage(const std::shared_ptr<const GraphicsFrame>& root)
    {
        _imageStatistics.reset();
        if (!root || root->images().empty()) {
            _imageAnalysis.clear();
            return;
        }
        const auto result = GraphicsCpu::analyze(root->images().front().payload);
        if (!result || result.value().count == 0U) {
            _imageAnalysis = QStringLiteral("No finite image samples");
            return;
        }
        const auto& analysis = result.value();
        _imageStatistics = ImageStatistics{analysis.count, analysis.minimum, analysis.maximum,
                                            analysis.mean, analysis.binCounts.size()};
        _imageAnalysis = QStringLiteral("Min %1 / Max %2\nMean %3 codes\nHistogram: %4 bins")
            .arg(analysis.minimum, 0, 'f', 0)
            .arg(analysis.maximum, 0, 'f', 0)
            .arg(analysis.mean, 0, 'f', 2)
            .arg(static_cast<qulonglong>(analysis.binCounts.size()));
    }

    bool placeDetached(GraphicsViewer* view, const QString& title)
    {
        if (_closing || !_viewer || _detached || !view) return false;
        _detached = view;
        view->setParent(_viewer.data(), Qt::Window);
        view->setWindowTitle(title);
        view->resize(700, 500);
        view->installEventFilter(this);
        connect(view, &GraphicsViewer::detachedTabTitleChanged, view, &QWidget::setWindowTitle);
        connect(view, &GraphicsViewer::detachedViewEmptied, this, [this, view] {
            view->removeEventFilter(this);
            _detached.clear();
            _detachedClosePending = false;
            view->hide();
            view->deleteLater();
            notify(QStringLiteral("Detached window retired."));
        });
        view->show();
        notify(QStringLiteral("Tab detached."));
        return true;
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched != _detached.data() || event->type() != QEvent::Close)
            return QObject::eventFilter(watched, event);

        static_cast<QCloseEvent*>(event)->ignore();
        if (!_detachedClosePending) {
            _detachedClosePending = true;
            QTimer::singleShot(0, this, [this, view = _detached] {
                if (view && _detached == view) view->closeDetachedView();
            });
        }
        return true;
    }

    void notify(QString message = {})
    {
        if (_closing) return;
        if (!message.isEmpty()) _status.message = std::move(message);
        if (!_statusUpdate.isActive()) _statusUpdate.start(0);
    }

    void emitStatus()
    {
        const auto callback = _callback;
        if (!callback) return;
        const auto state = status();
        const auto text = QStringLiteral("%1 | %2 | %3 | %4")
            .arg(sourceName(state.selected), modeName(state.mode),
                state.layout == GraphicsSourceLayout::Grid ? QStringLiteral("Grid") : QStringLiteral("Tabs"),
                state.message);
        callback(text);
    }

    GraphicsEngine _engine{GraphicsEngine::Config{32U * 1024U * 1024U}};
    GraphicsProducer _producer;
    QPointer<GraphicsViewer> _viewer;
    QPointer<GraphicsViewer> _detached;
    std::shared_ptr<GraphicsPresentationRouteState> _route = std::make_shared<GraphicsPresentationRouteState>();
    QTimer _delivery;
    QTimer _statusUpdate;
    std::optional<Request> _request;
    Status _status;
    QString _imageAnalysis;
    std::optional<ImageStatistics> _imageStatistics;
    std::function<void(const QString&)> _callback;
    bool _closing = false;
    bool _detachedClosePending = false;
};

WorkbenchAdapter::WorkbenchAdapter(QWidget* viewerParent) : _impl(std::make_unique<Impl>(viewerParent)) {}
WorkbenchAdapter::~WorkbenchAdapter() = default;
GraphicsViewer* WorkbenchAdapter::viewer() const { return _impl->viewer(); }
bool WorkbenchAdapter::ready() const { return _impl->ready(); }
WorkbenchAdapter::Status WorkbenchAdapter::status() const { return _impl->status(); }
void WorkbenchAdapter::setStatusCallback(std::function<void(const QString&)> callback)
{
    _impl->setStatusCallback(std::move(callback));
}
bool WorkbenchAdapter::selectSource(FixtureKind kind) { return _impl->selectSource(kind); }
bool WorkbenchAdapter::setGrid(bool grid) { return _impl->setGrid(grid); }
bool WorkbenchAdapter::setRangeSurface(bool surface) { return _impl->setRangeSurface(surface); }
bool WorkbenchAdapter::detach() { return _impl->detach(); }
bool WorkbenchAdapter::restore() { return _impl->restore(); }
bool WorkbenchAdapter::requestSyntheticFrame(FixtureKind kind, std::uint64_t sequence)
{
    return _impl->requestSyntheticFrame(kind, sequence);
}
void WorkbenchAdapter::cancelPending() { _impl->cancelPending(); }
bool WorkbenchAdapter::rerun() { return _impl->rerun(); }
bool WorkbenchAdapter::composite() { return _impl->composite(); }

} // namespace ge::workbench
